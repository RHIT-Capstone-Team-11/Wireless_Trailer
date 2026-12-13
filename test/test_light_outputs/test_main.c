/*
 * On-board tests for light_outputs (OTM lamp outputs). Run with: pio test -e otm_test
 *
 * Bench wiring (see docs/tests/light_outputs.md):
 *   GPIO11 (running output)         -> jumper -> GPIO1  (TEST_READBACK_PIN_RUNNING)
 *   GPIO12 (right stop/turn output) -> jumper -> GPIO2  (TEST_READBACK_PIN_STOP_TURN_R)
 *   GPIO13 (left stop/turn output)  -> jumper -> GPIO14 (TEST_READBACK_PIN_STOP_TURN_L)
 * Optional LEDs (with ~330 ohm resistors) on GPIO11-13 to watch the outputs.
 *
 * Tests run in order: the "before init" test must stay first.
 * The timeout test takes ~61 s.
 */

#include <stdbool.h>
#include <stdint.h>

#include <unity.h>

#include "driver/gpio.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "light_outputs.h"

#ifndef TEST_READBACK_PIN_RUNNING
#error "Set TEST_READBACK_PIN_RUNNING in platformio.ini build_flags"
#endif
#ifndef TEST_READBACK_PIN_STOP_TURN_R
#error "Set TEST_READBACK_PIN_STOP_TURN_R in platformio.ini build_flags"
#endif
#ifndef TEST_READBACK_PIN_STOP_TURN_L
#error "Set TEST_READBACK_PIN_STOP_TURN_L in platformio.ini build_flags"
#endif

#define SETTLE_MS   (2U)    /* time for a pin change to show on the read-back pin */

/* ---------------------------------------------------------------------------
 * Helpers
 * ------------------------------------------------------------------------- */

static void readback_init(void)
{
    const gpio_config_t cfg = {
        .pin_bit_mask = (1ULL << (uint32_t)TEST_READBACK_PIN_RUNNING) |
                        (1ULL << (uint32_t)TEST_READBACK_PIN_STOP_TURN_R) |
                        (1ULL << (uint32_t)TEST_READBACK_PIN_STOP_TURN_L),
        .mode         = GPIO_MODE_INPUT,
        .pull_up_en   = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_ENABLE,   /* reads 0 if a jumper is missing */
        .intr_type    = GPIO_INTR_DISABLE,
    };
    TEST_ASSERT_EQUAL(ESP_OK, gpio_config(&cfg));
}

static void settle(void)
{
    vTaskDelay(pdMS_TO_TICKS(SETTLE_MS) + 1);
}

static int read_running(void)
{
    return gpio_get_level((gpio_num_t)TEST_READBACK_PIN_RUNNING);
}

static int read_right(void)
{
    return gpio_get_level((gpio_num_t)TEST_READBACK_PIN_STOP_TURN_R);
}

static int read_left(void)
{
    return gpio_get_level((gpio_num_t)TEST_READBACK_PIN_STOP_TURN_L);
}

static trailer_light_state_t make_state(bool left, bool right, bool running)
{
    trailer_light_state_t s = { .raw = 0U };
    s.flags.left    = left    ? 1U : 0U;
    s.flags.right   = right   ? 1U : 0U;
    s.flags.running = running ? 1U : 0U;
    return s;
}

/* Apply mask + state, then check the three outputs on the read-back pins. */
static void check_outputs(trailer_signal_mask_t mask, bool left, bool right, bool running,
                          int expect_running, int expect_right, int expect_left)
{
    TEST_ASSERT_EQUAL(ESP_OK, light_outputs_set_mask(mask));
    light_outputs_set(make_state(left, right, running));
    settle();
    TEST_ASSERT_EQUAL_MESSAGE(expect_running, read_running(), "running output");
    TEST_ASSERT_EQUAL_MESSAGE(expect_right, read_right(), "right stop/turn output");
    TEST_ASSERT_EQUAL_MESSAGE(expect_left, read_left(), "left stop/turn output");
}

void setUp(void) {}
void tearDown(void) {}

/* ---------------------------------------------------------------------------
 * Tests: before init (must run first)
 * ------------------------------------------------------------------------- */

static void test_before_init_returns_invalid_state(void)
{
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, light_outputs_set_mask(TRAILER_SIGNAL_RUN));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, light_outputs_set_single(LIGHT_OUTPUT_PIN_RUNNING, true));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, light_outputs_identify_start());
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, light_outputs_identify_stop());
    TEST_ASSERT_FALSE(light_outputs_is_identifying());
    TEST_ASSERT_EQUAL_UINT8(0U, light_outputs_get_current().raw);
}

/* ---------------------------------------------------------------------------
 * Tests: init
 * ------------------------------------------------------------------------- */

