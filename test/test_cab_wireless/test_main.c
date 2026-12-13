/*
 * On-board tests for cab_wireless (ICM): the app's connect-sequence replies, the peer list and its
 * lock. No wiring needed.
 *
 *   pio test -e icm_test -f test_cab_wireless
 *
 * WARNING: erases everything app_config has saved on the board (lamps, name, trip). Use a bench
 * board, not a paired unit.
 *
 * Bluetooth is off in test builds, so replies are captured by icm_ble's test hook instead of being
 * sent; cab_wireless_test_command() runs a command the way the command worker does.
 * Expected replies: docs/app_protocol.md sections 6-8.
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <unity.h>

#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs_flash.h"

#include "app_config.h"
#include "cab_wireless.h"
#include "firmware_version.h"
#include "icm_ble.h"
#include "text_line.h"

#if !defined(ROLE_ICM)
#error "test_cab_wireless needs ROLE_ICM (pio test -e icm_test)"
#endif

static const uint8_t s_mac_left[APP_CONFIG_MAC_LEN]  = { 0x24U, 0x0AU, 0xC4U, 0x00U, 0x00U, 0x01U };
static const uint8_t s_mac_right[APP_CONFIG_MAC_LEN] = { 0x24U, 0x0AU, 0xC4U, 0x00U, 0x00U, 0x02U };

static esp_err_t s_nvs_init_result = ESP_FAIL;   /* set in app_main, checked by the first test */

void setUp(void)
{
    icm_ble_test_clear_events();
}

void tearDown(void) {}

/* ---------------------------------------------------------------------------
 * Helpers
 * ------------------------------------------------------------------------- */

/* Run a command and check that exactly these reply lines came back, in order. */
static void expect_replies(const char *cmd, uint32_t count, const char *const *lines)
{
    icm_ble_test_clear_events();
    cab_wireless_test_command(cmd);
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(count, icm_ble_test_event_count(), cmd);
    for (uint32_t i = 0U; i < count; i++) {
        TEST_ASSERT_EQUAL_STRING_MESSAGE(lines[i], icm_ble_test_event(i), cmd);
    }
}

static void expect_reply(const char *cmd, const char *line)
{
    expect_replies(cmd, 1U, &line);
}

static void mac_text(const uint8_t mac[APP_CONFIG_MAC_LEN], char out[18])
{
    text_line_t line;
    text_line_init(&line);
    text_line_add_mac(&line, mac);
    (void)strcpy(out, &line.text[1]);   /* skip the leading space */
}

static void add_lamp(const uint8_t mac[APP_CONFIG_MAC_LEN], trailer_signal_mask_t signals, const char *label)
{
    app_config_lamp_t lamp;
    (void)memset(&lamp, 0, sizeof(lamp));
    (void)memcpy(lamp.mac, mac, APP_CONFIG_MAC_LEN);
    lamp.signals = signals;
    (void)strncpy(lamp.label, label, APP_CONFIG_LABEL_MAX_LEN);
    TEST_ASSERT_EQUAL(ESP_OK, app_config_add_lamp(&lamp));
}

/* ---------------------------------------------------------------------------
 * Setup (must run first)
 * ------------------------------------------------------------------------- */

static void test_setup_fresh_board_and_radio(void)
{
    TEST_ASSERT_EQUAL(ESP_OK, s_nvs_init_result);
    TEST_ASSERT_EQUAL(ESP_OK, app_config_test_erase_all());
    TEST_ASSERT_EQUAL(ESP_OK, cab_wireless_init());
    TEST_ASSERT_EQUAL_UINT8(0U, cab_wireless_peer_count());
}

/* ---------------------------------------------------------------------------
 * Connect sequence (app_protocol.md 7)
 * ------------------------------------------------------------------------- */

static void test_version(void)
{
    uint8_t serial[APP_CONFIG_MAC_LEN];
    TEST_ASSERT_EQUAL(ESP_OK, app_config_get_serial(serial));
    char serial_text[18];
    mac_text(serial, serial_text);

    char expected[64];
    (void)strcpy(expected, "VERSION ");
    (void)strcat(expected, FIRMWARE_VERSION);
    (void)strcat(expected, " 1 ");
    (void)strcat(expected, serial_text);
    expect_reply("VERSION", expected);

    expect_reply("VERSION 2", "ERR VERSION BAD_FORMAT");
}

