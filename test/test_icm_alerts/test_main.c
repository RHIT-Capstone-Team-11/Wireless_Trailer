/*
 * On-board tests for icm_alerts (the ICM's alert list, buzzer pattern, LED, silence). No wiring needed:
 * the buzzer and LED levels are read back through icm_alerts_test_output() and the clock is moved with
 * icm_alerts_test_advance_ms(). The real pins and SW3 are checked by hand (docs/tests/alerts.md).
 *
 *   pio test -e icm_test -f test_icm_alerts
 *
 * Checks the sounds of system_plan item 17 and the event lines of docs/app_protocol.md section 8.
 */

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include <unity.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "icm_alerts.h"

#if !defined(ROLE_ICM)
#error "test_icm_alerts needs ROLE_ICM (pio test -e icm_test)"
#endif

#define MAX_SENT   (32U)

static text_line_t s_sent[MAX_SENT];
static uint32_t    s_sent_count = 0U;

static const uint8_t s_mac_a[APP_CONFIG_MAC_LEN] = { 0xAAU, 0x0BU, 0xC0U, 0x01U, 0x2EU, 0xFFU };
static const uint8_t s_mac_b[APP_CONFIG_MAC_LEN] = { 0xAAU, 0x0BU, 0xC0U, 0x01U, 0x2EU, 0xFEU };

static void capture(const text_line_t *line)
{
    if (s_sent_count < MAX_SENT) {
        s_sent[s_sent_count] = *line;
        s_sent_count++;
    }
}

void setUp(void)
{
    TEST_ASSERT_EQUAL(ESP_OK, icm_alerts_init(capture));
    icm_alerts_test_reset();
    s_sent_count = 0U;
}

void tearDown(void) {}

static void expect_sent(uint32_t index, const char *text)
{
    TEST_ASSERT_TRUE(index < s_sent_count);
    TEST_ASSERT_EQUAL_STRING(text, s_sent[index].text);
}

static bool buzzer_now(void)
{
    bool b = false;
    icm_alerts_test_output(&b, NULL);
    return b;
}

static bool led_now(void)
{
    bool l = false;
    icm_alerts_test_output(NULL, &l);
    return l;
}

/* ---------------------------------------------------------------------------
 * Buzzer patterns (system_plan item 17)
 * ------------------------------------------------------------------------- */

static void test_pattern_critical_is_continuous(void)
{
    TEST_ASSERT_TRUE(icm_alerts_test_pattern(ICM_ALERT_CRITICAL, 0U));
    TEST_ASSERT_TRUE(icm_alerts_test_pattern(ICM_ALERT_CRITICAL, 123456U));
    TEST_ASSERT_TRUE(icm_alerts_test_pattern(ICM_ALERT_CRITICAL, 900000U));
}

static void test_pattern_urgent_pulses_for_3_s_every_30_s(void)
{
    TEST_ASSERT_TRUE(icm_alerts_test_pattern(ICM_ALERT_URGENT, 0U));
    TEST_ASSERT_TRUE(icm_alerts_test_pattern(ICM_ALERT_URGENT, 149U));
    TEST_ASSERT_FALSE(icm_alerts_test_pattern(ICM_ALERT_URGENT, 150U));   /* 150 on, 100 off */
    TEST_ASSERT_FALSE(icm_alerts_test_pattern(ICM_ALERT_URGENT, 249U));
    TEST_ASSERT_TRUE(icm_alerts_test_pattern(ICM_ALERT_URGENT, 250U));
    TEST_ASSERT_TRUE(icm_alerts_test_pattern(ICM_ALERT_URGENT, 2750U));
    TEST_ASSERT_FALSE(icm_alerts_test_pattern(ICM_ALERT_URGENT, 3000U));  /* burst over */
    TEST_ASSERT_FALSE(icm_alerts_test_pattern(ICM_ALERT_URGENT, 20000U));
    TEST_ASSERT_TRUE(icm_alerts_test_pattern(ICM_ALERT_URGENT, 30000U));  /* next burst */
    TEST_ASSERT_TRUE(icm_alerts_test_pattern(ICM_ALERT_URGENT, 270000U)); /* still in the 5 minutes */
    TEST_ASSERT_FALSE(icm_alerts_test_pattern(ICM_ALERT_URGENT, 300000U));/* 5 minutes up: stops */
    TEST_ASSERT_FALSE(icm_alerts_test_pattern(ICM_ALERT_URGENT, 330000U));
}

