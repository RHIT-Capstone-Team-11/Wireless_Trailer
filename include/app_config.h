#pragma once

#include <stdint.h>
#include "esp_err.h"

/*
 * Signal mask: which truck signals this OTM's lamp follows (set during pairing). A lamp can follow
 * more than one, e.g. RUN | LEFT for a combined tail/brake lamp. Bits line up with
 * trailer_light_state_t.flags (left = bit 0, right = bit 1, running = bit 2); BACKUP uses bit 3,
 * which is still a reserved bit in the light state.
 * 0 = follows nothing (not assigned yet).
 */
typedef uint8_t trailer_signal_mask_t;

#define TRAILER_SIGNAL_LEFT     ((trailer_signal_mask_t)0x01U)
#define TRAILER_SIGNAL_RIGHT    ((trailer_signal_mask_t)0x02U)
#define TRAILER_SIGNAL_RUN      ((trailer_signal_mask_t)0x04U)
#define TRAILER_SIGNAL_BACKUP   ((trailer_signal_mask_t)0x08U)
#define TRAILER_SIGNAL_NONE     ((trailer_signal_mask_t)0x00U)

/**
 * @brief Read this OTM's signal mask from NVS.
 * @return The saved mask, or TRAILER_SIGNAL_NONE if none is saved.
 */
trailer_signal_mask_t app_config_get_signal_mask(void);

/**
 * @brief Save this OTM's signal mask to NVS.
 */
esp_err_t app_config_set_signal_mask(trailer_signal_mask_t mask);