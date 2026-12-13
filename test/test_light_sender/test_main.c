/*
 * On-board tests for light_sender (ICM): light packets go out on every input change and every 50 ms.
 *
 *   pio test -e icm_test -f test_light_sender
 *
 * Bench wiring: the same three jumpers as test_vehicle_inputs (docs/tests/vehicle_inputs.md):
 *   GPIO11 (TEST_DRIVE_PIN_LEFT)    -> jumper -> GPIO10 (VEHICLE_INPUT_PIN_LEFT)
 *   GPIO12 (TEST_DRIVE_PIN_RIGHT)   -> jumper -> GPIO9  (VEHICLE_INPUT_PIN_RIGHT)
 *   GPIO13 (TEST_DRIVE_PIN_RUNNING) -> jumper -> GPIO4  (VEHICLE_INPUT_PIN_PARK)
 *
 * No OTM is needed: with no paired OTMs the send does nothing on the radio, and the test counts the
 * sender's packets through its test hook. Whether OTMs receive them is the two-board checklist
 * (docs/tests/light_path.md).
 */

#include <stdbool.h>
#include <stdint.h>

#include <unity.h>

#include "driver/gpio.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "light_sender.h"
#include "vehicle_inputs.h"

#ifndef TEST_DRIVE_PIN_LEFT
#error "Set TEST_DRIVE_PIN_LEFT in platformio.ini build_flags"
#endif
#ifndef TEST_DRIVE_PIN_RIGHT
#error "Set TEST_DRIVE_PIN_RIGHT in platformio.ini build_flags"
#endif
#ifndef TEST_DRIVE_PIN_RUNNING
#error "Set TEST_DRIVE_PIN_RUNNING in platformio.ini build_flags"
#endif

#define SETTLE_MS               (40U)   /* inputs settle well within this (test_vehicle_inputs) */
#define RATE_WINDOW_MS          (2000U)
/* vehicle_inputs sees a change within 2 samples + 3 ms (13 ms); the sender then sends at once. */
#define MAX_CHANGE_TO_SEND_US   ((((uint32_t)VEHICLE_INPUT_SAMPLE_PERIOD_MS * 2000U) + 3000U) + 2000U)

void setUp(void) {}
void tearDown(void) {}

static void drive_init(void)
{
    const gpio_config_t cfg = {
        .pin_bit_mask = (1ULL << (uint32_t)TEST_DRIVE_PIN_LEFT) |
                        (1ULL << (uint32_t)TEST_DRIVE_PIN_RIGHT) |
                        (1ULL << (uint32_t)TEST_DRIVE_PIN_RUNNING),
        .mode         = GPIO_MODE_OUTPUT,
        .pull_up_en   = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type    = GPIO_INTR_DISABLE,
    };
    TEST_ASSERT_EQUAL(ESP_OK, gpio_config(&cfg));
}

static void drive(bool left, bool right, bool running)
{
    TEST_ASSERT_EQUAL(ESP_OK, gpio_set_level((gpio_num_t)TEST_DRIVE_PIN_LEFT,    left    ? 1U : 0U));
    TEST_ASSERT_EQUAL(ESP_OK, gpio_set_level((gpio_num_t)TEST_DRIVE_PIN_RIGHT,   right   ? 1U : 0U));
    TEST_ASSERT_EQUAL(ESP_OK, gpio_set_level((gpio_num_t)TEST_DRIVE_PIN_RUNNING, running ? 1U : 0U));
}

static bool sent_state_is(bool left, bool right, bool running)
{
    const trailer_light_state_t s = light_sender_test_last_state();
    return ((s.flags.left != 0U) == left) && ((s.flags.right != 0U) == right) &&
           ((s.flags.running != 0U) == running);
}

/* ---------------------------------------------------------------------------
 * Tests
 * ------------------------------------------------------------------------- */

