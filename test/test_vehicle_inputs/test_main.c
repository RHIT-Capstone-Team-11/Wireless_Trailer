/*
 * On-board tests for vehicle_inputs (ICM inputs). Run with: pio test -e icm_test
 *
 * Bench wiring (see docs/tests/vehicle_inputs.md): a jumper from a spare output straight to each
 * input pin, so the input sees a clean 0 V (off) or 3.3 V (on):
 *   GPIO11 (TEST_DRIVE_PIN_LEFT)    -> jumper -> GPIO10 (VEHICLE_INPUT_PIN_LEFT)
 *   GPIO12 (TEST_DRIVE_PIN_RIGHT)   -> jumper -> GPIO9 (VEHICLE_INPUT_PIN_RIGHT)
 *   GPIO13 (TEST_DRIVE_PIN_RUNNING) -> jumper -> GPIO4 (VEHICLE_INPUT_PIN_PARK)
 * Breadboard dividers can stay in place (jumper to the pin itself, not through the 56k); keep the
 * bench PSU off or at 0 V while these tests run.
 *
 * The thresholds and hysteresis are tested with exact voltages through the UNIT_TEST hooks, since
 * jumpers only give 0 V or 3.3 V. The real ADC is checked by the PSU sweep in the test doc.
 *
 * Tests run in order: the "before init" test must stay first.
 */

#include <stdbool.h>
#include <stdint.h>

#include <unity.h>

#include "driver/gpio.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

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

/* Long enough for a few samples (10 ms FreeRTOS tick, 5 ms sample period). */
#define WAIT_FOR_SAMPLES_MS     (40U)

/* A change must show up within two sample periods, plus margin for the ADC reads. */
#define MAX_CHANGE_DELAY_US     (((uint64_t)VEHICLE_INPUT_SAMPLE_PERIOD_MS * 2000U) + 3000U)

/* ---------------------------------------------------------------------------
 * Helpers
 * ------------------------------------------------------------------------- */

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

static void wait_for_samples(void)
{
    vTaskDelay(pdMS_TO_TICKS(WAIT_FOR_SAMPLES_MS) + 1);
}

static trailer_light_state_t make_state(bool left, bool right, bool running)
{
    trailer_light_state_t s = { .raw = 0U };
    s.flags.left    = left    ? 1U : 0U;
    s.flags.right   = right   ? 1U : 0U;
    s.flags.running = running ? 1U : 0U;
    return s;
}

/* Drive the inputs, wait for the sampler, and check the state it reports. */
static void check_inputs(bool left, bool right, bool running)
{
    drive(left, right, running);
    wait_for_samples();
    TEST_ASSERT_EQUAL_UINT8(make_state(left, right, running).raw, vehicle_inputs_read().raw);
}

/* Callback recorder */
static volatile uint32_t s_cb_count = 0U;
static volatile uint8_t  s_cb_last  = 0U;

static void record_change(trailer_light_state_t new_state)
{
    s_cb_count++;
    s_cb_last = new_state.raw;
}

void setUp(void) {}
void tearDown(void) {}

/* ---------------------------------------------------------------------------
 * Tests: before init (must run first)
 * ------------------------------------------------------------------------- */

static void test_before_init_reads_all_off(void)
{
    TEST_ASSERT_EQUAL_UINT8(0U, vehicle_inputs_read().raw);
    TEST_ASSERT_EQUAL(ESP_OK, vehicle_inputs_call_back(NULL));   /* allowed before init */
}

/* ---------------------------------------------------------------------------
 * Tests: init
 * ------------------------------------------------------------------------- */

static void test_init_all_off(void)
{
    drive(false, false, false);
    TEST_ASSERT_EQUAL(ESP_OK, vehicle_inputs_init());
    wait_for_samples();
    TEST_ASSERT_EQUAL_UINT8(0U, vehicle_inputs_read().raw);
}

static void test_init_twice_ok(void)
{
    TEST_ASSERT_EQUAL(ESP_OK, vehicle_inputs_init());
}

/* ---------------------------------------------------------------------------
 * Tests: each input, through the pins
 *   check_inputs(left, right, running)
 * ------------------------------------------------------------------------- */

static void test_left_only(void)
{
    check_inputs(true, false, false);
    check_inputs(false, false, false);
}

static void test_right_only(void)
{
    check_inputs(false, true, false);
    check_inputs(false, false, false);
}

static void test_running_only(void)
{
    check_inputs(false, false, true);
    check_inputs(false, false, false);
}

static void test_combinations(void)
{
    check_inputs(true,  false, true);    /* left turn with running lights */
    check_inputs(false, true,  true);    /* right turn with running lights */
    check_inputs(true,  true,  true);    /* hazards / brake with running lights */
    check_inputs(true,  true,  false);
    check_inputs(false, false, false);
}

/* ---------------------------------------------------------------------------
 * Tests: change callback and timing
 * ------------------------------------------------------------------------- */

static void test_callback_once_per_change(void)
{
    check_inputs(false, false, false);
    s_cb_count = 0U;
    TEST_ASSERT_EQUAL(ESP_OK, vehicle_inputs_call_back(record_change));

    drive(true, false, false);
    wait_for_samples();
    TEST_ASSERT_EQUAL_UINT32(1U, s_cb_count);
    TEST_ASSERT_EQUAL_UINT8(make_state(true, false, false).raw, s_cb_last);

    vTaskDelay(pdMS_TO_TICKS(100));      /* steady input: no more calls */
    TEST_ASSERT_EQUAL_UINT32(1U, s_cb_count);

    drive(true, false, true);            /* a second signal changes */
    wait_for_samples();
    TEST_ASSERT_EQUAL_UINT32(2U, s_cb_count);
    TEST_ASSERT_EQUAL_UINT8(make_state(true, false, true).raw, s_cb_last);

    drive(false, false, false);          /* both off at once: one call */
    wait_for_samples();
    TEST_ASSERT_EQUAL_UINT32(3U, s_cb_count);
    TEST_ASSERT_EQUAL_UINT8(0U, s_cb_last);
}

