/*
 * vehicle_inputs.c - ICM inputs from the truck's trailer module.
 *
 * The reciprocal of light_outputs.c: light_outputs turns a light state into lamp-driver pins on the
 * OTM; this turns the truck's lamp signals into a light state on the ICM.
 *
 * Every VEHICLE_INPUT_SAMPLE_PERIOD_MS each input is read VEHICLE_INPUT_AVERAGE_COUNT times with
 * ADC1 and averaged, converted to millivolts at the pin (ADC calibration), scaled to the truck wire
 * through the input divider, and compared against the on/off thresholds with hysteresis:
 *   ON  above VEHICLE_INPUT_ON_THRESHOLD_MV
 *   OFF below VEHICLE_INPUT_OFF_THRESHOLD_MV
 *   unchanged in between
 * The result is packed into trailer_light_state_t (left, right, running = park). When it changes,
 * the registered callback is called once with the new state.
 *
 * Backup (VEHICLE_INPUT_PIN_REVERSE) is not sampled and reads as off: it isn't tapped yet and the
 * light state has no backup bit yet (system_plan item 20).
 * No check-pulse filter yet (system_plan item 18): added once the TRM outputs are scoped.
 *
 * Timing: the FreeRTOS tick is 10 ms, too coarse for a 5 ms period, so an esp_timer wakes a small
 * sampling task that does the ADC reads. The reads stay out of the esp_timer task, which other
 * timers (including Wi-Fi's) share.
 *
 * MISRA C:2025. Deviations are marked "MISRA deviation" with the rule and reason.
 */

#include "vehicle_inputs.h"

#include <stddef.h>

#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

/* ---------------------------------------------------------------------------
 * Private definitions
 * ------------------------------------------------------------------------- */

#define INPUT_COUNT                 (3U)
#define INPUT_INDEX_LEFT            (0U)
#define INPUT_INDEX_RIGHT           (1U)
#define INPUT_INDEX_RUNNING         (2U)

#define SAMPLE_PERIOD_US            ((uint64_t)VEHICLE_INPUT_SAMPLE_PERIOD_MS * 1000U)

/* 12 dB attenuation: about 0-3.1 V at the pin, enough for a 16 V truck wire through 56k/8.2k
 * (about 2.04 V at the pin). */
#define INPUT_ATTENUATION           (ADC_ATTEN_DB_12)

/* Only used when calibration isn't available: approximate full scale at 12 dB, 12-bit. */
#define UNCALIBRATED_FULL_SCALE_MV  (3100U)
#define ADC_RAW_MAX                 (4095U)

#define SAMPLE_TASK_STACK_BYTES     (4096U)   /* ESP-IDF stack sizes are in bytes. Not measured
                                                 yet: docs/tests/beta_tuning.md T4 */
#define SAMPLE_TASK_PRIORITY        (10U)     /* above normal app tasks, below Wi-Fi */

typedef struct {
    int8_t            pin;           /* GPIO, or -1 = not connected (input stays off) */
    const char       *name;          /* for log messages */
    adc_channel_t     channel;
    adc_cali_handle_t cali;          /* NULL = no calibration, approximate conversion */
    bool              on;            /* current state, after hysteresis */
    bool              read_failed;   /* last read failed; logs once per failure streak */
} vehicle_input_t;

static const char *TAG = "VEHICLE_INPUTS";

/* ---------------------------------------------------------------------------
 * Private state
 * s_inputs[].on and .read_failed are only touched by the sampling task (and init, before it
 * starts). s_state, s_cb and s_initialized are shared, so they're accessed under s_lock.
 * ------------------------------------------------------------------------- */

static vehicle_input_t s_inputs[INPUT_COUNT] = {
    { .pin = VEHICLE_INPUT_PIN_LEFT,  .name = "LEFT",    .cali = NULL, .on = false, .read_failed = false },
    { .pin = VEHICLE_INPUT_PIN_RIGHT, .name = "RIGHT",   .cali = NULL, .on = false, .read_failed = false },
    { .pin = VEHICLE_INPUT_PIN_PARK,  .name = "RUNNING", .cali = NULL, .on = false, .read_failed = false },
};