static void test_time(void)
{
    uint32_t trip = 0U;
    TEST_ASSERT_EQUAL(ESP_OK, app_config_start_trip(&trip));
    TEST_ASSERT_EQUAL_UINT32(1U, trip);   /* first trip after the erase */

    icm_ble_test_clear_events();
    cab_wireless_test_command("TIME 1765600000");
    TEST_ASSERT_EQUAL_UINT32(1U, icm_ble_test_event_count());
    const char *reply = icm_ble_test_event(0U);
    TEST_ASSERT_EQUAL_STRING_LEN("OK TIME 1 ", reply, 10U);
    /* uptime: a whole number of seconds */
    const char *uptime = &reply[10];
    TEST_ASSERT_TRUE(strlen(uptime) > 0U);
    for (const char *c = uptime; *c != '\0'; c++) {
        TEST_ASSERT_TRUE((*c >= '0') && (*c <= '9'));
    }

    expect_reply("TIME", "ERR TIME BAD_FORMAT");
    expect_reply("TIME abc", "ERR TIME BAD_FORMAT");
    expect_reply("TIME -5", "ERR TIME BAD_FORMAT");
    expect_reply("TIME 12345678901", "ERR TIME BAD_FORMAT");   /* 11 digits */
    expect_reply("TIME 1 2", "ERR TIME BAD_FORMAT");
}

static void test_list_empty(void)
{
    expect_reply("LIST", "LIST 0");
    expect_reply("LIST ALL", "ERR LIST BAD_FORMAT");
}

static void test_alerts_none_yet(void)
{
    expect_reply("ALERTS", "ALERTS 0");
    expect_reply("ALERTS X", "ERR ALERTS BAD_FORMAT");
}

static void test_status_empty(void)
{
    expect_reply("STATUS", "STATUS 0");
    expect_reply("STATUS A B", "ERR STATUS BAD_FORMAT");
}

static void test_list_and_status_with_lamps(void)
{
    add_lamp(s_mac_left, TRAILER_SIGNAL_RUN | TRAILER_SIGNAL_LEFT, "left tail light");
    add_lamp(s_mac_right, TRAILER_SIGNAL_RIGHT, "right turn");

    /* Left is an ESP-NOW peer (just added, so counted as answering); right isn't. */
    TEST_ASSERT_EQUAL(ESP_OK, cab_wireless_add_peer(s_mac_left));

    char left[18];
    char right[18];
    mac_text(s_mac_left, left);
    mac_text(s_mac_right, right);

    char paired_left[96];
    char paired_right[96];
    (void)strcpy(paired_left, "PAIRED ");
    (void)strcat(paired_left, left);
    (void)strcat(paired_left, " RUN,LEFT ONLINE left tail light");
    (void)strcpy(paired_right, "PAIRED ");
    (void)strcat(paired_right, right);
    (void)strcat(paired_right, " RIGHT OFFLINE right turn");
    const char *const list_lines[] = { "LIST 2", paired_left, paired_right };
    expect_replies("LIST", 3U, list_lines);

    /* No status packets yet: RSSI, feeds, faults and firmware are "-", cap 0, age 0 s. */
    char status_left[96];
    char status_right[96];
    (void)strcpy(status_left, "STATUS ");
    (void)strcat(status_left, left);
    (void)strcat(status_left, " ONLINE - - - 0 - 0");
    (void)strcpy(status_right, "STATUS ");
    (void)strcat(status_right, right);
    (void)strcat(status_right, " OFFLINE - - - 0 - 0");
    const char *const status_lines[] = { "STATUS 2", status_left, status_right };
    expect_replies("STATUS", 3U, status_lines);

    TEST_ASSERT_EQUAL(ESP_OK, cab_wireless_remove_peer(s_mac_left));
    TEST_ASSERT_EQUAL(ESP_OK, app_config_remove_all_lamps());
}

static void test_unknown_and_messy_commands(void)
{
    expect_reply("HELLO", "ERR HELLO UNKNOWN");
    expect_reply("version", "ERR version UNKNOWN");      /* keywords are uppercase */
    expect_reply("  LIST  ", "LIST 0");                   /* extra spaces trimmed */
    expect_reply("LIST\r\n", "LIST 0");                   /* line endings from a generic BLE app */

    icm_ble_test_clear_events();
    cab_wireless_test_command("");                         /* empty: ignored, no reply */
    TEST_ASSERT_EQUAL_UINT32(0U, icm_ble_test_event_count());
}

