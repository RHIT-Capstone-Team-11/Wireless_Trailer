/*
 * On-board tests for cab_wireless (ICM): the app's connect-sequence replies, pairing (FOUND, FLASH,
 * LABEL, DONE, PAIR CANCEL, REMOVE), the peer list and its lock. No wiring needed. Takes ~30 s.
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
 * Pairing (app_protocol.md 6, pairing.md). The OTM is played by cab_wireless_test_receive(); no real
 * OTM answers, so sends to it get no ESP-NOW ack (NOT_REACHED where the protocol says so).
 * ------------------------------------------------------------------------- */

static const uint8_t s_mac_otm[APP_CONFIG_MAC_LEN] = { 0x24U, 0x0AU, 0xC4U, 0x00U, 0x00U, 0x10U };

static void otm_sends(uint8_t msg_type, const trailer_payload_t *payload)
{
    cab_wireless_test_receive(s_mac_otm, msg_type, payload, -40);
}

/* Wait for the command worker to send queued events (FOUND). */
static void let_worker_run(void)
{
    vTaskDelay(pdMS_TO_TICKS(100));
}

static bool event_seen(const char *line)
{
    for (uint32_t i = 0U; i < icm_ble_test_event_count(); i++) {
        if (strcmp(icm_ble_test_event(i), line) == 0) {
            return true;
        }
    }
    return false;
}

/* Plays the OTM's PAIR_ACK 200 ms after LABEL starts waiting for it. */
static void pair_ack_task(void *arg)
{
    (void)arg;
    vTaskDelay(pdMS_TO_TICKS(200));
    trailer_payload_t payload;
    (void)memset(&payload, 0, sizeof(payload));
    otm_sends(COMM_MSG_PAIR_ACK, &payload);
    vTaskDelete(NULL);
}

static void test_pair_start_and_not_now(void)
{
    expect_reply("DONE", "ERR DONE NOT_NOW");                 /* not pairing yet */
    expect_reply("PAIR CANCEL", "ERR PAIR CANCEL NOT_NOW");
    expect_reply("PAIR", "ERR PAIR BAD_FORMAT");
    expect_reply("LABEL 24:0A:C4:00:00:10 LEFT left", "ERR LABEL NOT_NOW");   /* editing not built */
    expect_reply("PAIR START", "OK PAIR");
    expect_reply("PAIR START", "ERR PAIR NOT_NOW");           /* already pairing */
}

static void test_found_event(void)
{
    char mac[18];
    mac_text(s_mac_otm, mac);
    char found[40];
    (void)strcpy(found, "FOUND ");
    (void)strcat(found, mac);
    (void)strcat(found, " -40");

    icm_ble_test_clear_events();
    trailer_payload_t payload;
    (void)memset(&payload, 0, sizeof(payload));
    otm_sends(COMM_MSG_PAIR_REQ, &payload);
    let_worker_run();
    TEST_ASSERT_TRUE_MESSAGE(event_seen(found), found);

    /* The OTM keeps broadcasting every 500 ms: FOUND only the first time. */
    icm_ble_test_clear_events();
    otm_sends(COMM_MSG_PAIR_REQ, &payload);
    let_worker_run();
    TEST_ASSERT_EQUAL_UINT32(0U, icm_ble_test_event_count());
}

static void test_flash_found_lamp(void)
{
    char mac[18];
    mac_text(s_mac_otm, mac);
    char line[48];

    expect_reply("FLASH", "ERR FLASH BAD_FORMAT");
    expect_reply("FLASH 24:0A:C4:00:00", "ERR FLASH BAD_FORMAT");
    expect_reply("FLASH 24:0A:C4:00:00:99", "FAIL 24:0A:C4:00:00:99 UNKNOWN_MAC");   /* never found */

    /* Found but no real OTM there: the radio never acks. */
    (void)strcpy(line, "FLASH ");
    (void)strcat(line, mac);
    char fail[48];
    (void)strcpy(fail, "FAIL ");
    (void)strcat(fail, mac);
    (void)strcat(fail, " NOT_REACHED");
    expect_reply(line, fail);

    expect_reply("FLASH STOP", "OK FLASH STOP");
}