static portMUX_TYPE                s_lock        = portMUX_INITIALIZER_UNLOCKED;
static bool                        s_initialized = false;
static trailer_light_state_t       s_state       = { .raw = 0U };
static vehicle_inputs_change_cb_t  s_cb          = NULL;

static adc_oneshot_unit_handle_t   s_adc         = NULL;
static esp_timer_handle_t          s_timer       = NULL;
static TaskHandle_t                s_task        = NULL;
static StaticTask_t                s_task_buffer;                         /* static: no heap */
static StackType_t                 s_task_stack[SAMPLE_TASK_STACK_BYTES]; /* static: no heap */

/* ---------------------------------------------------------------------------
 * Private helpers: pure logic (no hardware access), also reached by the UNIT_TEST hooks
 * ------------------------------------------------------------------------- */

/* Pin voltage -> truck-wire voltage, through the divider. 64-bit so no divider value can overflow. */
static uint32_t pin_to_truck_mv(uint32_t pin_mv)
{
    const uint64_t total_ohm = (uint64_t)VEHICLE_INPUT_DIVIDER_R_TOP_OHM +
                               (uint64_t)VEHICLE_INPUT_DIVIDER_R_BOTTOM_OHM;
    const uint64_t truck_mv  = ((uint64_t)pin_mv * total_ohm) /
                               (uint64_t)VEHICLE_INPUT_DIVIDER_R_BOTTOM_OHM;

    return (truck_mv > (uint64_t)UINT32_MAX) ? UINT32_MAX : (uint32_t)truck_mv;
}

/* ON above the on threshold, OFF below the off threshold, unchanged in between. */
static bool apply_hysteresis(bool was_on, uint32_t truck_mv)
{
    bool on = was_on;

    if (truck_mv > VEHICLE_INPUT_ON_THRESHOLD_MV) {
        on = true;
    } else if (truck_mv < VEHICLE_INPUT_OFF_THRESHOLD_MV) {
        on = false;
    } else {
        /* in the hysteresis band: keep the previous state */
    }
    return on;
}

/* ---------------------------------------------------------------------------
 * Private helpers: hardware
 * ------------------------------------------------------------------------- */

static uint32_t raw_to_pin_mv(const vehicle_input_t *input, uint32_t raw)
{
    uint32_t pin_mv = (raw * UNCALIBRATED_FULL_SCALE_MV) / ADC_RAW_MAX;   /* fallback */

    if (input->cali != NULL) {
        int mv = 0;
        /* ESP-IDF's ADC API takes an int. Explicit cast; raw is at most 4095, so it always fits. */
        if ((adc_cali_raw_to_voltage(input->cali, (int)raw, &mv) == ESP_OK) && (mv >= 0)) {
            pin_mv = (uint32_t)mv;
        }
    }
    return pin_mv;
}

/* Average VEHICLE_INPUT_AVERAGE_COUNT reads. Returns false (out unchanged) if any read fails. */
static bool read_pin_mv(vehicle_input_t *input, uint32_t *out_pin_mv)
{
    uint32_t sum = 0U;
    bool ok = true;

    for (uint32_t i = 0U; (i < VEHICLE_INPUT_AVERAGE_COUNT) && ok; i++) {
        int raw = 0;
        const esp_err_t err = adc_oneshot_read(s_adc, input->channel, &raw);
        if ((err == ESP_OK) && (raw >= 0)) {
            sum += (uint32_t)raw;
        } else {
            ok = false;
            if (!input->read_failed) {
                ESP_LOGW(TAG, "%s: ADC read failed: %s", input->name, esp_err_to_name(err));
            }
        }
    }

    input->read_failed = !ok;
    if (ok) {
        *out_pin_mv = raw_to_pin_mv(input, sum / VEHICLE_INPUT_AVERAGE_COUNT);
    }
    return ok;
}

