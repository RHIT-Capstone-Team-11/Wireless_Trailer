/*
 * On-board tests for text_line (protocol text lines). No wiring needed.
 *
 *   pio test -e icm_test -f test_text_line
 *
 * Checks the reply builder and the signals parser against docs/app_protocol.md sections 5 and 9.
 */

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include <unity.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "text_line.h"

void setUp(void) {}
void tearDown(void) {}

static const uint8_t s_mac[APP_CONFIG_MAC_LEN] = { 0xAAU, 0x0BU, 0xC0U, 0x01U, 0x2EU, 0xFFU };

/* ---------------------------------------------------------------------------
 * Building lines
 * ------------------------------------------------------------------------- */

static void test_empty_line_is_not_ok(void)
{
    text_line_t line;
    text_line_init(&line);
    TEST_ASSERT_FALSE(text_line_is_ok(&line));
    TEST_ASSERT_EQUAL_STRING("", line.text);
}

static void test_fields_and_numbers(void)
{
    text_line_t line;
    text_line_init(&line);
    text_line_add_str(&line, "OK TIME");
    text_line_add_u32(&line, 0U);
    text_line_add_u32(&line, 4294967295U);
    TEST_ASSERT_TRUE(text_line_is_ok(&line));
    TEST_ASSERT_EQUAL_STRING("OK TIME 0 4294967295", line.text);
    TEST_ASSERT_EQUAL_UINT16(strlen(line.text), line.len);
}

static void test_signed_numbers(void)
{
    text_line_t line;
    text_line_init(&line);
    text_line_add_str(&line, "N");
    text_line_add_i32(&line, -62);
    text_line_add_i32(&line, 0);
    text_line_add_i32(&line, 7);
    text_line_add_i32(&line, INT32_MIN);
    TEST_ASSERT_EQUAL_STRING("N -62 0 7 -2147483648", line.text);
}

static void test_mac_upper_hex_with_colons(void)
{
    text_line_t line;
    text_line_init(&line);
    text_line_add_str(&line, "OK");
    text_line_add_mac(&line, s_mac);
    TEST_ASSERT_EQUAL_STRING("OK AA:0B:C0:01:2E:FF", line.text);
}

static void test_null_mac_is_dash(void)
{
    text_line_t line;
    text_line_fail(&line, NULL, "TOO_BIG");
    TEST_ASSERT_EQUAL_STRING("FAIL - TOO_BIG", line.text);
}

static void test_signals_in_protocol_order(void)
{
    text_line_t line;
    text_line_init(&line);
    text_line_add_str(&line, "S");
    text_line_add_signals(&line, TRAILER_SIGNAL_RIGHT | TRAILER_SIGNAL_RUN);
    text_line_add_signals(&line, TRAILER_SIGNAL_LEFT);
    text_line_add_signals(&line, TRAILER_SIGNAL_BACKUP | TRAILER_SIGNAL_RIGHT |
                                 TRAILER_SIGNAL_LEFT | TRAILER_SIGNAL_RUN);
    text_line_add_signals(&line, TRAILER_SIGNAL_NONE);
    TEST_ASSERT_EQUAL_STRING("S RUN,RIGHT LEFT RUN,LEFT,RIGHT,BACKUP -", line.text);
}

static void test_err_and_fail_lines(void)
{
    text_line_t line;
    text_line_err(&line, "PAIR START", "NOT_NOW");
    TEST_ASSERT_EQUAL_STRING("ERR PAIR START NOT_NOW", line.text);
    text_line_fail(&line, s_mac, "NOT_REACHED");
    TEST_ASSERT_EQUAL_STRING("FAIL AA:0B:C0:01:2E:FF NOT_REACHED", line.text);
}

static void test_128_bytes_fit_129_overflow(void)
{
    char chunk[129];
    (void)memset(chunk, 'x', sizeof(chunk));
    chunk[128] = '\0';

    text_line_t line;
    text_line_init(&line);
    text_line_add_str(&line, chunk);                 /* exactly 128: fits */
    TEST_ASSERT_TRUE(text_line_is_ok(&line));
    TEST_ASSERT_EQUAL_UINT16(128U, line.len);

    text_line_add_str(&line, "y");                   /* 129: refused */
    TEST_ASSERT_FALSE(text_line_is_ok(&line));
    TEST_ASSERT_EQUAL_UINT16(128U, line.len);        /* line unchanged */
    TEST_ASSERT_EQUAL_UINT8('\0', (uint8_t)line.text[128]);

    text_line_add_str(&line, "");                    /* stays failed */
    TEST_ASSERT_FALSE(text_line_is_ok(&line));
}

