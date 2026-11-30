#pragma once
#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"
#include "comm_protocol.h"
#include "board_config.h"   // LIGHT_OUTPUT_PIN_* (pins moved there)
#include "app_config.h"     // trailer_signal_mask_t


/**
* @brief Initialize all trialer lights GPIOs and set them to OFF
*/
esp_err_t light_outputs_init(void);

/**
* @brief Set which truck signals this OTM's lamp follows. Call after init (with the mask from NVS)
*        and again whenever pairing or a re-label changes it; takes effect on the next
*        light_outputs_set(). Until called, the mask is TRAILER_SIGNAL_NONE and no output turns on.
*
* @param mask TRAILER_SIGNAL_* bits OR'ed together
*/
esp_err_t light_outputs_set_mask(trailer_signal_mask_t mask);

/**
* @brief Set trialer light states to given signal
*
* @param state Struct containing the current states
*/
void light_outputs_set(trailer_light_state_t state);

/**
* @brief Control specific light
*
* @param pin,on GPIO pin for light, TRUE when on FALSE when off
* @return ESP_OK, or ESP_ERR_INVALID_ARG if pin is not one of the LIGHT_OUTPUT_PIN_* pins
*         (including a pin set to -1 / not connected)
*/
esp_err_t light_outputs_set_single(int8_t pin, bool on);

/**
* @brief Read the current state of lights
*
*/
trailer_light_state_t light_outputs_get_current(void);

/**
* @brief Start the pairing identify flash: all outputs blink together at
*        LIGHT_OUTPUT_IDENTIFY_BLINK_PERIOD_MS, stopping on their own after
*        LIGHT_OUTPUT_IDENTIFY_TIMEOUT_MS. While blinking, light_outputs_set() saves the new state
*        but doesn't show it until the blinking ends.
*/
esp_err_t light_outputs_identify_start(void);

/**
* @brief Stop the identify flash (OTM labeled or pairing ended) and restore the outputs to the last
*        state given to light_outputs_set().
*/
esp_err_t light_outputs_identify_stop(void);

/**
* @brief True while the identify flash is running. False after stop or after the timeout, so the
*        pairing code can report "pairing failed: lamp not selected".
*/
bool light_outputs_is_identifying(void);