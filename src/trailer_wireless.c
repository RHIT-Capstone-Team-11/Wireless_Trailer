#include "trailer_wireless.h"
#include "light_outputs.h"
#include <string.h>
#include "esp_wifi.h"
#include "esp_netif.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_now.h"
#include "esp_timer.h"
#if defined(ROLE_OTM)
#include "driver/gpio.h"
#include "freertos/task.h"
#include "board_config.h"
#include "firmware_version.h"
#endif

#define TR_MAX_PEERS    1U
#define TRAILER_PEER_TIMEOUT_TICKS pdMS_TO_TICKS(3000)
#define PAIR_BROADCAST_PERIOD_US    (500000ULL)  // 500ms
static const char *TAG = "TRAILER_WIRELESS";

typedef struct {
    uint8_t mac[ESP_NOW_ETH_ALEN];
    bool is_paired; 
    bool is_connected;
    TickType_t last_seen_tick;
} trailer_peer_entry_t;

static trailer_peer_entry_t s_peers[TR_MAX_PEERS];
static uint8_t s_peer_count = 0U;
static uint8_t s_sequence_id = 0U;
static uint8_t s_pairing_token = 0U;

static bool s_is_pairing = false;
static esp_timer_handle_t s_pair_timer = NULL;
static trailer_paired_cb_t s_pair_cb = NULL;
static trailer_light_cb_t s_light_cb = NULL;
static trailer_unpair_cb_t s_unpair_cb = NULL;
static uint8_t s_pair_signals = 0U;   // signals from the last PAIR_RESP
static volatile uint32_t s_cab_ack_count = 0U;   // sends to the ICM its radio acknowledged
static trailer_light_state_t s_latest_light_state = { .raw = 0U };
static bool s_has_light_state = false;

static uint8_t s_peers_temp[TR_MAX_PEERS][ESP_NOW_ETH_ALEN];
static uint8_t s_temp_peer_count = 0U;

static const uint8_t s_broadcast_mac[ESP_NOW_ETH_ALEN] = {
    0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU
};

static void stop_pair_timer(void) {
    if (s_pair_timer != NULL) {
        /* ESP_ERR_INVALID_STATE only means the timer wasn't running. */
        const esp_err_t err = esp_timer_stop(s_pair_timer);
        if ((err != ESP_OK) && (err != ESP_ERR_INVALID_STATE)) {
            ESP_LOGE(TAG, "Failed to stop pairing timer: %s", esp_err_to_name(err));
        }
    }
}

static void pair_timer_cb(void *arg) {
    (void)arg;
    if (!s_is_pairing) {
        return;
    }

    trailer_payload_t payload;
    (void)memset(&payload, 0, sizeof(payload));
    payload.pair_info.trailer_index = 0U;
    payload.pair_info.pairing_token = s_pairing_token;

    const esp_err_t err = trailer_wireless_send_to(s_broadcast_mac, COMM_MSG_PAIR_REQ, &payload);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Pairing broadcast failed: %s", esp_err_to_name(err));
    }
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
                s_cab_ack_count++;
            }
            break;
        }
    }
}

