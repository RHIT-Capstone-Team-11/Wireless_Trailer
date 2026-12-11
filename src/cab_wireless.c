#include "cab_wireless.h"
#include <string.h>
#include "esp_wifi.h"
#include "esp_netif.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_now.h"
#include "esp_timer.h"
#include "icm_ble.h"

#define CAB_MAX_PEERS    20U
#define CAB_PEER_TIMEOUT_TICKS pdMS_TO_TICKS(3000)

static const char *TAG = "CAB_WIRELESS";

typedef struct {
    uint8_t mac[ESP_NOW_ETH_ALEN];
    bool is_paired;
    bool is_connected;
    trailer_status_t last_status;
    TickType_t last_seen_tick;
} cab_peer_entry_t;

static cab_peer_entry_t s_peers[CAB_MAX_PEERS];
static uint8_t s_peer_count = 0U;
static uint8_t s_sequence_id = 0U;
static uint8_t s_pairing_token = 0U;

static bool s_is_pairing = false;
static esp_timer_handle_t s_pair_timer = NULL;
static cab_peer_paired_cb_t s_pair_cb = NULL;
static cab_status_cb_t s_status_cb = NULL;

static uint8_t s_peers_temp[CAB_MAX_PEERS][ESP_NOW_ETH_ALEN];
static uint8_t s_temp_peer_count = 0U;

static void stop_pair_timer(void) {
    if (s_pair_timer != NULL) {
        /* ESP_ERR_INVALID_STATE only means the timer wasn't running. */
        const esp_err_t err = esp_timer_stop(s_pair_timer);
        if ((err != ESP_OK) && (err != ESP_ERR_INVALID_STATE)) {
            ESP_LOGE(TAG, "Failed to stop pairing timer: %s", esp_err_to_name(err));
        }
    }
}

static void pair_timeout_cb(void *arg) {
    (void)arg;
    if (!s_is_pairing) {
        return;
    }

    s_is_pairing = false;
    ESP_LOGI(TAG, "Pairing mode timed out");
}


static void on_data_sent(const esp_now_send_info_t *tx_info, esp_now_send_status_t status) {
    // ESP-IDF 5.5 send callback passes tx info; the destination MAC is tx_info->des_addr
    const uint8_t *mac_addr = (tx_info != NULL) ? tx_info->des_addr : NULL;
    if (mac_addr == NULL) {
        return;
    }
    for (uint8_t i = 0U; i < s_peer_count; i++) {
        if (memcmp(s_peers[i].mac, mac_addr, ESP_NOW_ETH_ALEN) == 0) {
            s_peers[i].is_connected = (status == ESP_NOW_SEND_SUCCESS);
            if (status == ESP_NOW_SEND_SUCCESS) {
                s_peers[i].last_seen_tick = xTaskGetTickCount();
            }
            break;
        }
    }
}