static void test_callback_null_stops_calls(void)
{
    TEST_ASSERT_EQUAL(ESP_OK, vehicle_inputs_call_back(NULL));
    s_cb_count = 0U;

    check_inputs(true, false, false);
    check_inputs(false, false, false);
    TEST_ASSERT_EQUAL_UINT32(0U, s_cb_count);
}

/* A change must be seen within two sample periods (busy-polls the state). */
static void test_change_seen_within_two_samples(void)
{
    check_inputs(false, false, false);

    drive(true, false, false);
    const int64_t start = esp_timer_get_time();
    int64_t elapsed = 0;
    while ((vehicle_inputs_read().flags.left == 0U) && (elapsed < 100000)) {
        esp_rom_delay_us(200U);
        elapsed = esp_timer_get_time() - start;
    }
    TEST_ASSERT_EQUAL_UINT8_MESSAGE(1U, vehicle_inputs_read().flags.left, "left never turned on");
    /* elapsed is under 100000 us here, so it fits in 32 bits (Unity's 64-bit asserts may be off). */
    TEST_ASSERT_LESS_OR_EQUAL_UINT32((uint32_t)MAX_CHANGE_DELAY_US, (uint32_t)elapsed);

    check_inputs(false, false, false);
}

/* ---------------------------------------------------------------------------
 * Tests: conversion and hysteresis, with exact voltages (UNIT_TEST hooks)
 * ------------------------------------------------------------------------- */

static void test_truck_mv_conversion(void)
{
    if ((VEHICLE_INPUT_DIVIDER_R_TOP_OHM != 56000U) || (VEHICLE_INPUT_DIVIDER_R_BOTTOM_OHM != 8200U)) {
        TEST_IGNORE_MESSAGE("expected values assume the 56k / 8.2k divider in board_config.h");
    }
    TEST_ASSERT_EQUAL_UINT32(0U,     vehicle_inputs_test_truck_mv(0U));
    TEST_ASSERT_EQUAL_UINT32(7829U,  vehicle_inputs_test_truck_mv(1000U));   /* 1000 * 64200 / 8200 */
    TEST_ASSERT_EQUAL_UINT32(6999U,  vehicle_inputs_test_truck_mv(894U));    /* just under 7 V */
    TEST_ASSERT_EQUAL_UINT32(7007U,  vehicle_inputs_test_truck_mv(895U));    /* just over 7 V */
    TEST_ASSERT_EQUAL_UINT32(25836U, vehicle_inputs_test_truck_mv(3300U));   /* full 3.3 V at the pin */
}

static void test_hysteresis_turns_on_above_on_threshold(void)
{
    TEST_ASSERT_TRUE(vehicle_inputs_test_hysteresis(false, VEHICLE_INPUT_ON_THRESHOLD_MV + 1U));
    TEST_ASSERT_FALSE(vehicle_inputs_test_hysteresis(false, VEHICLE_INPUT_ON_THRESHOLD_MV));  /* must be above */
    TEST_ASSERT_TRUE(vehicle_inputs_test_hysteresis(true, 14400U));
}

static void test_hysteresis_turns_off_below_off_threshold(void)
{
    TEST_ASSERT_FALSE(vehicle_inputs_test_hysteresis(true, VEHICLE_INPUT_OFF_THRESHOLD_MV - 1U));
    TEST_ASSERT_TRUE(vehicle_inputs_test_hysteresis(true, VEHICLE_INPUT_OFF_THRESHOLD_MV));   /* must be below */
    TEST_ASSERT_FALSE(vehicle_inputs_test_hysteresis(false, 0U));
}

static void test_hysteresis_band_keeps_state(void)
{
    const uint32_t mid = (VEHICLE_INPUT_ON_THRESHOLD_MV + VEHICLE_INPUT_OFF_THRESHOLD_MV) / 2U;

    TEST_ASSERT_TRUE(vehicle_inputs_test_hysteresis(true, mid));
    TEST_ASSERT_FALSE(vehicle_inputs_test_hysteresis(false, mid));
    TEST_ASSERT_TRUE(vehicle_inputs_test_hysteresis(true, VEHICLE_INPUT_ON_THRESHOLD_MV));
    TEST_ASSERT_FALSE(vehicle_inputs_test_hysteresis(false, VEHICLE_INPUT_OFF_THRESHOLD_MV));
}

/* ---------------------------------------------------------------------------
 * Runner
 * ------------------------------------------------------------------------- */

void app_main(void)
{
    vTaskDelay(pdMS_TO_TICKS(2000));   /* give the serial monitor time to connect */
    drive_init();

    UNITY_BEGIN();

    RUN_TEST(test_before_init_reads_all_off);   /* must stay first */

    RUN_TEST(test_init_all_off);
    RUN_TEST(test_init_twice_ok);

    RUN_TEST(test_left_only);
    RUN_TEST(test_right_only);
    RUN_TEST(test_running_only);
    RUN_TEST(test_combinations);

    RUN_TEST(test_callback_once_per_change);
    RUN_TEST(test_callback_null_stops_calls);
    RUN_TEST(test_change_seen_within_two_samples);

    RUN_TEST(test_truck_mv_conversion);
    RUN_TEST(test_hysteresis_turns_on_above_on_threshold);
    RUN_TEST(test_hysteresis_turns_off_below_off_threshold);
    RUN_TEST(test_hysteresis_band_keeps_state);

    UNITY_END();
}
