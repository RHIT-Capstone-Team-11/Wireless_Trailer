/*
 * light_sender.c - sends the truck's lamp signals to every paired OTM. See light_sender.h.
 *
 * The vehicle_inputs change callback only wakes this task (it must not block), and the task does the
 * sending: once per wake-up, or every LIGHT_SENDER_PERIOD_MS when nothing changes.
 *
 * MISRA C:2025. Static allocation only.
 */

#include "light_sender.h"

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "cab_wireless.h"
#include "comm_protocol.h"
#include "vehicle_inputs.h"

#define SENDER_TASK_STACK_BYTES (3072U)   /* ESP-IDF stack sizes are in bytes. Not measured yet */
#define SENDER_TASK_PRIORITY    (9U)      /* just below vehicle_inputs sampling (10), above BLE commands (5) */

static const char *TAG = "LIGHT_SENDER";

static TaskHandle_t s_task = NULL;
#ifdef UNIT_TEST
static volatile uint32_t     s_test_send_count = 0U;
static trailer_light_state_t s_test_last_state = { .raw = 0U };
#endif
static StaticTask_t s_task_buffer;
static StackType_t  s_task_stack[SENDER_TASK_STACK_BYTES];

/* Runs in the vehicle_inputs sampling task: wake the sender and return. */
static void on_inputs_changed(trailer_light_state_t new_state)
{
    (void)new_state;   /* the sender reads the latest state itself, so a burst of changes sends once */
    if (s_task != NULL) {
        (void)xTaskNotifyGive(s_task);   /* always returns pdPASS */
    }
}

static void sender_task(void *arg)
{
    (void)arg;

    for (;;) {
        /* Woken early by a change, otherwise after one period. Either way, send the latest state. */
        (void)ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(LIGHT_SENDER_PERIOD_MS));

        trailer_payload_t payload;
        (void)memset(&payload, 0, sizeof(payload));
        payload.light_state = vehicle_inputs_read();
#ifdef UNIT_TEST
        s_test_last_state = payload.light_state;
        s_test_send_count++;
#endif

        /* No paired OTMs is not an error (cab_wireless_send returns ESP_OK). A failed send to one OTM
         * is retried by the next repeat; whether OTMs answer is tracked from the acks (item 15). */
        const esp_err_t err = cab_wireless_send(COMM_MSG_LIGHT_DATA, &payload);
        if (err != ESP_OK) {
            ESP_LOGD(TAG, "Light send: %s", esp_err_to_name(err));
        }
    }
}

esp_err_t light_sender_init(void)
{
    esp_err_t err = ESP_OK;

    if (s_task == NULL) {
        s_task = xTaskCreateStatic(sender_task, "light_sender", SENDER_TASK_STACK_BYTES, NULL,
                                   SENDER_TASK_PRIORITY, s_task_stack, &s_task_buffer);
        if (s_task == NULL) {
            err = ESP_ERR_NO_MEM;
        } else {
            err = vehicle_inputs_call_back(on_inputs_changed);
        }

        if (err == ESP_OK) {
            ESP_LOGI(TAG, "Sending lights every %u ms and on every change",
                     (unsigned int)LIGHT_SENDER_PERIOD_MS);
        } else {
            ESP_LOGE(TAG, "Init failed: %s", esp_err_to_name(err));
        }
    }
    return err;
}

#ifdef UNIT_TEST
uint32_t light_sender_test_send_count(void)
{
    return s_test_send_count;
}

trailer_light_state_t light_sender_test_last_state(void)
{
    return s_test_last_state;
}
#endif