/* ---------------------------------------------------------------------------
 * Peer list
 * ------------------------------------------------------------------------- */

static void make_mac(uint8_t index, uint8_t out[APP_CONFIG_MAC_LEN])
{
    out[0] = 0x24U;
    out[1] = 0x0AU;
    out[2] = 0xC4U;
    out[3] = 0xEEU;
    out[4] = 0x00U;
    out[5] = index;
}

static void test_peers_add_remove(void)
{
    uint8_t mac[APP_CONFIG_MAC_LEN];
    make_mac(1U, mac);

    TEST_ASSERT_EQUAL(ESP_OK, cab_wireless_add_peer(mac));
    TEST_ASSERT_EQUAL(ESP_OK, cab_wireless_add_peer(mac));         /* again: no duplicate */
    TEST_ASSERT_EQUAL_UINT8(1U, cab_wireless_peer_count());
    TEST_ASSERT_TRUE(cab_wireless_peer_connected(mac));             /* new peers count as answering */
    TEST_ASSERT_TRUE(cab_wireless_all_connected());
    TEST_ASSERT_LESS_OR_EQUAL_UINT32(1U, cab_wireless_peer_age_s(mac));

    trailer_status_t status;
    TEST_ASSERT_TRUE(cab_wireless_get_peer_status(mac, &status));

    TEST_ASSERT_EQUAL(ESP_OK, cab_wireless_remove_peer(mac));
    TEST_ASSERT_EQUAL(ESP_ERR_NOT_FOUND, cab_wireless_remove_peer(mac));
    TEST_ASSERT_EQUAL_UINT8(0U, cab_wireless_peer_count());
    TEST_ASSERT_FALSE(cab_wireless_peer_connected(mac));
    TEST_ASSERT_FALSE(cab_wireless_all_connected());                /* none = not all connected */
    TEST_ASSERT_EQUAL_UINT32(UINT32_MAX, cab_wireless_peer_age_s(mac));
    TEST_ASSERT_FALSE(cab_wireless_get_peer_status(mac, &status));

    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, cab_wireless_add_peer(NULL));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, cab_wireless_remove_peer(NULL));
}

static void test_peers_limit_20(void)
{
    uint8_t mac[APP_CONFIG_MAC_LEN];
    for (uint8_t i = 0U; i < 20U; i++) {
        make_mac(i, mac);
        TEST_ASSERT_EQUAL(ESP_OK, cab_wireless_add_peer(mac));
    }
    TEST_ASSERT_EQUAL_UINT8(20U, cab_wireless_peer_count());
    make_mac(20U, mac);
    TEST_ASSERT_EQUAL(ESP_ERR_NO_MEM, cab_wireless_add_peer(mac));

    /* Removing from the middle keeps the rest. */
    make_mac(10U, mac);
    TEST_ASSERT_EQUAL(ESP_OK, cab_wireless_remove_peer(mac));
    TEST_ASSERT_EQUAL_UINT8(19U, cab_wireless_peer_count());
    make_mac(19U, mac);
    TEST_ASSERT_TRUE(cab_wireless_peer_connected(mac));

    for (uint8_t i = 0U; i < 20U; i++) {
        make_mac(i, mac);
        (void)cab_wireless_remove_peer(mac);   /* 10 is already gone */
    }
    TEST_ASSERT_EQUAL_UINT8(0U, cab_wireless_peer_count());
}

/*
 * The lock: one task adds and removes peers while another reads the list and sends to it, the way
 * REMOVE/LABEL (command worker) and the light sender will. Without the lock this corrupts the list
 * or reads past its end; with it, the list must end consistent and nothing may crash.
 */
#define STRESS_MS           (3000U)
#define STRESS_MAC_COUNT    (8U)

static volatile bool     s_stress_run = false;
static volatile uint32_t s_writer_loops = 0U;
static volatile uint32_t s_reader_loops = 0U;
static volatile bool     s_reader_saw_bad_count = false;

static void stress_writer(void *arg)
{
    (void)arg;
    uint8_t mac[APP_CONFIG_MAC_LEN];
    uint32_t i = 0U;
    while (s_stress_run) {
        make_mac((uint8_t)(i % STRESS_MAC_COUNT), mac);
        (void)cab_wireless_add_peer(mac);
        make_mac((uint8_t)((i + 3U) % STRESS_MAC_COUNT), mac);
        (void)cab_wireless_remove_peer(mac);
        i++;
        s_writer_loops = i;
        if ((i % 16U) == 0U) {
            vTaskDelay(1);   /* let the idle task run (task watchdog) */
        }
    }
    vTaskDelete(NULL);
}

