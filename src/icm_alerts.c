/*
 * icm_alerts.c - the ICM's active alerts, sounds, LED and silence button. See icm_alerts.h.
 *
 * The table is changed by the command worker and read by the 50 ms output timer, under s_lock.
 * Event lines are built under the lock and sent after it is released.
 *
 * MISRA C:2025. Static allocation only.
 */

#include "icm_alerts.h"

#if defined(ROLE_ICM)

#include <string.h>

#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#include "board_config.h"

#define SOUND_ON        (0U)
#define SOUND_SILENCED  (1U)
#define SOUND_NONE      (2U)   /* INFO never sounds */

#define URGENT_BURST_MS     (3000U)   /* fast pulsing for 3 s ... */
#define URGENT_PULSE_MS     (250U)    /* ... 150 ms on, 100 ms off */
#define URGENT_ON_MS        (150U)
#define WARNING_BEEP_MS     (100U)    /* two beeps: on 0-100 ms, off, on 200-300 ms */
#define LED_FLASH_MS        (500U)    /* 1 Hz */
#define BUTTON_DEBOUNCE     (2U)      /* low on 2 updates in a row (100 ms) = pressed */

static const char *TAG = "ICM_ALERTS";

typedef struct {
    bool              used;
    char              type[ICM_ALERTS_TYPE_MAX_LEN + 1U];
    bool              has_mac;
    uint8_t           mac[APP_CONFIG_MAC_LEN];
    char              detail[ICM_ALERTS_DETAIL_MAX_LEN + 1U];   /* "" = none */
    icm_alert_level_t level;
    uint64_t          start_ms;        /* for AGE_S */
    uint64_t          sound_start_ms;  /* for the sound pattern */
    uint64_t          silenced_ms;
    uint8_t           sound;           /* SOUND_* */
} alert_t;

static alert_t            s_alerts[ICM_ALERTS_MAX];
static SemaphoreHandle_t  s_lock = NULL;
static StaticSemaphore_t  s_lock_buffer;
static icm_alerts_send_fn s_send = NULL;
#ifndef UNIT_TEST
static esp_timer_handle_t s_output_timer = NULL;
static uint32_t           s_button_low = 0U;
static bool               s_button_down = false;
#endif
static volatile bool      s_button_pressed = false;
#ifdef UNIT_TEST
static uint64_t           s_test_offset_ms = 0U;
#endif

static const char *const s_level_names[] = { "INFO", "WARNING", "URGENT", "CRITICAL" };
static const char *const s_sound_names[] = { "ON", "SILENCED", "NONE" };

/* ---------------------------------------------------------------------------
 * Helpers
 * ------------------------------------------------------------------------- */

static void lock(void)
{
    if (s_lock != NULL) {
        (void)xSemaphoreTake(s_lock, portMAX_DELAY);   /* waits forever: always succeeds */
    }
}

static void unlock(void)
{
    if (s_lock != NULL) {
        (void)xSemaphoreGive(s_lock);
    }
}

static uint64_t now_ms(void)
{
    uint64_t ms = (uint64_t)esp_timer_get_time() / 1000U;
#ifdef UNIT_TEST
    ms += s_test_offset_ms;
#endif
    return ms;
}

/* NULL and "-" both mean "no detail". */
static const char *detail_or_empty(const char *detail)
{
    return ((detail == NULL) || (strcmp(detail, "-") == 0)) ? "" : detail;
}

static bool same_key(const alert_t *a, const char *type, const uint8_t *mac, const char *detail)
{
    const bool mac_match = (mac == NULL) ? !a->has_mac
                                         : (a->has_mac && (memcmp(a->mac, mac, APP_CONFIG_MAC_LEN) == 0));
    return a->used && (strcmp(a->type, type) == 0) && mac_match &&
           (strcmp(a->detail, detail_or_empty(detail)) == 0);
}

/* Caller holds the lock. */
static alert_t *find(const char *type, const uint8_t *mac, const char *detail)
{
    for (uint32_t i = 0U; i < ICM_ALERTS_MAX; i++) {
        if (same_key(&s_alerts[i], type, mac, detail)) {
            return &s_alerts[i];
        }
    }
    return NULL;
}

/* "<TYPE> <MAC|-> <DETAIL|->" */
static void add_key(text_line_t *line, const alert_t *a)
{
    text_line_add_field(line, a->type);
    text_line_add_mac(line, a->has_mac ? a->mac : NULL);
    text_line_add_field(line, (a->detail[0] != '\0') ? a->detail : "-");
}