static void on_data_recv(const esp_now_recv_info_t *recv_info, const uint8_t *data, int data_len) {
    if (recv_info == NULL) {
        return;
    }

    // Header first (system_plan item 23). A packet from another protocol version is never acted on:
    // the lamps hold their last state, as for a lost link (item 11).
    uint8_t rx_version = 0U;
    const comm_rx_check_t check = comm_check_received(data, data_len, &rx_version);
    if (check == COMM_RX_VERSION_MISMATCH) {
        ESP_LOGW(TAG, "Ignored packet with protocol 0x%02X (this OTM: 0x%02X)",
                 (unsigned int)rx_version, (unsigned int)COMM_PROTOCAL_VERSION);
        return;
    }
    if (check != COMM_RX_OK) {
        ESP_LOGW(TAG, "Received invalid or corrupted packet");
        return;
    }

    const trailer_message_t *msg = (const trailer_message_t *)data;

    const uint8_t *src_mac = recv_info->src_addr;

    const bool from_paired_icm =
        (s_peers[0].is_paired) && (memcmp(s_peers[0].mac, src_mac, ESP_NOW_ETH_ALEN) == 0);
    const bool from_temp_icm =
        (s_temp_peer_count > 0U) && (memcmp(s_peers_temp[0], src_mac, ESP_NOW_ETH_ALEN) == 0);

    if (!s_is_pairing && !from_paired_icm && !from_temp_icm) {
        return;
    }

    switch (msg->msg_type) {

        case COMM_MSG_PAIR_RESP: { // From ICM
            if (s_is_pairing) {
                ESP_LOGI(TAG, "Pair response received from %02X:%02X:%02X:%02X:%02X:%02X", src_mac[0], src_mac[1], src_mac[2], src_mac[3], src_mac[4], src_mac[5]);
                
                s_pair_signals = msg->payload.pair_info.signals;
                (void)trailer_wireless_set_cab(src_mac);
                
                trailer_payload_t ack_payload;
                (void)memset(&ack_payload, 0, sizeof(ack_payload));
                ack_payload.pair_info.trailer_index = msg->payload.pair_info.trailer_index;
                ack_payload.pair_info.pairing_token = msg->payload.pair_info.pairing_token;

                (void)trailer_wireless_send_to(src_mac, COMM_MSG_PAIR_ACK, &ack_payload);
                
                s_is_pairing = false;
                stop_pair_timer();
                if (s_pair_cb != NULL) {
                    s_pair_cb(src_mac);
                }
            } else if (from_paired_icm) {
                // Our ICM sent PAIR_RESP again: it didn't get our PAIR_ACK, so send it again.
                trailer_payload_t ack_payload;
                (void)memset(&ack_payload, 0, sizeof(ack_payload));
                ack_payload.pair_info.trailer_index = msg->payload.pair_info.trailer_index;
                ack_payload.pair_info.pairing_token = msg->payload.pair_info.pairing_token;
                (void)trailer_wireless_send_to(src_mac, COMM_MSG_PAIR_ACK, &ack_payload);
            } else {
                // Paired to another ICM: ignore (system_plan item 9).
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
                    s_pair_cb(src_mac);
                }
            }

        break;
        }

        case COMM_MSG_PAIR_TEMP: {
            memcpy(s_peers_temp[0], src_mac, ESP_NOW_ETH_ALEN);
        break; 
        }

        case COMM_MSG_LIGHT_DATA: {
            if ((s_peers[0].is_paired) && !(memcmp(s_peers[0].mac, src_mac, ESP_NOW_ETH_ALEN))) {
                s_peers[0].is_connected = true;
                s_peers[0].last_seen_tick = xTaskGetTickCount();
                s_latest_light_state = msg->payload.light_state;
                s_has_light_state = true;
                
                if (s_light_cb != NULL) {
                    s_light_cb(msg->payload.light_state);
                }
            }
        break;
        }

        case COMM_MSG_FLASH: {
            const esp_err_t err = light_outputs_identify_start();
            if (err != ESP_OK) {
                ESP_LOGW(TAG, "Identify start failed: %s", esp_err_to_name(err));
            }

        break;
        }

        case COMM_MSG_FLASH_STOP: {
            const esp_err_t err = light_outputs_identify_stop();
            if (err != ESP_OK) {
                ESP_LOGW(TAG, "Identify stop failed: %s", esp_err_to_name(err));
            }

        break;
        }

        case COMM_MSG_UNPAIR: { // From the paired ICM only (REMOVE in the app)
            if (from_paired_icm) {
                ESP_LOGI(TAG, "Unpair received from the ICM");
                if (s_unpair_cb != NULL) {
                    s_unpair_cb();
                }
            }
        break;
        }
        
        default: {
        ESP_LOGW(TAG, "Unkown message type: 0x%02X", msg->msg_type);
        break;
        }
    }   
}

esp_err_t trailer_wireless_init(void) {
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

    ret = esp_wifi_set_channel(TRAILER_WIRELESS_WIFI_CHANNEL, WIFI_SECOND_CHAN_NONE);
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

    esp_now_peer_info_t bcast_peer;
    (void)memset(&bcast_peer, 0, sizeof(bcast_peer));
    (void)memcpy(bcast_peer.peer_addr, s_broadcast_mac, ESP_NOW_ETH_ALEN);
    bcast_peer.channel = TRAILER_WIRELESS_WIFI_CHANNEL;
    bcast_peer.ifidx = WIFI_IF_STA;
    bcast_peer.encrypt = false;

    ret = esp_now_add_peer(&bcast_peer);
    if ((ret != ESP_OK) && (ret != ESP_ERR_ESPNOW_EXIST)) {
        ESP_LOGE(TAG, "Add broadcast peer failed: %s", esp_err_to_name(ret));
        return ret;
    }

    const esp_timer_create_args_t timer_args = {
        .callback = pair_timer_cb,
        .arg = NULL,
        .dispatch_method = ESP_TIMER_TASK,
        .name = "otm_pair_bcast",
        .skip_unhandled_events = true,
    };
    ret = esp_timer_create(&timer_args, &s_pair_timer);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "esp_timer_create failed: %s", esp_err_to_name(ret));
        return ret;
    }

    ESP_LOGI(TAG, "Trailer wireless (ESP-NOW) initialized on channel %d", TRAILER_WIRELESS_WIFI_CHANNEL);
    return ESP_OK;

}