static void stress_reader(void *arg)
{
    (void)arg;
    uint8_t mac[APP_CONFIG_MAC_LEN];
    trailer_payload_t payload;
    (void)memset(&payload, 0, sizeof(payload));
    trailer_status_t status;
    uint32_t i = 0U;
    while (s_stress_run) {
        if (cab_wireless_peer_count() > STRESS_MAC_COUNT) {
            s_reader_saw_bad_count = true;
        }
        make_mac((uint8_t)(i % STRESS_MAC_COUNT), mac);
        (void)cab_wireless_peer_connected(mac);
        (void)cab_wireless_get_peer_status(mac, &status);
        (void)cab_wireless_peer_age_s(mac);
        (void)cab_wireless_all_connected();
        (void)cab_wireless_send(COMM_MSG_LIGHT_DATA, &payload);   /* errors are fine, crashes aren't */
        i++;
        s_reader_loops = i;
        vTaskDelay(1);
    }
    vTaskDelete(NULL);
}

static void test_peers_lock_under_load(void)
{
    s_stress_run = true;
    s_writer_loops = 0U;
    s_reader_loops = 0U;
    s_reader_saw_bad_count = false;

    /* Pinned to different cores, so they really run at the same time. */
    TEST_ASSERT_EQUAL(pdPASS, xTaskCreatePinnedToCore(stress_writer, "stress_w", 4096, NULL, 5, NULL, 0));
    TEST_ASSERT_EQUAL(pdPASS, xTaskCreatePinnedToCore(stress_reader, "stress_r", 4096, NULL, 5, NULL, 1));
    vTaskDelay(pdMS_TO_TICKS(STRESS_MS));
    s_stress_run = false;
    vTaskDelay(pdMS_TO_TICKS(100));   /* let both tasks finish their loop and delete themselves */

    TEST_ASSERT_GREATER_THAN_UINT32(100U, s_writer_loops);
    TEST_ASSERT_GREATER_THAN_UINT32(100U, s_reader_loops);
    TEST_ASSERT_FALSE(s_reader_saw_bad_count);
    TEST_ASSERT_LESS_OR_EQUAL_UINT8(STRESS_MAC_COUNT, cab_wireless_peer_count());

    /* Every peer still listed must be one of the stress MACs, and removable exactly once. */
    uint8_t mac[APP_CONFIG_MAC_LEN];
    uint8_t removed = 0U;
    const uint8_t before = cab_wireless_peer_count();
    for (uint8_t i = 0U; i < STRESS_MAC_COUNT; i++) {
        make_mac(i, mac);
        if (cab_wireless_remove_peer(mac) == ESP_OK) {
            removed++;
        }
    }
    TEST_ASSERT_EQUAL_UINT8(before, removed);
    TEST_ASSERT_EQUAL_UINT8(0U, cab_wireless_peer_count());
}

/* ---------------------------------------------------------------------------
 * Runner
 * ------------------------------------------------------------------------- */

void app_main(void)
{
    vTaskDelay(pdMS_TO_TICKS(2000));   /* give the serial monitor time to connect */

    s_nvs_init_result = nvs_flash_init();
    if ((s_nvs_init_result == ESP_ERR_NVS_NO_FREE_PAGES) ||
        (s_nvs_init_result == ESP_ERR_NVS_NEW_VERSION_FOUND)) {
        (void)nvs_flash_erase();
        s_nvs_init_result = nvs_flash_init();
    }

    UNITY_BEGIN();
    RUN_TEST(test_setup_fresh_board_and_radio);   /* must stay first */

    RUN_TEST(test_version);
    RUN_TEST(test_time);
    RUN_TEST(test_list_empty);
    RUN_TEST(test_alerts_none_yet);
    RUN_TEST(test_status_empty);
    RUN_TEST(test_list_and_status_with_lamps);
    RUN_TEST(test_unknown_and_messy_commands);

    RUN_TEST(test_peers_add_remove);
    RUN_TEST(test_peers_limit_20);
    RUN_TEST(test_peers_lock_under_load);

    (void)app_config_test_erase_all();   /* leave the board clean */
    UNITY_END();
}
