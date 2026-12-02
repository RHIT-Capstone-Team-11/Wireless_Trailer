#pragma once

/*
 * Board configuration: every GPIO pin and hardware-tuning value in one place.
 * Change values here only; the rest of the code refers to these names.
 * Each pin value is the GPIO number (e.g. 3 = GPIO3).
 *
 * NOTE: pin numbers below are the values currently used in the code. They do not yet match the
 * ICM / OTM schematics.
 */

/* ---------------------------------------------------------------------------
 * ICM (in-cab module): vehicle inputs from the truck's trailer module
 * ------------------------------------------------------------------------- */
#define VEHICLE_INPUT_PIN_LEFT          (5)
#define VEHICLE_INPUT_PIN_RIGHT         (3)
#define VEHICLE_INPUT_PIN_REVERSE       (-1)  /* not connected (= GPIO_NUM_NC): backup not tapped yet,
                                                 read as off (system_plan item 20, J2 pin 6 empty) */
#define VEHICLE_INPUT_PIN_PARK          (4)

/*
 * Input divider on each vehicle input (ICM schematic): truck signal -> R_TOP -> pin -> R_BOTTOM -> GND.
 * Pin voltage = truck voltage * R_BOTTOM / (R_TOP + R_BOTTOM).
 */
#define VEHICLE_INPUT_DIVIDER_R_TOP_OHM     (56000U)
#define VEHICLE_INPUT_DIVIDER_R_BOTTOM_OHM  (8200U)

/*
 * On/off thresholds, in millivolts at the truck wire (before the divider). Two thresholds give
 * hysteresis so a noisy signal near one level doesn't flicker on/off. Common practice for 12 V
 * automotive lamp signals: on above ~7 V, off below ~3 V. Widen the gap if signals are noisy.
 */
#define VEHICLE_INPUT_ON_THRESHOLD_MV       (7000U)   /* turns ON above this  (~0.89 V at the pin) */
#define VEHICLE_INPUT_OFF_THRESHOLD_MV      (3000U)   /* turns OFF below this (~0.38 V at the pin) */

/*
 * Sampling: every SAMPLE_PERIOD the inputs are read with the ADC, each reading being the average of
 * AVERAGE_COUNT quick conversions, then compared against the thresholds above.
 * - Each input already has an RC filter on the board (100 nF with the divider, ~0.7 ms).
 * - 5 ms is a common automotive input scan rate: fast enough for lamp signals and well under the
 *   50 ms send rate.
 * - 16x averaging per reading is from the ICM schematic note.
 */
#define VEHICLE_INPUT_SAMPLE_PERIOD_MS      (5U)
#define VEHICLE_INPUT_AVERAGE_COUNT         (16U)

/* ---------------------------------------------------------------------------
 * OTM (on-trailer module): lamp outputs (to the lamp driver's IN pins)
 * Which signals drive each output depends on the OTM's assignment from pairing:
 *   running   = assigned RUN    AND running
 *   stop/turn = (assigned LEFT AND left) OR (assigned RIGHT AND right)
 *   backup    = assigned BACKUP AND backup
 * ------------------------------------------------------------------------- */
#define LIGHT_OUTPUT_PIN_RUNNING        (4)
#define LIGHT_OUTPUT_PIN_STOP_TURN      (5)
#define LIGHT_OUTPUT_PIN_BACKUP         (-1)  /* not connected (= GPIO_NUM_NC); */

/* ---------------------------------------------------------------------------
 * OTM: lamp driver (TPS4H160) diagnostics, from OTM Draft 1
 * ------------------------------------------------------------------------- */
#define LAMP_DRIVER_PIN_DIAG_EN         (15)  /* enables fault diagnostics */
#define LAMP_DRIVER_PIN_SEL1            (17)  /* ST1_SEH_N: current-sense channel select */
#define LAMP_DRIVER_PIN_SEL2            (16)  /* ST2_SEL_N: current-sense channel select */
#define LAMP_DRIVER_PIN_FAULT           (18)  /* ST3_FAULT_N: low on a fault */
#define LAMP_DRIVER_PIN_CS              (6)   /* ST4_CS_N: current sense, ADC input */

/* ---------------------------------------------------------------------------
 * OTM: identify flash during pairing
 * When the app selects this OTM, every output blinks together so the user can find the lamp.
 * Stops when the OTM is labeled, pairing ends, or the timeout runs out (the app then shows
 * "pairing failed: lamp not selected"; see docs/pairing.md).
 * ------------------------------------------------------------------------- */
#define LIGHT_OUTPUT_IDENTIFY_BLINK_PERIOD_MS   (500U)    /* one on+off cycle = 2 Hz */
#define LIGHT_OUTPUT_IDENTIFY_TIMEOUT_MS        (60000U)  /* 60 s */
