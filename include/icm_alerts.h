#pragma once

/*
 * icm_alerts: the ICM's active alerts, their sounds and LED, and SW3 to silence them
 * (docs/system_plan.md item 17, docs/app_protocol.md section 8, docs/demo_plan.md order step 4b).
 * ICM build only.
 *
 * - An alert is identified by type + MAC + detail (app_protocol.md 8.1). icm_alerts_set() raises it or
 *   changes its level; icm_alerts_clear() ends it. Each sends its event line to the app (ALERT / CLEAR).
 * - Deciding WHEN an alert is active is the caller's job (cab_wireless's lamp check); this module only
 *   keeps the list, the sound and the LED.
 * - Sounds (active buzzer, on/off), decided 2026-12-13 (demo_plan.md, firmware decision 6):
 *     CRITICAL  continuous until fixed; a silenced one sounds again after ICM_ALERTS_SILENCE_MS
 *     URGENT    3 s of fast pulsing (150 ms on / 100 ms off), every 30 s for 5 min
 *     WARNING   two short beeps, every 30 s for 5 min
 *     INFO      no sound (SOUND NONE)
 *   The most severe sounding alert sets the pattern.
 * - LED (ICM_ALERT_LED_PIN): off with no alerts; steady when only INFO alerts are active; flashing at
 *   1 Hz for WARNING and above (system_plan items 13, 15). It stays on while silenced alerts remain.
 * - SW3 (ICM_BUTTON_PIN): a press while any alert is sounding silences all sounding alerts.
 * - Called from the command worker only (set, clear, silence, tick, lines); the output timer only reads.
 */

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "text_line.h"

#if defined(ROLE_ICM)

#define ICM_ALERTS_MAX              (24U)
#define ICM_ALERTS_TYPE_MAX_LEN     (20U)       /* "VERSION_MISMATCH" */
#define ICM_ALERTS_DETAIL_MAX_LEN   (12U)       /* "16/16", "STOP_TURN", "A" */
#define ICM_ALERTS_REPEAT_MS        (30000U)    /* urgent / warning sound repeats (item 17) */
#define ICM_ALERTS_SOUND_WINDOW_MS  (300000U)   /* ... for 5 min, then stops (item 17) */
#define ICM_ALERTS_SILENCE_MS       (300000U)   /* silenced critical sounds again after 5 min (item 23) */
#define ICM_ALERTS_OUTPUT_MS        (50U)       /* buzzer / LED / button update period */

typedef enum {
    ICM_ALERT_INFO = 0,   /* in order of severity */
    ICM_ALERT_WARNING,
    ICM_ALERT_URGENT,
    ICM_ALERT_CRITICAL,
} icm_alert_level_t;

/** @brief Sends one event line to the app (cab_wireless provides it). */
typedef void (*icm_alerts_send_fn)(const text_line_t *line);

/**
 * @brief Set up the buzzer, LED and button pins and start the 50 ms output timer (not in test builds:
 *        tests call icm_alerts_test_output()). send is used for ALERT / CLEAR / SILENCED lines.
 */
esp_err_t icm_alerts_init(icm_alerts_send_fn send);

/**
 * @brief Raise an alert, or change its level. Sends ALERT when it's new or its level changes.
 * @param mac    the lamp, or NULL for a trailer-wide alert ("-")
 * @param detail e.g. "A", "6/8", or NULL ("-")
 */
void icm_alerts_set(const char *type, const uint8_t *mac, const char *detail, icm_alert_level_t level);

/** @brief End an alert if it's active. Sends CLEAR. */
void icm_alerts_clear(const char *type, const uint8_t *mac, const char *detail);

/** @brief End every alert of this type (any MAC and detail). Sends CLEAR for each. */
void icm_alerts_clear_type(const char *type);

/** @brief End every alert for this lamp (it was removed). Sends CLEAR for each. */
void icm_alerts_clear_mac(const uint8_t *mac);

bool icm_alerts_is_active(const char *type, const uint8_t *mac, const char *detail);

/**
 * @brief Silence one alert (SILENCE from the app). The LED stays on until it clears.
 * @return ESP_OK (and SILENCED is sent), or ESP_ERR_NOT_FOUND if it isn't active.
 */
esp_err_t icm_alerts_silence(const char *type, const uint8_t *mac, const char *detail);

/** @brief Silence every sounding alert (SW3). Sends SILENCED for each. @return how many. */
uint32_t icm_alerts_silence_all(void);

/** @brief Number of active alerts. */
uint32_t icm_alerts_count(void);

/** @brief The ALERT line for active alert number index (ALERTS reply). @return false past the end. */
bool icm_alerts_line(uint32_t index, text_line_t *line);

/** @brief Call every 100 ms (command worker): a silenced critical alert sounds again after 5 min. */
void icm_alerts_tick(void);

/** @brief True if SW3 was pressed since the last call (the output timer saw a press). */
bool icm_alerts_take_button_press(void);

#ifdef UNIT_TEST
/* Test-only hooks (built only with -DUNIT_TEST). */
/** @brief Forget every alert without sending anything. */
void icm_alerts_test_reset(void);
/** @brief Move the module's clock forward (5-minute timeouts without waiting). */
void icm_alerts_test_advance_ms(uint32_t ms);
/** @brief Buzzer state for a level, ms after its sound started (pure pattern). */
bool icm_alerts_test_pattern(icm_alert_level_t level, uint32_t ms_since_start);
/** @brief Run one output update; returns the buzzer and LED levels it would set. */
void icm_alerts_test_output(bool *out_buzzer, bool *out_led);
#endif

#endif /* ROLE_ICM */