/* ALERT <LEVEL> <TYPE> <MAC|-> <DETAIL|-> <AGE_S> <SOUND> (app_protocol.md 8.1). Caller holds the lock. */
static void build_alert_line(const alert_t *a, text_line_t *line)
{
    const uint64_t age_ms = now_ms() - a->start_ms;
    text_line_init(line);
    text_line_add_str(line, "ALERT");
    text_line_add_field(line, s_level_names[a->level]);
    add_key(line, a);
    text_line_add_u32(line, (uint32_t)(age_ms / 1000U));
    text_line_add_field(line, s_sound_names[a->sound]);
}

static void build_key_line(const char *keyword, const alert_t *a, text_line_t *line)
{
    text_line_init(line);
    text_line_add_str(line, keyword);
    add_key(line, a);
}

static void send(const text_line_t *line)
{
    if (s_send != NULL) {
        s_send(line);
    }
}

/* Buzzer on or off for this level, ms after its sound started (system_plan item 17). */
static bool pattern_on(icm_alert_level_t level, uint64_t ms)
{
    bool on = false;
    if (level == ICM_ALERT_CRITICAL) {
        on = true;
    } else if (ms < ICM_ALERTS_SOUND_WINDOW_MS) {
        const uint64_t phase = ms % ICM_ALERTS_REPEAT_MS;
        if (level == ICM_ALERT_URGENT) {
            on = (phase < URGENT_BURST_MS) && ((phase % URGENT_PULSE_MS) < URGENT_ON_MS);
        } else if (level == ICM_ALERT_WARNING) {
            on = (phase < WARNING_BEEP_MS) ||
                 ((phase >= (2U * WARNING_BEEP_MS)) && (phase < (3U * WARNING_BEEP_MS)));
        } else {
            on = false;   /* INFO */
        }
    } else {
        on = false;       /* 5 minutes are up */
    }
    return on;
}

/* Buzzer and LED levels for now. */
static void compute_outputs(bool *buzzer, bool *led)
{
    const uint64_t now = now_ms();
    bool any = false;
    icm_alert_level_t highest = ICM_ALERT_INFO;
    const alert_t *sounding = NULL;

    lock();
    for (uint32_t i = 0U; i < ICM_ALERTS_MAX; i++) {
        const alert_t *a = &s_alerts[i];
        if (!a->used) {
            continue;
        }
        if (!any || (a->level > highest)) {
            highest = a->level;
        }
        any = true;
        if ((a->sound == SOUND_ON) &&
            ((sounding == NULL) || (a->level > sounding->level) ||
             ((a->level == sounding->level) && (a->sound_start_ms > sounding->sound_start_ms)))) {
            sounding = a;   /* most severe; the newest of that level restarts the pattern */
        }
    }
    *buzzer = (sounding != NULL) && pattern_on(sounding->level, now - sounding->sound_start_ms);
    unlock();

    if (!any) {
        *led = false;
    } else if (highest == ICM_ALERT_INFO) {
        *led = true;
    } else {
        *led = (((now / LED_FLASH_MS) % 2U) == 0U);
    }
}

#ifndef UNIT_TEST
static void output_timer_cb(void *arg)
{
    (void)arg;
    bool buzzer = false;
    bool led = false;
    compute_outputs(&buzzer, &led);
    (void)gpio_set_level((gpio_num_t)ICM_BUZZER_PIN, buzzer ? 1U : 0U);   /* fixed output pins */
    (void)gpio_set_level((gpio_num_t)ICM_ALERT_LED_PIN, led ? 1U : 0U);

    /* SW3: active low (to GND, internal pull-up). One press per push. */
    if (gpio_get_level((gpio_num_t)ICM_BUTTON_PIN) == 0) {
        if (s_button_low < BUTTON_DEBOUNCE) {
            s_button_low++;
        }
        if ((s_button_low >= BUTTON_DEBOUNCE) && !s_button_down) {
            s_button_down = true;
            s_button_pressed = true;
        }
    } else {
        s_button_low = 0U;
        s_button_down = false;
    }
}
#endif

/* ---------------------------------------------------------------------------
 * Public API
 * ------------------------------------------------------------------------- */

