/*
 * otm_status.c - the OTM's status reports. See otm_status.h.
 *
 * One task, woken every OTM_STATUS_SAMPLE_PERIOD_MS: read, decide, send. The readings are shared with
 * otm_status_get() under a spinlock.
 *
 * MISRA C:2025. Static allocation only.
 */

#include "otm_status.h"

#if defined(ROLE_OTM)

#include <string.h>

#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "board_config.h"
#include "comm_protocol.h"
#include "trailer_wireless.h"

#define CHANNEL_COUNT               (3U)
#define CHANNEL_FEED_A              (0U)
#define CHANNEL_FEED_B              (1U)
#define CHANNEL_CAP                 (2U)

#define AVERAGE_COUNT               (4U)          /* conversions averaged per reading */
#define ADC_ATTENUATION             (ADC_ATTEN_DB_12)   /* about 0-3.1 V at the pin */
#define UNCALIBRATED_FULL_SCALE_MV  (3100U)       /* fallback when calibration isn't available */
#define ADC_RAW_MAX                 (4095U)

#define STATUS_TASK_STACK_BYTES     (3072U)       /* ESP-IDF stack sizes are in bytes. Not measured yet */
#define STATUS_TASK_PRIORITY        (8U)

static const char *TAG = "OTM_STATUS";

typedef struct {
    int8_t            pin;
    adc_channel_t     channel;
    adc_cali_handle_t cali;   /* NULL = approximate conversion */
} status_channel_t;

static status_channel_t s_channels[CHANNEL_COUNT] = {
    { .pin = OTM_FEED_A_PIN, .cali = NULL },
    { .pin = OTM_FEED_B_PIN, .cali = NULL },
    { .pin = OTM_CAP_PIN,    .cali = NULL },
};

static adc_oneshot_unit_handle_t s_adc = NULL;
static TaskHandle_t  s_task = NULL;
static StaticTask_t  s_task_buffer;
static StackType_t   s_task_stack[STATUS_TASK_STACK_BYTES];

/* Shared with otm_status_get() */
static portMUX_TYPE s_lock    = portMUX_INITIALIZER_UNLOCKED;
static bool         s_sampled = false;
static uint8_t      s_feeds   = 0U;
static uint16_t     s_cap_mv  = 0U;

#ifdef UNIT_TEST
static volatile uint32_t s_test_send_count = 0U;
static volatile uint8_t  s_test_last_feeds = 0U;
#endif

/* ---------------------------------------------------------------------------
 * Pure helpers
 * ------------------------------------------------------------------------- */

static uint32_t divider_to_source_mv(uint32_t pin_mv, uint32_t r_top_ohm, uint32_t r_bottom_ohm)
{
    const uint64_t source_mv = ((uint64_t)pin_mv * ((uint64_t)r_top_ohm + (uint64_t)r_bottom_ohm)) /
                               (uint64_t)r_bottom_ohm;
    return (source_mv > (uint64_t)UINT32_MAX) ? UINT32_MAX : (uint32_t)source_mv;
}

static uint32_t feed_mv_from_pin(uint32_t pin_mv)
{
    return divider_to_source_mv(pin_mv, OTM_FEED_DIVIDER_R_TOP_OHM, OTM_FEED_DIVIDER_R_BOTTOM_OHM);
}

/* Present above the on threshold, absent below the off threshold, unchanged in between. */
static bool feed_present(bool was_present, uint32_t feed_mv)
{
    bool present = was_present;
    if (feed_mv > OTM_FEED_ON_THRESHOLD_MV) {
        present = true;
    } else if (feed_mv < OTM_FEED_OFF_THRESHOLD_MV) {
        present = false;
    } else {
        /* in the hysteresis band: keep the previous state */
    }
    return present;
}

/* ---------------------------------------------------------------------------
 * Hardware
 * ------------------------------------------------------------------------- */