static void test_init_all_off(void)
{
    TEST_ASSERT_EQUAL(ESP_OK, light_outputs_init());
    settle();
    TEST_ASSERT_EQUAL(0, read_running());
    TEST_ASSERT_EQUAL(0, read_right());
    TEST_ASSERT_EQUAL(0, read_left());
}

static void test_init_twice_ok(void)
{
    TEST_ASSERT_EQUAL(ESP_OK, light_outputs_init());
}

/* ---------------------------------------------------------------------------
 * Tests: decision logic, through the pins
 *   check_outputs(mask, left, right, running, expect_running, expect_right, expect_left)
 * ------------------------------------------------------------------------- */

static void test_mask_none_all_off(void)
{
    check_outputs(TRAILER_SIGNAL_NONE, true, true, true, 0, 0, 0);
}

static void test_mask_run(void)
{
    check_outputs(TRAILER_SIGNAL_RUN, false, false, true,  1, 0, 0);
    check_outputs(TRAILER_SIGNAL_RUN, true,  true,  false, 0, 0, 0);
    check_outputs(TRAILER_SIGNAL_RUN, false, false, false, 0, 0, 0);
}

static void test_mask_left(void)
{
    check_outputs(TRAILER_SIGNAL_LEFT, true,  false, false, 0, 0, 1);
    check_outputs(TRAILER_SIGNAL_LEFT, false, true,  false, 0, 0, 0);
    check_outputs(TRAILER_SIGNAL_LEFT, false, false, true,  0, 0, 0);
}

static void test_mask_right(void)
{
    check_outputs(TRAILER_SIGNAL_RIGHT, false, true,  false, 0, 1, 0);
    check_outputs(TRAILER_SIGNAL_RIGHT, true,  false, false, 0, 0, 0);
}

static void test_mask_run_left(void)   /* combined left tail/brake lamp */
{
    check_outputs(TRAILER_SIGNAL_RUN | TRAILER_SIGNAL_LEFT, true,  false, true,  1, 0, 1);
    check_outputs(TRAILER_SIGNAL_RUN | TRAILER_SIGNAL_LEFT, false, true,  true,  1, 0, 0);
    check_outputs(TRAILER_SIGNAL_RUN | TRAILER_SIGNAL_LEFT, true,  false, false, 0, 0, 1);
}

static void test_mask_run_right(void)  /* combined right tail/brake lamp */
{
    check_outputs(TRAILER_SIGNAL_RUN | TRAILER_SIGNAL_RIGHT, true,  false, true, 1, 0, 0);
    check_outputs(TRAILER_SIGNAL_RUN | TRAILER_SIGNAL_RIGHT, false, true,  true, 1, 1, 0);
}

static void test_mask_backup_only_stays_off(void)   /* no backup bit in the light state yet */
{
    check_outputs(TRAILER_SIGNAL_BACKUP, true, true, true, 0, 0, 0);
}

static void test_set_mask_applies_immediately(void)
{
    TEST_ASSERT_EQUAL(ESP_OK, light_outputs_set_mask(TRAILER_SIGNAL_NONE));
    light_outputs_set(make_state(false, false, true));
    settle();
    TEST_ASSERT_EQUAL(0, read_running());

    TEST_ASSERT_EQUAL(ESP_OK, light_outputs_set_mask(TRAILER_SIGNAL_RUN));   /* no set() call */
    settle();
    TEST_ASSERT_EQUAL(1, read_running());
}

/* ---------------------------------------------------------------------------
 * Tests: get_current and set_single
 * ------------------------------------------------------------------------- */

static void test_get_current_returns_last_state(void)
{
    const trailer_light_state_t s = make_state(true, false, true);
    light_outputs_set(s);
    TEST_ASSERT_EQUAL_UINT8(s.raw, light_outputs_get_current().raw);
}

static void test_set_single_rejects_bad_pins(void)
{
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, light_outputs_set_single(-1, true));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, light_outputs_set_single(LIGHT_OUTPUT_PIN_BACKUP, true));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, light_outputs_set_single(7, true));
}

static void test_set_single_drives_pin(void)
{
    TEST_ASSERT_EQUAL(ESP_OK, light_outputs_set_mask(TRAILER_SIGNAL_NONE));
    light_outputs_set(make_state(false, false, false));

    TEST_ASSERT_EQUAL(ESP_OK, light_outputs_set_single(LIGHT_OUTPUT_PIN_STOP_TURN_L, true));
    settle();
    TEST_ASSERT_EQUAL(1, read_left());
    TEST_ASSERT_EQUAL(0, read_right());
    TEST_ASSERT_EQUAL(0, read_running());

    TEST_ASSERT_EQUAL(ESP_OK, light_outputs_set_single(LIGHT_OUTPUT_PIN_STOP_TURN_L, false));
    settle();
    TEST_ASSERT_EQUAL(0, read_left());
}

