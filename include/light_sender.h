#pragma once

/*
 * light_sender: ICM side of the light path (docs/system_plan.md item 10, docs/demo_plan.md order
 * step 2). Sends the truck's lamp signals (vehicle_inputs) to every paired OTM as COMM_MSG_LIGHT_DATA:
 * at once when any signal changes, plus a repeat every LIGHT_SENDER_PERIOD_MS.
 *
 * Each OTM gets its own packet (cab_wireless_send), not one broadcast, so the ESP-NOW ack of every
 * packet tells the ICM whether that OTM is still there (LAMP_SILENT, system_plan item 15).
 */

#include "esp_err.h"

#define LIGHT_SENDER_PERIOD_MS  (50U)   /* repeat rate, 20 packets per second (system_plan item 10) */

/**
 * @brief Start the sender task and register for vehicle_inputs changes. Call after cab_wireless_init()
 *        and vehicle_inputs_init(). Calling it again after it succeeded returns ESP_OK.
 * @return ESP_OK, or ESP_ERR_NO_MEM if the task couldn't be created.
 */
esp_err_t light_sender_init(void);

#ifdef UNIT_TEST
#include <stdint.h>
#include "comm_protocol.h"
/* Test-only hooks (built only with -DUNIT_TEST): how many light packets the task has sent (one per
 * wake-up), and the last state it sent. */
uint32_t light_sender_test_send_count(void);
trailer_light_state_t light_sender_test_last_state(void);
#endif
