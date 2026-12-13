/*
 * light_outputs.c - OTM lamp outputs.
 *
 * Drives the OTM's four lamp-driver inputs (running, right stop/turn, left stop/turn, backup) from
 * the light state the ICM broadcasts, using this OTM's signal mask from pairing:
 *   running         = mask RUN   AND state.running
 *   right stop/turn = mask RIGHT AND state.right
 *   left stop/turn  = mask LEFT  AND state.left
 *   backup          = always off for now (no backup bit in the light state yet)
 * Which stop/turn output a lamp uses is a wiring choice (docs/pairing.md, signals table).
 *
 * Plain GPIO outputs, active high. A pin set to -1 in board_config.h is skipped.
 * Also runs the pairing identify flash (all outputs blink together, with a timeout).
 *
 * Lamp-fault / current-sense reading is a separate module (docs/system_plan.md item 14).
 *
 * MISRA C:2025. Deviations are marked "MISRA deviation" with the rule and reason.
 */

#include "light_outputs.h"

#include <stddef.h>

#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

/* ---------------------------------------------------------------------------
 * Private definitions
 * ------------------------------------------------------------------------- */

#define LIGHT_OUTPUT_COUNT          (4U)
#define OUTPUT_INDEX_RUNNING        (0U)
#define OUTPUT_INDEX_STOP_TURN_R    (1U)
#define OUTPUT_INDEX_STOP_TURN_L    (2U)
#define OUTPUT_INDEX_BACKUP         (3U)

/* The blink timer fires every half period (one toggle per tick). */
#define IDENTIFY_HALF_PERIOD_MS     (LIGHT_OUTPUT_IDENTIFY_BLINK_PERIOD_MS / 2U)
#define IDENTIFY_HALF_PERIOD_US     ((uint64_t)IDENTIFY_HALF_PERIOD_MS * 1000U)
#define IDENTIFY_MAX_TICKS          (LIGHT_OUTPUT_IDENTIFY_TIMEOUT_MS / IDENTIFY_HALF_PERIOD_MS)

static const char *TAG = "LIGHT_OUTPUTS";

static const int8_t s_output_pins[LIGHT_OUTPUT_COUNT] = {
    LIGHT_OUTPUT_PIN_RUNNING,
    LIGHT_OUTPUT_PIN_STOP_TURN_R,
    LIGHT_OUTPUT_PIN_STOP_TURN_L,
    LIGHT_OUTPUT_PIN_BACKUP,
};

/* ---------------------------------------------------------------------------
 * Private state (all access under s_lock once initialized)
 * ------------------------------------------------------------------------- */

static bool                  s_initialized = false;
static trailer_signal_mask_t s_mask        = TRAILER_SIGNAL_NONE;
static trailer_light_state_t s_state       = { .raw = 0U };
static bool                  s_identifying = false;
static bool                  s_blink_on    = false;
static uint32_t              s_blink_ticks = 0U;

static esp_timer_handle_t    s_blink_timer = NULL;
static SemaphoreHandle_t     s_lock        = NULL;
static StaticSemaphore_t     s_lock_buffer;   /* static: no heap allocation */

/* ---------------------------------------------------------------------------
 * Private helpers
 * ------------------------------------------------------------------------- */

static void lock(void)
{
    /* portMAX_DELAY waits forever, so the take always succeeds; result intentionally unused. */
    (void)xSemaphoreTake(s_lock, portMAX_DELAY);
}

static void unlock(void)
{
    (void)xSemaphoreGive(s_lock);
}

static bool pin_is_connected(int8_t pin)
{
    return (pin >= 0);
}

static bool pin_is_output(int8_t pin)
{
    bool found = false;

    if (pin_is_connected(pin)) {
        for (uint32_t i = 0U; i < LIGHT_OUTPUT_COUNT; i++) {
            if (s_output_pins[i] == pin) {
                found = true;
            }
        }
    }
    return found;
}

/*
 * Decision logic, kept pure (no hardware access) so it can be tested on its own.
 */