static esp_err_t setup_channel(status_channel_t *ch)
{
    adc_unit_t unit = ADC_UNIT_1;
    esp_err_t err = adc_oneshot_io_to_channel((int)ch->pin, &unit, &ch->channel);
    if ((err != ESP_OK) || (unit != ADC_UNIT_1)) {
        ESP_LOGE(TAG, "GPIO%d is not an ADC1 pin", (int)ch->pin);
        err = ESP_ERR_INVALID_ARG;
    } else {
        const adc_oneshot_chan_cfg_t chan_cfg = {
            .atten    = ADC_ATTENUATION,
            .bitwidth = ADC_BITWIDTH_DEFAULT,
        };
        err = adc_oneshot_config_channel(s_adc, ch->channel, &chan_cfg);
    }

    if ((err == ESP_OK) && (ch->cali == NULL)) {
        const adc_cali_curve_fitting_config_t cali_cfg = {
            .unit_id  = ADC_UNIT_1,
            .chan     = ch->channel,
            .atten    = ADC_ATTENUATION,
            .bitwidth = ADC_BITWIDTH_DEFAULT,
        };
        if (adc_cali_create_scheme_curve_fitting(&cali_cfg, &ch->cali) != ESP_OK) {
            ch->cali = NULL;   /* best effort: approximate conversion instead */
            ESP_LOGW(TAG, "GPIO%d: no ADC calibration, approximate readings", (int)ch->pin);
        }
    }
    return err;
}

/* Averaged pin voltage in mV, or 0 if every read failed. */
static uint32_t read_pin_mv(const status_channel_t *ch)
{
    uint32_t sum = 0U;
    uint32_t good = 0U;
    for (uint32_t i = 0U; i < AVERAGE_COUNT; i++) {
        int raw = 0;
        if ((adc_oneshot_read(s_adc, ch->channel, &raw) == ESP_OK) && (raw >= 0)) {
            sum += (uint32_t)raw;
            good++;
        }
    }
    if (good == 0U) {
        return 0U;
    }

    const uint32_t raw_avg = sum / good;
    uint32_t pin_mv = (raw_avg * UNCALIBRATED_FULL_SCALE_MV) / ADC_RAW_MAX;
    if (ch->cali != NULL) {
        int mv = 0;
        if ((adc_cali_raw_to_voltage(ch->cali, (int)raw_avg, &mv) == ESP_OK) && (mv >= 0)) {
            pin_mv = (uint32_t)mv;
        }
    }
    return pin_mv;
}

static void send_report(uint8_t feeds, uint16_t cap_mv)
{
    trailer_status_t status;
    (void)memset(&status, 0, sizeof(status));
    status.bulb_fault_detected = false;   /* lamp faults left out of the demo (decision 9) */
    status.battery_mv = cap_mv;
    status.feeds = feeds;
    /* INVALID_STATE while not paired: nothing to report to. */
    (void)trailer_wireless_send_status(&status);
#ifdef UNIT_TEST
    s_test_send_count++;
    s_test_last_feeds = feeds;
#endif
}

