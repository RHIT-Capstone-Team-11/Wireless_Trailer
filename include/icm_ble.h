#pragma once

#include <stdint.h>
#include "esp_err.h"

/**
 * @brief Callback invoked when a plain-text command is written to the BLE Command characteristic.
 *
 * Runs on the NimBLE host task; offload long-running or blocking work if needed.
 *
 * @param cmd Null-terminated ASCII command string (at most 128 bytes).
 * @param len Byte length of @p cmd excluding the null terminator.
 */
typedef void (*icm_ble_cmd_cb_t)(const char *cmd, uint16_t len);

/**
 * @brief Initialize BLE (NimBLE) advertising and GATT service for the ICM.
 *
 * When Bluetooth NimBLE is disabled in sdkconfig (e.g. OTM builds), this
 * function is a no-op returning ESP_OK.
 *
 * @return ESP_OK on success, or an error code on failure.
 */
esp_err_t icm_ble_init(void);

/**
 * @brief Register the callback that receives incoming BLE Command writes.
 */
esp_err_t icm_ble_register_cmd_cb(icm_ble_cmd_cb_t cb);

/**
 * @brief Send one ASCII reply or event notification on the BLE Events characteristic.
 *
 * @param msg Null-terminated ASCII message (1..128 bytes, no trailing newline).
 * @return ESP_OK on success, ESP_ERR_INVALID_STATE if not connected/subscribed,
 *         or an error code on invalid argument or NimBLE failure.
 */
esp_err_t icm_ble_send_event(const char *msg);

#ifdef UNIT_TEST
/*
 * Test-only hooks (built only with -DUNIT_TEST, where Bluetooth is off): icm_ble_send_event() keeps
 * each message (up to 24) instead of sending it, so the tests can check the replies.
 */
uint32_t icm_ble_test_event_count(void);
/** @brief The message at index (0 = oldest), or NULL past the end. */
const char *icm_ble_test_event(uint32_t index);
void icm_ble_test_clear_events(void);
#endif