// from OTM
static void on_data_recv(const esp_now_recv_info_t *recv_info, const uint8_t *data, int data_len) {
    if ((recv_info == NULL) || (data == NULL) || (data_len != (int)sizeof(trailer_message_t))) {
        ESP_LOGW(TAG, "Recieved invalid message");
        return;
    }

    const trailer_message_t *msg = (const trailer_message_t *)data;
    if (!comm_validate_message(msg)) {
        ESP_LOGW(TAG, "Recieved invalid or corrupted packet");
        return;
    }

    const uint8_t *src_mac = recv_info->src_addr;

    bool in_temp = false;

    switch (msg->msg_type) {

        case COMM_MSG_PAIR_REQ: { //From OTM
            if (s_is_pairing) {
                ESP_LOGI(TAG, "Pair request recieved from %02X:%02X:%02X:%02X:%02X:%02X", src_mac[0], src_mac[1], src_mac[2], src_mac[3], src_mac[4], src_mac[5]);
               
                if (s_temp_peer_count == 0) {
                    memcpy(s_peers_temp[0], src_mac, ESP_NOW_ETH_ALEN);
                    s_temp_peer_count++;
                }
                else {
                    for (uint8_t i = 0U; i < s_temp_peer_count; i++) {
                        if (memcmp(s_peers_temp[i], src_mac, ESP_NOW_ETH_ALEN) == 0) { // if in list
                            in_temp = true;
                            break;
                        }
                    }
                    if (!in_temp) {
                    memcpy(s_peers_temp[s_temp_peer_count], src_mac, ESP_NOW_ETH_ALEN);
                        s_temp_peer_count++;
                    }
                }
            }
            break;
        }

        case COMM_MSG_PAIR_ACK: {
            if (s_is_pairing) {
                if (msg->payload.pair_info.pairing_token != s_pairing_token) {
                    ESP_LOGW(TAG, "Rejected PAIR_ACK: token mismatch");
                    break;
                }
                
                ESP_LOGI(TAG, "Pair ACK Received from %02X:%02X:%02X:%02X:%02X:%02X", src_mac[0], src_mac[1], src_mac[2], src_mac[3], src_mac[4], src_mac[5]);
                for (uint8_t i = 0U; i < s_peer_count; i++) {
                    if (memcmp(s_peers[i].mac, src_mac, ESP_NOW_ETH_ALEN) == 0) {
                        s_peers[i].is_paired = true;
                        s_peers[i].is_connected = true;
                        s_peers[i].last_seen_tick = xTaskGetTickCount();
                        break;
                    }
                }
                
                if (s_pair_cb != NULL) {
                    s_pair_cb(src_mac, msg->payload.pair_info.trailer_index);
                }
            }
            break;
        }

        case COMM_MSG_TELEMTRY: {
            for (uint8_t i = 0U; i < s_peer_count; i++) {
                if (memcmp(s_peers[i].mac, src_mac, ESP_NOW_ETH_ALEN) == 0) {
                    s_peers[i].is_connected = true;
                    s_peers[i].last_seen_tick = xTaskGetTickCount();
                    (void)memcpy(s_peers[i].last_status.peer_mac, src_mac, ESP_NOW_ETH_ALEN);
                    s_peers[i].last_status.bulb_fault_detected = msg->payload.telemetry.lamp_fault; // may need inverted
                    s_peers[i].last_status.battery_mv = msg->payload.telemetry.battery_mv;
                    s_peers[i].last_status.rssi = (recv_info->rx_ctrl != NULL) ? recv_info->rx_ctrl->rssi : 0;

                    if (s_status_cb != NULL) {
                        s_status_cb(&s_peers[i].last_status); 
                    }
                    break;
                }
            }
        break;
        }  

        default: {
            ESP_LOGW(TAG, "Unknown message type: 0x%02X", msg->msg_type);
            break;
        }
    }
}

// from App over BLE
static void on_ble_cmd_recv(const char *cmd, uint16_t len) {
    if (cmd == NULL) {
        return;
    }

    ESP_LOGI(TAG, "Dispatching BLE command (%u bytes): %s", (unsigned int)len, cmd);

/*
    Needs to handle FLASH and FLASH_STOP in addition to PAIR_INFO
    Can likely make this a case statment once ASCII msg from App is decoded.
    

  COMM_MSG_FLASH: 
            trailer_payload_t flash_payload;
            (void)memset(&flash_payload, 0, sizeof(flash_payload));
            flash_payload.pair_info.trailer_index = msg->payload.pair_info.trailer_index;
            flash_payload.pair_info.pairing_token = msg->payload.pair_info.pairing_token;
            flash_payload.flash.enable = true;

    // target_mac is gotten via BLE between App and ICM
            (void)cab_wireless_send_to(target_mac, COMM_MSG_FLASH, &flash_payload);
        break;
        }

    COMM_MSG_FLASH_STOP: 
            trailer_payload_t flash_stop_payload;
            (void)memset(&flash_stop_payload, 0, sizeof(flash_stop_payload));
            flash_stop_payload.pair_info.trailer_index = msg->payload.pair_info.trailer_index;
            flash_stop_payload.pair_info.pairing_token = msg->payload.pair_info.pairing_token;
            flash_payload.flash.enable = false;

    // target_mac is gotten via BLE between App and ICM
            (void)cab_wireless_send_to(target_mac, COMM_MSG_FLASH_STOP, &flash_stop_payload);


    COMM_MSG_PAIR_INFO: 
            // send to OTM label and signal type
            // On OTM side treat this like a pair response meaning to add ICM to peer list
            // Same for ICM. Save OTM to peer list

            const esp_err_t ret = cab_wireless_add_peer(src_mac);
            if (ret != ESP_OK) {
                ESP_LOGE(TAG, "Failed to add peer: %s", esp_err_to_name(ret));
            } 

*/
}

