#pragma once

/*
 * Board configuration: every GPIO pin and hardware-tuning value in one place.
 * Change values here only; the rest of the code refers to these names.
 * Each pin value is the GPIO number (e.g. 3 = GPIO3).
 *
 * Pins follow the schematics in docs/PCB schematics/ (In_Cab_Module.kicad_sch,
 * On_Trailer_Module.kicad_sch), with the changes decided in docs/demo_plan.md (Hardware check).
 * The demo breadboards (ESP32-S3 N16R8 dev modules) use the same pins.
 */

/* ---------------------------------------------------------------------------
 * ICM (in-cab module): vehicle inputs from the truck's trailer module
 * All on ADC1: ADC2 can't be read while Wi-Fi / ESP-NOW is running.
 * ------------------------------------------------------------------------- */
#define VEHICLE_INPUT_PIN_LEFT          (10)  /* Yellow_ESP, LH turn/stop */
#define VEHICLE_INPUT_PIN_RIGHT         (9)   /* Green_ESP, RH turn/stop */
#define VEHICLE_INPUT_PIN_REVERSE       (-1)  /* not connected (= GPIO_NUM_NC): backup not tapped yet,
                                                 read as off (system_plan item 20, J2 pin 6 empty) */
#define VEHICLE_INPUT_PIN_PARK          (4)   /* Brown_ESP. The schematic has GPIO11 (ADC2); moving to
                                                 GPIO4 is a PCB change (demo_plan.md, 2026-12-13) */

/* ---------------------------------------------------------------------------
 * ICM: driver alerts and the button (system_plan item 17)
 * ------------------------------------------------------------------------- */
#define ICM_BUZZER_PIN                  (18)  /* Q1 gate: high = buzzer on. Active buzzer, on/off only */
#define ICM_ALERT_LED_PIN               (21)  /* D3, red, high = on (system_plan item 13) */
#define ICM_BUTTON_PIN                  (40)  /* SW3: silence an alert; later also phone bonding */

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
 *   running         = assigned RUN   AND running                  (OUT1)
 *   right stop/turn = assigned RIGHT AND right                    (OUT2)
 *   left stop/turn  = assigned LEFT  AND left                     (OUT3)
 *   backup          = assigned BACKUP AND backup                  (OUT4)
 * Which stop/turn output a lamp uses is a wiring choice (docs/pairing.md, signals table).
 * ------------------------------------------------------------------------- */
#define LIGHT_OUTPUT_PIN_RUNNING        (11)  /* IN1 -> OUT1 */
#define LIGHT_OUTPUT_PIN_STOP_TURN_R    (12)  /* IN2 -> OUT2 */
#define LIGHT_OUTPUT_PIN_STOP_TURN_L    (13)  /* IN3 -> OUT3 */
#define LIGHT_OUTPUT_PIN_BACKUP         (-1)  /* not connected (= GPIO_NUM_NC): IN4 isn't wired on the
                                                 OTM schematic, and backup isn't tapped (item 20) */

/* ---------------------------------------------------------------------------
 * OTM: 12 V feed and supercap sensing (system_plan items 12, 13, 16). All on ADC1.
 * Feeds: Feed -> 10k -> pin -> 1.5k -> GND, tapped before the OR diodes.
 * Supercap: VCAP -> 100k -> pin -> 100k -> GND.
 * ------------------------------------------------------------------------- */
#define OTM_FEED_A_PIN                  (4)   /* 12V_A_Check */
#define OTM_FEED_B_PIN                  (5)   /* 12V_B_Check */
#define OTM_CAP_PIN                     (7)   /* supercap voltage */
#define OTM_FEED_DIVIDER_R_TOP_OHM      (10000U)
#define OTM_FEED_DIVIDER_R_BOTTOM_OHM   (1500U)
#define OTM_CAP_DIVIDER_R_TOP_OHM       (100000U)
#define OTM_CAP_DIVIDER_R_BOTTOM_OHM    (100000U)

/*
 * Feed present / absent, in millivolts at the feed (before the divider). Decided 2026-12-13 for the
 * demo (docs/demo_plan.md, firmware decision 4). TO TUNE on hardware: normal sag, cranking dips and
 * how fast an unplugged feed decays. Both feeds absent = POWER_LOST.
 */
#define OTM_FEED_ON_THRESHOLD_MV        (9000U)   /* present above this (~1.17 V at the pin) */
#define OTM_FEED_OFF_THRESHOLD_MV       (6000U)   /* absent below this  (~0.78 V at the pin) */

/* ---------------------------------------------------------------------------
 * OTM: button and LEDs
 * ------------------------------------------------------------------------- */
#define OTM_BUTTON_PIN                  (40)  /* SW3: clears this OTM's pairing (system_plan item 6) */
#define OTM_FAULT_LED_PIN               (21)  /* red */
#define OTM_LINK_LED_PIN                (37)  /* green, pairing/link. Not usable on N16R8 dev modules:
                                                 GPIO35-37 belong to their octal PSRAM */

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
