#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"
#include "comm_protocol.h"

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
* @brief Initialize WIFI and ESP-NOW transmitter
*/
esp_err_t trailer_wireless_init(void);

/**
* @brief start listening to cab pairing requests
*
* @param timeout_ms time allocated to searching for cab
*/
esp_err_t trailer_wireless_start_pairing(uint32_t timeout_ms);

/**
* @brief Is trailer pairing
*/
bool trailer_wireless_is_pairing(void);

/**
* @brief callback for when a connection is exstablished
*/
esp_err_t trailer_wireless_register_pair_callback(trailer_paired_cb_t cb);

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