/* One sample of every input. Runs in the sampling task only. */
static void sample_once(void)
{
    trailer_light_state_t next = { .raw = 0U };
    trailer_light_state_t previous;
    vehicle_inputs_change_cb_t cb;

    for (uint32_t i = 0U; i < INPUT_COUNT; i++) {
        vehicle_input_t *const input = &s_inputs[i];
        uint32_t pin_mv = 0U;

        /* A failed read keeps the input's previous state. */
        if ((input->pin >= 0) && read_pin_mv(input, &pin_mv)) {
            const uint32_t truck_mv = pin_to_truck_mv(pin_mv);
            const bool was_on = input->on;

            input->on = apply_hysteresis(was_on, truck_mv);
            if (input->on != was_on) {
                ESP_LOGI(TAG, "%s %s at %lu mV", input->name, input->on ? "ON" : "OFF",
                         (unsigned long)truck_mv);
            }
        }
    }

    /* MISRA deviation (Rule 19.2, advisory): trailer_light_state_t is a union of bit-fields and a
     * raw byte (comm_protocol.h); written through the bit-fields, compared through raw. */
    next.flags.left    = s_inputs[INPUT_INDEX_LEFT].on    ? (uint8_t)1U : (uint8_t)0U;
    next.flags.right   = s_inputs[INPUT_INDEX_RIGHT].on   ? (uint8_t)1U : (uint8_t)0U;
    next.flags.running = s_inputs[INPUT_INDEX_RUNNING].on ? (uint8_t)1U : (uint8_t)0U;

    portENTER_CRITICAL(&s_lock);
    previous = s_state;
    s_state  = next;
    cb       = s_cb;
    portEXIT_CRITICAL(&s_lock);

    if ((next.raw != previous.raw) && (cb != NULL)) {
        cb(next);   /* outside the critical section: the callback may take its own locks */
    }
}

#ifdef VEHICLE_INPUTS_STACK_REPORT
/* For sizing SAMPLE_TASK_STACK_BYTES (docs/tests/beta_tuning.md, T4). Logs the most stack this task
 * has used, each time that reaches a new high. Off unless built with -DVEHICLE_INPUTS_STACK_REPORT;
 * remove once the stack size is set from measurements. */
static void report_stack_use(void)
{
    static UBaseType_t lowest_free = (UBaseType_t)SAMPLE_TASK_STACK_BYTES;
    const UBaseType_t free_now = uxTaskGetStackHighWaterMark(NULL);   /* bytes on ESP-IDF */

    if (free_now < lowest_free) {
        lowest_free = free_now;
        ESP_LOGI(TAG, "Stack: at most %u of %u bytes used",
                 (unsigned int)(SAMPLE_TASK_STACK_BYTES - free_now),
                 (unsigned int)SAMPLE_TASK_STACK_BYTES);
    }
}
#endif

static void sample_task(void *arg)
{
    (void)arg;

    for (;;) {
        /* Clear all pending wakeups: if a sample ever runs long, skip ahead instead of catching up. */
        (void)ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        sample_once();
#ifdef VEHICLE_INPUTS_STACK_REPORT
        report_stack_use();
#endif
    }
}

static void sample_timer_cb(void *arg)
{
    (void)arg;
    /* Runs in the esp_timer task: only wake the sampling task. Always returns pdPASS. */
    (void)xTaskNotifyGive(s_task);
}