static void test_label_rejects_bad_input(void)
{
    char mac[18];
    mac_text(s_mac_otm, mac);
    char cmd[96];
    char reply[64];

    (void)strcpy(cmd, "LABEL ");
    (void)strcat(cmd, mac);
    expect_reply(cmd, "ERR LABEL BAD_FORMAT");                 /* no signals or label */

    (void)strcpy(cmd, "LABEL ");
    (void)strcat(cmd, mac);
    (void)strcat(cmd, " LEFT,RIGHT both");
    (void)strcpy(reply, "FAIL ");
    (void)strcat(reply, mac);
    (void)strcat(reply, " BAD_SIGNALS");
    expect_reply(cmd, reply);

    (void)strcpy(cmd, "LABEL ");
    (void)strcat(cmd, mac);
    (void)strcat(cmd, " BACKUP reverse");
    expect_reply(cmd, reply);                                  /* BACKUP not allowed yet */

    (void)strcpy(cmd, "LABEL ");
    (void)strcat(cmd, mac);
    (void)strcat(cmd, " LEFT bad_label!");
    (void)strcpy(reply, "FAIL ");
    (void)strcat(reply, mac);
    (void)strcat(reply, " BAD_LABEL");
    expect_reply(cmd, reply);

    expect_reply("LABEL 24:0A:C4:00:00:99 LEFT left", "FAIL 24:0A:C4:00:00:99 UNKNOWN_MAC");
}

static void test_label_no_answer_not_reached(void)   /* ~7 s: all PAIR_RESP tries */
{
    char mac[18];
    mac_text(s_mac_otm, mac);
    char cmd[96];
    char reply[64];
    (void)strcpy(cmd, "LABEL ");
    (void)strcat(cmd, mac);
    (void)strcat(cmd, " LEFT left tail");
    (void)strcpy(reply, "FAIL ");
    (void)strcat(reply, mac);
    (void)strcat(reply, " NOT_REACHED");
    expect_reply(cmd, reply);
    expect_reply("LIST", "LIST 0");                            /* nothing saved */
}

static void test_label_pairs_and_saves(void)
{
    char mac[18];
    mac_text(s_mac_otm, mac);
    char cmd[96];
    char ok[32];
    (void)strcpy(cmd, "LABEL ");
    (void)strcat(cmd, mac);
    (void)strcat(cmd, " RUN,LEFT left tail light");
    (void)strcpy(ok, "OK ");
    (void)strcat(ok, mac);

    TEST_ASSERT_EQUAL(pdPASS, xTaskCreate(pair_ack_task, "pair_ack", 4096, NULL, 5, NULL));
    expect_reply(cmd, ok);

    app_config_lamp_t lamp;
    TEST_ASSERT_TRUE(app_config_find_lamp(s_mac_otm, &lamp));
    TEST_ASSERT_EQUAL_HEX8(TRAILER_SIGNAL_RUN | TRAILER_SIGNAL_LEFT, lamp.signals);
    TEST_ASSERT_EQUAL_STRING("left tail light", lamp.label);
    TEST_ASSERT_TRUE(cab_wireless_peer_connected(s_mac_otm));   /* now an ESP-NOW peer */

    /* It's no longer a found lamp: a second LABEL during pairing is UNKNOWN_MAC. */
    char unknown[64];
    (void)strcpy(unknown, "FAIL ");
    (void)strcat(unknown, mac);
    (void)strcat(unknown, " UNKNOWN_MAC");
    expect_reply(cmd, unknown);

    expect_reply("DONE", "OK DONE");
    expect_reply("DONE", "ERR DONE NOT_NOW");

    char paired[96];
    (void)strcpy(paired, "PAIRED ");
    (void)strcat(paired, mac);
    (void)strcat(paired, " RUN,LEFT ONLINE left tail light");
    const char *const lines[] = { "LIST 1", paired };
    expect_replies("LIST", 2U, lines);
}

static void test_boot_info_fills_firmware(void)
{
    trailer_payload_t payload;
    (void)memset(&payload, 0, sizeof(payload));
    (void)strncpy(payload.boot_info.fw_version, "2026.12.13", COMM_FW_VERSION_LEN - 1U);
    otm_sends(COMM_MSG_BOOT_INFO, &payload);

    trailer_status_t status;
    TEST_ASSERT_TRUE(cab_wireless_get_peer_status(s_mac_otm, &status));
    TEST_ASSERT_EQUAL_STRING("2026.12.13", status.fw_version);
}

