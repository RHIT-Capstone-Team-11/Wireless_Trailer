#include "cab_wireless.h"
#include <string.h>
#include "esp_wifi.h"
#include "esp_netif.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_now.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "icm_ble.h"
#include "icm_alerts.h"
#include "text_line.h"

#define CAB_MAX_PEERS    20U
// No packet or ack from an OTM for this long = offline / LAMP_SILENT (system_plan item 15, decided
// 2026-12-13: 1 s; the light packets give ~20 acks a second per OTM). Was 3000.
#define CAB_PEER_TIMEOUT_TICKS pdMS_TO_TICKS(1000)

/*
 * BLE command worker: the BLE write callback runs on the NimBLE host task, and some commands wait
 * for an OTM (LABEL up to 15 s), so each command is copied into a queue and handled on its own task.
 * The app sends one command at a time (app_protocol.md 5.2), so a short queue is enough.
 */
#define CAB_CMD_QUEUE_LEN           (8U)      /* commands, plus events (FOUND) queued while one runs */
#define CAB_CMD_TASK_STACK_BYTES    (4096U)   /* ESP-IDF stack sizes are in bytes. Not measured yet */
#define CAB_CMD_TASK_PRIORITY       (5U)      /* below the vehicle_inputs sampling task (10) */
#define CAB_REPLY_RETRIES           (3U)      /* a notify can fail while BLE buffers are full */
#define CAB_REPLY_RETRY_DELAY_MS    (20U)

/* Pairing (docs/pairing.md, system_plan item 8, app_protocol.md section 6) */
#define CAB_PAIR_TIMEOUT_MS         (600000U) /* pairing ends after 10 min with no pairing command */
#define CAB_ACK_WAIT_MS             (100U)    /* ESP-NOW reports each send within a few ms */
#define CAB_SEND_ATTEMPTS           (3U)      /* sends tried per command before NOT_REACHED */
#define CAB_PAIR_ACK_WAIT_MS        (1000U)   /* wait for PAIR_ACK after each PAIR_RESP */
#define CAB_PAIR_RESP_TRIES         (5U)      /* LABEL gives up after ~5 s; the app waits 15 s */
#define CAB_NOTIFY_ACK_OK           (0x01U)   /* task notification bits for the command worker */
#define CAB_NOTIFY_ACK_FAIL         (0x02U)
#define CAB_NOTIFY_PAIR_ACK         (0x04U)

/* What the command worker is given (cab_cmd_item_t.kind) */
#define CAB_ITEM_COMMAND            (0U)      /* an app command to handle */
#define CAB_ITEM_EVENT              (1U)      /* a finished event line to send to the app (e.g. FOUND) */
#define CAB_ITEM_PAIR_TIMEOUT       (2U)      /* pairing timed out: clean up, send PAIR ENDED TIMEOUT */
#define CAB_ITEM_TICK               (3U)      /* periodic lamp check (STATUS events, stream, alerts) */

#define CAB_TICK_MS                 (100U)    /* lamp check period */
#define CAB_STATUS_STREAM_MS        (1000U)   /* STATUS ON: one line per lamp every 1 s (app_protocol.md 6) */

static const char *TAG = "CAB_WIRELESS";

/*
 * s_peers, s_peer_count and the temporary pairing list are used by the Wi-Fi task (ESP-NOW callbacks)
 * and by other tasks (BLE command worker, light sender), so every access holds s_peers_lock.
 * Callbacks to the user (s_pair_cb, s_status_cb) are called after the lock is released.
 */
static SemaphoreHandle_t s_peers_lock = NULL;
static StaticSemaphore_t s_peers_lock_buffer;   /* static: no heap allocation */

static void peers_lock(void) {
    /* NULL only before cab_wireless_init(), when no other task can use the peers yet. */
    if (s_peers_lock != NULL) {
        /* portMAX_DELAY waits forever, so the take always succeeds; result intentionally unused. */
        (void)xSemaphoreTake(s_peers_lock, portMAX_DELAY);
    }
}

static void peers_unlock(void) {
    if (s_peers_lock != NULL) {
        (void)xSemaphoreGive(s_peers_lock);
    }
}

typedef struct {
    uint8_t mac[ESP_NOW_ETH_ALEN];
    bool is_paired;
    bool is_connected;
    trailer_status_t last_status;
    TickType_t last_seen_tick;
    bool version_mismatch;   // its last packet had another protocol number (VERSION_MISMATCH, item 23)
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

/*
 * The command worker waiting on the radio, set and read under s_peers_lock:
 * - s_ack_task / s_ack_mac: the ESP-NOW ack of one send (FLASH, PAIR_RESP, UNPAIR).
 * - s_label_task / s_label_mac / s_label_acked: the OTM's PAIR_ACK during LABEL.
 */
static TaskHandle_t s_ack_task = NULL;
static uint8_t s_ack_mac[ESP_NOW_ETH_ALEN];
static TaskHandle_t s_label_task = NULL;
static uint8_t s_label_mac[ESP_NOW_ETH_ALEN];
static bool s_label_acked = false;

#if defined(ROLE_ICM)
/* The lamp asked to blink (FLASH), if any. Command worker only. */
static bool s_flash_active = false;
static uint8_t s_flash_mac[ESP_NOW_ETH_ALEN];
#endif

/* Hand an event line or the pairing timeout to the command worker (defined with the queue below). */
static void post_to_worker(uint8_t kind, const char *text);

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
    post_to_worker(CAB_ITEM_PAIR_TIMEOUT, NULL);   /* worker cleans up and sends PAIR ENDED TIMEOUT */
}


static void on_data_sent(const esp_now_send_info_t *tx_info, esp_now_send_status_t status) {
    // ESP-IDF 5.5 send callback passes tx info; the destination MAC is tx_info->des_addr
    const uint8_t *mac_addr = (tx_info != NULL) ? tx_info->des_addr : NULL;
    if (mac_addr == NULL) {
        return;
    }
    TaskHandle_t notify_task = NULL;
    uint32_t notify_bits = 0U;

    peers_lock();
    for (uint8_t i = 0U; i < s_peer_count; i++) {
        if (memcmp(s_peers[i].mac, mac_addr, ESP_NOW_ETH_ALEN) == 0) {
            s_peers[i].is_connected = (status == ESP_NOW_SEND_SUCCESS);
            if (status == ESP_NOW_SEND_SUCCESS) {
                s_peers[i].last_seen_tick = xTaskGetTickCount();
            }
            break;
        }
    }
    // A command waiting for this send's ack (send_wait_ack)
    if ((s_ack_task != NULL) && (memcmp(s_ack_mac, mac_addr, ESP_NOW_ETH_ALEN) == 0)) {
        notify_task = s_ack_task;
        notify_bits = (status == ESP_NOW_SEND_SUCCESS) ? CAB_NOTIFY_ACK_OK : CAB_NOTIFY_ACK_FAIL;
    }
    peers_unlock();

    if (notify_task != NULL) {
        (void)xTaskNotify(notify_task, notify_bits, eSetBits);   /* eSetBits always returns pdPASS */
    }
}

