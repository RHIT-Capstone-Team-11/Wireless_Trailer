#include <stdio.h>
#include "esp_log.h"
#include "nvs_flash.h"
#include "app_config.h"

#if defined(ROLE_ICM)
#include "cab_wireless.h"
#include "vehicle_inputs.h"
#elif defined(ROLE_OTM)
#include "trailer_wireless.h"
#include "light_outputs.h"
#endif

// Unit tests (pio test -e otm_test) provide their own app_main, so this one is left out of
// test builds. UNIT_TEST is set only in [env:otm_test] in platformio.ini.
#ifndef UNIT_TEST

static const char *TAG = "MAIN"; // used in labeling messages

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

    #if defined(ROLE_ICM)
        ESP_LOGI(TAG, "Role: ICM Initializing.");
        cab_wireless_init();
        vehicle_inputs_init();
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