static void test_pattern_warning_is_two_beeps_every_30_s(void)
{
    TEST_ASSERT_TRUE(icm_alerts_test_pattern(ICM_ALERT_WARNING, 0U));
    TEST_ASSERT_FALSE(icm_alerts_test_pattern(ICM_ALERT_WARNING, 100U));
    TEST_ASSERT_TRUE(icm_alerts_test_pattern(ICM_ALERT_WARNING, 200U));
    TEST_ASSERT_FALSE(icm_alerts_test_pattern(ICM_ALERT_WARNING, 300U));
    TEST_ASSERT_FALSE(icm_alerts_test_pattern(ICM_ALERT_WARNING, 15000U));
    TEST_ASSERT_TRUE(icm_alerts_test_pattern(ICM_ALERT_WARNING, 30000U));
    TEST_ASSERT_FALSE(icm_alerts_test_pattern(ICM_ALERT_WARNING, 300000U));
}

static void test_pattern_info_is_silent(void)
{
    TEST_ASSERT_FALSE(icm_alerts_test_pattern(ICM_ALERT_INFO, 0U));
    TEST_ASSERT_FALSE(icm_alerts_test_pattern(ICM_ALERT_INFO, 30000U));
}

/* ---------------------------------------------------------------------------
 * Raising and clearing (app_protocol.md 8.1)
 * ------------------------------------------------------------------------- */

static void test_set_sends_alert_once(void)
{
    icm_alerts_set("LINK_LOST", NULL, NULL, ICM_ALERT_CRITICAL);
    TEST_ASSERT_EQUAL_UINT32(1U, s_sent_count);
    expect_sent(0U, "ALERT CRITICAL LINK_LOST - - 0 ON");
    TEST_ASSERT_TRUE(icm_alerts_is_active("LINK_LOST", NULL, NULL));
    TEST_ASSERT_EQUAL_UINT32(1U, icm_alerts_count());

    icm_alerts_set("LINK_LOST", NULL, NULL, ICM_ALERT_CRITICAL);   /* same alert, same level */
    TEST_ASSERT_EQUAL_UINT32(1U, s_sent_count);
    TEST_ASSERT_EQUAL_UINT32(1U, icm_alerts_count());
}

static void test_level_change_sends_again(void)
{
    icm_alerts_set("LAMP_SILENT", s_mac_a, NULL, ICM_ALERT_INFO);
    TEST_ASSERT_EQUAL_UINT32(1U, s_sent_count);
    TEST_ASSERT_NOT_NULL(strstr(s_sent[0].text, " NONE"));        /* INFO never sounds */
    icm_alerts_set("LAMP_SILENT", s_mac_a, NULL, ICM_ALERT_WARNING);
    TEST_ASSERT_EQUAL_UINT32(2U, s_sent_count);
    TEST_ASSERT_EQUAL_UINT32(1U, icm_alerts_count());              /* same alert, not a second one */
    TEST_ASSERT_NOT_NULL(strstr(s_sent[1].text, "ALERT WARNING LAMP_SILENT"));
    TEST_ASSERT_NOT_NULL(strstr(s_sent[1].text, " ON"));           /* now it sounds */
}

static void test_identity_is_type_mac_and_detail(void)
{
    icm_alerts_set("FEED_LOST", s_mac_a, "A", ICM_ALERT_URGENT);
    icm_alerts_set("FEED_LOST", s_mac_a, "B", ICM_ALERT_URGENT);
    icm_alerts_set("FEED_LOST", s_mac_b, "A", ICM_ALERT_URGENT);
    TEST_ASSERT_EQUAL_UINT32(3U, icm_alerts_count());
    TEST_ASSERT_TRUE(icm_alerts_is_active("FEED_LOST", s_mac_a, "B"));
    TEST_ASSERT_FALSE(icm_alerts_is_active("FEED_LOST", NULL, "A"));
}

static void test_clear_sends_clear_only_when_active(void)
{
    icm_alerts_set("LINK_LOST", NULL, NULL, ICM_ALERT_CRITICAL);
    s_sent_count = 0U;
    icm_alerts_clear("LINK_LOST", NULL, NULL);
    TEST_ASSERT_EQUAL_UINT32(1U, s_sent_count);
    expect_sent(0U, "CLEAR LINK_LOST - -");
    TEST_ASSERT_FALSE(icm_alerts_is_active("LINK_LOST", NULL, NULL));

    icm_alerts_clear("LINK_LOST", NULL, NULL);                      /* already gone */
    TEST_ASSERT_EQUAL_UINT32(1U, s_sent_count);
}

