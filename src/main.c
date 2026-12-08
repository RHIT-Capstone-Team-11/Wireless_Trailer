#include <stdio.h>
#include "esp_log.h"
#include "esp_system.h"          // esp_restart
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"       // vTaskDelay
#include "nvs_flash.h"
#include "app_config.h"

#if defined(ROLE_ICM)
#include "cab_wireless.h"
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
        restart_if_failed("Vehicle inputs", vehicle_inputs_init());
    #elif defined(ROLE_OTM)
        ESP_LOGI(TAG, "Role: OTM Initializing.");
        trailer_wireless_init();
        ESP_ERROR_CHECK(light_outputs_init());
        // Signals this OTM's lamp follows, saved at pairing. NONE (not paired yet) = all outputs off.
        ESP_ERROR_CHECK(light_outputs_set_mask(app_config_get_signal_mask()));
    #else
    #error "Neither ROLE_ICM nor ROLE_OTM defined. Select an appropriate build enviroment."
    #endif
}

#endif // UNIT_TEST
