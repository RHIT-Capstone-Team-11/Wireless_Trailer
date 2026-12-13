/*
 * On-board tests for otm_status (OTM): feed and supercap readings, the 1 s report, a report at once when
 * a feed changes, and POWER_LOST resent until acknowledged.
 *
 *   pio test -e otm_test -f test_otm_status
 *
 * Bench wiring (jumpers; 3.3 V on a feed pin reads as about 25 V at the feed, so "present"):
 *   GPIO11 (TEST_DRIVE_PIN_FEED_A) -> jumper -> GPIO4 (OTM_FEED_A_PIN)
 *   GPIO12 (TEST_DRIVE_PIN_FEED_B) -> jumper -> GPIO5 (OTM_FEED_B_PIN)
 *   GPIO13 (TEST_DRIVE_PIN_CAP)    -> jumper -> GPIO7 (OTM_CAP_PIN)
 * These are the light_outputs pins; this suite doesn't start light_outputs, so it can drive them.
 *
 * The ICM is a MAC with no board behind it: reports are sent but never acknowledged, which is what the
 * POWER_LOST resend test needs.
 */

#include <stdbool.h>
#include <stdint.h>

#include <unity.h>

#include "driver/gpio.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs_flash.h"

#include "board_config.h"
#include "comm_protocol.h"
#include "otm_status.h"
#include "trailer_wireless.h"

#ifndef TEST_DRIVE_PIN_FEED_A
#define TEST_DRIVE_PIN_FEED_A   (11)
#endif
#ifndef TEST_DRIVE_PIN_FEED_B
#define TEST_DRIVE_PIN_FEED_B   (12)
#endif
#ifndef TEST_DRIVE_PIN_CAP
#define TEST_DRIVE_PIN_CAP      (13)
#endif

#define SETTLE_MS   (60U)   /* several 10 ms samples */

static const uint8_t s_fake_icm[6] = { 0x24U, 0x0AU, 0xC4U, 0x77U, 0x88U, 0x99U };
static esp_err_t s_nvs_init_result = ESP_FAIL;

void setUp(void) {}
void tearDown(void) {}

static void drive(bool feed_a, bool feed_b, bool cap)
{
    TEST_ASSERT_EQUAL(ESP_OK, gpio_set_level((gpio_num_t)TEST_DRIVE_PIN_FEED_A, feed_a ? 1U : 0U));
    TEST_ASSERT_EQUAL(ESP_OK, gpio_set_level((gpio_num_t)TEST_DRIVE_PIN_FEED_B, feed_b ? 1U : 0U));
    TEST_ASSERT_EQUAL(ESP_OK, gpio_set_level((gpio_num_t)TEST_DRIVE_PIN_CAP, cap ? 1U : 0U));
}

/* ---------------------------------------------------------------------------
 * Pure logic (no wiring)
 * ------------------------------------------------------------------------- */

static void test_divider_math(void)
{
    /* 10k / 1.5k: feed = pin x 11.5 / 1.5 */
    TEST_ASSERT_UINT32_WITHIN(5U, 11998U, otm_status_test_feed_mv(1565U));   /* 12 V */
    TEST_ASSERT_UINT32_WITHIN(5U, 8970U, otm_status_test_feed_mv(1170U));    /* 9 V threshold */
    TEST_ASSERT_EQUAL_UINT32(0U, otm_status_test_feed_mv(0U));
}

static void test_feed_hysteresis(void)
{
    TEST_ASSERT_TRUE(otm_status_test_feed_present(false, 9001U));
    TEST_ASSERT_FALSE(otm_status_test_feed_present(false, 9000U));
    TEST_ASSERT_TRUE(otm_status_test_feed_present(true, 6000U));     /* in the band: stays present */
    TEST_ASSERT_FALSE(otm_status_test_feed_present(true, 5999U));
    TEST_ASSERT_FALSE(otm_status_test_feed_present(false, 7500U));   /* in the band: stays absent */
}

/* ---------------------------------------------------------------------------
 * On the board (jumpers)
 * ------------------------------------------------------------------------- */