static void test_clear_type_and_clear_mac(void)
{
    icm_alerts_set("FEED_LOST", s_mac_a, "A", ICM_ALERT_URGENT);
    icm_alerts_set("FEED_LOST", s_mac_b, "A", ICM_ALERT_URGENT);
    icm_alerts_set("LAMP_SILENT", s_mac_a, NULL, ICM_ALERT_WARNING);
    icm_alerts_set("LINK_LOST", NULL, NULL, ICM_ALERT_CRITICAL);

    icm_alerts_clear_mac(s_mac_a);                  /* a removed lamp: both of its alerts */
    TEST_ASSERT_EQUAL_UINT32(2U, icm_alerts_count());
    TEST_ASSERT_TRUE(icm_alerts_is_active("FEED_LOST", s_mac_b, "A"));

    icm_alerts_clear_type("FEED_LOST");
    TEST_ASSERT_EQUAL_UINT32(1U, icm_alerts_count());
    TEST_ASSERT_TRUE(icm_alerts_is_active("LINK_LOST", NULL, NULL));
}

static void test_bad_arguments_are_ignored(void)
{
    icm_alerts_set(NULL, NULL, NULL, ICM_ALERT_INFO);
    icm_alerts_set("THIS_TYPE_NAME_IS_FAR_TOO_LONG", NULL, NULL, ICM_ALERT_INFO);
    icm_alerts_set("X", NULL, "DETAIL_IS_TOO_LONG", ICM_ALERT_INFO);
    TEST_ASSERT_EQUAL_UINT32(0U, icm_alerts_count());
    TEST_ASSERT_EQUAL_UINT32(0U, s_sent_count);
}

static void test_full_table_drops_the_new_alert(void)
{
    uint8_t mac[APP_CONFIG_MAC_LEN] = { 0x02U, 0U, 0U, 0U, 0U, 0U };
    for (uint32_t i = 0U; i < ICM_ALERTS_MAX; i++) {
        mac[5] = (uint8_t)i;
        icm_alerts_set("LAMP_SILENT", mac, NULL, ICM_ALERT_INFO);
    }
    TEST_ASSERT_EQUAL_UINT32(ICM_ALERTS_MAX, icm_alerts_count());
    mac[5] = 0xF0U;
    icm_alerts_set("LAMP_SILENT", mac, NULL, ICM_ALERT_INFO);
    TEST_ASSERT_EQUAL_UINT32(ICM_ALERTS_MAX, icm_alerts_count());
    TEST_ASSERT_FALSE(icm_alerts_is_active("LAMP_SILENT", mac, NULL));
}

static void test_alerts_reply_lines(void)
{
    icm_alerts_set("LINK_LOST", NULL, NULL, ICM_ALERT_CRITICAL);
    icm_alerts_set("FEED_LOST", s_mac_a, "A", ICM_ALERT_URGENT);
    text_line_t line;
    TEST_ASSERT_TRUE(icm_alerts_line(0U, &line));
    TEST_ASSERT_EQUAL_STRING("ALERT CRITICAL LINK_LOST - - 0 ON", line.text);
    TEST_ASSERT_TRUE(icm_alerts_line(1U, &line));
    TEST_ASSERT_NOT_NULL(strstr(line.text, "ALERT URGENT FEED_LOST "));
    TEST_ASSERT_FALSE(icm_alerts_line(2U, &line));
}

static void test_age_counts_seconds(void)
{
    icm_alerts_set("LINK_LOST", NULL, NULL, ICM_ALERT_CRITICAL);
    icm_alerts_test_advance_ms(42000U);
    text_line_t line;
    TEST_ASSERT_TRUE(icm_alerts_line(0U, &line));
    TEST_ASSERT_EQUAL_STRING("ALERT CRITICAL LINK_LOST - - 42 ON", line.text);
}

/* ---------------------------------------------------------------------------
 * Outputs, silence
 * ------------------------------------------------------------------------- */

static void test_no_alerts_means_buzzer_and_led_off(void)
{
    TEST_ASSERT_FALSE(buzzer_now());
    TEST_ASSERT_FALSE(led_now());
}

static void test_info_is_a_steady_led_and_no_sound(void)
{
    icm_alerts_set("LAMP_SILENT", s_mac_a, NULL, ICM_ALERT_INFO);
    TEST_ASSERT_FALSE(buzzer_now());
    TEST_ASSERT_TRUE(led_now());
    icm_alerts_test_advance_ms(500U);
    TEST_ASSERT_TRUE(led_now());       /* steady, not flashing */
}

static void test_critical_sounds_and_the_led_flashes(void)
{
    icm_alerts_set("LINK_LOST", NULL, NULL, ICM_ALERT_CRITICAL);
    TEST_ASSERT_TRUE(buzzer_now());
    /* 1 Hz: the LED level differs 500 ms apart. */
    const bool first = led_now();
    icm_alerts_test_advance_ms(500U);
    TEST_ASSERT_NOT_EQUAL(first, led_now());
}

