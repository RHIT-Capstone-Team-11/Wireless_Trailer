/*
 * otm_pairing.c - the OTM's side of pairing. See otm_pairing.h.
 *
 * MISRA C:2025. Static allocation only.
 */

#include "otm_pairing.h"

#if defined(ROLE_OTM)

#include <stdbool.h>
#include <string.h>

#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/timers.h"

#include "board_config.h"
#include "comm_protocol.h"
#include "firmware_version.h"
#include "light_outputs.h"
#include "trailer_wireless.h"

static const char *TAG = "OTM_PAIRING";

static uint8_t            s_pending_icm[APP_CONFIG_MAC_LEN];   /* from the last PAIR_RESP */
static esp_timer_handle_t s_button_timer = NULL;
static uint32_t           s_button_low_count = 0U;
static bool               s_button_pressed = false;

/* ---------------------------------------------------------------------------
 * Work done on the FreeRTOS timer task (flash writes, ESP-NOW peer changes)
 * ------------------------------------------------------------------------- */

static void deferred_save(void *arg, uint32_t signals)
{
    (void)arg;
    const esp_err_t err = otm_pairing_save(s_pending_icm, (trailer_signal_mask_t)signals);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Pairing not saved: %s", esp_err_to_name(err));
    }
}

static void deferred_forget(void *arg, uint32_t unused)
{
    (void)arg;
    (void)unused;
    const esp_err_t err = otm_pairing_forget();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Forget failed: %s", esp_err_to_name(err));
    }
}

/* ---------------------------------------------------------------------------
 * Callbacks (Wi-Fi task, esp_timer task): hand the work over and return
 * ------------------------------------------------------------------------- */

static void on_paired(const uint8_t *cab_mac)
{
    if (cab_mac != NULL) {
        (void)memcpy(s_pending_icm, cab_mac, APP_CONFIG_MAC_LEN);
        const uint32_t signals = (uint32_t)trailer_wireless_get_pair_signals();
        if (xTimerPendFunctionCall(deferred_save, NULL, signals, 0U) != pdPASS) {
            ESP_LOGE(TAG, "Pairing save not queued");
        }
    }
}

static void on_unpair(void)
{
    if (xTimerPendFunctionCall(deferred_forget, NULL, 0U, 0U) != pdPASS) {
        ESP_LOGE(TAG, "Forget not queued");
    }
}

/* SW3: active low (to GND when pressed, internal pull-up). Acts once per press. */
static void button_timer_cb(void *arg)
{
    (void)arg;
    if (gpio_get_level((gpio_num_t)OTM_BUTTON_PIN) == 0) {
        if (s_button_low_count < OTM_BUTTON_DEBOUNCE_COUNT) {
            s_button_low_count++;
        }
        if ((s_button_low_count >= OTM_BUTTON_DEBOUNCE_COUNT) && !s_button_pressed) {
            s_button_pressed = true;
            ESP_LOGI(TAG, "Button: forgetting the ICM");
            on_unpair();
        }
    } else {
        s_button_low_count = 0U;
        s_button_pressed = false;
    }
}

/* ---------------------------------------------------------------------------
 * Public API
 * ------------------------------------------------------------------------- */

esp_err_t otm_pairing_send_boot_info(void)
{
    trailer_payload_t payload;
    (void)memset(&payload, 0, sizeof(payload));
    (void)strncpy(payload.boot_info.fw_version, FIRMWARE_VERSION, COMM_FW_VERSION_LEN - 1U);
    return trailer_wireless_send(COMM_MSG_BOOT_INFO, &payload);
}

