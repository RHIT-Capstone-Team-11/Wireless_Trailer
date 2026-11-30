#include "app_config.h"
#include "nvs_flash.h"
#include "nvs.h"
#include "esp_log.h"

static const char *TAG = "APP_CONFIG";

#define NVS_NAMESPACE       "trailer_cfg"
#define NVS_KEY_SIGNAL_MASK "signal_mask"

trailer_signal_mask_t app_config_get_signal_mask(void)
{
    trailer_signal_mask_t mask = TRAILER_SIGNAL_NONE;
    nvs_handle_t handle;
    esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READONLY, &handle);

    if (err == ESP_OK) {
        uint8_t mask_val = 0U;
        err = nvs_get_u8(handle, NVS_KEY_SIGNAL_MASK, &mask_val);
        nvs_close(handle);

        if (err == ESP_OK) {
            mask = (trailer_signal_mask_t)mask_val;
        } else {
            ESP_LOGI(TAG, "Signal mask not set in NVS, returning NONE");
        }
    } else {
        ESP_LOGW(TAG, "No config partition found, signal mask NONE");
    }

    return mask;
}

esp_err_t app_config_set_signal_mask(trailer_signal_mask_t mask)
{
    nvs_handle_t handle;
    esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &handle);

    if (err == ESP_OK) {
        err = nvs_set_u8(handle, NVS_KEY_SIGNAL_MASK, (uint8_t)mask);
        if (err == ESP_OK) {
            err = nvs_commit(handle);
            ESP_LOGI(TAG, "Saved signal mask 0x%02X to NVS", (unsigned int)mask);
        } else {
            ESP_LOGE(TAG, "Failed to write signal mask: %s", esp_err_to_name(err));
        }
        nvs_close(handle);
    } else {
        ESP_LOGE(TAG, "Failed to open NVS for writing signal mask: %s", esp_err_to_name(err));
    }

    return err;
}