static void test_silence_stops_the_buzzer_not_the_alert(void)
{
    icm_alerts_set("LINK_LOST", NULL, NULL, ICM_ALERT_CRITICAL);
    s_sent_count = 0U;
    TEST_ASSERT_EQUAL(ESP_OK, icm_alerts_silence("LINK_LOST", NULL, NULL));
    expect_sent(0U, "SILENCED LINK_LOST - -");
    TEST_ASSERT_FALSE(buzzer_now());
    TEST_ASSERT_TRUE(icm_alerts_is_active("LINK_LOST", NULL, NULL));
    TEST_ASSERT_EQUAL(ESP_ERR_NOT_FOUND, icm_alerts_silence("NOT_ACTIVE", NULL, NULL));
}

static void test_silence_all_silences_every_sounding_alert(void)
{
    icm_alerts_set("LINK_LOST", NULL, NULL, ICM_ALERT_CRITICAL);
    icm_alerts_set("FEED_LOST", s_mac_a, "A", ICM_ALERT_URGENT);
    icm_alerts_set("LAMP_SILENT", s_mac_b, NULL, ICM_ALERT_INFO);   /* not sounding */
    s_sent_count = 0U;
    TEST_ASSERT_EQUAL_UINT32(2U, icm_alerts_silence_all());
    TEST_ASSERT_EQUAL_UINT32(2U, s_sent_count);
    TEST_ASSERT_FALSE(buzzer_now());
    TEST_ASSERT_EQUAL_UINT32(0U, icm_alerts_silence_all());          /* nothing left to silence */
}

static void test_silenced_critical_sounds_again_after_5_minutes(void)
{
    icm_alerts_set("LINK_LOST", NULL, NULL, ICM_ALERT_CRITICAL);
    TEST_ASSERT_EQUAL(ESP_OK, icm_alerts_silence("LINK_LOST", NULL, NULL));
    s_sent_count = 0U;

    icm_alerts_test_advance_ms(ICM_ALERTS_SILENCE_MS - 1000U);
    icm_alerts_tick();
    TEST_ASSERT_EQUAL_UINT32(0U, s_sent_count);
    TEST_ASSERT_FALSE(buzzer_now());

    icm_alerts_test_advance_ms(1000U);
    icm_alerts_tick();
    TEST_ASSERT_EQUAL_UINT32(1U, s_sent_count);                      /* ALERT again, sound ON */
    TEST_ASSERT_NOT_NULL(strstr(s_sent[0].text, "ALERT CRITICAL LINK_LOST"));
    TEST_ASSERT_TRUE(buzzer_now());
}

static void test_silenced_urgent_stays_quiet(void)
{
    icm_alerts_set("FEED_LOST", s_mac_a, "A", ICM_ALERT_URGENT);
    TEST_ASSERT_EQUAL(ESP_OK, icm_alerts_silence("FEED_LOST", s_mac_a, "A"));
    s_sent_count = 0U;
    icm_alerts_test_advance_ms(ICM_ALERTS_SILENCE_MS + 1000U);
    icm_alerts_tick();
    TEST_ASSERT_EQUAL_UINT32(0U, s_sent_count);
    TEST_ASSERT_FALSE(buzzer_now());
}

static void test_button_press_is_taken_once(void)
{
    /* The press itself comes from the output timer; only the flag handling is checked here. */
    TEST_ASSERT_FALSE(icm_alerts_take_button_press());
}

void app_main(void)
{
    vTaskDelay(pdMS_TO_TICKS(2000));   /* let the serial monitor connect */
    UNITY_BEGIN();
    RUN_TEST(test_pattern_critical_is_continuous);
    RUN_TEST(test_pattern_urgent_pulses_for_3_s_every_30_s);
    RUN_TEST(test_pattern_warning_is_two_beeps_every_30_s);
    RUN_TEST(test_pattern_info_is_silent);
    RUN_TEST(test_set_sends_alert_once);
    RUN_TEST(test_level_change_sends_again);
    RUN_TEST(test_identity_is_type_mac_and_detail);
    RUN_TEST(test_clear_sends_clear_only_when_active);
    RUN_TEST(test_clear_type_and_clear_mac);
    RUN_TEST(test_bad_arguments_are_ignored);
    RUN_TEST(test_full_table_drops_the_new_alert);
    RUN_TEST(test_alerts_reply_lines);
    RUN_TEST(test_age_counts_seconds);
    RUN_TEST(test_no_alerts_means_buzzer_and_led_off);
    RUN_TEST(test_info_is_a_steady_led_and_no_sound);
    RUN_TEST(test_critical_sounds_and_the_led_flashes);
    RUN_TEST(test_silence_stops_the_buzzer_not_the_alert);
    RUN_TEST(test_silence_all_silences_every_sounding_alert);
    RUN_TEST(test_silenced_critical_sounds_again_after_5_minutes);
    RUN_TEST(test_silenced_urgent_stays_quiet);
    RUN_TEST(test_button_press_is_taken_once);
    UNITY_END();
}