static void test_cancel_ends_pairing(void)
{
    expect_reply("PAIR START", "OK PAIR");
    expect_reply("PAIR CANCEL", "OK CANCEL");
    expect_reply("PAIR CANCEL", "ERR PAIR CANCEL NOT_NOW");
    /* Found lamps are forgotten when pairing ends. */
    expect_reply("FLASH 24:0A:C4:00:00:77", "FAIL 24:0A:C4:00:00:77 UNKNOWN_MAC");
}

static void test_remove(void)
{
    char mac[18];
    mac_text(s_mac_otm, mac);
    char cmd[40];
    char ok[48];

    expect_reply("REMOVE", "ERR REMOVE BAD_FORMAT");
    expect_reply("REMOVE 24:0A:C4:00:00:99", "FAIL 24:0A:C4:00:00:99 UNKNOWN_MAC");

    /* No real OTM to tell: removed from the ICM only. */
    (void)strcpy(cmd, "REMOVE ");
    (void)strcat(cmd, mac);
    (void)strcpy(ok, "OK ");
    (void)strcat(ok, mac);
    (void)strcat(ok, " NOT_REACHED");
    expect_reply(cmd, ok);
    TEST_ASSERT_FALSE(app_config_find_lamp(s_mac_otm, NULL));
    TEST_ASSERT_FALSE(cab_wireless_peer_connected(s_mac_otm));
    expect_reply("LIST", "LIST 0");
}

static void test_remove_all(void)
{
    add_lamp(s_mac_left, TRAILER_SIGNAL_LEFT, "left");
    add_lamp(s_mac_right, TRAILER_SIGNAL_RIGHT, "right");
    char left[18];
    char right[18];
    mac_text(s_mac_left, left);
    mac_text(s_mac_right, right);
    char ok_left[48];
    char ok_right[48];
    (void)strcpy(ok_left, "OK ");
    (void)strcat(ok_left, left);
    (void)strcat(ok_left, " NOT_REACHED");
    (void)strcpy(ok_right, "OK ");
    (void)strcat(ok_right, right);
    (void)strcat(ok_right, " NOT_REACHED");
    const char *const lines[] = { ok_left, ok_right, "OK ALL" };
    expect_replies("REMOVE ALL", 3U, lines);
    TEST_ASSERT_EQUAL_UINT8(0U, app_config_lamp_count());

    expect_reply("REMOVE ALL", "OK ALL");                      /* none left */
}

/* ---------------------------------------------------------------------------
 * Status events and link health (demo step 4). Lamp checks run only when the test calls
 * cab_wireless_test_tick() (every 100 ms on the board).
 * ------------------------------------------------------------------------- */

static void status_line_for(const uint8_t mac[APP_CONFIG_MAC_LEN], const char *rest, char out[96])
{
    char text[18];
    mac_text(mac, text);
    (void)strcpy(out, "STATUS ");
    (void)strcat(out, text);
    (void)strcat(out, rest);
}

/* ALERT / CLEAR / SILENCED events come from the alert checks that run in every lamp check. They are
 * tested on their own (test_alerts_follow_the_lamp), so the status tests leave them out. */
static bool is_alert_event(const char *text)
{
    return (strncmp(text, "ALERT ", 6U) == 0) || (strncmp(text, "CLEAR ", 6U) == 0) ||
           (strncmp(text, "SILENCED ", 9U) == 0);
}

static uint32_t status_events_in_last_tick(void)
{
    uint32_t n = 0U;
    for (uint32_t i = 0U; i < icm_ble_test_event_count(); i++) {
        if (!is_alert_event(icm_ble_test_event(i))) {
            n++;
        }
    }
    return n;
}

static void tick_expect(uint32_t count, const char *const *lines)
{
    icm_ble_test_clear_events();
    cab_wireless_test_tick();
    TEST_ASSERT_EQUAL_UINT32(count, status_events_in_last_tick());
    uint32_t next = 0U;
    for (uint32_t i = 0U; i < icm_ble_test_event_count(); i++) {
        if (!is_alert_event(icm_ble_test_event(i))) {
            TEST_ASSERT_EQUAL_STRING(lines[next], icm_ble_test_event(i));
            next++;
        }
    }
}