// from OTM
static void on_data_recv(const esp_now_recv_info_t *recv_info, const uint8_t *data, int data_len) {
    if (recv_info == NULL) {
        return;
    }

    // Header first (system_plan item 23): another protocol version is reported, not just dropped.
    uint8_t rx_version = 0U;
    const comm_rx_check_t check = comm_check_received(data, data_len, &rx_version);
    if (check == COMM_RX_VERSION_MISMATCH) {
        // Any packet from a paired OTM with another protocol number raises VERSION_MISMATCH (demo_plan.md,
        // firmware decision 7, changed 2026-12-13). Its contents are never used.
        ESP_LOGW(TAG, "Ignored packet with protocol 0x%02X (this ICM: 0x%02X)",
                 (unsigned int)rx_version, (unsigned int)COMM_PROTOCAL_VERSION);
        peers_lock();
        for (uint8_t i = 0U; i < s_peer_count; i++) {
            if (memcmp(s_peers[i].mac, recv_info->src_addr, ESP_NOW_ETH_ALEN) == 0) {
                s_peers[i].version_mismatch = true;
                break;
            }
        }
        peers_unlock();
        return;
    }
    if (check != COMM_RX_OK) {
        ESP_LOGW(TAG, "Recieved invalid or corrupted packet");
        return;
    }

    // A good packet: this OTM speaks our protocol (again).
    peers_lock();
    for (uint8_t i = 0U; i < s_peer_count; i++) {
        if (memcmp(s_peers[i].mac, recv_info->src_addr, ESP_NOW_ETH_ALEN) == 0) {
            s_peers[i].version_mismatch = false;
            break;
        }
    }
    peers_unlock();

    const trailer_message_t *msg = (const trailer_message_t *)data;
    const uint8_t *src_mac = recv_info->src_addr;

    bool in_temp = false;

    // Set under the lock, called after it is released.
    bool call_pair_cb = false;
    bool call_status_cb = false;
    bool found_new = false;               // a new unpaired OTM: tell the app (FOUND)
    TaskHandle_t label_task = NULL;       // LABEL waiting for this PAIR_ACK
    trailer_status_t status_copy;
    (void)memset(&status_copy, 0, sizeof(status_copy));

    peers_lock();
    switch (msg->msg_type) {

        case COMM_MSG_PAIR_REQ: { //From OTM
            if (s_is_pairing) {
                ESP_LOGI(TAG, "Pair request recieved from %02X:%02X:%02X:%02X:%02X:%02X", src_mac[0], src_mac[1], src_mac[2], src_mac[3], src_mac[4], src_mac[5]);
               
                if (s_temp_peer_count == 0) {
                    memcpy(s_peers_temp[0], src_mac, ESP_NOW_ETH_ALEN);
                    s_temp_peer_count++;
                    found_new = true;
                }
                else {
                    for (uint8_t i = 0U; i < s_temp_peer_count; i++) {
                        if (memcmp(s_peers_temp[i], src_mac, ESP_NOW_ETH_ALEN) == 0) { // if in list
                            in_temp = true;
                            break;
                        }
                    }
                    if (!in_temp && (s_temp_peer_count < CAB_MAX_PEERS)) { // list full: ignore the rest
                    memcpy(s_peers_temp[s_temp_peer_count], src_mac, ESP_NOW_ETH_ALEN);
                        s_temp_peer_count++;
                        found_new = true;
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

                call_pair_cb = (s_pair_cb != NULL);

                // LABEL is waiting for this lamp's PAIR_ACK
                if ((s_label_task != NULL) && (memcmp(s_label_mac, src_mac, ESP_NOW_ETH_ALEN) == 0)) {
                    s_label_acked = true;
                    label_task = s_label_task;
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
                    s_peers[i].last_status.feeds = msg->payload.telemetry.feeds;
                    s_peers[i].last_status.rssi = (recv_info->rx_ctrl != NULL) ? recv_info->rx_ctrl->rssi : 0;

                    status_copy = s_peers[i].last_status;
                    call_status_cb = (s_status_cb != NULL);
                    break;
                }
            }
        break;
        }

        case COMM_MSG_BOOT_INFO: { // From a paired OTM at boot and after pairing: its firmware version
            for (uint8_t i = 0U; i < s_peer_count; i++) {
                if (memcmp(s_peers[i].mac, src_mac, ESP_NOW_ETH_ALEN) == 0) {
                    s_peers[i].is_connected = true;
                    s_peers[i].last_seen_tick = xTaskGetTickCount();
                    (void)memcpy(s_peers[i].last_status.fw_version, msg->payload.boot_info.fw_version,
                                 COMM_FW_VERSION_LEN);
                    s_peers[i].last_status.fw_version[COMM_FW_VERSION_LEN - 1U] = '\0';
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
    peers_unlock();

    if (call_pair_cb) {
        s_pair_cb(src_mac, msg->payload.pair_info.trailer_index);
    }
    if (call_status_cb) {
        s_status_cb(&status_copy);
    }
    if (label_task != NULL) {
        (void)xTaskNotify(label_task, CAB_NOTIFY_PAIR_ACK, eSetBits);
    }
    if (found_new) {
        // FOUND <MAC> <RSSI> (app_protocol.md 8): sent by the command worker, not this Wi-Fi task.
        text_line_t line;
        text_line_init(&line);
        text_line_add_str(&line, "FOUND");
        text_line_add_mac(&line, src_mac);
        text_line_add_i32(&line, (recv_info->rx_ctrl != NULL) ? (int32_t)recv_info->rx_ctrl->rssi : 0);
        post_to_worker(CAB_ITEM_EVENT, line.text);
    }
}

#define CAB_BLE_CMD_MAX_LEN      (128U)
#define CAB_BLE_KEYWORD_MAX_LEN  (32U)
#define CAB_BLE_MAX_ARGS         (8U)

typedef struct {
    char keyword[CAB_BLE_KEYWORD_MAX_LEN + 1U];
    char raw_args[CAB_BLE_CMD_MAX_LEN + 1U];
    char args_buf[CAB_BLE_CMD_MAX_LEN + 1U];
    const char *args[CAB_BLE_MAX_ARGS];
    const char *arg_rest[CAB_BLE_MAX_ARGS];
    uint8_t arg_count;
} cab_ble_msg_t;

typedef enum {
    CAB_BLE_CMD_UNKNOWN =   0X00,
    CAB_BLE_CMD_VERSION =   0X01,
    CAB_BLE_CMD_TIME =      0X02,
    CAB_BLE_CMD_NAME =      0X03,
    CAB_BLE_CMD_LIST =      0X04,
    CAB_BLE_CMD_REMOVE =    0X05,
    CAB_BLE_CMD_LABEL =     0X06,
    CAB_BLE_CMD_FLASH =     0X07,
    CAB_BLE_CMD_PAIR =      0X08,
    CAB_BLE_CMD_DONE =      0X09,
    CAB_BLE_CMD_ALERTS =    0X0A,
    CAB_BLE_CMD_SILENCE =   0X0B,
    CAB_BLE_CMD_STATUS =    0X0C,
    CAB_BLE_CMD_LOG =       0X0D,
    CAB_BLE_CMD_UPDATE =    0X0E,
} cab_ble_cmd_id_t;

typedef struct {
    const char *keyword;
    cab_ble_cmd_id_t id;
} cab_ble_cmd_map_t;

static cab_ble_cmd_id_t lookup_ble_cmd(const char *keyword) {
    static const cab_ble_cmd_map_t s_cmd_map[] = {
        { "VERSION", CAB_BLE_CMD_VERSION },
        { "TIME",    CAB_BLE_CMD_TIME },
        { "NAME",    CAB_BLE_CMD_NAME },
        { "LIST",    CAB_BLE_CMD_LIST },
        { "REMOVE",  CAB_BLE_CMD_REMOVE },
        { "LABEL",   CAB_BLE_CMD_LABEL },
        { "FLASH",   CAB_BLE_CMD_FLASH },
        { "PAIR",    CAB_BLE_CMD_PAIR },
        { "DONE",    CAB_BLE_CMD_DONE },
        { "ALERTS",  CAB_BLE_CMD_ALERTS },
        { "SILENCE", CAB_BLE_CMD_SILENCE },
        { "STATUS",  CAB_BLE_CMD_STATUS },
        { "LOG",     CAB_BLE_CMD_LOG },
        { "UPDATE",  CAB_BLE_CMD_UPDATE }
    };
    if (keyword == NULL) {
        return CAB_BLE_CMD_UNKNOWN;
    }

    const size_t count = sizeof(s_cmd_map) / sizeof(s_cmd_map[0]);
    for (size_t i = 0U; i < count; i++) {
        if (strcmp(keyword, s_cmd_map[i].keyword) == 0) {
            return s_cmd_map[i].id;
        }
    }
    return CAB_BLE_CMD_UNKNOWN;
}

static bool parse_ble_ascii_msg(const char *cmd, uint16_t len, cab_ble_msg_t *out_msg) {
    if ((cmd == NULL) || (out_msg == NULL) || (len == 0U) || (len > CAB_BLE_CMD_MAX_LEN)) {
        return false;
    }

    (void)memset(out_msg, 0, sizeof(*out_msg));

    /* Trim trailing CR/LF/spaces in case a generic BLE app appends line endings. */
    uint16_t trimmed_len = len;
    while ((trimmed_len > 0U) &&
           ((cmd[trimmed_len - 1U] == '\r') ||
            (cmd[trimmed_len - 1U] == '\n') ||
            (cmd[trimmed_len - 1U] == ' '))) {
        trimmed_len--;
    }

    /* Skip leading spaces. */
    uint16_t idx = 0U;
    while ((idx < trimmed_len) && (cmd[idx] == ' ')) {
        idx++;
    }
    if (idx >= trimmed_len) {
        return false;
    }

    /* Extract the first space-delimited token as keyword. */
    uint16_t kw_len = 0U;
    while ((idx < trimmed_len) && (cmd[idx] != ' ')) {
        if (kw_len >= CAB_BLE_KEYWORD_MAX_LEN) {
            return false;
        }
        out_msg->keyword[kw_len] = cmd[idx];
        kw_len++;
        idx++;
    }
    out_msg->keyword[kw_len] = '\0';

    /* Skip spaces between keyword and arguments. */
    while ((idx < trimmed_len) && (cmd[idx] == ' ')) {
        idx++;
    }

    /* Copy the remaining ASCII text into raw_args and split space-separated tokens into args[]. */
    const uint16_t args_len = trimmed_len - idx;
    if (args_len > 0U) {
        (void)memcpy(out_msg->raw_args, &cmd[idx], (size_t)args_len);
        out_msg->raw_args[args_len] = '\0';
        (void)memcpy(out_msg->args_buf, &cmd[idx], (size_t)args_len);
        out_msg->args_buf[args_len] = '\0';

        uint16_t pos = 0U;
        while ((pos < args_len) && (out_msg->arg_count < (uint8_t)CAB_BLE_MAX_ARGS)) {
            while ((pos < args_len) && (out_msg->args_buf[pos] == ' ')) {
                pos++;
            }
            if (pos >= args_len) {
                break;
            }

            const uint8_t arg_idx = out_msg->arg_count;
            out_msg->args[arg_idx] = &out_msg->args_buf[pos];
            out_msg->arg_rest[arg_idx] = &out_msg->raw_args[pos];
            out_msg->arg_count++;

            while ((pos < args_len) && (out_msg->args_buf[pos] != ' ')) {
                pos++;
            }
            if (pos < args_len) {
                out_msg->args_buf[pos] = '\0';
                pos++;
            }
        }
    }

    return true;
}

static bool parse_hex_nibble(char ch, uint8_t *out_nibble) {
    if (out_nibble == NULL) {
        return false;
    }

    if ((ch >= '0') && (ch <= '9')) {
        *out_nibble = (uint8_t)((uint8_t)ch - (uint8_t)'0');
        return true;
    }
    if ((ch >= 'A') && (ch <= 'F')) {
        *out_nibble = (uint8_t)(((uint8_t)ch - (uint8_t)'A') + 10U);
        return true;
    }
    if ((ch >= 'a') && (ch <= 'f')) {
        *out_nibble = (uint8_t)(((uint8_t)ch - (uint8_t)'a') + 10U);
        return true;
    }

    return false;
}

static bool parse_mac_str(const char *mac_str, uint8_t out_mac[ESP_NOW_ETH_ALEN]) {
    static const size_t MAC_STR_LEN = 17U; /* "AA:BB:CC:DD:EE:FF" */

    if ((mac_str == NULL) || (out_mac == NULL)) {
        return false;
    }
    if (strlen(mac_str) != MAC_STR_LEN) {
        return false;
    }

    uint8_t parsed[ESP_NOW_ETH_ALEN];
    for (size_t i = 0U; i < (size_t)ESP_NOW_ETH_ALEN; i++) {
        const size_t pos = i * 3U;
        uint8_t hi = 0U;
        uint8_t lo = 0U;

        if (!parse_hex_nibble(mac_str[pos], &hi) || !parse_hex_nibble(mac_str[pos + 1U], &lo)) {
            return false;
        }
        if ((i < ((size_t)ESP_NOW_ETH_ALEN - 1U)) && (mac_str[pos + 2U] != ':')) {
            return false;
        }

        parsed[i] = (uint8_t)(((uint32_t)hi << 4U) | (uint32_t)lo);
    }

    (void)memcpy(out_mac, parsed, (size_t)ESP_NOW_ETH_ALEN);
    return true;
}

/*
 * Send one reply or event line to the app. Retries briefly when the BLE stack can't take it yet
 * (e.g. right after a burst of lines); gives up at once if no phone is connected and subscribed.
 */
static esp_err_t ble_send_line(const text_line_t *line) {
    if (!text_line_is_ok(line)) {
        ESP_LOGE(TAG, "Reply too long or empty, not sent");
        return ESP_ERR_INVALID_SIZE;
    }

    esp_err_t err = ESP_FAIL;
    for (uint32_t attempt = 0U; attempt < CAB_REPLY_RETRIES; attempt++) {
        err = icm_ble_send_event(line->text);
        if ((err == ESP_OK) || (err == ESP_ERR_INVALID_STATE) || (err == ESP_ERR_INVALID_ARG) ||
            (err == ESP_ERR_INVALID_SIZE)) {
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(CAB_REPLY_RETRY_DELAY_MS));
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Reply \"%s\" not sent: %s", line->text, esp_err_to_name(err));
    }
    return err;
}

/* Reply ERR <command> <reason> (app_protocol.md 9). */
static void ble_reply_err(const char *command, const char *reason) {
    text_line_t line;
    text_line_err(&line, command, reason);
    (void)ble_send_line(&line);   /* failure already logged; nothing else to do */
}

#if defined(ROLE_ICM)
/* ---------------------------------------------------------------------------
 * Connect-sequence replies (app_protocol.md sections 6 and 7): VERSION, TIME, LIST, ALERTS, STATUS.
 * ICM build only: they read the ICM's saved lamps from app_config.
 * ------------------------------------------------------------------------- */

#define APP_PROTOCOL_VERSION    (1U)    /* app <-> ICM protocol (app_protocol.md 5.5), not ESP-NOW's */
#define UTC_SECONDS_MAX_DIGITS  (10U)   /* TIME <utc_seconds>: fits in 32 bits until 2106 */

/* True if text is 1 to max_digits decimal digits. */
static bool is_decimal(const char *text, size_t max_digits) {
    const size_t len = strlen(text);
    bool ok = (len > 0U) && (len <= max_digits);
    for (size_t i = 0U; ok && (i < len); i++) {
        ok = (text[i] >= '0') && (text[i] <= '9');
    }
    return ok;
}

/* VERSION -> VERSION <firmware> <protocol> <serial> */
static void reply_version(const cab_ble_msg_t *msg) {
    if (msg->arg_count != 0U) {
        ble_reply_err("VERSION", "BAD_FORMAT");
        return;
    }

    uint8_t serial[APP_CONFIG_MAC_LEN];
    const esp_err_t err = app_config_get_serial(serial);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Serial not readable: %s", esp_err_to_name(err));
        (void)memset(serial, 0, sizeof(serial));
    }

    text_line_t line;
    text_line_init(&line);
    text_line_add_str(&line, "VERSION");
    text_line_add_field(&line, app_config_get_firmware_version());
    text_line_add_u32(&line, APP_PROTOCOL_VERSION);
    text_line_add_mac(&line, serial);
    (void)ble_send_line(&line);   /* failure already logged */
}

/* TIME <utc_seconds> -> OK TIME <trip> <uptime_s>. The ICM doesn't keep the phone's time: the app maps
 * trip + uptime to real time itself (app_protocol.md 6, Session). */
static void reply_time(const cab_ble_msg_t *msg) {
    if ((msg->arg_count != 1U) || !is_decimal(msg->args[0], UTC_SECONDS_MAX_DIGITS)) {
        ble_reply_err("TIME", "BAD_FORMAT");
        return;
    }

    const uint32_t uptime_s = (uint32_t)(esp_timer_get_time() / 1000000LL);

    text_line_t line;
    text_line_init(&line);
    text_line_add_str(&line, "OK TIME");
    text_line_add_u32(&line, app_config_get_trip());
    text_line_add_u32(&line, uptime_s);
    (void)ble_send_line(&line);
}

/* LIST -> LIST <n>, then n x PAIRED <MAC> <SIGNALS> <ONLINE|OFFLINE> <label> */
static void reply_list(const cab_ble_msg_t *msg) {
    if (msg->arg_count != 0U) {
        ble_reply_err("LIST", "BAD_FORMAT");
        return;
    }

    const uint8_t count = app_config_lamp_count();
    text_line_t line;
    text_line_init(&line);
    text_line_add_str(&line, "LIST");
    text_line_add_u32(&line, count);
    if (ble_send_line(&line) != ESP_OK) {
        return;   /* phone gone: no point sending the rest */
    }

    for (uint8_t i = 0U; i < count; i++) {
        app_config_lamp_t lamp;
        if (!app_config_get_lamp(i, &lamp)) {
            ESP_LOGE(TAG, "Lamp %u not readable", (unsigned int)i);
            break;
        }
        text_line_init(&line);
        text_line_add_str(&line, "PAIRED");
        text_line_add_mac(&line, lamp.mac);
        text_line_add_signals(&line, lamp.signals);
        text_line_add_field(&line, cab_wireless_peer_connected(lamp.mac) ? "ONLINE" : "OFFLINE");
        text_line_add_field(&line, lamp.label);   /* free text last (app_protocol.md 5.1) */
        if (ble_send_line(&line) != ESP_OK) {
            break;
        }
    }
}

/* ALERTS -> ALERTS <n>, then n x ALERT lines (app_protocol.md 6, 8.1). */
static void reply_alerts(const cab_ble_msg_t *msg) {
    if (msg->arg_count != 0U) {
        ble_reply_err("ALERTS", "BAD_FORMAT");
        return;
    }

    const uint32_t count = icm_alerts_count();
    text_line_t line;
    text_line_init(&line);
    text_line_add_str(&line, "ALERTS");
    text_line_add_u32(&line, count);
    if (ble_send_line(&line) != ESP_OK) {
        return;
    }
    for (uint32_t i = 0U; i < count; i++) {
        if (!icm_alerts_line(i, &line) || (ble_send_line(&line) != ESP_OK)) {
            break;   /* list changed or phone gone */
        }
    }
}

/* One STATUS <MAC> <ONLINE|OFFLINE> <RSSI> <FEEDS> <FAULTS> <CAP_MV> <FW> <AGE_S> line
 * (app_protocol.md 8.3). Fields the OTM hasn't reported yet are "-" (RSSI, FEEDS, FW) or 0. */
static esp_err_t send_status_line(const app_config_lamp_t *lamp) {
    trailer_status_t status;
    (void)memset(&status, 0, sizeof(status));
    static const uint8_t s_no_mac[ESP_NOW_ETH_ALEN] = { 0U, 0U, 0U, 0U, 0U, 0U };

    /* peer_mac is filled in when the first status packet arrives. */
    const bool heard = cab_wireless_get_peer_status(lamp->mac, &status) &&
                       (memcmp(status.peer_mac, s_no_mac, ESP_NOW_ETH_ALEN) != 0);
    status.fw_version[COMM_FW_VERSION_LEN - 1U] = '\0';

    uint32_t age_s = cab_wireless_peer_age_s(lamp->mac);
    if (age_s == UINT32_MAX) {
        age_s = 0U;   /* not in the peer list: OFFLINE says enough */
    }

    text_line_t line;
    text_line_init(&line);
    text_line_add_str(&line, "STATUS");
    text_line_add_mac(&line, lamp->mac);
    text_line_add_field(&line, cab_wireless_peer_connected(lamp->mac) ? "ONLINE" : "OFFLINE");
    if (heard) {
        text_line_add_i32(&line, (int32_t)status.rssi);
    } else {
        text_line_add_field(&line, "-");
    }

    const bool feed_a = heard && ((status.feeds & COMM_FEED_A) != 0U);
    const bool feed_b = heard && ((status.feeds & COMM_FEED_B) != 0U);
    if (feed_a && feed_b) {
        text_line_add_field(&line, "AB");
    } else if (feed_a) {
        text_line_add_field(&line, "A");
    } else if (feed_b) {
        text_line_add_field(&line, "B");
    } else {
        text_line_add_field(&line, "-");
    }

    /* Lamp-fault detection is left out of the demo (demo_plan.md, firmware decision 9). */
    text_line_add_field(&line, "-");
    text_line_add_u32(&line, heard ? (uint32_t)status.battery_mv : 0U);
    text_line_add_field(&line, (status.fw_version[0] != '\0') ? status.fw_version : "-");
    text_line_add_u32(&line, age_s);
    return ble_send_line(&line);
}

/* STATUS -> STATUS <n>, then n x STATUS <MAC> ... lines */
static void reply_status(void) {
    const uint8_t count = app_config_lamp_count();
    text_line_t line;
    text_line_init(&line);
    text_line_add_str(&line, "STATUS");
    text_line_add_u32(&line, count);
    if (ble_send_line(&line) != ESP_OK) {
        return;
    }

    for (uint8_t i = 0U; i < count; i++) {
        app_config_lamp_t lamp;
        if (!app_config_get_lamp(i, &lamp)) {
            ESP_LOGE(TAG, "Lamp %u not readable", (unsigned int)i);
            break;
        }
        if (send_status_line(&lamp) != ESP_OK) {
            break;
        }
    }
}

/* ---------------------------------------------------------------------------
 * Pairing and removing lamps (app_protocol.md 6; docs/pairing.md; system_plan items 5, 7, 8)
 * ------------------------------------------------------------------------- */

static void reply_text(const char *text) {
    text_line_t line;
    text_line_init(&line);
    text_line_add_str(&line, text);
    (void)ble_send_line(&line);
}

static void reply_fail(const uint8_t mac[ESP_NOW_ETH_ALEN], const char *reason) {
    text_line_t line;
    text_line_fail(&line, mac, reason);
    (void)ble_send_line(&line);
}

/* OK <MAC>, or OK <MAC> NOT_REACHED */
static void reply_ok_mac(const char *prefix, const uint8_t mac[ESP_NOW_ETH_ALEN], bool not_reached) {
    text_line_t line;
    text_line_init(&line);
    text_line_add_str(&line, prefix);
    text_line_add_mac(&line, mac);
    if (not_reached) {
        text_line_add_field(&line, "NOT_REACHED");
    }
    (void)ble_send_line(&line);
}

/* ESP-NOW only sends to MACs the driver knows: register a found (not yet paired) OTM with it. */
static esp_err_t ensure_driver_peer(const uint8_t mac[ESP_NOW_ETH_ALEN]) {
    if (esp_now_is_peer_exist(mac)) {
        return ESP_OK;
    }
    esp_now_peer_info_t peer_info;
    (void)memset(&peer_info, 0, sizeof(peer_info));
    (void)memcpy(peer_info.peer_addr, mac, ESP_NOW_ETH_ALEN);
    peer_info.channel = CAB_WIRELESS_WIFI_CHANNEL;
    peer_info.ifidx = WIFI_IF_STA;
    peer_info.encrypt = false;
    const esp_err_t err = esp_now_add_peer(&peer_info);
    return (err == ESP_ERR_ESPNOW_EXIST) ? ESP_OK : err;
}

/*
 * Send one packet and wait for its ESP-NOW ack (the OTM's radio got it), up to CAB_SEND_ATTEMPTS
 * tries. ESP_OK, ESP_ERR_TIMEOUT / ESP_FAIL if never acked, or the send error.
 */
static esp_err_t send_wait_ack(const uint8_t mac[ESP_NOW_ETH_ALEN], comm_msg_type_t msg_type,
                               const trailer_payload_t *payload) {
    esp_err_t result = ESP_ERR_TIMEOUT;

    peers_lock();
    (void)memcpy(s_ack_mac, mac, ESP_NOW_ETH_ALEN);
    s_ack_task = xTaskGetCurrentTaskHandle();
    peers_unlock();

    for (uint32_t attempt = 0U; (attempt < CAB_SEND_ATTEMPTS) && (result != ESP_OK); attempt++) {
        (void)ulTaskNotifyValueClear(NULL, CAB_NOTIFY_ACK_OK | CAB_NOTIFY_ACK_FAIL);
        const esp_err_t err = cab_wireless_send_to(mac, msg_type, payload);
        if (err != ESP_OK) {
            result = err;
            vTaskDelay(pdMS_TO_TICKS(CAB_REPLY_RETRY_DELAY_MS));
        } else {
            result = ESP_ERR_TIMEOUT;
            const TickType_t start = xTaskGetTickCount();
            const TickType_t limit = pdMS_TO_TICKS(CAB_ACK_WAIT_MS);
            bool done = false;
            while (!done) {
                const TickType_t waited = xTaskGetTickCount() - start;
                uint32_t bits = 0U;
                if (waited >= limit) {
                    done = true;
                } else if (xTaskNotifyWait(0U, UINT32_MAX, &bits, limit - waited) == pdTRUE) {
                    if ((bits & CAB_NOTIFY_ACK_OK) != 0U) {
                        result = ESP_OK;
                        done = true;
                    } else if ((bits & CAB_NOTIFY_ACK_FAIL) != 0U) {
                        result = ESP_FAIL;   /* the radio gave up after its own retries */
                        done = true;
                    } else {
                        /* another bit (PAIR_ACK is tracked by s_label_acked): keep waiting */
                    }
                } else {
                    done = true;
                }
            }
        }
    }

    peers_lock();
    s_ack_task = NULL;
    peers_unlock();
    return result;
}

static bool temp_contains(const uint8_t mac[ESP_NOW_ETH_ALEN]) {
    bool found = false;
    peers_lock();
    for (uint8_t i = 0U; (i < s_temp_peer_count) && !found; i++) {
        found = (memcmp(s_peers_temp[i], mac, ESP_NOW_ETH_ALEN) == 0);
    }
    peers_unlock();
    return found;
}

static void temp_remove(const uint8_t mac[ESP_NOW_ETH_ALEN]) {
    peers_lock();
    for (uint8_t i = 0U; i < s_temp_peer_count; i++) {
        if (memcmp(s_peers_temp[i], mac, ESP_NOW_ETH_ALEN) == 0) {
            for (uint8_t j = i; j < (s_temp_peer_count - 1U); j++) {
                (void)memcpy(s_peers_temp[j], s_peers_temp[j + 1U], ESP_NOW_ETH_ALEN);
            }
            s_temp_peer_count--;
            break;
        }
    }
    peers_unlock();
}

/* Caller holds s_peers_lock. */
static bool peer_listed_locked(const uint8_t mac[ESP_NOW_ETH_ALEN]) {
    bool listed = false;
    for (uint8_t i = 0U; (i < s_peer_count) && !listed; i++) {
        listed = (memcmp(s_peers[i].mac, mac, ESP_NOW_ETH_ALEN) == 0);
    }
    return listed;
}

/* Stop the blinking lamp, if any (FLASH STOP, another FLASH, end of pairing). */
static void stop_flash(void) {
    if (s_flash_active) {
        trailer_payload_t payload;
        (void)memset(&payload, 0, sizeof(payload));
        payload.flash.enable = false;
        (void)cab_wireless_send_to(s_flash_mac, COMM_MSG_FLASH_STOP, &payload);   /* best effort */
        s_flash_active = false;
    }
}

/* Any pairing command restarts the 10-minute timeout (system_plan item 8). */
static void touch_pairing(void) {
    if (s_is_pairing && (s_pair_timer != NULL)) {
        stop_pair_timer();
        const esp_err_t err = esp_timer_start_once(s_pair_timer, (uint64_t)CAB_PAIR_TIMEOUT_MS * 1000ULL);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "Pairing timer restart failed: %s", esp_err_to_name(err));
        }
    }
}

/* DONE, PAIR CANCEL, timeout: stop blinking, forget the found lamps that weren't paired. */
static void end_pairing(void) {
    s_is_pairing = false;
    stop_pair_timer();
    stop_flash();

    peers_lock();
    for (uint8_t i = 0U; i < s_temp_peer_count; i++) {
        if (!peer_listed_locked(s_peers_temp[i])) {
            (void)esp_now_del_peer(s_peers_temp[i]);   /* NOT_FOUND if FLASH never registered it */
        }
    }
    s_temp_peer_count = 0U;
    peers_unlock();
    ESP_LOGI(TAG, "Pairing mode ended");
}

static void pairing_timed_out(void) {
    end_pairing();
    reply_text("PAIR ENDED TIMEOUT");   /* event (app_protocol.md 8) */
}

/* FLASH <MAC>: blink a found lamp (pairing) or a paired lamp. Only one blinks at a time. */
static void flash_lamp(const cab_ble_msg_t *msg) {
    uint8_t mac[ESP_NOW_ETH_ALEN];
    if ((msg->arg_count != 1U) || !parse_mac_str(msg->args[0], mac)) {
        ble_reply_err("FLASH", "BAD_FORMAT");
        return;
    }

    const bool paired = app_config_find_lamp(mac, NULL);
    const bool found = s_is_pairing && temp_contains(mac);
    if (!paired && !found) {
        reply_fail(mac, "UNKNOWN_MAC");
        return;
    }
    touch_pairing();

    if (s_flash_active && (memcmp(s_flash_mac, mac, ESP_NOW_ETH_ALEN) != 0)) {
        stop_flash();   /* a new FLASH silently stops the previous one */
    }

    esp_err_t err = paired ? ESP_OK : ensure_driver_peer(mac);
    if (err == ESP_OK) {
        trailer_payload_t payload;
        (void)memset(&payload, 0, sizeof(payload));
        payload.flash.enable = true;
        err = send_wait_ack(mac, COMM_MSG_FLASH, &payload);
    }

    if (err == ESP_OK) {
        s_flash_active = true;
        (void)memcpy(s_flash_mac, mac, ESP_NOW_ETH_ALEN);
        reply_ok_mac("OK FLASH", mac, false);
    } else {
        reply_fail(mac, "NOT_REACHED");
    }
}

/* Send PAIR_RESP (with the signals) until the OTM answers PAIR_ACK, about 5 s at most. */
static bool pair_lamp(const uint8_t mac[ESP_NOW_ETH_ALEN], trailer_signal_mask_t signals) {
    bool acked = false;

    peers_lock();
    (void)memcpy(s_label_mac, mac, ESP_NOW_ETH_ALEN);
    s_label_acked = false;
    s_label_task = xTaskGetCurrentTaskHandle();
    peers_unlock();

    trailer_payload_t payload;
    (void)memset(&payload, 0, sizeof(payload));
    payload.pair_info.trailer_index = 0U;
    payload.pair_info.pairing_token = s_pairing_token;
    payload.pair_info.signals = (uint8_t)signals;

    for (uint32_t attempt = 0U; (attempt < CAB_PAIR_RESP_TRIES) && !acked; attempt++) {
        (void)send_wait_ack(mac, COMM_MSG_PAIR_RESP, &payload);   /* the PAIR_ACK is what counts */
        const TickType_t start = xTaskGetTickCount();
        while (!acked && ((xTaskGetTickCount() - start) < pdMS_TO_TICKS(CAB_PAIR_ACK_WAIT_MS))) {
            peers_lock();
            acked = s_label_acked;
            peers_unlock();
            if (!acked) {
                uint32_t bits = 0U;
                (void)xTaskNotifyWait(0U, UINT32_MAX, &bits, pdMS_TO_TICKS(20U));
            }
        }
    }

    peers_lock();
    s_label_task = NULL;
    peers_unlock();
    return acked;
}

/*
 * LABEL <MAC> <SIGNALS> <label> during pairing: pair a found lamp. It is saved at the OK <MAC>
 * (system_plan item 8). Editing a paired lamp outside pairing (item 4) isn't built yet: NOT_NOW.
 */
static void label_lamp(const cab_ble_msg_t *msg) {
    uint8_t mac[ESP_NOW_ETH_ALEN];
    if ((msg->arg_count < 3U) || !parse_mac_str(msg->args[0], mac)) {
        ble_reply_err("LABEL", "BAD_FORMAT");
        return;
    }
    if (!s_is_pairing) {
        ble_reply_err("LABEL", "NOT_NOW");
        return;
    }

    trailer_signal_mask_t signals = TRAILER_SIGNAL_NONE;
    if (!text_parse_signals(msg->args[1], &signals) || !app_config_signals_are_valid(signals)) {
        reply_fail(mac, "BAD_SIGNALS");
        return;
    }
    const char *label = msg->arg_rest[2];   /* free text: the rest of the line, spaces included */
    if ((strlen(label) > APP_CONFIG_LABEL_MAX_LEN) || !app_config_label_is_valid(label)) {
        reply_fail(mac, "BAD_LABEL");
        return;
    }
    if (!temp_contains(mac)) {
        reply_fail(mac, "UNKNOWN_MAC");
        return;
    }
    // A lamp that forgot this ICM (its button, or a reflash) can be paired again: replace its record.
    const bool already = app_config_find_lamp(mac, NULL);
    if (!already && (app_config_lamp_count() >= APP_CONFIG_MAX_LAMPS)) {
        reply_fail(mac, "FULL");
        return;
    }
    touch_pairing();

    // Registered by FLASH normally; LABEL without a FLASH first (e.g. from nRF Connect) needs it too.
    if ((ensure_driver_peer(mac) != ESP_OK) || !pair_lamp(mac, signals)) {
        reply_fail(mac, "NOT_REACHED");
        return;
    }

    if (already) {
        (void)app_config_remove_lamp(mac);   /* replaced just below */
    }
    app_config_lamp_t lamp;
    (void)memset(&lamp, 0, sizeof(lamp));   /* link key zeros until security is built (item 25) */
    (void)memcpy(lamp.mac, mac, ESP_NOW_ETH_ALEN);
    lamp.signals = signals;
    (void)strncpy(lamp.label, label, APP_CONFIG_LABEL_MAX_LEN);
    const esp_err_t err = app_config_add_lamp(&lamp);
    if (err != ESP_OK) {
        // The OTM saved its side; the ICM couldn't. LIST won't show it, so the user can try again.
        ESP_LOGE(TAG, "Lamp not saved: %s", esp_err_to_name(err));
        reply_fail(mac, (err == ESP_ERR_NO_MEM) ? "FULL" : "NOT_REACHED");
        return;
    }

    const esp_err_t peer_err = cab_wireless_add_peer(mac);
    if (peer_err != ESP_OK) {
        ESP_LOGE(TAG, "Paired lamp not added as a peer: %s", esp_err_to_name(peer_err));
    }
    temp_remove(mac);
    if (s_flash_active && (memcmp(s_flash_mac, mac, ESP_NOW_ETH_ALEN) == 0)) {
        s_flash_active = false;   /* the OTM stops its own blink when it saves the pairing */
    }
    reply_ok_mac("OK", mac, false);
}

/* Remove one saved lamp: tell it to forget the ICM (UNPAIR) if it can be reached, then forget it. */
static void remove_lamp_mac(const uint8_t mac[ESP_NOW_ETH_ALEN]) {
    trailer_payload_t payload;
    (void)memset(&payload, 0, sizeof(payload));
    const bool reached = (send_wait_ack(mac, COMM_MSG_UNPAIR, &payload) == ESP_OK);

    const esp_err_t err = app_config_remove_lamp(mac);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Lamp not removed from flash: %s", esp_err_to_name(err));
    }
    (void)cab_wireless_remove_peer(mac);   /* NOT_FOUND if it never became a peer */
    icm_alerts_clear_mac(mac);             /* a removed lamp has no alerts */
    if (s_flash_active && (memcmp(s_flash_mac, mac, ESP_NOW_ETH_ALEN) == 0)) {
        s_flash_active = false;
    }
    reply_ok_mac("OK", mac, !reached);
}

/* REMOVE <MAC> (system_plan item 5) */
static void remove_one_lamp(const cab_ble_msg_t *msg) {
    uint8_t mac[ESP_NOW_ETH_ALEN];
    if ((msg->arg_count != 1U) || !parse_mac_str(msg->args[0], mac)) {
        ble_reply_err("REMOVE", "BAD_FORMAT");
        return;
    }
    if (!app_config_find_lamp(mac, NULL)) {
        reply_fail(mac, "UNKNOWN_MAC");
        return;
    }
    remove_lamp_mac(mac);
}

/* REMOVE ALL (system_plan item 7): one OK <MAC> [NOT_REACHED] per lamp, then OK ALL. */
static void remove_all_lamps(void) {
    uint8_t macs[APP_CONFIG_MAX_LAMPS][ESP_NOW_ETH_ALEN];
    uint8_t count = 0U;
    const uint8_t saved = app_config_lamp_count();
    for (uint8_t i = 0U; (i < saved) && (count < APP_CONFIG_MAX_LAMPS); i++) {
        app_config_lamp_t lamp;
        if (app_config_get_lamp(i, &lamp)) {
            (void)memcpy(macs[count], lamp.mac, ESP_NOW_ETH_ALEN);
            count++;
        }
    }
    for (uint8_t i = 0U; i < count; i++) {
        remove_lamp_mac(macs[i]);
    }
    reply_text("OK ALL");
}

/* ---------------------------------------------------------------------------
 * Lamp check, every CAB_TICK_MS on the command worker (demo plan step 4):
 * STATUS <MAC> events when a lamp goes online/offline or its feeds change, and the STATUS ON stream.
 * ------------------------------------------------------------------------- */

typedef struct {
    bool    used;
    bool    seen;      /* still a saved lamp at this check */
    uint8_t mac[ESP_NOW_ETH_ALEN];
    bool    online;
    uint8_t feeds;
    bool    power_lost;          /* last status had no feed (POWER_LOST) */
    TickType_t power_lost_tick;  /* when it started, for the UNPLUGGED 2 s window */
} reported_lamp_t;

static reported_lamp_t s_reported[APP_CONFIG_MAX_LAMPS];
static bool s_status_stream = false;     /* STATUS ON */
static uint32_t s_stream_ticks = 0U;

/* What the app last heard about this lamp, or a free slot for it. NULL only if all slots are taken. */
static reported_lamp_t *reported_for(const uint8_t mac[ESP_NOW_ETH_ALEN]) {
    reported_lamp_t *free_slot = NULL;
    for (uint32_t i = 0U; i < APP_CONFIG_MAX_LAMPS; i++) {
        if (s_reported[i].used && (memcmp(s_reported[i].mac, mac, ESP_NOW_ETH_ALEN) == 0)) {
            return &s_reported[i];
        }
        if (!s_reported[i].used && (free_slot == NULL)) {
            free_slot = &s_reported[i];
        }
    }
    return free_slot;
}

/* True once a status report has arrived from this lamp (its peer_mac is filled in then). */
static bool heard_status(const uint8_t mac[ESP_NOW_ETH_ALEN]) {
    static const uint8_t s_no_mac[ESP_NOW_ETH_ALEN] = { 0U, 0U, 0U, 0U, 0U, 0U };
    trailer_status_t status;
    return cab_wireless_get_peer_status(mac, &status) &&
           (memcmp(status.peer_mac, s_no_mac, ESP_NOW_ETH_ALEN) != 0);
}

/* Feeds the app is told for this lamp: 0 until its first status report arrives. */
static uint8_t heard_feeds(const uint8_t mac[ESP_NOW_ETH_ALEN]) {
    trailer_status_t status;
    if (heard_status(mac) && cab_wireless_get_peer_status(mac, &status)) {
        return status.feeds;
    }
    return 0U;
}

static void evaluate_alerts(void);   /* below: alerts from the lamp check */

static void check_lamps(void) {
    for (uint32_t i = 0U; i < APP_CONFIG_MAX_LAMPS; i++) {
        s_reported[i].seen = false;
    }

    s_stream_ticks++;
    const bool stream_now = s_status_stream &&
                            ((s_stream_ticks * CAB_TICK_MS) >= CAB_STATUS_STREAM_MS);
    if (stream_now) {
        s_stream_ticks = 0U;
    }

    const uint8_t count = app_config_lamp_count();
    for (uint8_t i = 0U; i < count; i++) {
        app_config_lamp_t lamp;
        if (!app_config_get_lamp(i, &lamp)) {
            continue;
        }
        reported_lamp_t *rep = reported_for(lamp.mac);
        if (rep == NULL) {
            continue;
        }
        const bool online = cab_wireless_peer_connected(lamp.mac);
        const uint8_t feeds = heard_feeds(lamp.mac);
        const bool changed = !rep->used || (rep->online != online) || (rep->feeds != feeds);

        const bool power_lost = heard_status(lamp.mac) && (feeds == 0U);
        if (power_lost && (!rep->used || !rep->power_lost)) {
            rep->power_lost_tick = xTaskGetTickCount();
        }

        rep->used = true;
        rep->seen = true;
        (void)memcpy(rep->mac, lamp.mac, ESP_NOW_ETH_ALEN);
        rep->online = online;
        rep->feeds = feeds;
        rep->power_lost = power_lost;

        if (changed || stream_now) {
            const esp_err_t err = send_status_line(&lamp);
            if ((err == ESP_ERR_INVALID_STATE) && s_status_stream) {
                s_status_stream = false;   /* no phone: the stream stops on disconnect (app_protocol.md 6) */
            }
        }
    }

    for (uint32_t i = 0U; i < APP_CONFIG_MAX_LAMPS; i++) {
        if (s_reported[i].used && !s_reported[i].seen) {
            s_reported[i].used = false;   /* removed lamp: forget what was reported */
            icm_alerts_clear_mac(s_reported[i].mac);
        }
    }

    evaluate_alerts();
    icm_alerts_tick();
    if (icm_alerts_take_button_press() && (icm_alerts_silence_all() == 0U)) {
        ESP_LOGI(TAG, "Button: no alert sounding (phone bonding window not built yet)");
    }
}

/* ---------------------------------------------------------------------------
 * Alerts (app_protocol.md 8.2; system_plan items 11-15, 23; demo_plan.md decisions 5, 7).
 * Decides from the lamp check which alerts are active; icm_alerts keeps the list and the sound.
 * ------------------------------------------------------------------------- */

#define UNPLUGGED_WINDOW_TICKS  pdMS_TO_TICKS(2000)   /* every lamp's POWER_LOST within 2 s (item 12) */
#define SILENT_WARNING_S        (3U)                  /* LAMP_SILENT: INFO at 1 s, WARNING at 3 s (item 15) */
#define MISSING_CHECK_US        (10000000LL)          /* LAMPS_MISSING checked 10 s after power-up */

static bool s_missing_checked = false;
static char s_missing_detail[ICM_ALERTS_DETAIL_MAX_LEN + 1U] = "";

static void send_alert_line(const text_line_t *line) {
    (void)ble_send_line(line);   /* no phone connected: the app reads ALERTS when it connects */
}

/* "found/expected", e.g. "6/8" */
static void missing_detail(uint32_t found, uint32_t expected, char out[ICM_ALERTS_DETAIL_MAX_LEN + 1U]) {
    text_line_t line;
    text_line_init(&line);
    text_line_add_u32(&line, found);
    text_line_add_str(&line, "/");
    text_line_add_u32(&line, expected);
    (void)strncpy(out, &line.text[1], ICM_ALERTS_DETAIL_MAX_LEN);   /* skip the leading space */
    out[ICM_ALERTS_DETAIL_MAX_LEN] = '\0';
}

static void evaluate_alerts(void) {
    uint32_t lamps = 0U;
    uint32_t online = 0U;
    uint32_t power_lost = 0U;
    uint32_t heard = 0U;          /* online, or explained by a power-lost report */
    TickType_t pl_oldest = 0U;    /* how long ago the first / latest lamp reported POWER_LOST */
    TickType_t pl_newest = 0U;
    const TickType_t now = xTaskGetTickCount();

    for (uint32_t i = 0U; i < APP_CONFIG_MAX_LAMPS; i++) {
        const reported_lamp_t *r = &s_reported[i];
        if (!r->used) {
            continue;
        }
        lamps++;
        if (r->online) {
            online++;
        }
        if (r->power_lost) {
            const TickType_t ago = now - r->power_lost_tick;   /* unsigned: correct across tick wrap */
            if ((power_lost == 0U) || (ago > pl_oldest)) {
                pl_oldest = ago;
            }
            if ((power_lost == 0U) || (ago < pl_newest)) {
                pl_newest = ago;
            }
            power_lost++;
        }
        if (r->online || r->power_lost) {
            heard++;
        }
    }

    /* UNPLUGGED vs LAMP_POWER_LOST (item 12, decision 5): raise per lamp at once; one trailer-wide alert
     * once every lamp still heard has reported POWER_LOST within 2 s. Stays until no lamp is without power. */
    bool unplugged = false;
    if (power_lost > 0U) {
        unplugged = icm_alerts_is_active("UNPLUGGED", NULL, NULL) ||
                    ((power_lost == heard) && ((pl_oldest - pl_newest) <= UNPLUGGED_WINDOW_TICKS));
    }
    if (unplugged) {
        icm_alerts_set("UNPLUGGED", NULL, NULL, ICM_ALERT_URGENT);
        icm_alerts_clear_type("LAMP_POWER_LOST");
    } else {
        icm_alerts_clear("UNPLUGGED", NULL, NULL);
    }

    /* LINK_LOST (item 11): no lamp answering, and not explained by power loss. */
    const bool link_lost = (lamps > 0U) && (online == 0U) && (power_lost == 0U);
    if (link_lost) {
        icm_alerts_set("LINK_LOST", NULL, NULL, ICM_ALERT_URGENT);
    } else {
        icm_alerts_clear("LINK_LOST", NULL, NULL);
    }

    for (uint32_t i = 0U; i < APP_CONFIG_MAX_LAMPS; i++) {
        const reported_lamp_t *r = &s_reported[i];
        if (!r->used) {
            continue;
        }

        /* LAMP_POWER_LOST (item 12) */
        if (r->power_lost && !unplugged) {
            icm_alerts_set("LAMP_POWER_LOST", r->mac, NULL, ICM_ALERT_URGENT);
        } else {
            icm_alerts_clear("LAMP_POWER_LOST", r->mac, NULL);
        }

        /* LAMP_SILENT (item 15): not for a lamp explained by power loss or a whole-link loss. */
        if (!r->online && !r->power_lost && !unplugged && !link_lost) {
            const uint32_t age_s = cab_wireless_peer_age_s(r->mac);
            const icm_alert_level_t level = ((age_s != UINT32_MAX) && (age_s < SILENT_WARNING_S))
                                                ? ICM_ALERT_INFO : ICM_ALERT_WARNING;
            icm_alerts_set("LAMP_SILENT", r->mac, NULL, level);
        } else {
            icm_alerts_clear("LAMP_SILENT", r->mac, NULL);
        }

        /* FEED_LOST (item 13): one feed missing on a lamp that's reporting. Detail = the missing feed. */
        const bool reporting = r->online && heard_status(r->mac);
        if (reporting && (r->feeds == (uint8_t)COMM_FEED_A)) {
            icm_alerts_set("FEED_LOST", r->mac, "B", ICM_ALERT_WARNING);
        } else {
            icm_alerts_clear("FEED_LOST", r->mac, "B");
        }
        if (reporting && (r->feeds == (uint8_t)COMM_FEED_B)) {
            icm_alerts_set("FEED_LOST", r->mac, "A", ICM_ALERT_WARNING);
        } else {
            icm_alerts_clear("FEED_LOST", r->mac, "A");
        }

        /* VERSION_MISMATCH (item 23, decision 7) */
        if (cab_wireless_peer_version_mismatch(r->mac)) {
            icm_alerts_set("VERSION_MISMATCH", r->mac, NULL, ICM_ALERT_CRITICAL);
        } else {
            icm_alerts_clear("VERSION_MISMATCH", r->mac, NULL);
        }
    }

    /* LAMPS_MISSING (item 15): checked 10 s after power-up; clears once every lamp has checked in. */
    const bool missing_active = (s_missing_detail[0] != '\0');
    if (!s_missing_checked && (esp_timer_get_time() >= MISSING_CHECK_US)) {
        s_missing_checked = true;
        if (heard < lamps) {
            missing_detail(heard, lamps, s_missing_detail);
            icm_alerts_set("LAMPS_MISSING", NULL, s_missing_detail, ICM_ALERT_WARNING);
        }
    } else if (missing_active) {
        if (heard >= lamps) {
            icm_alerts_clear("LAMPS_MISSING", NULL, s_missing_detail);
            s_missing_detail[0] = '\0';
        } else {
            char detail[ICM_ALERTS_DETAIL_MAX_LEN + 1U];
            missing_detail(heard, lamps, detail);
            if (strcmp(detail, s_missing_detail) != 0) {   /* the count changed: new identity */
                icm_alerts_clear("LAMPS_MISSING", NULL, s_missing_detail);
                (void)strcpy(s_missing_detail, detail);
                icm_alerts_set("LAMPS_MISSING", NULL, s_missing_detail, ICM_ALERT_WARNING);
            }
        }
    } else {
        /* not checked yet, or nothing missing */
    }
}

/* SILENCE <TYPE> <MAC|-> <DETAIL|-> (app_protocol.md 6, Alerts) */
static void silence_alert(const cab_ble_msg_t *msg) {
    if (msg->arg_count != 3U) {
        ble_reply_err("SILENCE", "BAD_FORMAT");
        return;
    }
    uint8_t mac[ESP_NOW_ETH_ALEN];
    const uint8_t *mac_ptr = NULL;
    if (strcmp(msg->args[1], "-") != 0) {
        if (!parse_mac_str(msg->args[1], mac)) {
            ble_reply_err("SILENCE", "BAD_FORMAT");
            return;
        }
        mac_ptr = mac;
    }
    if (!icm_alerts_is_active(msg->args[0], mac_ptr, msg->args[2])) {
        ble_reply_err("SILENCE", "NOT_FOUND");
        return;
    }
    reply_text("OK SILENCE");
    (void)icm_alerts_silence(msg->args[0], mac_ptr, msg->args[2]);   /* then the SILENCED event */
}
#endif /* ROLE_ICM */

// from App over BLE
// Called by the command worker task (cab_cmd_task), one command at a time; queue_ble_cmd() feeds it.
static void on_ble_cmd_recv(const char *cmd, uint16_t len) {
    cab_ble_msg_t msg;
    if (!parse_ble_ascii_msg(cmd, len, &msg)) {
        ESP_LOGW(TAG, "Ignored invalid or empty BLE ASCII message");
        return;
    }

    ESP_LOGI(TAG, "BLE msg keyword=\"%s\" arg_count=%u raw_args=\"%s\"",
             msg.keyword,
             (unsigned int)msg.arg_count,
             msg.raw_args);

    const cab_ble_cmd_id_t cmd_id = lookup_ble_cmd(msg.keyword);

    switch (cmd_id) {
        case CAB_BLE_CMD_VERSION: {
#if defined(ROLE_ICM)
            reply_version(&msg);
#endif
            break;
        }

        case CAB_BLE_CMD_TIME: {
#if defined(ROLE_ICM)
            reply_time(&msg);
#endif
            break;
        }

        case CAB_BLE_CMD_NAME: {
            
            break;
        }

        case CAB_BLE_CMD_LIST: {
#if defined(ROLE_ICM)
            reply_list(&msg);
#endif
            break;
        }

        case CAB_BLE_CMD_REMOVE: {
#if defined(ROLE_ICM)
            if ((msg.arg_count == 1U) && (strcmp(msg.args[0], "ALL") == 0)) {
                // remove all
                remove_all_lamps();
            } else {
                // remove target mac
                remove_one_lamp(&msg);
            }
#endif
            break;
        }

        case CAB_BLE_CMD_LABEL: {
#if defined(ROLE_ICM)
            label_lamp(&msg);
#endif
            break;
        }

        case CAB_BLE_CMD_FLASH: {
#if defined(ROLE_ICM)
            if ((msg.arg_count == 1U) && (strcmp(msg.args[0], "STOP") == 0)) {
                stop_flash();
                reply_text("OK FLASH STOP");
            } else { 
                flash_lamp(&msg);
            }
#endif
            break;
        }

        case CAB_BLE_CMD_PAIR: {
#if defined(ROLE_ICM)
            if ((msg.arg_count == 1U) && (strcmp(msg.args[0], "START") == 0)) {
                // start the pairing process
                if (cab_wireless_start_pairing(CAB_PAIR_TIMEOUT_MS) == ESP_OK) {
                    reply_text("OK PAIR");
                } else {
                    ble_reply_err("PAIR", "NOT_NOW");   /* already pairing */
                }
            } else if ((msg.arg_count == 1U) && (strcmp(msg.args[0], "CANCEL") == 0)) {
                // cancel pairing process
                if (s_is_pairing) {
                    end_pairing();   /* only the lamp in progress is dropped: saved lamps stay */
                    reply_text("OK CANCEL");
                } else {
                    ble_reply_err("PAIR CANCEL", "NOT_NOW");
                }
            } else {
                // invalid
                ble_reply_err("PAIR", "BAD_FORMAT");
            }
#endif
            break;
        }

        case CAB_BLE_CMD_DONE: {
            // end pairing
#if defined(ROLE_ICM)
            if (msg.arg_count != 0U) {
                ble_reply_err("DONE", "BAD_FORMAT");
            } else if (!s_is_pairing) {
                ble_reply_err("DONE", "NOT_NOW");
            } else {
                end_pairing();
                reply_text("OK DONE");
            }
#endif
            break;
        }

        case CAB_BLE_CMD_ALERTS: {
            // send all alerts
#if defined(ROLE_ICM)
            reply_alerts(&msg);
#endif
            break;
        }

        case CAB_BLE_CMD_SILENCE: {
            // silence an alert
#if defined(ROLE_ICM)
            silence_alert(&msg);
#endif
            break;
        }

        case CAB_BLE_CMD_STATUS: {
            if ((msg.arg_count == 1U) && (strcmp(msg.args[0], "ON") == 0)) {
                // start polling one line of status from OTMs
#if defined(ROLE_ICM)
                s_status_stream = true;
                s_stream_ticks = 0U;
                reply_text("OK STATUS");
#endif
            } else if ((msg.arg_count == 1U) && (strcmp(msg.args[0], "OFF") == 0)) {
                // stop polling status
#if defined(ROLE_ICM)
                s_status_stream = false;
                reply_text("OK STATUS");
#endif
            } else if (msg.arg_count == 0U) {
                // polling status of all OTMs
#if defined(ROLE_ICM)
                reply_status();
#endif
            } else {
                // invalid
                ble_reply_err("STATUS", "BAD_FORMAT");
            }
            break;
        }

        case CAB_BLE_CMD_LOG: {
            if ((msg.arg_count == 1U) && (strcmp(msg.args[0], "CANCEL") == 0)) {
                // cancel log
            } else {
                // pull log from records
            }
            break;
        }

        case CAB_BLE_CMD_UPDATE: {
            /* TODO: Handle UPDATE <START|STATUS|FINISH|INSTALL|RETRY|CANCEL> ... */
            break;
        }

        case CAB_BLE_CMD_UNKNOWN: {
            ble_reply_err(msg.keyword, "UNKNOWN");
            break;
        }

        default: {
            ESP_LOGW(TAG, "Unknown BLE command: %s", msg.keyword);
            break;
        }
    }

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

/* ---------------------------------------------------------------------------
 * BLE command worker (queue + task, all static: no heap)
 * ------------------------------------------------------------------------- */

typedef struct {
    uint8_t  kind;                             /* CAB_ITEM_* */
    char     text[CAB_BLE_CMD_MAX_LEN + 1U];   /* NUL-terminated */
    uint16_t len;
} cab_cmd_item_t;

static QueueHandle_t s_cmd_queue = NULL;
static StaticQueue_t s_cmd_queue_buffer;
static uint8_t       s_cmd_queue_storage[CAB_CMD_QUEUE_LEN * sizeof(cab_cmd_item_t)];
static StaticTask_t  s_cmd_task_buffer;
static StackType_t   s_cmd_task_stack[CAB_CMD_TASK_STACK_BYTES];

// Registered with icm_ble. Runs on the NimBLE host task: copy the command and return at once;
// cab_cmd_task then passes it to on_ble_cmd_recv().
static void queue_ble_cmd(const char *cmd, uint16_t len) {
    if ((cmd == NULL) || (len == 0U) || (len > CAB_BLE_CMD_MAX_LEN) || (s_cmd_queue == NULL)) {
        ESP_LOGW(TAG, "Ignored empty or over-long BLE command");
        return;
    }

    cab_cmd_item_t item;
    item.kind = CAB_ITEM_COMMAND;
    (void)memcpy(item.text, cmd, (size_t)len);
    item.text[len] = '\0';
    item.len = len;

    if (xQueueSend(s_cmd_queue, &item, 0U) != pdTRUE) {
        // The app waits for each reply, so this means it sent without waiting.
        ESP_LOGW(TAG, "BLE command queue full, dropped: %s", item.text);
    }
}

// From any task (Wi-Fi, esp_timer): never waits.
static void post_to_worker(uint8_t kind, const char *text) {
    if (s_cmd_queue == NULL) {
        return;
    }
    cab_cmd_item_t item;
    (void)memset(&item, 0, sizeof(item));
    item.kind = kind;
    if (text != NULL) {
        const size_t len = strnlen(text, CAB_BLE_CMD_MAX_LEN);
        (void)memcpy(item.text, text, len);
        item.text[len] = '\0';
        item.len = (uint16_t)len;
    }
    if (xQueueSend(s_cmd_queue, &item, 0U) != pdTRUE) {
        ESP_LOGW(TAG, "Worker queue full, dropped item %u", (unsigned int)kind);
    }
}

#if defined(ROLE_ICM) && !defined(UNIT_TEST)
static esp_timer_handle_t s_tick_timer = NULL;
static volatile bool s_tick_pending = false;   /* at most one tick waiting in the queue */

static void tick_timer_cb(void *arg) {
    (void)arg;
    if (!s_tick_pending) {
        s_tick_pending = true;
        post_to_worker(CAB_ITEM_TICK, NULL);
    }
}
#endif

static void cab_cmd_task(void *arg) {
    (void)arg;
    cab_cmd_item_t item;

    for (;;) {
        if (xQueueReceive(s_cmd_queue, &item, portMAX_DELAY) == pdTRUE) {
            switch (item.kind) {
                case CAB_ITEM_COMMAND:
                    on_ble_cmd_recv(item.text, item.len);
                    break;
                case CAB_ITEM_EVENT: {
                    text_line_t line;
                    text_line_init(&line);
                    text_line_add_str(&line, item.text);
                    (void)ble_send_line(&line);   /* no phone connected: nothing to do */
                    break;
                }
                case CAB_ITEM_PAIR_TIMEOUT:
#if defined(ROLE_ICM)
                    pairing_timed_out();
#endif
                    break;
                case CAB_ITEM_TICK:
#if defined(ROLE_ICM) && !defined(UNIT_TEST)
                    s_tick_pending = false;
                    check_lamps();
#endif
                    break;
                default:
                    ESP_LOGW(TAG, "Unknown worker item %u", (unsigned int)item.kind);
                    break;
            }
        }
    }
}

esp_err_t cab_wireless_init(void) {
    (void)memset(s_peers, 0, sizeof(s_peers));
    s_peer_count = 0U;

    if (s_peers_lock == NULL) {
        s_peers_lock = xSemaphoreCreateMutexStatic(&s_peers_lock_buffer);
        if (s_peers_lock == NULL) {
            ESP_LOGE(TAG, "Peer lock create failed");
            return ESP_ERR_NO_MEM;
        }
    }

    if (s_cmd_queue == NULL) {
        s_cmd_queue = xQueueCreateStatic(CAB_CMD_QUEUE_LEN, sizeof(cab_cmd_item_t),
                                         s_cmd_queue_storage, &s_cmd_queue_buffer);
        if (s_cmd_queue == NULL) {
            ESP_LOGE(TAG, "BLE command queue create failed");
            return ESP_ERR_NO_MEM;
        }
        const TaskHandle_t task = xTaskCreateStatic(cab_cmd_task, "cab_cmd", CAB_CMD_TASK_STACK_BYTES,
                                                    NULL, CAB_CMD_TASK_PRIORITY, s_cmd_task_stack,
                                                    &s_cmd_task_buffer);
        if (task == NULL) {
            ESP_LOGE(TAG, "BLE command task create failed");
            return ESP_ERR_NO_MEM;
        }
    }

#if defined(ROLE_ICM)
    {
        const esp_err_t alerts_err = icm_alerts_init(send_alert_line);
        if (alerts_err != ESP_OK) {
            return alerts_err;
        }
    }
#endif

#if defined(ROLE_ICM) && !defined(UNIT_TEST)
    // Test builds run the lamp check on demand (cab_wireless_test_tick), so replies don't mix.
    if (s_tick_timer == NULL) {
        const esp_timer_create_args_t tick_args = {
            .callback = tick_timer_cb,
            .arg = NULL,
            .dispatch_method = ESP_TIMER_TASK,
            .name = "cab_tick",
            .skip_unhandled_events = true,
        };
        esp_err_t tick_err = esp_timer_create(&tick_args, &s_tick_timer);
        if (tick_err == ESP_OK) {
            tick_err = esp_timer_start_periodic(s_tick_timer, (uint64_t)CAB_TICK_MS * 1000ULL);
        }
        if (tick_err != ESP_OK) {
            ESP_LOGE(TAG, "Lamp check timer failed: %s", esp_err_to_name(tick_err));
            return tick_err;
        }
    }
#endif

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

    ret = icm_ble_register_cmd_cb(queue_ble_cmd);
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

    esp_err_t ret = ESP_OK;
    bool added = false;
    uint8_t total = 0U;

    peers_lock();
    bool known = false;
    for (uint8_t i = 0U; i < s_peer_count; i++) {
        if (memcmp(s_peers[i].mac, peer_mac, ESP_NOW_ETH_ALEN) == 0) {
            known = true;
            break;
        }
    }

    if (!known) {
        if (s_peer_count >= CAB_MAX_PEERS) {
            ESP_LOGE(TAG, "Max peers reached (%u)", CAB_MAX_PEERS);
            ret = ESP_ERR_NO_MEM;
        } else {
            esp_now_peer_info_t peer_info;
            (void)memset(&peer_info, 0, sizeof(peer_info));
            (void)memcpy(peer_info.peer_addr, peer_mac, ESP_NOW_ETH_ALEN);
            peer_info.channel = CAB_WIRELESS_WIFI_CHANNEL;
            peer_info.ifidx = WIFI_IF_STA;
            peer_info.encrypt = false;

            ret = esp_now_add_peer(&peer_info);
            if ((ret != ESP_OK) && (ret != ESP_ERR_ESPNOW_EXIST)) {
                ESP_LOGE(TAG, "esp_now_add_peer failed: %s", esp_err_to_name(ret));
            } else {
                ret = ESP_OK;
                /* The slot may still hold a removed peer's status, firmware version and flags. */
                (void)memset(&s_peers[s_peer_count], 0, sizeof(s_peers[s_peer_count]));
                (void)memcpy(s_peers[s_peer_count].mac, peer_mac, ESP_NOW_ETH_ALEN);
                s_peers[s_peer_count].is_paired = true;
                s_peers[s_peer_count].is_connected = true;
                s_peers[s_peer_count].last_seen_tick = xTaskGetTickCount();
                s_peer_count++;
                added = true;
                total = s_peer_count;
            }
        }
    }
    peers_unlock();

    if (added) {
        ESP_LOGI(TAG, "Peer added: %02X:%02X:%02X:%02X:%02X:%02X (total: %u)",
                 peer_mac[0], peer_mac[1], peer_mac[2], peer_mac[3], peer_mac[4], peer_mac[5], total);
    }
    return ret;
}

esp_err_t cab_wireless_remove_peer(const uint8_t *peer_mac)
{
    if (peer_mac == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    esp_err_t result = ESP_ERR_NOT_FOUND;

    peers_lock();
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
            result = ESP_OK;
            break;
        }
    }
    peers_unlock();

    if (result == ESP_OK) {
        ESP_LOGI(TAG, "Peer removed: %02X:%02X:%02X:%02X:%02X:%02X",
                 peer_mac[0], peer_mac[1], peer_mac[2], peer_mac[3], peer_mac[4], peer_mac[5]);
    }
    return result;
}

uint8_t cab_wireless_peer_count(void) {
    peers_lock();
    const uint8_t count = s_peer_count;
    peers_unlock();
    return count;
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

    // Copy the MACs under the lock, send outside it: the send callback (Wi-Fi task) takes the lock too.
    uint8_t macs[CAB_MAX_PEERS][ESP_NOW_ETH_ALEN];
    peers_lock();
    const uint8_t count = s_peer_count;
    for (uint8_t i = 0U; i < count; i++) {
        (void)memcpy(macs[i], s_peers[i].mac, ESP_NOW_ETH_ALEN);
    }
    peers_unlock();

    esp_err_t overall_err = ESP_OK;
    for (uint8_t i = 0U; i < count; i++) {
        esp_err_t err = cab_wireless_send_to(macs[i], msg_type, payload);
        if (err != ESP_OK) {
            overall_err = err;
        }
    }
    return overall_err;
}

/* Caller holds s_peers_lock. Online = heard (a packet or an ack) within CAB_PEER_TIMEOUT_TICKS. A single
 * failed send (is_connected false) doesn't count: one lost packet must not flip a lamp offline. */
static bool peer_connected_locked(uint8_t index, TickType_t now) {
    return ((now - s_peers[index].last_seen_tick) <= CAB_PEER_TIMEOUT_TICKS);
}

bool cab_wireless_peer_connected(const uint8_t *peer_mac) {
    if (peer_mac == NULL) {
        return false;
    }
    bool connected = false;
    const TickType_t now = xTaskGetTickCount();
    peers_lock();
    for (uint8_t i = 0U; i < s_peer_count; i++) {
        if (memcmp(s_peers[i].mac, peer_mac, ESP_NOW_ETH_ALEN) == 0) {
            connected = peer_connected_locked(i, now);
            break;
        }
    }
    peers_unlock();
    return connected;
}

bool cab_wireless_all_connected(void) {
    const TickType_t now = xTaskGetTickCount();
    peers_lock();
    bool all = (s_peer_count > 0U);
    for (uint8_t i = 0U; all && (i < s_peer_count); i++) {
        all = peer_connected_locked(i, now);
    }
    peers_unlock();
    return all;
}

bool cab_wireless_get_peer_status(const uint8_t *peer_mac, trailer_status_t *out_status) {
    if ((peer_mac == NULL) || (out_status == NULL)) {
        return false;
    }
    bool found = false;
    peers_lock();
    for (uint8_t i = 0U; i < s_peer_count; i++) {
        if (memcmp(s_peers[i].mac, peer_mac, ESP_NOW_ETH_ALEN) == 0) {
            (void)memcpy(out_status, &s_peers[i].last_status, sizeof(trailer_status_t));
            found = true;
            break;
        }
    }
    peers_unlock();
    return found;
}


uint32_t cab_wireless_peer_age_s(const uint8_t *peer_mac) {
    if (peer_mac == NULL) {
        return UINT32_MAX;
    }
    uint32_t age_s = UINT32_MAX;
    const TickType_t now = xTaskGetTickCount();
    peers_lock();
    for (uint8_t i = 0U; i < s_peer_count; i++) {
        if (memcmp(s_peers[i].mac, peer_mac, ESP_NOW_ETH_ALEN) == 0) {
            const TickType_t elapsed = now - s_peers[i].last_seen_tick;
            age_s = (uint32_t)(((uint64_t)elapsed * (uint64_t)portTICK_PERIOD_MS) / 1000U);
            break;
        }
    }
    peers_unlock();
    return age_s;
}

#ifdef UNIT_TEST
void cab_wireless_test_command(const char *cmd) {
    if (cmd != NULL) {
        on_ble_cmd_recv(cmd, (uint16_t)strlen(cmd));
    }
}
#endif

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

void cab_wireless_test_receive(const uint8_t *src_mac, uint8_t msg_type, const trailer_payload_t *payload,
                               int8_t rssi) {
    test_receive(src_mac, msg_type, payload, rssi);
}
#endif

#if defined(UNIT_TEST) && defined(ROLE_ICM)
void cab_wireless_test_tick(void) {
    check_lamps();
}
#endif

bool cab_wireless_peer_version_mismatch(const uint8_t *peer_mac) {
    if (peer_mac == NULL) {
        return false;
    }
    bool mismatch = false;
    peers_lock();
    for (uint8_t i = 0U; i < s_peer_count; i++) {
        if (memcmp(s_peers[i].mac, peer_mac, ESP_NOW_ETH_ALEN) == 0) {
            mismatch = s_peers[i].version_mismatch;
            break;
        }
    }
    peers_unlock();
    return mismatch;
}