esp_err_t icm_alerts_init(icm_alerts_send_fn send_fn)
{
    esp_err_t err = ESP_OK;
    s_send = send_fn;

    if (s_lock == NULL) {
        s_lock = xSemaphoreCreateMutexStatic(&s_lock_buffer);
        if (s_lock == NULL) {
            err = ESP_ERR_NO_MEM;
        }
    }

#ifndef UNIT_TEST
    if ((err == ESP_OK) && (s_output_timer == NULL)) {
        const gpio_config_t out_cfg = {
            .pin_bit_mask = (1ULL << (uint32_t)ICM_BUZZER_PIN) | (1ULL << (uint32_t)ICM_ALERT_LED_PIN),
            .mode         = GPIO_MODE_OUTPUT,
            .pull_up_en   = GPIO_PULLUP_DISABLE,
            .pull_down_en = GPIO_PULLDOWN_DISABLE,
            .intr_type    = GPIO_INTR_DISABLE,
        };
        err = gpio_config(&out_cfg);
        if (err == ESP_OK) {
            const gpio_config_t in_cfg = {
                .pin_bit_mask = 1ULL << (uint32_t)ICM_BUTTON_PIN,
                .mode         = GPIO_MODE_INPUT,
                .pull_up_en   = GPIO_PULLUP_ENABLE,   /* SW3 pulls GPIO40 to GND, no pull-up on the board */
                .pull_down_en = GPIO_PULLDOWN_DISABLE,
                .intr_type    = GPIO_INTR_DISABLE,
            };
            err = gpio_config(&in_cfg);
        }
        if (err == ESP_OK) {
            const esp_timer_create_args_t timer_args = {
                .callback              = output_timer_cb,
                .arg                   = NULL,
                .dispatch_method       = ESP_TIMER_TASK,
                .name                  = "icm_alerts",
                .skip_unhandled_events = true,
            };
            err = esp_timer_create(&timer_args, &s_output_timer);
        }
        if (err == ESP_OK) {
            err = esp_timer_start_periodic(s_output_timer, (uint64_t)ICM_ALERTS_OUTPUT_MS * 1000U);
        }
    }
#endif

    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Init failed: %s", esp_err_to_name(err));
    }
    return err;
}

void icm_alerts_set(const char *type, const uint8_t *mac, const char *detail, icm_alert_level_t level)
{
    if ((type == NULL) || (strlen(type) > ICM_ALERTS_TYPE_MAX_LEN) ||
        (strlen(detail_or_empty(detail)) > ICM_ALERTS_DETAIL_MAX_LEN) || (level > ICM_ALERT_CRITICAL)) {
        return;
    }

    text_line_t line;
    bool send_line = false;
    const uint64_t now = now_ms();

    lock();
    alert_t *a = find(type, mac, detail);
    if (a == NULL) {
        for (uint32_t i = 0U; (i < ICM_ALERTS_MAX) && (a == NULL); i++) {
            if (!s_alerts[i].used) {
                a = &s_alerts[i];
            }
        }
        if (a != NULL) {
            (void)memset(a, 0, sizeof(*a));
            a->used = true;
            (void)strcpy(a->type, type);
            a->has_mac = (mac != NULL);
            if (mac != NULL) {
                (void)memcpy(a->mac, mac, APP_CONFIG_MAC_LEN);
            }
            (void)strcpy(a->detail, detail_or_empty(detail));
            a->level = level;
            a->start_ms = now;
            a->sound_start_ms = now;
            a->sound = (level == ICM_ALERT_INFO) ? SOUND_NONE : SOUND_ON;
            send_line = true;
        } else {
            ESP_LOGE(TAG, "Alert table full: %s not raised", type);
        }
    } else if (a->level != level) {
        const bool louder = (level > a->level);
        a->level = level;
        if (level == ICM_ALERT_INFO) {
            a->sound = SOUND_NONE;
        } else if (louder) {
            a->sound = SOUND_ON;          /* e.g. LAMP_SILENT INFO -> WARNING starts sounding */
            a->sound_start_ms = now;
        } else if (a->sound == SOUND_NONE) {
            a->sound = SOUND_ON;
        } else {
            /* quieter but still sounding: keep its sound state */
        }
        send_line = true;
    } else {
        /* already active at this level: nothing to tell */
    }
    if (send_line && (a != NULL)) {
        build_alert_line(a, &line);
    }
    unlock();

    if (send_line) {
        send(&line);
    }
}

void icm_alerts_clear(const char *type, const uint8_t *mac, const char *detail)
{
    if (type == NULL) {
        return;
    }
    text_line_t line;
    bool cleared = false;

    lock();
    alert_t *a = find(type, mac, detail);
    if (a != NULL) {
        build_key_line("CLEAR", a, &line);
        a->used = false;
        cleared = true;
    }
    unlock();

    if (cleared) {
        send(&line);
    }
}

/* Clear every alert matching type (if not NULL) and mac (if not NULL). */
static void clear_matching(const char *type, const uint8_t *mac)
{
    for (uint32_t i = 0U; i < ICM_ALERTS_MAX; i++) {
        text_line_t line;
        bool cleared = false;

        lock();
        alert_t *a = &s_alerts[i];
        if (a->used && ((type == NULL) || (strcmp(a->type, type) == 0)) &&
            ((mac == NULL) || (a->has_mac && (memcmp(a->mac, mac, APP_CONFIG_MAC_LEN) == 0)))) {
            build_key_line("CLEAR", a, &line);
            a->used = false;
            cleared = true;
        }
        unlock();

        if (cleared) {
            send(&line);
        }
    }
}