esp_err_t cab_wireless_init(void) {
    (void)memset(s_peers, 0, sizeof(s_peers));
    s_peer_count = 0U;

    esp_err_t ret = esp_netif_init();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "esp_netif_init failed: %s", esp_err_to_name(ret));
        return ret;
    }

    ret = esp_event_loop_create_default();
    if ((ret != ESP_OK) && (ret != ESP_ERR_INVALID_STATE)) {
        ESP_LOGE(TAG, "esp_event_loop_creat_default failed: %s", esp_err_to_name(ret));
        return ret;
    }

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ret = esp_wifi_init(&cfg);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "esp_wifi_init failed: %s", esp_err_to_name(ret));
    return ret;
    }

    ret = esp_wifi_start();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "esp_wifi_start failed: %s", esp_err_to_name(ret));
        return ret;
    }

    ret = esp_wifi_set_channel(CAB_WIRELESS_WIFI_CHANNEL, WIFI_SECOND_CHAN_NONE);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "esp_wifi_set_channel failed: %s", esp_err_to_name(ret));
        return ret;
    }

    ret = esp_now_init();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "esp_now_init failed: %s", esp_err_to_name(ret));
        return ret;
    }
    
    ret = esp_now_register_send_cb(on_data_sent);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Register send callback failed: %s", esp_err_to_name(ret));
        return ret;
    }

    ret = esp_now_register_recv_cb(on_data_recv);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Register recv callback failed: %s", esp_err_to_name(ret));
        return ret;
    }

    const esp_timer_create_args_t timer_args = {
        .callback = pair_timeout_cb,
        .arg = NULL,
        .dispatch_method = ESP_TIMER_TASK,
        .name = "cab_pair_timeout",
        .skip_unhandled_events = true,
    };

    ret = esp_timer_create(&timer_args, &s_pair_timer);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "esp_timer_create failed: %s", esp_err_to_name(ret));
        return ret;
    }

    ret = icm_ble_register_cmd_cb(on_ble_cmd_recv);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "icm_ble_register_cmd_cb failed: %s", esp_err_to_name(ret));
        return ret;
    }

    ret = icm_ble_init();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "icm_ble_init failed: %s", esp_err_to_name(ret));
        return ret;
    }

    ESP_LOGI(TAG, "Cab wireless (ESP-NOW) initialized on channel %d", CAB_WIRELESS_WIFI_CHANNEL);
    return ESP_OK;

}

esp_err_t cab_wireless_start_pairing(uint32_t timeout_ms) {
    if (s_is_pairing) {
        ESP_LOGW(TAG, "Pairing mode already active");
        return ESP_ERR_INVALID_STATE;
    }
    if (s_pair_timer == NULL) {
        return ESP_ERR_INVALID_STATE;
    }

    stop_pair_timer();
    s_is_pairing = true;

    if (timeout_ms > 0U) {
        const uint64_t timeout_us = (uint64_t)timeout_ms * 1000ULL;
        const esp_err_t ret = esp_timer_start_once(s_pair_timer, timeout_us);
        if (ret != ESP_OK) {
            s_is_pairing = false;
            ESP_LOGE(TAG, "Failed to start pairing timeout timer: %s", esp_err_to_name(ret));
            return ret;
        }
    }

    ESP_LOGI(TAG, "Started pairing mode for %lu ms", (unsigned long)timeout_ms);
    return ESP_OK;
}

bool cab_wireless_is_pairing(void) {
    return s_is_pairing;
}

esp_err_t cab_wireless_register_pair_callback(cab_peer_paired_cb_t cb) {
    s_pair_cb = cb;
    return ESP_OK;
}

esp_err_t cab_wireless_register_status_callback(cab_status_cb_t cb) {
    s_status_cb = cb;
    return ESP_OK;
}