/* True if an event of the last command or tick starts with this text. */
static bool event_starts_with(const char *prefix)
{
    for (uint32_t i = 0U; i < icm_ble_test_event_count(); i++) {
        if (strncmp(icm_ble_test_event(i), prefix, strlen(prefix)) == 0) {
            return true;
        }
    }
    return false;
}

static void test_status_events_on_change(void)
{
    add_lamp(s_mac_left, TRAILER_SIGNAL_LEFT, "left");
    TEST_ASSERT_EQUAL(ESP_OK, cab_wireless_add_peer(s_mac_left));
    char line[96];

    /* First check: the app hears about the lamp once. */
    status_line_for(s_mac_left, " ONLINE - - - 0 - 0", line);
    const char *first[] = { line };
    tick_expect(1U, first);
    tick_expect(0U, NULL);                                     /* nothing changed */

    /* A status report with both feeds: an event with the new feeds, RSSI and cap voltage. */
    trailer_payload_t payload;
    (void)memset(&payload, 0, sizeof(payload));
    payload.telemetry.feeds = (uint8_t)(COMM_FEED_A | COMM_FEED_B);
    payload.telemetry.battery_mv = 4870U;
    cab_wireless_test_receive(s_mac_left, COMM_MSG_TELEMTRY, &payload, -55);
    status_line_for(s_mac_left, " ONLINE -55 AB - 4870 - 0", line);
    const char *feeds[] = { line };
    tick_expect(1U, feeds);

    /* Feed B lost. */
    payload.telemetry.feeds = (uint8_t)COMM_FEED_A;
    cab_wireless_test_receive(s_mac_left, COMM_MSG_TELEMTRY, &payload, -55);
    status_line_for(s_mac_left, " ONLINE -55 A - 4870 - 0", line);
    const char *feed_b_lost[] = { line };
    tick_expect(1U, feed_b_lost);

    /* Nothing heard for over 1 s: offline (system_plan item 15). */
    vTaskDelay(pdMS_TO_TICKS(1100));
    status_line_for(s_mac_left, " OFFLINE -55 A - 4870 - 1", line);
    const char *offline[] = { line };
    tick_expect(1U, offline);

    /* Heard again: online. */
    cab_wireless_test_receive(s_mac_left, COMM_MSG_TELEMTRY, &payload, -55);
    status_line_for(s_mac_left, " ONLINE -55 A - 4870 - 0", line);
    const char *back[] = { line };
    tick_expect(1U, back);
}

static void test_alerts_follow_the_lamp(void)
{
    /* The lamp is online with feed A only (end of test_status_events_on_change): feed B is lost. */
    char mac_str[18];
    mac_text(s_mac_left, mac_str);
    char feed_b[96];
    (void)strcpy(feed_b, "ALERT WARNING FEED_LOST ");
    (void)strcat(feed_b, mac_str);
    (void)strcat(feed_b, " B ");

    icm_ble_test_clear_events();
    cab_wireless_test_command("ALERTS");
    TEST_ASSERT_TRUE(event_starts_with(feed_b));

    /* Feed B back: the alert clears and the app is told. */
    trailer_payload_t payload;
    (void)memset(&payload, 0, sizeof(payload));
    payload.telemetry.feeds = (uint8_t)(COMM_FEED_A | COMM_FEED_B);
    payload.telemetry.battery_mv = 4870U;
    cab_wireless_test_receive(s_mac_left, COMM_MSG_TELEMTRY, &payload, -55);
    icm_ble_test_clear_events();
    cab_wireless_test_tick();
    char clear_b[64];
    (void)strcpy(clear_b, "CLEAR FEED_LOST ");
    (void)strcat(clear_b, mac_str);
    (void)strcat(clear_b, " B");
    TEST_ASSERT_TRUE(event_starts_with(clear_b));

    /* Nothing heard for over 1 s: every lamp is silent, so LINK_LOST. */
    vTaskDelay(pdMS_TO_TICKS(1100));
    icm_ble_test_clear_events();
    cab_wireless_test_tick();
    TEST_ASSERT_TRUE(event_starts_with("ALERT URGENT LINK_LOST - - "));

    /* The app silences it: OK first, then the SILENCED event. */
    const char *silence[] = { "OK SILENCE", "SILENCED LINK_LOST - -" };
    expect_replies("SILENCE LINK_LOST - -", 2U, silence);
    expect_reply("SILENCE LINK_LOST - -", "OK SILENCE");            /* still active: allowed again */
    expect_reply("SILENCE NO_SUCH_ALERT - -", "ERR SILENCE NOT_FOUND");
    expect_reply("SILENCE LINK_LOST -", "ERR SILENCE BAD_FORMAT");

    /* Heard again: LINK_LOST clears. */
    cab_wireless_test_receive(s_mac_left, COMM_MSG_TELEMTRY, &payload, -55);
    icm_ble_test_clear_events();
    cab_wireless_test_tick();
    TEST_ASSERT_TRUE(event_starts_with("CLEAR LINK_LOST - -"));

    /* Leave the lamp as test_status_events_on_change left it: online with feed A only. */
    payload.telemetry.feeds = (uint8_t)COMM_FEED_A;
    cab_wireless_test_receive(s_mac_left, COMM_MSG_TELEMTRY, &payload, -55);
    cab_wireless_test_tick();
}