static void compute_outputs(trailer_signal_mask_t mask, trailer_light_state_t state,
                            bool levels[LIGHT_OUTPUT_COUNT])
{
    /* MISRA deviation (Rule 19.2, advisory): trailer_light_state_t is a union of bit-fields and a
     * raw byte (comm_protocol.h); read here through the bit-field member only. */
    const bool left    = (state.flags.left    != 0U);
    const bool right   = (state.flags.right   != 0U);
    const bool running = (state.flags.running != 0U);

    const bool follows_run   = ((mask & TRAILER_SIGNAL_RUN)   != 0U);
    const bool follows_left  = ((mask & TRAILER_SIGNAL_LEFT)  != 0U);
    const bool follows_right = ((mask & TRAILER_SIGNAL_RIGHT) != 0U);

    levels[OUTPUT_INDEX_RUNNING]     = (follows_run && running);
    levels[OUTPUT_INDEX_STOP_TURN_R] = (follows_right && right);
    levels[OUTPUT_INDEX_STOP_TURN_L] = (follows_left && left);
    levels[OUTPUT_INDEX_BACKUP]      = false;   /* no backup bit in the light state yet */
}

static esp_err_t write_levels(const bool levels[LIGHT_OUTPUT_COUNT])
{
    esp_err_t result = ESP_OK;

    for (uint32_t i = 0U; i < LIGHT_OUTPUT_COUNT; i++) {
        if (pin_is_connected(s_output_pins[i])) {
            /* MISRA deviation (Rule 10.5): int8_t pin converted to ESP-IDF's gpio_num_t enum. */
            const esp_err_t err = gpio_set_level((gpio_num_t)s_output_pins[i], levels[i] ? 1U : 0U);
            if ((err != ESP_OK) && (result == ESP_OK)) {
                result = err;
            }
        }
    }
    return result;
}

static esp_err_t write_all(bool on)
{
    bool levels[LIGHT_OUTPUT_COUNT];

    for (uint32_t i = 0U; i < LIGHT_OUTPUT_COUNT; i++) {
        levels[i] = on;
    }
    return write_levels(levels);
}

/* Apply s_mask / s_state to the pins. Caller holds s_lock. */
static esp_err_t apply_state(void)
{
    bool levels[LIGHT_OUTPUT_COUNT];

    compute_outputs(s_mask, s_state, levels);
    return write_levels(levels);
}

static void stop_blink_timer(void)
{
    /* ESP_ERR_INVALID_STATE only means the timer wasn't running. */
    const esp_err_t err = esp_timer_stop(s_blink_timer);
    if ((err != ESP_OK) && (err != ESP_ERR_INVALID_STATE)) {
        ESP_LOGE(TAG, "Failed to stop identify timer: %s", esp_err_to_name(err));
    }
}

static void identify_timer_cb(void *arg)
{
    bool timed_out = false;
    esp_err_t err = ESP_OK;

    (void)arg;

    lock();
    if (s_identifying) {
        s_blink_ticks++;
        if (s_blink_ticks >= IDENTIFY_MAX_TICKS) {
            s_identifying = false;
            timed_out = true;
            err = apply_state();   /* back to the last commanded state */
        } else {
            s_blink_on = !s_blink_on;
            err = write_all(s_blink_on);
        }
    }
    unlock();

    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Identify flash write failed: %s", esp_err_to_name(err));
    }
    if (timed_out) {
        stop_blink_timer();
        ESP_LOGW(TAG, "Identify flash timed out (lamp not selected)");
    }
}

/* ---------------------------------------------------------------------------
 * Public API
 * ------------------------------------------------------------------------- */