esp_err_t trailer_wireless_start_pairing(void) {
    if (s_peers[0].is_paired) {
        ESP_LOGI(TAG, "OTM is already paired with an ICM");
        return ESP_ERR_INVALID_STATE;
    }
    if (s_pair_timer == NULL) {
        return ESP_ERR_INVALID_STATE;
    }

    stop_pair_timer();
    s_is_pairing = true;

    const esp_err_t ret = esp_timer_start_periodic(s_pair_timer, PAIR_BROADCAST_PERIOD_US);
    if (ret != ESP_OK) {
        s_is_pairing = false;
        ESP_LOGE(TAG, "Failed to start pairing timer: %s", esp_err_to_name(ret));
        return ret;
    }

    pair_timer_cb(NULL);

    ESP_LOGI(TAG, "Started pairing mode");
    return ESP_OK;
}

bool trailer_wireless_is_pairing(void) {
    return s_is_pairing;
}

esp_err_t trailer_wireless_register_pair_callback(trailer_paired_cb_t cb) {
    s_pair_cb = cb;
    return ESP_OK;
}

esp_err_t trailer_wireless_unpair(void) {
    esp_err_t ret = ESP_OK;
    for (uint8_t i = 0U; i < s_peer_count; i++) {
        s_peers[i].is_paired = false;
        s_peers[i].is_connected = false;
        // add clear NVS
        const esp_err_t err = esp_now_del_peer(s_peers[i].mac);
        if ((err != ESP_OK) && (err != ESP_ERR_ESPNOW_NOT_FOUND)) {
            ret = err;
        }
    }
    s_peer_count = 0U;
    return ret;
}

uint32_t trailer_wireless_ack_count(void) {
    return s_cab_ack_count;
}

uint8_t trailer_wireless_get_pair_signals(void) {
    return s_pair_signals;
}

esp_err_t trailer_wireless_register_unpair_callback(trailer_unpair_cb_t cb) {
    s_unpair_cb = cb;
    return ESP_OK;
}

esp_err_t trailer_wireless_register_status_callback(trailer_light_cb_t cb) {
    s_light_cb = cb;
    return ESP_OK;
}

bool trailer_wireless_is_paired(void) {
    return s_peers[0].is_paired;
}