esp_err_t otm_pairing_save(const uint8_t icm_mac[APP_CONFIG_MAC_LEN], trailer_signal_mask_t signals)
{
    if (icm_mac == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    /* Keys are zeros until security is built (system_plan item 25). */
    static const uint8_t s_no_link_key[APP_CONFIG_LINK_KEY_LEN] = { 0U };
    static const uint8_t s_no_trailer_key[APP_CONFIG_TRAILER_KEY_LEN] = { 0U };

    esp_err_t err = app_config_save_pairing(icm_mac, s_no_link_key, s_no_trailer_key, signals);
    if (err == ESP_OK) {
        err = light_outputs_set_mask(signals);
    }
    if (err == ESP_OK) {
        err = light_outputs_identify_stop();
    }
    if (err == ESP_OK) {
        const esp_err_t boot_err = otm_pairing_send_boot_info();
        if (boot_err != ESP_OK) {
            ESP_LOGW(TAG, "BOOT_INFO not sent: %s", esp_err_to_name(boot_err));   /* not fatal */
        }
        ESP_LOGI(TAG, "Paired to %02X:%02X:%02X:%02X:%02X:%02X, signals 0x%02X", icm_mac[0], icm_mac[1],
                 icm_mac[2], icm_mac[3], icm_mac[4], icm_mac[5], (unsigned int)signals);
    }
    return err;
}

esp_err_t otm_pairing_forget(void)
{
    esp_err_t err = app_config_clear_pairing();
    const esp_err_t mask_err = light_outputs_set_mask(TRAILER_SIGNAL_NONE);   /* all outputs off */
    if (err == ESP_OK) {
        err = mask_err;
    }
    (void)light_outputs_identify_stop();   /* only fails before init */

    const esp_err_t unpair_err = trailer_wireless_unpair();
    if (unpair_err != ESP_OK) {
        ESP_LOGW(TAG, "ESP-NOW unpair: %s", esp_err_to_name(unpair_err));   /* peer may already be gone */
    }

    const esp_err_t pair_err = trailer_wireless_start_pairing();
    if ((pair_err != ESP_OK) && (err == ESP_OK)) {
        err = pair_err;
    }
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "ICM forgotten: in pairing mode");
    }
    return err;
}

esp_err_t otm_pairing_init(void)
{
    const gpio_config_t cfg = {
        .pin_bit_mask = 1ULL << (uint32_t)OTM_BUTTON_PIN,
        .mode         = GPIO_MODE_INPUT,
        .pull_up_en   = GPIO_PULLUP_ENABLE,    /* SW3 pulls GPIO40 to GND, no pull-up on the board */
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type    = GPIO_INTR_DISABLE,
    };
    esp_err_t err = gpio_config(&cfg);

    if (err == ESP_OK) {
        err = trailer_wireless_register_pair_callback(on_paired);
    }
    if (err == ESP_OK) {
        err = trailer_wireless_register_unpair_callback(on_unpair);
    }
    if ((err == ESP_OK) && (s_button_timer == NULL)) {
        const esp_timer_create_args_t timer_args = {
            .callback              = button_timer_cb,
            .arg                   = NULL,
            .dispatch_method       = ESP_TIMER_TASK,
            .name                  = "otm_button",
            .skip_unhandled_events = true,
        };
        err = esp_timer_create(&timer_args, &s_button_timer);
        if (err == ESP_OK) {
            err = esp_timer_start_periodic(s_button_timer, (uint64_t)OTM_BUTTON_POLL_MS * 1000U);
        }
    }

    /* Startup (system_plan item 10): back to the saved ICM, or wait to be paired. */
    if (err == ESP_OK) {
        uint8_t icm_mac[APP_CONFIG_MAC_LEN];
        if (app_config_get_icm_mac(icm_mac)) {
            err = trailer_wireless_set_cab(icm_mac);
            if (err == ESP_OK) {
                const esp_err_t boot_err = otm_pairing_send_boot_info();
                if (boot_err != ESP_OK) {
                    ESP_LOGW(TAG, "BOOT_INFO not sent: %s", esp_err_to_name(boot_err));
                }
                ESP_LOGI(TAG, "Paired: following ICM %02X:%02X:%02X:%02X:%02X:%02X", icm_mac[0],
                         icm_mac[1], icm_mac[2], icm_mac[3], icm_mac[4], icm_mac[5]);
            }
        } else {
            err = trailer_wireless_start_pairing();
            if (err == ESP_OK) {
                ESP_LOGI(TAG, "Not paired: in pairing mode");
            }
        }
    }
    return err;
}

#endif /* ROLE_OTM */