esp_err_t cab_wireless_add_peer(const uint8_t *peer_mac) {
    if (peer_mac == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    for (uint8_t i = 0U; i < s_peer_count; i++) {
        if (memcmp(s_peers[i].mac, peer_mac, ESP_NOW_ETH_ALEN) == 0) {
            return ESP_OK;
        }
    }

    if (s_peer_count >= CAB_MAX_PEERS) {
        ESP_LOGE(TAG, "Max peers reached (%u)", CAB_MAX_PEERS);
        return ESP_ERR_NO_MEM;
    }

    esp_now_peer_info_t peer_info;
    (void)memset(&peer_info, 0, sizeof(peer_info));
    (void)memcpy(peer_info.peer_addr, peer_mac, ESP_NOW_ETH_ALEN);
    peer_info.channel = CAB_WIRELESS_WIFI_CHANNEL;
    peer_info.ifidx = WIFI_IF_STA;
    peer_info.encrypt = false;

    esp_err_t ret = esp_now_add_peer(&peer_info);
    if ((ret != ESP_OK) && (ret != ESP_ERR_ESPNOW_EXIST)) {
        ESP_LOGE(TAG, "esp_now_add_peer failed: %s", esp_err_to_name(ret));
        return ret;
    }

    (void)memcpy(s_peers[s_peer_count].mac, peer_mac, ESP_NOW_ETH_ALEN);
    s_peers[s_peer_count].is_paired = true;
    s_peers[s_peer_count].is_connected = true;
    s_peers[s_peer_count].last_seen_tick = xTaskGetTickCount();
    s_peer_count++;

    ESP_LOGI(TAG, "Peer added: %02X:%02X:%02X:%02X:%02X:%02X (total: %u)",
             peer_mac[0], peer_mac[1], peer_mac[2], peer_mac[3], peer_mac[4], peer_mac[5], s_peer_count);
    return ESP_OK;
}

esp_err_t cab_wireless_remove_peer(const uint8_t *peer_mac)
{
    if (peer_mac == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    for (uint8_t i = 0U; i < s_peer_count; i++) {
        if (memcmp(s_peers[i].mac, peer_mac, ESP_NOW_ETH_ALEN) == 0) {
            esp_err_t ret = esp_now_del_peer(peer_mac);
            if (ret != ESP_OK) {
                ESP_LOGW(TAG, "esp_now_del_peer returned %s", esp_err_to_name(ret));
            }
            for (uint8_t j = i; j < (s_peer_count - 1U); j++) {
                s_peers[j] = s_peers[j + 1U];
            }
            s_peer_count--;
            ESP_LOGI(TAG, "Peer removed: %02X:%02X:%02X:%02X:%02X:%02X",
                     peer_mac[0], peer_mac[1], peer_mac[2], peer_mac[3], peer_mac[4], peer_mac[5]);
            return ESP_OK;
        }
    }
    return ESP_ERR_NOT_FOUND;
}

uint8_t cab_wireless_peer_count(void) {
    return s_peer_count;
}

esp_err_t cab_wireless_send_to(const uint8_t *peer_mac, comm_msg_type_t msg_type, const trailer_payload_t *payload)
{
    if ((peer_mac == NULL) || (payload == NULL)) {
        return ESP_ERR_INVALID_ARG;
    }
    trailer_message_t msg;
    (void)memset(&msg, 0, sizeof(msg));
    msg.id               = COMM_ID;
    msg.truck_trailer_id = 0x01U;
    msg.version          = COMM_PROTOCAL_VERSION;
    msg.msg_type         = (uint8_t)msg_type;
    msg.sequence_id      = s_sequence_id++;
    msg.payload          = *payload;
    msg.checksum         = comm_calc_checksum(&msg);
    return esp_now_send(peer_mac, (const uint8_t *)&msg, sizeof(msg));
}

esp_err_t cab_wireless_send(comm_msg_type_t msg_type, const trailer_payload_t *payload)
{
    if (payload == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_peer_count == 0U) {
        return ESP_OK;
    }
    esp_err_t overall_err = ESP_OK;
    for (uint8_t i = 0U; i < s_peer_count; i++) {
        esp_err_t err = cab_wireless_send_to(s_peers[i].mac, msg_type, payload);
        if (err != ESP_OK) {
            overall_err = err;
        }
    }
    return overall_err;
}

bool cab_wireless_peer_connected(const uint8_t *peer_mac) {
    if (peer_mac == NULL) {
        return false;
    }
    TickType_t now = xTaskGetTickCount();
    for (uint8_t i = 0U; i < s_peer_count; i++) {
        if (memcmp(s_peers[i].mac, peer_mac, ESP_NOW_ETH_ALEN) == 0) {
            return (s_peers[i].is_connected && ((now - s_peers[i].last_seen_tick) <= CAB_PEER_TIMEOUT_TICKS));
        }
    }
    return false;
}

bool cab_wireless_all_connected(void) {
    if (s_peer_count == 0U) {
        return false;
    }
    for (uint8_t i = 0U; i < s_peer_count; i++) {
        if (!cab_wireless_peer_connected(s_peers[i].mac)) {
            return false;
        }
    }
    return true;
}

bool cab_wireless_get_peer_status(const uint8_t *peer_mac, trailer_status_t *out_status) {
    if ((peer_mac == NULL) || (out_status == NULL)) {
        return false;
    }
    for (uint8_t i = 0U; i < s_peer_count; i++) {
        if (memcmp(s_peers[i].mac, peer_mac, ESP_NOW_ETH_ALEN) == 0) {
            (void)memcpy(out_status, &s_peers[i].last_status, sizeof(trailer_status_t));
            return true;
        }
    }
    return false;
}

