#pragma once

#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"
#include "comm_protocol.h"  // For trailer_light_state_t
#include "board_config.h"   // VEHICLE_INPUT_PIN_* and input thresholds (pins moved there)

/**
 * @brief Callback invoked whenever an input light signal state changes.
 * 
 * @param new_state The new state of all vehicle inputs.
 */
typedef void (*vehicle_inputs_change_cb_t)(trailer_light_state_t new_state);

/**
* @brief Initialize GPIO pins for lights
*/
esp_err_t vehicle_inputs_init(void);

/**
* @brief Read inpurs from vehicle
*/
trailer_light_state_t vehicle_inputs_read(void);

/**
* @brief an interrupt when signal changes
*/
esp_err_t vehicle_inputs_call_back(vehicle_inputs_change_cb_t cb);