void icm_alerts_clear_type(const char *type)
{
    if (type != NULL) {
        clear_matching(type, NULL);
    }
}

void icm_alerts_clear_mac(const uint8_t *mac)
{
    if (mac != NULL) {
        clear_matching(NULL, mac);
    }
}

bool icm_alerts_is_active(const char *type, const uint8_t *mac, const char *detail)
{
    if (type == NULL) {
        return false;
    }
    lock();
    const bool active = (find(type, mac, detail) != NULL);
    unlock();
    return active;
}

esp_err_t icm_alerts_silence(const char *type, const uint8_t *mac, const char *detail)
{
    if (type == NULL) {
        return ESP_ERR_NOT_FOUND;
    }
    text_line_t line;
    esp_err_t err = ESP_ERR_NOT_FOUND;

    lock();
    alert_t *a = find(type, mac, detail);
    if (a != NULL) {
        if (a->sound != SOUND_NONE) {
            a->sound = SOUND_SILENCED;
            a->silenced_ms = now_ms();
        }
        build_key_line("SILENCED", a, &line);
        err = ESP_OK;
    }
    unlock();

    if (err == ESP_OK) {
        send(&line);
    }
    return err;
}

uint32_t icm_alerts_silence_all(void)
{
    uint32_t count = 0U;
    for (uint32_t i = 0U; i < ICM_ALERTS_MAX; i++) {
        text_line_t line;
        bool silenced = false;

        lock();
        alert_t *a = &s_alerts[i];
        if (a->used && (a->sound == SOUND_ON)) {
            a->sound = SOUND_SILENCED;
            a->silenced_ms = now_ms();
            build_key_line("SILENCED", a, &line);
            silenced = true;
        }
        unlock();

        if (silenced) {
            send(&line);
            count++;
        }
    }
    return count;
}

uint32_t icm_alerts_count(void)
{
    uint32_t count = 0U;
    lock();
    for (uint32_t i = 0U; i < ICM_ALERTS_MAX; i++) {
        if (s_alerts[i].used) {
            count++;
        }
    }
    unlock();
    return count;
}

bool icm_alerts_line(uint32_t index, text_line_t *line)
{
    bool found = false;
    uint32_t n = 0U;
    lock();
    for (uint32_t i = 0U; (i < ICM_ALERTS_MAX) && !found; i++) {
        if (s_alerts[i].used) {
            if (n == index) {
                build_alert_line(&s_alerts[i], line);
                found = true;
            }
            n++;
        }
    }
    unlock();
    return found;
}

void icm_alerts_tick(void)
{
    const uint64_t now = now_ms();
    for (uint32_t i = 0U; i < ICM_ALERTS_MAX; i++) {
        text_line_t line;
        bool resound = false;

        lock();
        alert_t *a = &s_alerts[i];
        if (a->used && (a->level == ICM_ALERT_CRITICAL) && (a->sound == SOUND_SILENCED) &&
            ((now - a->silenced_ms) >= ICM_ALERTS_SILENCE_MS)) {
            a->sound = SOUND_ON;          /* item 23: silenced only for a few minutes */
            a->sound_start_ms = now;
            build_alert_line(a, &line);
            resound = true;
        }
        unlock();

        if (resound) {
            send(&line);                  /* ALERT again: "starts sounding again" (app_protocol.md 8) */
        }
    }
}

bool icm_alerts_take_button_press(void)
{
    const bool pressed = s_button_pressed;
    s_button_pressed = false;
    return pressed;
}

#ifdef UNIT_TEST
void icm_alerts_test_reset(void)
{
    lock();
    (void)memset(s_alerts, 0, sizeof(s_alerts));
    unlock();
    s_test_offset_ms = 0U;
}

void icm_alerts_test_advance_ms(uint32_t ms)
{
    s_test_offset_ms += ms;
}

bool icm_alerts_test_pattern(icm_alert_level_t level, uint32_t ms_since_start)
{
    return pattern_on(level, ms_since_start);
}

void icm_alerts_test_output(bool *out_buzzer, bool *out_led)
{
    bool buzzer = false;
    bool led = false;
    compute_outputs(&buzzer, &led);
    if (out_buzzer != NULL) {
        *out_buzzer = buzzer;
    }
    if (out_led != NULL) {
        *out_led = led;
    }
}
#endif

#endif /* ROLE_ICM */