static void test_status_stream(void)
{
    expect_reply("STATUS ON", "OK STATUS");
    uint32_t lines = 0U;
    for (uint32_t i = 0U; i < 10U; i++) {                     /* 10 checks = 1 s */
        icm_ble_test_clear_events();
        cab_wireless_test_tick();
        lines += status_events_in_last_tick();
    }
    TEST_ASSERT_EQUAL_UINT32(1U, lines);                       /* one line per lamp per second */

    expect_reply("STATUS OFF", "OK STATUS");
    lines = 0U;
    for (uint32_t i = 0U; i < 10U; i++) {
        icm_ble_test_clear_events();
        cab_wireless_test_tick();
        lines += status_events_in_last_tick();
    }
    TEST_ASSERT_EQUAL_UINT32(0U, lines);

    TEST_ASSERT_EQUAL(ESP_OK, cab_wireless_remove_peer(s_mac_left));
    TEST_ASSERT_EQUAL(ESP_OK, app_config_remove_all_lamps());
    cab_wireless_test_tick();                                  /* forget the removed lamp */
}

static void test_one_lost_packet_stays_online(void)
{
    /* A failed send marks is_connected false, but a lamp is online until 1 s without being heard. */
    uint8_t mac[APP_CONFIG_MAC_LEN] = { 0x24U, 0x0AU, 0xC4U, 0x00U, 0x00U, 0x30U };
    TEST_ASSERT_EQUAL(ESP_OK, cab_wireless_add_peer(mac));
    trailer_payload_t payload;
    (void)memset(&payload, 0, sizeof(payload));
    (void)cab_wireless_send_to(mac, COMM_MSG_LIGHT_DATA, &payload);   /* no OTM there: fails */
    vTaskDelay(pdMS_TO_TICKS(100));
    TEST_ASSERT_TRUE(cab_wireless_peer_connected(mac));
    vTaskDelay(pdMS_TO_TICKS(1000));
    TEST_ASSERT_FALSE(cab_wireless_peer_connected(mac));
    TEST_ASSERT_EQUAL(ESP_OK, cab_wireless_remove_peer(mac));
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

    RUN_TEST(test_pair_start_and_not_now);
    RUN_TEST(test_found_event);
    RUN_TEST(test_flash_found_lamp);
    RUN_TEST(test_label_rejects_bad_input);
    RUN_TEST(test_label_no_answer_not_reached);
    RUN_TEST(test_label_pairs_and_saves);
    RUN_TEST(test_boot_info_fills_firmware);
    RUN_TEST(test_cancel_ends_pairing);
    RUN_TEST(test_remove);
    RUN_TEST(test_remove_all);

    RUN_TEST(test_status_events_on_change);
    RUN_TEST(test_alerts_follow_the_lamp);
    RUN_TEST(test_status_stream);
    RUN_TEST(test_one_lost_packet_stays_online);

    RUN_TEST(test_peers_add_remove);
    RUN_TEST(test_peers_limit_20);
    RUN_TEST(test_peers_lock_under_load);

    (void)app_config_test_erase_all();   /* leave the board clean */
    UNITY_END();
}
