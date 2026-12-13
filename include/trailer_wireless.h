#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"
#include "comm_protocol.h"
#include "app_config.h"

#define ESP_NOW_ETH_ADDLEN              6
#define TRAILER_WIRELESS_WIFI_CHANNEL   1

/**
 * @brief Callback function type invoked when a validated light command arrives from the cab.
 *
 * @param state The newly received light states (left turn, brake, etc.).
 */
typedef void (*trailer_light_cb_t)(trailer_light_state_t state);

/**
 * @brief Callback invoked when the trailer successfully pairs with a truck cab.
 *
 * @param cab_mac 6-byte MAC address of the paired cab.
 */
typedef void (*trailer_paired_cb_t)(const uint8_t *cab_mac);

/**
 * @brief Callback invoked when the paired ICM sends COMM_MSG_UNPAIR (REMOVE in the app): the OTM
 *        should forget the ICM and go back to pairing mode. Runs on the Wi-Fi task: don't block.
 */
typedef void (*trailer_unpair_cb_t)(void);

/**
* @brief Initialize WIFI and ESP-NOW transmitter
*/
esp_err_t trailer_wireless_init(void);

/**
* @brief Start broadcasting pairing requests to nearby ICMs until paired.
*/
esp_err_t trailer_wireless_start_pairing(void);

/**
* @brief Is trailer pairing
*/
bool trailer_wireless_is_pairing(void);

/**
* @brief callback for when a connection is exstablished
*/
esp_err_t trailer_wireless_register_pair_callback(trailer_paired_cb_t cb);

/**
 * @brief Signals the ICM assigned in its last PAIR_RESP (TRAILER_SIGNAL_* bits, app_config.h). Read it
 *        in the pair callback to save the pairing.
 */
uint8_t trailer_wireless_get_pair_signals(void);

/**
 * @brief How many sends to the paired ICM its radio has acknowledged so far. Compare before and after
 *        a send to know that it arrived (POWER_LOST, system_plan item 12).
 */
uint32_t trailer_wireless_ack_count(void);

/**
 * @brief Register for COMM_MSG_UNPAIR from the paired ICM.
 */
esp_err_t trailer_wireless_register_unpair_callback(trailer_unpair_cb_t cb);

/**
 * @brief Clear pairing data (unpair from cab).
 */
esp_err_t trailer_wireless_unpair(void);


/**
 * @brief Register a callback to be notified immediately when a new light packet arrives.
 *
 * @param cb Callback function pointer.
 * @return esp_err_t ESP_OK on success.
 */
esp_err_t trailer_wireless_register_status_callback(trailer_light_cb_t cb);

/**
 * @brief Check if this trailer is currently paired with a cab.
 */
bool trailer_wireless_is_paired(void);


/** may not need this
* @brief set truck as peer
*
* @param peer_mac 6 byte MAC address of peer
*
* 
*/
esp_err_t trailer_wireless_set_cab(const uint8_t *cab_mac);

/**
* @brief send light data to cab
*
* @param status Pointer to data
*/
esp_err_t trailer_wireless_send_status(const trailer_status_t *status);

/**
* @brief 
*/
esp_err_t trailer_wireless_send(uint8_t msg_type, const trailer_payload_t *payload);

/**
* @brief
*/
esp_err_t trailer_wireless_send_to(const uint8_t *dest_mac, uint8_t msg_type, const trailer_payload_t *payload);

/**
* @brief Check if cab ACK status update
*/
bool trailer_wireless_cab_connected(void);

/**
 * @brief Poll the latest received and validated light state.
 * 
 * @param out_state Pointer to copy the latest light state into.
 * @return true if a valid state has been received, false otherwise.
 */
bool trailer_wireless_get_latest_state(trailer_light_state_t *out_state);

#if defined(ROLE_OTM)
/**
 * @brief Set up the SW3 button and the pairing callbacks, then follow the saved ICM or start pairing.
 *        Call after trailer_wireless_init() and light_outputs_init().
 */
esp_err_t trailer_wireless_pairing_init(void);

/**
 * @brief Save a pairing (what a PAIR_RESP does): ICM MAC and signals to flash, signals to the lamp,
 *        identify blink off, BOOT_INFO to the ICM.
 * @return ESP_OK, ESP_ERR_INVALID_ARG for NULL or a signal set a lamp can't follow, or an NVS error.
 */
esp_err_t trailer_wireless_save_pairing(const uint8_t icm_mac[APP_CONFIG_MAC_LEN], trailer_signal_mask_t signals);

/**
 * @brief Forget the ICM (what UNPAIR or SW3 does): clear the saved pairing, all lamp outputs off,
 *        back to pairing mode.
 */
esp_err_t trailer_wireless_forget_pairing(void);

/**
 * @brief Send BOOT_INFO (this OTM's firmware version) to the paired ICM.
 * @return ESP_OK, or ESP_ERR_INVALID_STATE when not paired.
 */
esp_err_t trailer_wireless_send_boot_info(void);
#endif /* ROLE_OTM */

#ifdef UNIT_TEST
/**
 * @brief Test-only hook (built only with -DUNIT_TEST): pass a packet from src_mac to the ESP-NOW
 *        receive callback, as if it had arrived over the air.
 */
void trailer_wireless_test_receive(const uint8_t *src_mac, uint8_t msg_type, const trailer_payload_t *payload);
#endif


