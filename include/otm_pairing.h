#pragma once

/*
 * otm_pairing: the OTM's side of pairing (docs/pairing.md, docs/system_plan.md items 5, 6, 10,
 * docs/demo_plan.md order step 3). OTM build only.
 *
 * - At boot: follow the saved ICM and send it BOOT_INFO, or start pairing if none is saved.
 * - PAIR_RESP from an ICM (pairing): save the ICM's MAC and the signals, set the lamp's signals, stop
 *   the identify blink, send BOOT_INFO.
 * - UNPAIR from the paired ICM, or a press of SW3 (OTM_BUTTON_PIN): forget the ICM and start pairing.
 *
 * The radio callbacks run on the Wi-Fi task, so the flash writes are handed to the FreeRTOS timer task.
 * Link keys are saved as zeros until security is built (system_plan item 25).
 */

#include <stdint.h>

#include "esp_err.h"
#include "app_config.h"

#if defined(ROLE_OTM)

#define OTM_BUTTON_POLL_MS          (20U)   /* SW3 is read every 20 ms */
#define OTM_BUTTON_DEBOUNCE_COUNT   (3U)    /* pressed = low on 3 reads in a row (60 ms) */

/**
 * @brief Set up the button and the pairing callbacks, then follow the saved ICM or start pairing.
 *        Call after trailer_wireless_init() and light_outputs_init().
 */
esp_err_t otm_pairing_init(void);

/**
 * @brief Save a pairing (what a PAIR_RESP does): ICM MAC and signals to flash, signals to the lamp,
 *        identify blink off, BOOT_INFO to the ICM.
 * @return ESP_OK, ESP_ERR_INVALID_ARG for NULL or a signal set a lamp can't follow, or an NVS error.
 */
esp_err_t otm_pairing_save(const uint8_t icm_mac[APP_CONFIG_MAC_LEN], trailer_signal_mask_t signals);

/**
 * @brief Forget the ICM (what UNPAIR or SW3 does): clear the saved pairing, all lamp outputs off,
 *        back to pairing mode.
 */
esp_err_t otm_pairing_forget(void);

/**
 * @brief Send BOOT_INFO (this OTM's firmware version) to the paired ICM.
 * @return ESP_OK, or ESP_ERR_INVALID_STATE when not paired.
 */
esp_err_t otm_pairing_send_boot_info(void);

#endif /* ROLE_OTM */