static void status_task(void *arg)
{
    (void)arg;
    bool present_a = false;
    bool present_b = false;
    bool first = true;
    uint8_t last_sent_feeds = 0U;
    TickType_t last_report = 0U;

    bool power_lost_acked = false;   /* ICM acknowledged a POWER_LOST report */
    bool power_lost_sent = false;
    uint32_t ack_count_at_send = 0U;
    TickType_t last_power_send = 0U;

    TickType_t wake = xTaskGetTickCount();
    for (;;) {
        vTaskDelayUntil(&wake, pdMS_TO_TICKS(OTM_STATUS_SAMPLE_PERIOD_MS));

        present_a = feed_present(present_a, feed_mv_from_pin(read_pin_mv(&s_channels[CHANNEL_FEED_A])));
        present_b = feed_present(present_b, feed_mv_from_pin(read_pin_mv(&s_channels[CHANNEL_FEED_B])));
        const uint32_t cap = divider_to_source_mv(read_pin_mv(&s_channels[CHANNEL_CAP]),
                                                  OTM_CAP_DIVIDER_R_TOP_OHM, OTM_CAP_DIVIDER_R_BOTTOM_OHM);
        const uint16_t cap_mv = (cap > UINT16_MAX) ? UINT16_MAX : (uint16_t)cap;
        const uint8_t feeds = (uint8_t)((present_a ? COMM_FEED_A : 0U) | (present_b ? COMM_FEED_B : 0U));

        portENTER_CRITICAL(&s_lock);
        s_feeds = feeds;
        s_cap_mv = cap_mv;
        s_sampled = true;
        portEXIT_CRITICAL(&s_lock);

        const TickType_t now = xTaskGetTickCount();
        if (feeds == 0U) {
            /* POWER_LOST (item 12): resend until one is acknowledged by the ICM's radio. */
            if (!power_lost_acked) {
                if (power_lost_sent && (trailer_wireless_ack_count() != ack_count_at_send)) {
                    power_lost_acked = true;
                    ESP_LOGW(TAG, "Power lost: reported to the ICM");
                } else if (!power_lost_sent ||
                           ((now - last_power_send) >= pdMS_TO_TICKS(OTM_STATUS_POWER_LOST_RESEND_MS))) {
                    ack_count_at_send = trailer_wireless_ack_count();
                    send_report(feeds, cap_mv);
                    power_lost_sent = true;
                    last_power_send = now;
                    last_report = now;
                    last_sent_feeds = feeds;
                } else {
                    /* wait for the ack or the next resend */
                }
            }
        } else {
            power_lost_acked = false;
            power_lost_sent = false;
        }

        if (first || (feeds != last_sent_feeds) ||
            ((now - last_report) >= pdMS_TO_TICKS(OTM_STATUS_REPORT_PERIOD_MS))) {
            send_report(feeds, cap_mv);
            last_report = now;
            last_sent_feeds = feeds;
            first = false;
        }
    }
}

/* ---------------------------------------------------------------------------
 * Public API
 * ------------------------------------------------------------------------- */

esp_err_t otm_status_init(void)
{
    esp_err_t err = ESP_OK;

    if (s_task == NULL) {
        if (s_adc == NULL) {
            const adc_oneshot_unit_init_cfg_t unit_cfg = {
                .unit_id = ADC_UNIT_1,
            };
            err = adc_oneshot_new_unit(&unit_cfg, &s_adc);
        }
        for (uint32_t i = 0U; (i < CHANNEL_COUNT) && (err == ESP_OK); i++) {
            err = setup_channel(&s_channels[i]);
        }
        if (err == ESP_OK) {
            s_task = xTaskCreateStatic(status_task, "otm_status", STATUS_TASK_STACK_BYTES, NULL,
                                       STATUS_TASK_PRIORITY, s_task_stack, &s_task_buffer);
            if (s_task == NULL) {
                err = ESP_ERR_NO_MEM;
            }
        }
        if (err == ESP_OK) {
            ESP_LOGI(TAG, "Reporting status every %u ms", (unsigned int)OTM_STATUS_REPORT_PERIOD_MS);
        } else {
            ESP_LOGE(TAG, "Init failed: %s", esp_err_to_name(err));
        }
    }
    return err;
}

bool otm_status_get(uint8_t *out_feeds, uint16_t *out_cap_mv)
{
    portENTER_CRITICAL(&s_lock);
    const bool sampled = s_sampled;
    const uint8_t feeds = s_feeds;
    const uint16_t cap_mv = s_cap_mv;
    portEXIT_CRITICAL(&s_lock);

    if (out_feeds != NULL) {
        *out_feeds = feeds;
    }
    if (out_cap_mv != NULL) {
        *out_cap_mv = cap_mv;
    }
    return sampled;
}

#ifdef UNIT_TEST
uint32_t otm_status_test_feed_mv(uint32_t pin_mv)
{
    return feed_mv_from_pin(pin_mv);
}

bool otm_status_test_feed_present(bool was_present, uint32_t feed_mv)
{
    return feed_present(was_present, feed_mv);
}

uint32_t otm_status_test_send_count(void)
{
    return s_test_send_count;
}

uint8_t otm_status_test_last_feeds(void)
{
    return s_test_last_feeds;
}
#endif

#endif /* ROLE_OTM */