static void test_init_and_readings(void)
{
    TEST_ASSERT_EQUAL(ESP_OK, s_nvs_init_result);
    const gpio_config_t cfg = {
        .pin_bit_mask = (1ULL << (uint32_t)TEST_DRIVE_PIN_FEED_A) | (1ULL << (uint32_t)TEST_DRIVE_PIN_FEED_B) |
                        (1ULL << (uint32_t)TEST_DRIVE_PIN_CAP),
        .mode         = GPIO_MODE_OUTPUT,
        .pull_up_en   = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type    = GPIO_INTR_DISABLE,
    };
    TEST_ASSERT_EQUAL(ESP_OK, gpio_config(&cfg));
    drive(true, true, true);

    TEST_ASSERT_EQUAL(ESP_OK, trailer_wireless_init());
    TEST_ASSERT_EQUAL(ESP_OK, trailer_wireless_set_cab(s_fake_icm));   /* "paired", so reports go out */
    TEST_ASSERT_EQUAL(ESP_OK, otm_status_init());
    vTaskDelay(pdMS_TO_TICKS(SETTLE_MS));

    uint8_t feeds = 0U;
    uint16_t cap_mv = 0U;
    TEST_ASSERT_TRUE(otm_status_get(&feeds, &cap_mv));
    TEST_ASSERT_EQUAL_HEX8(COMM_FEED_A | COMM_FEED_B, feeds);
    /* 3.3 V at the pin through 100k / 100k reads as about 6.6 V (the ADC tops out near 3.1 V). */
    TEST_ASSERT_GREATER_THAN_UINT16(5500U, cap_mv);

    drive(true, true, false);
    vTaskDelay(pdMS_TO_TICKS(SETTLE_MS));
    TEST_ASSERT_TRUE(otm_status_get(NULL, &cap_mv));
    TEST_ASSERT_LESS_THAN_UINT16(300U, cap_mv);
}

static void test_report_every_second(void)
{
    const uint32_t start = otm_status_test_send_count();
    vTaskDelay(pdMS_TO_TICKS(3000));
    TEST_ASSERT_UINT32_WITHIN(1U, 3U, otm_status_test_send_count() - start);
}

static void test_feed_change_reported_at_once(void)
{
    vTaskDelay(pdMS_TO_TICKS(200));
    const uint32_t start = otm_status_test_send_count();
    drive(true, false, false);                                      /* feed B lost */
    vTaskDelay(pdMS_TO_TICKS(SETTLE_MS));
    TEST_ASSERT_GREATER_THAN_UINT32(start, otm_status_test_send_count());
    TEST_ASSERT_EQUAL_HEX8(COMM_FEED_A, otm_status_test_last_feeds());

    drive(true, true, false);                                       /* back */
    vTaskDelay(pdMS_TO_TICKS(SETTLE_MS));
    TEST_ASSERT_EQUAL_HEX8(COMM_FEED_A | COMM_FEED_B, otm_status_test_last_feeds());
}

static void test_power_lost_resent_until_acked(void)
{
    const uint32_t start = otm_status_test_send_count();
    drive(false, false, false);                                     /* both feeds gone */
    vTaskDelay(pdMS_TO_TICKS(500));
    const uint32_t sent = otm_status_test_send_count() - start;
    /* No ICM acknowledges, so it keeps resending every 20 ms: about 25 in 500 ms. */
    TEST_ASSERT_GREATER_OR_EQUAL_UINT32(15U, sent);
    TEST_ASSERT_LESS_OR_EQUAL_UINT32(30U, sent);
    TEST_ASSERT_EQUAL_HEX8(0U, otm_status_test_last_feeds());

    drive(true, true, false);                                       /* power back: normal reports */
    vTaskDelay(pdMS_TO_TICKS(SETTLE_MS));
    const uint32_t after = otm_status_test_send_count();
    vTaskDelay(pdMS_TO_TICKS(1500));
    TEST_ASSERT_LESS_OR_EQUAL_UINT32(2U, otm_status_test_send_count() - after);
}

/* ---------------------------------------------------------------------------
 * Runner
 * ------------------------------------------------------------------------- */

void app_main(void)
{
    vTaskDelay(pdMS_TO_TICKS(2000));   /* give the serial monitor time to connect */

    s_nvs_init_result = nvs_flash_init();   /* Wi-Fi needs NVS */
    if ((s_nvs_init_result == ESP_ERR_NVS_NO_FREE_PAGES) ||
        (s_nvs_init_result == ESP_ERR_NVS_NEW_VERSION_FOUND)) {
        (void)nvs_flash_erase();
        s_nvs_init_result = nvs_flash_init();
    }

    UNITY_BEGIN();
    RUN_TEST(test_divider_math);
    RUN_TEST(test_feed_hysteresis);
    RUN_TEST(test_init_and_readings);
    RUN_TEST(test_report_every_second);
    RUN_TEST(test_feed_change_reported_at_once);
    RUN_TEST(test_power_lost_resent_until_acked);
    UNITY_END();

    (void)gpio_set_level((gpio_num_t)TEST_DRIVE_PIN_FEED_A, 0U);
    (void)gpio_set_level((gpio_num_t)TEST_DRIVE_PIN_FEED_B, 0U);
    (void)gpio_set_level((gpio_num_t)TEST_DRIVE_PIN_CAP, 0U);
}