static void test_init(void)
{
    drive_init();
    drive(false, false, false);
    TEST_ASSERT_EQUAL(ESP_OK, vehicle_inputs_init());
    TEST_ASSERT_EQUAL(ESP_OK, light_sender_init());
    TEST_ASSERT_EQUAL(ESP_OK, light_sender_init());   /* again: no second task */
    vTaskDelay(pdMS_TO_TICKS(SETTLE_MS));
    TEST_ASSERT_TRUE(sent_state_is(false, false, false));
}

/* Steady inputs: one packet every 50 ms, so 40 in 2 s (one either way for where the window falls). */
static void test_repeat_every_50_ms(void)
{
    const uint32_t start = light_sender_test_send_count();
    vTaskDelay(pdMS_TO_TICKS(RATE_WINDOW_MS));
    const uint32_t sent = light_sender_test_send_count() - start;
    const uint32_t expected = RATE_WINDOW_MS / LIGHT_SENDER_PERIOD_MS;
    TEST_ASSERT_UINT32_WITHIN(1U, expected, sent);
}

/* A change goes out at once, not at the next 50 ms repeat. */
static void check_change_is_sent_fast(bool left, bool right, bool running)
{
    vTaskDelay(pdMS_TO_TICKS(SETTLE_MS));
    const int64_t start_us = esp_timer_get_time();
    drive(left, right, running);
    while (!sent_state_is(left, right, running) &&
           ((uint64_t)(esp_timer_get_time() - start_us) < 200000U)) {
        vTaskDelay(1);
    }
    /* Unity here has no 64-bit asserts: a 32-bit microsecond count covers 71 minutes. */
    const uint32_t took_us = (uint32_t)(esp_timer_get_time() - start_us);
    TEST_ASSERT_TRUE_MESSAGE(sent_state_is(left, right, running), "new state never sent");
    /* One RTOS tick (10 ms) extra: the loop above only looks once per tick. */
    TEST_ASSERT_LESS_OR_EQUAL_UINT32(MAX_CHANGE_TO_SEND_US + ((uint32_t)portTICK_PERIOD_MS * 1000U), took_us);
}

static void test_each_signal_sent_fast(void)
{
    check_change_is_sent_fast(true,  false, false);   /* left on */
    check_change_is_sent_fast(false, false, false);   /* left off */
    check_change_is_sent_fast(false, true,  false);   /* right on */
    check_change_is_sent_fast(false, false, true);    /* right off, running on */
    check_change_is_sent_fast(true,  true,  true);    /* all on */
    check_change_is_sent_fast(false, false, false);   /* all off */
}

/* Blinking at 1.5 Hz for 3 s (a turn signal): every on and off goes out, and the repeat keeps going. */
static void test_blinking_signal(void)
{
    const uint32_t start = light_sender_test_send_count();
    for (uint32_t i = 0U; i < 9U; i++) {
        check_change_is_sent_fast(true, false, false);
        vTaskDelay(pdMS_TO_TICKS(333U - SETTLE_MS));
        check_change_is_sent_fast(false, false, false);
        vTaskDelay(pdMS_TO_TICKS(333U - SETTLE_MS));
    }
    const uint32_t sent = light_sender_test_send_count() - start;
    TEST_ASSERT_GREATER_OR_EQUAL_UINT32(9U * 2U, sent);   /* at least one per change, plus repeats */
}

/* ---------------------------------------------------------------------------
 * Runner
 * ------------------------------------------------------------------------- */

void app_main(void)
{
    vTaskDelay(pdMS_TO_TICKS(2000));   /* give the serial monitor time to connect */

    UNITY_BEGIN();
    RUN_TEST(test_init);   /* must stay first */
    RUN_TEST(test_repeat_every_50_ms);
    RUN_TEST(test_each_signal_sent_fast);
    RUN_TEST(test_blinking_signal);
    UNITY_END();

    /* Leave the inputs off (outside a test: no asserts). */
    (void)gpio_set_level((gpio_num_t)TEST_DRIVE_PIN_LEFT, 0U);
    (void)gpio_set_level((gpio_num_t)TEST_DRIVE_PIN_RIGHT, 0U);
    (void)gpio_set_level((gpio_num_t)TEST_DRIVE_PIN_RUNNING, 0U);
}