static void test_overflowing_field_is_not_half_added(void)
{
    char chunk[128];
    (void)memset(chunk, 'x', sizeof(chunk));
    chunk[126] = '\0';                               /* 126 bytes */

    text_line_t line;
    text_line_init(&line);
    text_line_add_str(&line, chunk);
    text_line_add_u32(&line, 12345U);                /* " 12345" = 6 more: too long */
    TEST_ASSERT_FALSE(text_line_is_ok(&line));
    TEST_ASSERT_EQUAL_UINT16(126U, line.len);        /* neither the space nor any digit was kept */
    TEST_ASSERT_EQUAL_UINT8('\0', (uint8_t)line.text[126]);
}

/* ---------------------------------------------------------------------------
 * Parsing signals
 * ------------------------------------------------------------------------- */

static void check_parse(const char *text, bool expect_ok, trailer_signal_mask_t expect_mask)
{
    trailer_signal_mask_t mask = 0xEEU;   /* sentinel: unchanged on failure */
    const bool ok = text_parse_signals(text, &mask);
    TEST_ASSERT_EQUAL_MESSAGE(expect_ok, ok, text);
    if (expect_ok) {
        TEST_ASSERT_EQUAL_HEX8_MESSAGE(expect_mask, mask, text);
    } else {
        TEST_ASSERT_EQUAL_HEX8_MESSAGE(0xEEU, mask, text);
    }
}

static void test_parse_good_lists(void)
{
    check_parse("RUN", true, TRAILER_SIGNAL_RUN);
    check_parse("LEFT", true, TRAILER_SIGNAL_LEFT);
    check_parse("RUN,LEFT", true, TRAILER_SIGNAL_RUN | TRAILER_SIGNAL_LEFT);
    check_parse("RIGHT,RUN", true, TRAILER_SIGNAL_RUN | TRAILER_SIGNAL_RIGHT);   /* any order */
    check_parse("RUN,LEFT,RIGHT,BACKUP", true, TRAILER_SIGNAL_RUN | TRAILER_SIGNAL_LEFT |
                                              TRAILER_SIGNAL_RIGHT | TRAILER_SIGNAL_BACKUP);
}

static void test_parse_rejects_bad_lists(void)
{
    check_parse(NULL, false, 0U);
    check_parse("", false, 0U);
    check_parse("-", false, 0U);
    check_parse("run", false, 0U);          /* keywords are uppercase */
    check_parse("RUN,", false, 0U);         /* trailing comma */
    check_parse(",RUN", false, 0U);         /* empty item */
    check_parse("RUN,,LEFT", false, 0U);
    check_parse("RUN,RUN", false, 0U);      /* named twice */
    check_parse("RUN LEFT", false, 0U);     /* space, not comma */
    check_parse("BRAKE", false, 0U);
    check_parse("BACKUPS", false, 0U);
}

/* ---------------------------------------------------------------------------
 * Runner
 * ------------------------------------------------------------------------- */

void app_main(void)
{
    vTaskDelay(pdMS_TO_TICKS(2000));   /* give the serial monitor time to connect */

    UNITY_BEGIN();
    RUN_TEST(test_empty_line_is_not_ok);
    RUN_TEST(test_fields_and_numbers);
    RUN_TEST(test_signed_numbers);
    RUN_TEST(test_mac_upper_hex_with_colons);
    RUN_TEST(test_null_mac_is_dash);
    RUN_TEST(test_signals_in_protocol_order);
    RUN_TEST(test_err_and_fail_lines);
    RUN_TEST(test_128_bytes_fit_129_overflow);
    RUN_TEST(test_overflowing_field_is_not_half_added);
    RUN_TEST(test_parse_good_lists);
    RUN_TEST(test_parse_rejects_bad_lists);
    UNITY_END();
}