esp_err_t trailer_wireless_set_cab(const uint8_t *cab_mac) {
    if (cab_mac == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    esp_now_peer_info_t peer_info;
    (void)memset(&peer_info, 0, sizeof(peer_info));
    (void)memcpy(peer_info.peer_addr, cab_mac, ESP_NOW_ETH_ALEN);
    peer_info.channel = TRAILER_WIRELESS_WIFI_CHANNEL;
    peer_info.ifidx = WIFI_IF_STA;
    peer_info.encrypt = false;

    esp_err_t ret = esp_now_add_peer(&peer_info);
    if ((ret != ESP_OK) && (ret != ESP_ERR_ESPNOW_EXIST)) {
        ESP_LOGE(TAG, "esp_now_add_peer failed: %s", esp_err_to_name(ret));
        return ret;
    }

    (void)memcpy(s_peers[0].mac, cab_mac, ESP_NOW_ETH_ALEN);
    s_peers[0].is_paired = true;
    s_peers[0].is_connected = true;
    s_peers[0].last_seen_tick = xTaskGetTickCount();
    s_peer_count = 1U;

    return ESP_OK;
}

esp_err_t trailer_wireless_send_status(const trailer_status_t *status) {
    if (status == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    trailer_payload_t payload;
    (void)memset(&payload, 0, sizeof(payload));
    payload.telemetry.lamp_fault = status->bulb_fault_detected;
    payload.telemetry.battery_mv = status->battery_mv;
    payload.telemetry.feeds = status->feeds;
    return trailer_wireless_send(COMM_MSG_TELEMTRY, &payload);
}

esp_err_t trailer_wireless_send(uint8_t msg_type, const trailer_payload_t *payload) {
    if ((s_peer_count == 0U) || (!s_peers[0].is_paired)) {
        return ESP_ERR_INVALID_STATE;
    }
    return trailer_wireless_send_to(s_peers[0].mac, msg_type, payload);
}

esp_err_t trailer_wireless_send_to(const uint8_t *dest_mac, uint8_t msg_type, const trailer_payload_t *payload) {
    if (dest_mac == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    trailer_message_t msg;
    (void)memset(&msg, 0, sizeof(msg));
    msg.id = COMM_ID;
    msg.truck_trailer_id = 0U;
    msg.version = COMM_PROTOCAL_VERSION;
    msg.msg_type = msg_type;
    msg.sequence_id = s_sequence_id++;

    if (payload != NULL) {
        msg.payload = *payload;
    }

    msg.checksum = comm_calc_checksum(&msg);

    return esp_now_send(dest_mac, (const uint8_t*)&msg, sizeof(msg));
}

bool trailer_wireless_cab_connected(void) {
    if ((s_peer_count == 0U) || (!s_peers[0].is_paired)) {
        return false;
    }
    TickType_t elapsed = xTaskGetTickCount() - s_peers[0].last_seen_tick;
    return (s_peers[0].is_connected && (elapsed <= TRAILER_PEER_TIMEOUT_TICKS));
}

bool trailer_wireless_get_latest_state(trailer_light_state_t *out_state) {
    if ((out_state == NULL) || (!s_has_light_state)) {
        return false;
    }
    *out_state = s_latest_light_state;
    return true;
}


#if defined(ROLE_OTM)
/* ---------------------------------------------------------------------------
 * OTM side of pairing (docs/pairing.md, system_plan items 5, 6, 10; demo_plan order step 3).
 *
 * - At boot: follow the saved ICM and send it BOOT_INFO, or start pairing if none is saved.
 * - PAIR_RESP from an ICM (pairing): save the ICM's MAC and the signals, set the lamp's signals, stop the
 *   identify blink, send BOOT_INFO.
 * - UNPAIR from the paired ICM, or a press of SW3 (OTM_BUTTON_PIN): forget the ICM and start pairing.
 *
 * The radio callbacks run on the Wi-Fi task, so the flash writes are handed to the FreeRTOS timer task.
 * Link keys are saved as zeros until security is built (system_plan item 25).
 * ------------------------------------------------------------------------- */

#define OTM_BUTTON_POLL_MS          (20U)   /* SW3 is read every 20 ms */
#define OTM_BUTTON_DEBOUNCE_COUNT   (3U)    /* pressed = low on 3 reads in a row (60 ms) */

static uint8_t            s_pending_icm[APP_CONFIG_MAC_LEN];   /* from the last PAIR_RESP */
static esp_timer_handle_t s_button_timer = NULL;
static uint32_t           s_button_low_count = 0U;
static bool               s_button_pressed = false;

/* ---------------------------------------------------------------------------
 * Work done on the pairing task (flash writes, ESP-NOW peer changes). The radio callbacks run on the
 * Wi-Fi task and must not block, and the FreeRTOS timer task's stack is too small for flash writes
 * with logging (it overflowed), so this work has its own task.
 * ------------------------------------------------------------------------- */

#define PAIR_WORK_SAVE      (1UL << 0)
#define PAIR_WORK_FORGET    (1UL << 1)
#define PAIR_TASK_STACK     (4096U)
#define PAIR_TASK_PRIORITY  (5U)

static TaskHandle_t       s_pair_task = NULL;
static StaticTask_t       s_pair_task_tcb;
static StackType_t        s_pair_task_stack[PAIR_TASK_STACK];
static volatile uint32_t  s_pending_signals = 0U;   /* from the last PAIR_RESP */

static void pair_task(void *arg)
{
    (void)arg;
    for (;;) {   /* a task never returns */
        uint32_t work = 0U;
        (void)xTaskNotifyWait(0U, UINT32_MAX, &work, portMAX_DELAY);

        if ((work & PAIR_WORK_SAVE) != 0U) {
            const esp_err_t err = trailer_wireless_save_pairing(s_pending_icm,
                                                               (trailer_signal_mask_t)s_pending_signals);
            if (err != ESP_OK) {
                ESP_LOGE(TAG, "Pairing not saved: %s", esp_err_to_name(err));
            }
        }
        if ((work & PAIR_WORK_FORGET) != 0U) {
            const esp_err_t err = trailer_wireless_forget_pairing();
            if (err != ESP_OK) {
                ESP_LOGE(TAG, "Forget failed: %s", esp_err_to_name(err));
            }
        }
    }
}

/* ---------------------------------------------------------------------------
 * Callbacks (Wi-Fi task, esp_timer task): hand the work over and return
 * ------------------------------------------------------------------------- */

static void on_paired(const uint8_t *cab_mac)
{
    if ((cab_mac != NULL) && (s_pair_task != NULL)) {
        (void)memcpy(s_pending_icm, cab_mac, APP_CONFIG_MAC_LEN);
        s_pending_signals = (uint32_t)trailer_wireless_get_pair_signals();
        (void)xTaskNotify(s_pair_task, PAIR_WORK_SAVE, eSetBits);
    }
}

static void on_unpair(void)
{
    if (s_pair_task != NULL) {
        (void)xTaskNotify(s_pair_task, PAIR_WORK_FORGET, eSetBits);
    }
}

/* SW3: active low (to GND when pressed, internal pull-up). Acts once per press. */
static void button_timer_cb(void *arg)
{
    (void)arg;
    if (gpio_get_level((gpio_num_t)OTM_BUTTON_PIN) == 0) {
        if (s_button_low_count < OTM_BUTTON_DEBOUNCE_COUNT) {
            s_button_low_count++;
        }
        if ((s_button_low_count >= OTM_BUTTON_DEBOUNCE_COUNT) && !s_button_pressed) {
            s_button_pressed = true;
            ESP_LOGI(TAG, "Button: forgetting the ICM");
            on_unpair();
        }
    } else {
        s_button_low_count = 0U;
        s_button_pressed = false;
    }
}

/* ---------------------------------------------------------------------------
 * Public API
 * ------------------------------------------------------------------------- */

esp_err_t trailer_wireless_send_boot_info(void)
{
    trailer_payload_t payload;
    (void)memset(&payload, 0, sizeof(payload));
    (void)strncpy(payload.boot_info.fw_version, FIRMWARE_VERSION, COMM_FW_VERSION_LEN - 1U);
    return trailer_wireless_send(COMM_MSG_BOOT_INFO, &payload);
}

esp_err_t trailer_wireless_save_pairing(const uint8_t icm_mac[APP_CONFIG_MAC_LEN], trailer_signal_mask_t signals)
{
    if (icm_mac == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    /* Keys are zeros until security is built (system_plan item 25). */
    static const uint8_t s_no_link_key[APP_CONFIG_LINK_KEY_LEN] = { 0U };
    static const uint8_t s_no_trailer_key[APP_CONFIG_TRAILER_KEY_LEN] = { 0U };

    esp_err_t err = app_config_save_pairing(icm_mac, s_no_link_key, s_no_trailer_key, signals);
    if (err == ESP_OK) {
        err = light_outputs_set_mask(signals);
    }
    if (err == ESP_OK) {
        err = light_outputs_identify_stop();
    }
    if (err == ESP_OK) {
        const esp_err_t boot_err = trailer_wireless_send_boot_info();
        if (boot_err != ESP_OK) {
            ESP_LOGW(TAG, "BOOT_INFO not sent: %s", esp_err_to_name(boot_err));   /* not fatal */
        }
        ESP_LOGI(TAG, "Paired to %02X:%02X:%02X:%02X:%02X:%02X, signals 0x%02X", icm_mac[0], icm_mac[1],
                 icm_mac[2], icm_mac[3], icm_mac[4], icm_mac[5], (unsigned int)signals);
    }
    return err;
}

esp_err_t trailer_wireless_forget_pairing(void)
{
    esp_err_t err = app_config_clear_pairing();
    const esp_err_t mask_err = light_outputs_set_mask(TRAILER_SIGNAL_NONE);   /* all outputs off */
    if (err == ESP_OK) {
        err = mask_err;
    }
    (void)light_outputs_identify_stop();   /* only fails before init */

    const esp_err_t unpair_err = trailer_wireless_unpair();
    if (unpair_err != ESP_OK) {
        ESP_LOGW(TAG, "ESP-NOW unpair: %s", esp_err_to_name(unpair_err));   /* peer may already be gone */
    }

    const esp_err_t pair_err = trailer_wireless_start_pairing();
    if ((pair_err != ESP_OK) && (err == ESP_OK)) {
        err = pair_err;
    }
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "ICM forgotten: in pairing mode");
    }
    return err;
}

esp_err_t trailer_wireless_pairing_init(void)
{
    const gpio_config_t cfg = {
        .pin_bit_mask = 1ULL << (uint32_t)OTM_BUTTON_PIN,
        .mode         = GPIO_MODE_INPUT,
        .pull_up_en   = GPIO_PULLUP_ENABLE,    /* SW3 pulls GPIO40 to GND, no pull-up on the board */
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type    = GPIO_INTR_DISABLE,
    };
    esp_err_t err = gpio_config(&cfg);

    if ((err == ESP_OK) && (s_pair_task == NULL)) {
        s_pair_task = xTaskCreateStatic(pair_task, "otm_pairing", PAIR_TASK_STACK, NULL, PAIR_TASK_PRIORITY,
                                        s_pair_task_stack, &s_pair_task_tcb);
        if (s_pair_task == NULL) {
            err = ESP_ERR_NO_MEM;
        }
    }

    if (err == ESP_OK) {
        err = trailer_wireless_register_pair_callback(on_paired);
    }
    if (err == ESP_OK) {
        err = trailer_wireless_register_unpair_callback(on_unpair);
    }
    if ((err == ESP_OK) && (s_button_timer == NULL)) {
        const esp_timer_create_args_t timer_args = {
            .callback              = button_timer_cb,
            .arg                   = NULL,
            .dispatch_method       = ESP_TIMER_TASK,
            .name                  = "otm_button",
            .skip_unhandled_events = true,
        };
        err = esp_timer_create(&timer_args, &s_button_timer);
        if (err == ESP_OK) {
            err = esp_timer_start_periodic(s_button_timer, (uint64_t)OTM_BUTTON_POLL_MS * 1000U);
        }
    }

    /* Startup (system_plan item 10): back to the saved ICM, or wait to be paired. */
    if (err == ESP_OK) {
        uint8_t icm_mac[APP_CONFIG_MAC_LEN];
        if (app_config_get_icm_mac(icm_mac)) {
            err = trailer_wireless_set_cab(icm_mac);
            if (err == ESP_OK) {
                const esp_err_t boot_err = trailer_wireless_send_boot_info();
                if (boot_err != ESP_OK) {
                    ESP_LOGW(TAG, "BOOT_INFO not sent: %s", esp_err_to_name(boot_err));
                }
                ESP_LOGI(TAG, "Paired: following ICM %02X:%02X:%02X:%02X:%02X:%02X", icm_mac[0],
                         icm_mac[1], icm_mac[2], icm_mac[3], icm_mac[4], icm_mac[5]);
            }
        } else {
            err = trailer_wireless_start_pairing();
            if (err == ESP_OK) {
                ESP_LOGI(TAG, "Not paired: in pairing mode");
            }
        }
    }
    return err;
}

#endif /* ROLE_OTM */


#ifdef UNIT_TEST
// Test-only: build a valid packet and pass it to the receive callback, as if it came over ESP-NOW.
static void test_receive(const uint8_t *src_mac, uint8_t msg_type, const trailer_payload_t *payload,
                         int8_t rssi) {
    trailer_message_t msg;
    (void)memset(&msg, 0, sizeof(msg));
    msg.id = COMM_ID;
    msg.version = COMM_PROTOCAL_VERSION;
    msg.msg_type = msg_type;
    if (payload != NULL) {
        msg.payload = *payload;
    }
    msg.checksum = comm_calc_checksum(&msg);

    wifi_pkt_rx_ctrl_t rx_ctrl;
    (void)memset(&rx_ctrl, 0, sizeof(rx_ctrl));
    rx_ctrl.rssi = rssi;
    esp_now_recv_info_t info;
    (void)memset(&info, 0, sizeof(info));
    info.src_addr = (uint8_t *)src_mac;
    info.rx_ctrl = &rx_ctrl;
    on_data_recv(&info, (const uint8_t *)&msg, (int)sizeof(msg));
}

void trailer_wireless_test_receive(const uint8_t *src_mac, uint8_t msg_type, const trailer_payload_t *payload) {
    test_receive(src_mac, msg_type, payload, -40);
}
#endif