static esp_err_t setup_input(vehicle_input_t *input)
{
    esp_err_t err = ESP_OK;

    if (input->pin >= 0) {
        adc_unit_t unit = ADC_UNIT_1;

        err = adc_oneshot_io_to_channel((int)input->pin, &unit, &input->channel);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "%s: GPIO%d is not an ADC pin", input->name, (int)input->pin);
            err = ESP_ERR_INVALID_ARG;
        } else if (unit != ADC_UNIT_1) {
            /* ADC2 reads can fail while Wi-Fi (ESP-NOW) is running. */
            ESP_LOGE(TAG, "%s: GPIO%d is on ADC2; vehicle inputs must use ADC1 pins (GPIO1-10)",
                     input->name, (int)input->pin);
            err = ESP_ERR_INVALID_ARG;
        } else {
            const adc_oneshot_chan_cfg_t chan_cfg = {
                .atten    = INPUT_ATTENUATION,
                .bitwidth = ADC_BITWIDTH_DEFAULT,
            };
            err = adc_oneshot_config_channel(s_adc, input->channel, &chan_cfg);
        }

        /* Calibration is best effort: without it the conversion is approximate, but the wide
         * gap between the on and off thresholds still works. */
        if ((err == ESP_OK) && (input->cali == NULL)) {
            const adc_cali_curve_fitting_config_t cali_cfg = {
                .unit_id  = ADC_UNIT_1,
                .chan     = input->channel,
                .atten    = INPUT_ATTENUATION,
                .bitwidth = ADC_BITWIDTH_DEFAULT,
            };
            const esp_err_t cali_err = adc_cali_create_scheme_curve_fitting(&cali_cfg, &input->cali);
            if (cali_err != ESP_OK) {
                input->cali = NULL;
                ESP_LOGW(TAG, "%s: no ADC calibration (%s), using approximate conversion",
                         input->name, esp_err_to_name(cali_err));
            }
        }
    }
    return err;
}

/* ---------------------------------------------------------------------------
 * Public API
 * ------------------------------------------------------------------------- */

esp_err_t vehicle_inputs_init(void)
{
    esp_err_t err = ESP_OK;
    bool initialized;

    portENTER_CRITICAL(&s_lock);
    initialized = s_initialized;
    portEXIT_CRITICAL(&s_lock);

    if (!initialized) {
        /* Each step is skipped if an earlier, failed init already did it, so init can be retried. */
        if (s_adc == NULL) {
            const adc_oneshot_unit_init_cfg_t unit_cfg = {
                .unit_id = ADC_UNIT_1,
            };
            err = adc_oneshot_new_unit(&unit_cfg, &s_adc);
        }

        for (uint32_t i = 0U; (i < INPUT_COUNT) && (err == ESP_OK); i++) {
            err = setup_input(&s_inputs[i]);
        }

        if ((err == ESP_OK) && (s_task == NULL)) {
            s_task = xTaskCreateStatic(sample_task, "vehicle_inputs", SAMPLE_TASK_STACK_BYTES, NULL,
                                       SAMPLE_TASK_PRIORITY, s_task_stack, &s_task_buffer);
            if (s_task == NULL) {
                err = ESP_ERR_NO_MEM;
            }
        }

        if ((err == ESP_OK) && (s_timer == NULL)) {
            const esp_timer_create_args_t timer_args = {
                .callback              = sample_timer_cb,
                .arg                   = NULL,
                .dispatch_method       = ESP_TIMER_TASK,
                .name                  = "vehicle_inputs",
                .skip_unhandled_events = true,
            };
            err = esp_timer_create(&timer_args, &s_timer);
        }

        if (err == ESP_OK) {
            err = esp_timer_start_periodic(s_timer, SAMPLE_PERIOD_US);
        }

        if (err == ESP_OK) {
            portENTER_CRITICAL(&s_lock);
            s_initialized = true;
            portEXIT_CRITICAL(&s_lock);
            ESP_LOGI(TAG, "Initialized, sampling every %u ms", (unsigned int)VEHICLE_INPUT_SAMPLE_PERIOD_MS);
        } else {
            ESP_LOGE(TAG, "Init failed: %s", esp_err_to_name(err));
        }
    }
    return err;
}

trailer_light_state_t vehicle_inputs_read(void)
{
    trailer_light_state_t state;

    portENTER_CRITICAL(&s_lock);
    state = s_state;
    portEXIT_CRITICAL(&s_lock);
    return state;
}

esp_err_t vehicle_inputs_call_back(vehicle_inputs_change_cb_t cb)
{
    portENTER_CRITICAL(&s_lock);
    s_cb = cb;
    portEXIT_CRITICAL(&s_lock);
    return ESP_OK;
}

#ifdef UNIT_TEST
uint32_t vehicle_inputs_test_truck_mv(uint32_t pin_mv)
{
    return pin_to_truck_mv(pin_mv);
}

bool vehicle_inputs_test_hysteresis(bool was_on, uint32_t truck_mv)
{
    return apply_hysteresis(was_on, truck_mv);
}
#endif