esp_err_t light_outputs_init(void)
{
    esp_err_t err = ESP_OK;

    if (!s_initialized) {
        uint64_t pin_mask = 0U;

        for (uint32_t i = 0U; i < LIGHT_OUTPUT_COUNT; i++) {
            if (pin_is_connected(s_output_pins[i])) {
                pin_mask |= (1ULL << (uint32_t)s_output_pins[i]);
            }
        }

        s_lock = xSemaphoreCreateMutexStatic(&s_lock_buffer);
        if (s_lock == NULL) {
            err = ESP_ERR_NO_MEM;
        }

        if ((err == ESP_OK) && (pin_mask != 0U)) {
            const gpio_config_t cfg = {
                .pin_bit_mask = pin_mask,
                .mode         = GPIO_MODE_OUTPUT,
                .pull_up_en   = GPIO_PULLUP_DISABLE,
                .pull_down_en = GPIO_PULLDOWN_DISABLE,
                .intr_type    = GPIO_INTR_DISABLE,
            };
            err = gpio_config(&cfg);
        }

        if (err == ESP_OK) {
            err = write_all(false);   /* startup: everything off until the first valid packet */
        }

        if (err == ESP_OK) {
            const esp_timer_create_args_t timer_args = {
                .callback              = identify_timer_cb,
                .arg                   = NULL,
                .dispatch_method       = ESP_TIMER_TASK,
                .name                  = "identify_flash",
                .skip_unhandled_events = true,
            };
            err = esp_timer_create(&timer_args, &s_blink_timer);
        }

        if (err == ESP_OK) {
            s_initialized = true;
            ESP_LOGI(TAG, "Initialized, all outputs off");
        } else {
            ESP_LOGE(TAG, "Init failed: %s", esp_err_to_name(err));
        }
    }
    return err;
}

esp_err_t light_outputs_set_mask(trailer_signal_mask_t mask)
{
    esp_err_t err = ESP_OK;

    if (!s_initialized) {
        err = ESP_ERR_INVALID_STATE;
    } else {
        lock();
        s_mask = mask;
        if (!s_identifying) {
            err = apply_state();
        }
        unlock();
    }
    return err;
}

void light_outputs_set(trailer_light_state_t state)
{
    if (s_initialized) {
        esp_err_t err = ESP_OK;

        lock();
        s_state = state;   /* always saved; shown once any identify flash ends */
        if (!s_identifying) {
            err = apply_state();
        }
        unlock();

        if (err != ESP_OK) {
            ESP_LOGE(TAG, "Output write failed: %s", esp_err_to_name(err));
        }
    }
}

esp_err_t light_outputs_set_single(int8_t pin, bool on)
{
    esp_err_t err;

    if (!s_initialized) {
        err = ESP_ERR_INVALID_STATE;
    } else if (!pin_is_output(pin)) {
        err = ESP_ERR_INVALID_ARG;
    } else {
        lock();
        /* MISRA deviation (Rule 10.5): int8_t pin converted to ESP-IDF's gpio_num_t enum. */
        err = gpio_set_level((gpio_num_t)pin, on ? 1U : 0U);
        unlock();
    }
    return err;
}

trailer_light_state_t light_outputs_get_current(void)
{
    trailer_light_state_t state = { .raw = 0U };

    if (s_initialized) {
        lock();
        state = s_state;
        unlock();
    }
    return state;
}

esp_err_t light_outputs_identify_start(void)
{
    esp_err_t err;

    if (!s_initialized) {
        err = ESP_ERR_INVALID_STATE;
    } else {
        stop_blink_timer();   /* restart cleanly if already blinking */

        lock();
        s_identifying = true;
        s_blink_ticks = 0U;
        s_blink_on    = true;
        err = write_all(true);
        unlock();

        if (err == ESP_OK) {
            err = esp_timer_start_periodic(s_blink_timer, IDENTIFY_HALF_PERIOD_US);
        }

        if (err != ESP_OK) {
            lock();
            s_identifying = false;
            (void)apply_state();   /* best effort: back to normal outputs; start error is returned */
            unlock();
            ESP_LOGE(TAG, "Identify start failed: %s", esp_err_to_name(err));
        }
    }
    return err;
}

esp_err_t light_outputs_identify_stop(void)
{
    esp_err_t err;

    if (!s_initialized) {
        err = ESP_ERR_INVALID_STATE;
    } else {
        stop_blink_timer();

        lock();
        s_identifying = false;
        err = apply_state();   /* restore the last commanded state */
        unlock();
    }
    return err;
}

bool light_outputs_is_identifying(void)
{
    bool identifying = false;

    if (s_initialized) {
        lock();
        identifying = s_identifying;
        unlock();
    }
    return identifying;
}

