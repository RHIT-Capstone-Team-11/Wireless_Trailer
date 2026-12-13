#pragma once

#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"
#include "comm_protocol.h"

#define CAB_WIRELESS_WIFI_CHANNEL   1

/**
* @brief once response is detected add MAC to peer list
*/
typedef void (*cab_peer_paired_cb_t)(const uint8_t *peer_mac, uint8_t trailer_index);

/**
 * @brief Callback function type invoked when telemetry is received from a trailer node.
 * 
 * @param status Pointer to the latest telemetry packet received.
 */
typedef void (*cab_status_cb_t)(const trailer_status_t *status);

/**
* @brief Initialize WIFI and ESP-NOW trhanscevier
*/
esp_err_t cab_wireless_init(void);

/**
* @brief Start searching for other ESP-32's to pair with
*
* @param timeout_ms time to find other ESPs
*/
esp_err_t cab_wireless_start_pairing(uint32_t timeout_ms);

/**
* @brief Is cab pairing
*/
bool cab_wireless_is_pairing(void);

/**
 * @brief Register callback for when a new trailer peer pairs.
 */
esp_err_t cab_wireless_register_pair_callback(cab_peer_paired_cb_t cb);

/**
 * @brief Register a user callback to be notified when new trailer status packets arrive.
 * 
 * @param cb Function pointer to callback.
 */
esp_err_t cab_wireless_register_status_callback(cab_status_cb_t cb);


/**
* @brief Register a new peer receiver
*
* @param peer_mac 6 byte MAC address of peer
*
* 
*/
esp_err_t cab_wireless_add_peer(const uint8_t *peer_mac);

/**
* @brief remove a registered peer receiver
*
* @param peer_mac 6 byte MAC address of peer
*/
esp_err_t cab_wireless_remove_peer(const uint8_t *peer_mac);

/**
* @brief how many esp's are paired
*/
uint8_t cab_wireless_peer_count(void);

/**
* @brief Transmit light state to all peers
*
* @param state Current light states
*/
esp_err_t cab_wireless_send(comm_msg_type_t msg_type, const trailer_payload_t *payload);

/**
* @brief Transmit light state to specific peer
*
* @param peer_mac 6 byte MAC address of target peer
* @param state Current light state
*/
esp_err_t cab_wireless_send_to(const uint8_t *peer_mac, comm_msg_type_t msg_type, const trailer_payload_t *payload);

/** 
* @brief Check if all peers are responsive via ack
*
* 
*/
bool cab_wireless_all_connected(void);

/**
* @brief Check if a specific peer is responsive via ack
*
* @param peer_mac 6 byte MAC address of peer
*/
bool cab_wireless_peer_connected(const uint8_t *peer_mac);

/**
 * @brief Fetch the latest cached telemetry reported by a specific trailer peer.
 * 
 * @param peer_mac 6 byte MAC address of the target trailer node.
 * @param out_status Output pointer to copy status data into.
 */
bool cab_wireless_get_peer_status(const uint8_t *peer_mac, trailer_status_t *out_status);

/**
 * @brief Seconds since the ICM last heard from a peer (a received packet or an ack to a send),
 *        for the AGE_S field of the app's STATUS line (app_protocol.md 8.3).
 *
 * @param peer_mac 6 byte MAC address of the target trailer node.
 * @return Seconds, or UINT32_MAX if the MAC isn't in the peer list.
 */
uint32_t cab_wireless_peer_age_s(const uint8_t *peer_mac);

/**
 * @brief True if this peer's last packet carried another protocol number (VERSION_MISMATCH,
 *        system_plan item 23). Cleared by its next good packet.
 */
bool cab_wireless_peer_version_mismatch(const uint8_t *peer_mac);

#ifdef UNIT_TEST
/**
 * @brief Test-only hook (built only with -DUNIT_TEST): handle one app command at once, on the calling
 *        task, as the command worker would. Replies go to icm_ble_send_event().
 */
void cab_wireless_test_command(const char *cmd);

/**
 * @brief Test-only hook: pass a packet from src_mac to the ESP-NOW receive callback, as if it had
 *        arrived over the air with that signal strength.
 */
void cab_wireless_test_receive(const uint8_t *src_mac, uint8_t msg_type, const trailer_payload_t *payload,
                               int8_t rssi);

/**
 * @brief Test-only hook: run one lamp check (STATUS events, STATUS ON stream) on the calling task. Test
 *        builds don't start the 100 ms check timer, so the checks run only when a test asks.
 */
void cab_wireless_test_tick(void);
#endif

