#include <stdio.h>
#include "esp_log.h"
#include "esp_system.h"          // esp_restart
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"       // vTaskDelay
#include "nvs_flash.h"
#include "app_config.h"

#if defined(ROLE_ICM)
#include "cab_wireless.h"
#include "light_sender.h"
#include "vehicle_inputs.h"
#elif defined(ROLE_OTM)
#include "trailer_wireless.h"
#include "light_outputs.h"
#endif

// If a required module fails to start, wait this long (so the error can be read on the serial
// monitor), then restart to retry.
#define INIT_RESTART_DELAY_MS   (5000U)

// Unit tests (pio test -e otm_test / icm_test) provide their own app_main, so this one is left out
// of test builds. UNIT_TEST is set only in [env:otm_test] and [env:icm_test] in platformio.ini.
#ifndef UNIT_TEST

static const char *TAG = "MAIN"; // used in labeling messages

// A board that can't start a required module can't do its job: log, wait, then restart to retry.
// (ICM decided 2026-12-02, OTM 2026-12-08: system_plan item 10.)
static void restart_if_failed(const char *module, esp_err_t err)
{
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "%s failed to start (%s). Restarting in %u ms.",
                 module, esp_err_to_name(err), (unsigned int)INIT_RESTART_DELAY_MS);
        vTaskDelay(pdMS_TO_TICKS(INIT_RESTART_DELAY_MS));
        esp_restart();
    }
}

#if defined(ROLE_ICM)
// Startup (system_plan item 10): every lamp saved at pairing becomes an ESP-NOW peer again, so the
// light packets reach it. A lamp that can't be added is logged; the others still work.
static void add_saved_lamps(void)
{
    const uint8_t count = app_config_lamp_count();
    for (uint8_t i = 0U; i < count; i++) {
        app_config_lamp_t lamp;
        if (!app_config_get_lamp(i, &lamp)) {
            ESP_LOGE(TAG, "Saved lamp %u not readable", (unsigned int)i);
        } else {
            const esp_err_t err = cab_wireless_add_peer(lamp.mac);
            if (err != ESP_OK) {
                ESP_LOGE(TAG, "Saved lamp %u not added as a peer: %s", (unsigned int)i, esp_err_to_name(err));
            }
        }
    }
    ESP_LOGI(TAG, "%u saved lamp(s)", (unsigned int)count);
}
#elif defined(ROLE_OTM)
// Runs on the Wi-Fi task for each light packet from the paired ICM: drive the lamps.
static void on_light_state(trailer_light_state_t state)
{
    light_outputs_set(state);
}
#endif

void app_main(void)
{
    //esp_logi is similar to printf
    ESP_LOGI(TAG, "ESP32 Wireless Trailer System Starting...");

    // initialize non violtole flash memory
    esp_err_t status = nvs_flash_init();
    if (status == ESP_ERR_NVS_NO_FREE_PAGES || status == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        status = nvs_flash_init();
    }
    ESP_ERROR_CHECK(status);
    ESP_LOGI(TAG, "NVS initialized successfully.");

    // Saved settings (pairing, keys, name, trip): loaded into RAM once, before anything uses them.
    restart_if_failed("App config", app_config_init());

    #if defined(ROLE_ICM)
        ESP_LOGI(TAG, "Role: ICM Initializing.");
        // New trip number for this power-up (log times, replay check). Lights work without it, so a
        // failure is only logged.
        uint32_t trip = 0U;
        if (app_config_start_trip(&trip) == ESP_OK) {
            ESP_LOGI(TAG, "Trip %lu", (unsigned long)trip);
        } else {
            ESP_LOGW(TAG, "Trip number not saved; this trip's log times can't be told apart.");
        }
        restart_if_failed("Cab wireless (ESP-NOW)", cab_wireless_init());
        add_saved_lamps();
        restart_if_failed("Vehicle inputs", vehicle_inputs_init());
        restart_if_failed("Light sender", light_sender_init());
    #elif defined(ROLE_OTM)
        ESP_LOGI(TAG, "Role: OTM Initializing.");
        restart_if_failed("Trailer wireless (ESP-NOW)", trailer_wireless_init());
        restart_if_failed("Light outputs", light_outputs_init());
        // Signals this OTM's lamp follows, saved at pairing. NONE (not paired yet) = all outputs off.
        restart_if_failed("Light outputs mask", light_outputs_set_mask(app_config_get_signal_mask()));
        restart_if_failed("Light callback", trailer_wireless_register_status_callback(on_light_state));

        // Startup (system_plan item 10): back to the saved ICM, or wait to be paired (pairing.md).
        uint8_t icm_mac[APP_CONFIG_MAC_LEN];
        if (app_config_get_icm_mac(icm_mac)) {
            restart_if_failed("Saved ICM", trailer_wireless_set_cab(icm_mac));
            ESP_LOGI(TAG, "Paired: following ICM %02X:%02X:%02X:%02X:%02X:%02X", icm_mac[0], icm_mac[1],
                     icm_mac[2], icm_mac[3], icm_mac[4], icm_mac[5]);
        } else {
            restart_if_failed("Pairing", trailer_wireless_start_pairing());
            ESP_LOGI(TAG, "Not paired: in pairing mode");
        }
    #else
    #error "Neither ROLE_ICM nor ROLE_OTM defined. Select an appropriate build enviroment."
    #endif
}

#endif // UNIT_TEST
