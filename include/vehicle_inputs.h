#pragma once

#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"
#include "comm_protocol.h"  // For trailer_light_state_t
#include "board_config.h"   // VEHICLE_INPUT_PIN_* and input thresholds (pins moved there)

/*
 * vehicle_inputs - ICM inputs from the truck's trailer module (the reciprocal of light_outputs).
 *
 * Reads the truck's lamp signals through the input dividers with the ADC, every
 * VEHICLE_INPUT_SAMPLE_PERIOD_MS, and turns them into a trailer_light_state_t:
 *   left    = VEHICLE_INPUT_PIN_LEFT
 *   right   = VEHICLE_INPUT_PIN_RIGHT
 *   running = VEHICLE_INPUT_PIN_PARK
 * Backup (VEHICLE_INPUT_PIN_REVERSE) is read as off until it is wired (system_plan item 20).
 *
 * Each input has hysteresis: ON above VEHICLE_INPUT_ON_THRESHOLD_MV, OFF below
 * VEHICLE_INPUT_OFF_THRESHOLD_MV (at the truck wire), unchanged in between.
 * No check-pulse filter yet (system_plan item 18): it is added after the TRM outputs are scoped.
 */

/**
 * @brief Callback invoked whenever an input light signal state changes.
 *
 * Runs in the vehicle_inputs sampling task: keep it short and don't block (e.g. queue the
 * ESP-NOW send). Called once per change, with every signal's new state.
 *
 * @param new_state The new state of all vehicle inputs.
 */
typedef void (*vehicle_inputs_change_cb_t)(trailer_light_state_t new_state);

/**
* @brief Set up the ADC inputs and start sampling. All signals read as off until the first
*        sample (one sample period). Calling it again after it succeeded returns ESP_OK.
*
* @return ESP_OK, ESP_ERR_INVALID_ARG if a configured pin is not an ADC1 pin (ADC2 reads can fail
*         while Wi-Fi/ESP-NOW is running), or an ESP-IDF error from the ADC, timer or task setup.
*/
esp_err_t vehicle_inputs_init(void);

/**
* @brief Latest state of the vehicle inputs. All off before init and before the first sample.
*/
trailer_light_state_t vehicle_inputs_read(void);

/**
* @brief Register the change callback. Can be called before or after init; NULL removes it.
*        If a signal is already on at the first sample, the callback fires for that change too.
*
* @return ESP_OK
*/
esp_err_t vehicle_inputs_call_back(vehicle_inputs_change_cb_t cb);

#ifdef UNIT_TEST
/*
 * Test-only hooks (built only with -DUNIT_TEST) so the tests can check the conversion and the
 * hysteresis with exact voltages, which GPIO jumpers (0 V / 3.3 V only) can't produce.
 */

/** @brief Voltage at the truck wire (mV) for a voltage at the ADC pin (mV), through the divider. */
uint32_t vehicle_inputs_test_truck_mv(uint32_t pin_mv);

/** @brief New on/off state for one input, given its previous state and the truck-wire voltage. */
bool vehicle_inputs_test_hysteresis(bool was_on, uint32_t truck_mv);
#endif