/* ---------------------------------------------------------------------------
 * Tests: identify flash
 * ------------------------------------------------------------------------- */

/* Sample the running read-back for ~1.2 s and count level changes (2 Hz blink = ~4-5 changes). */
static uint32_t count_toggles(void)
{
    uint32_t toggles = 0U;
    int last = read_running();

    for (uint32_t i = 0U; i < 24U; i++) {
        vTaskDelay(pdMS_TO_TICKS(50));
        const int now = read_running();
        TEST_ASSERT_EQUAL_MESSAGE(now, read_right(), "outputs must blink together");
        TEST_ASSERT_EQUAL_MESSAGE(now, read_left(), "outputs must blink together");
        if (now != last) {
            toggles++;
        }
        last = now;
    }
    return toggles;
}

static void test_identify_blinks_and_stop_restores(void)
{
    TEST_ASSERT_EQUAL(ESP_OK, light_outputs_set_mask(TRAILER_SIGNAL_RUN));
    light_outputs_set(make_state(false, false, false));

    TEST_ASSERT_EQUAL(ESP_OK, light_outputs_identify_start());
    TEST_ASSERT_TRUE(light_outputs_is_identifying());
    TEST_ASSERT_GREATER_OR_EQUAL_UINT32(3U, count_toggles());

    /* a new state during the blink is saved but not shown */
    light_outputs_set(make_state(false, false, true));
    TEST_ASSERT_TRUE(light_outputs_is_identifying());
    TEST_ASSERT_GREATER_OR_EQUAL_UINT32(3U, count_toggles());

    TEST_ASSERT_EQUAL(ESP_OK, light_outputs_identify_stop());
    TEST_ASSERT_FALSE(light_outputs_is_identifying());
    settle();
    TEST_ASSERT_EQUAL(1, read_running());     /* held state now shown */
    TEST_ASSERT_EQUAL(0, read_right());
    TEST_ASSERT_EQUAL(0, read_left());
}

static void test_identify_restart_while_blinking(void)
{
    TEST_ASSERT_EQUAL(ESP_OK, light_outputs_identify_start());
    TEST_ASSERT_EQUAL(ESP_OK, light_outputs_identify_start());
    TEST_ASSERT_TRUE(light_outputs_is_identifying());
    TEST_ASSERT_EQUAL(ESP_OK, light_outputs_identify_stop());
    TEST_ASSERT_FALSE(light_outputs_is_identifying());
}

static void test_identify_times_out(void)   /* ~61 s */
{
    TEST_ASSERT_EQUAL(ESP_OK, light_outputs_set_mask(TRAILER_SIGNAL_RUN | TRAILER_SIGNAL_LEFT));
    light_outputs_set(make_state(true, false, false));

    TEST_ASSERT_EQUAL(ESP_OK, light_outputs_identify_start());
    vTaskDelay(pdMS_TO_TICKS(LIGHT_OUTPUT_IDENTIFY_TIMEOUT_MS + 1000U));

    TEST_ASSERT_FALSE(light_outputs_is_identifying());
    settle();
    TEST_ASSERT_EQUAL(0, read_running());     /* restored: running off */
    TEST_ASSERT_EQUAL(1, read_left());        /* restored: left on */
    TEST_ASSERT_EQUAL(0, read_right());
}

/* ---------------------------------------------------------------------------
 * Runner
 * ------------------------------------------------------------------------- */

void app_main(void)
{
    vTaskDelay(pdMS_TO_TICKS(2000));   /* give the serial monitor time to connect */
    readback_init();

    UNITY_BEGIN();

    RUN_TEST(test_before_init_returns_invalid_state);   /* must stay first */

    RUN_TEST(test_init_all_off);
    RUN_TEST(test_init_twice_ok);

    RUN_TEST(test_mask_none_all_off);
    RUN_TEST(test_mask_run);
    RUN_TEST(test_mask_left);
    RUN_TEST(test_mask_right);
    RUN_TEST(test_mask_run_left);
    RUN_TEST(test_mask_run_right);
    RUN_TEST(test_mask_backup_only_stays_off);
    RUN_TEST(test_set_mask_applies_immediately);

    RUN_TEST(test_get_current_returns_last_state);
    RUN_TEST(test_set_single_rejects_bad_pins);
    RUN_TEST(test_set_single_drives_pin);

    RUN_TEST(test_identify_blinks_and_stop_restores);
    RUN_TEST(test_identify_restart_while_blinking);
    RUN_TEST(test_identify_times_out);

    UNITY_END();
}
