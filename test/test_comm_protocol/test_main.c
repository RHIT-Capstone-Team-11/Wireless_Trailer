/*
 * On-board tests for comm_protocol.h (ESP-NOW packet layout and checks, protocol 0x03). No wiring.
 *
 *   pio test -e icm_test -f test_comm_protocol
 *
 * Checks the fixed header and comm_check_received(): a packet from another protocol version must be
 * reported as a mismatch, not dropped as invalid (system_plan item 23).
 */

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <unity.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "comm_protocol.h"
#include "firmware_version.h"

void setUp(void) {}
void tearDown(void) {}

/* A valid light packet, as the ICM sends it. */
static trailer_message_t make_packet(void)
{
    trailer_message_t msg;
    (void)memset(&msg, 0, sizeof(msg));
    msg.id = COMM_ID;
    msg.truck_trailer_id = 0x01U;
    msg.version = COMM_PROTOCAL_VERSION;
    msg.msg_type = (uint8_t)COMM_MSG_LIGHT_DATA;
    msg.sequence_id = 7U;
    msg.payload.light_state.flags.left = 1U;
    msg.checksum = comm_calc_checksum(&msg);
    return msg;
}

static comm_rx_check_t check(const trailer_message_t *msg, int len, uint8_t *version)
{
    return comm_check_received((const uint8_t *)msg, len, version);
}

/* ---------------------------------------------------------------------------
 * Layout
 * ------------------------------------------------------------------------- */

static void test_layout(void)
{
    TEST_ASSERT_EQUAL_HEX8(0x03U, COMM_PROTOCAL_VERSION);
    TEST_ASSERT_EQUAL(COMM_PAYLOAD_LEN, sizeof(trailer_payload_t));
    TEST_ASSERT_EQUAL(0U, offsetof(trailer_message_t, id));
    TEST_ASSERT_EQUAL(2U, offsetof(trailer_message_t, version));
    /* header (5) + payload (16) + checksum (1) */
    TEST_ASSERT_EQUAL(22U, sizeof(trailer_message_t));
    /* The firmware version must fit the BOOT_INFO field with its NUL. */
    TEST_ASSERT_LESS_OR_EQUAL(COMM_FW_VERSION_LEN, strlen(FIRMWARE_VERSION) + 1U);
}

/* ---------------------------------------------------------------------------
 * comm_check_received
 * ------------------------------------------------------------------------- */

static void test_good_packet_ok(void)
{
    const trailer_message_t msg = make_packet();
    uint8_t version = 0U;
    TEST_ASSERT_EQUAL(COMM_RX_OK, check(&msg, (int)sizeof(msg), &version));
    TEST_ASSERT_EQUAL_HEX8(COMM_PROTOCAL_VERSION, version);
    TEST_ASSERT_EQUAL(COMM_RX_OK, check(&msg, (int)sizeof(msg), NULL));   /* version optional */
}

static void test_null_or_short_invalid(void)
{
    const trailer_message_t msg = make_packet();
    TEST_ASSERT_EQUAL(COMM_RX_INVALID, comm_check_received(NULL, (int)sizeof(msg), NULL));
    TEST_ASSERT_EQUAL(COMM_RX_INVALID, check(&msg, 0, NULL));
    TEST_ASSERT_EQUAL(COMM_RX_INVALID, check(&msg, 2, NULL));    /* version byte not there */
    TEST_ASSERT_EQUAL(COMM_RX_INVALID, check(&msg, -1, NULL));
}

static void test_wrong_id_invalid(void)
{
    trailer_message_t msg = make_packet();
    msg.id = 0x5AU;
    msg.checksum = comm_calc_checksum(&msg);
    TEST_ASSERT_EQUAL(COMM_RX_INVALID, check(&msg, (int)sizeof(msg), NULL));
}

static void test_wrong_size_invalid(void)
{
    const trailer_message_t msg = make_packet();
    TEST_ASSERT_EQUAL(COMM_RX_INVALID, check(&msg, (int)sizeof(msg) - 1, NULL));
    TEST_ASSERT_EQUAL(COMM_RX_INVALID, check(&msg, (int)sizeof(msg) + 1, NULL));
}

static void test_bad_checksum_invalid(void)
{
    trailer_message_t msg = make_packet();
    msg.payload.raw[3] ^= 0x10U;   /* corrupt one bit, keep the old checksum */
    TEST_ASSERT_EQUAL(COMM_RX_INVALID, check(&msg, (int)sizeof(msg), NULL));
}

static void test_other_version_is_mismatch_not_invalid(void)
{
    /* An older board (0x02): its packets were 10 bytes, and its checksum covers its own layout. */
    uint8_t old_packet[10];
    (void)memset(old_packet, 0, sizeof(old_packet));
    old_packet[COMM_HEADER_ID_INDEX] = COMM_ID;
    old_packet[COMM_HEADER_VERSION_INDEX] = 0x02U;

    uint8_t version = 0U;
    TEST_ASSERT_EQUAL(COMM_RX_VERSION_MISMATCH,
                      comm_check_received(old_packet, (int)sizeof(old_packet), &version));
    TEST_ASSERT_EQUAL_HEX8(0x02U, version);

    /* A newer board with a bigger packet. */
    uint8_t new_packet[40];
    (void)memset(new_packet, 0, sizeof(new_packet));
    new_packet[COMM_HEADER_ID_INDEX] = COMM_ID;
    new_packet[COMM_HEADER_VERSION_INDEX] = 0x04U;
    TEST_ASSERT_EQUAL(COMM_RX_VERSION_MISMATCH,
                      comm_check_received(new_packet, (int)sizeof(new_packet), &version));
    TEST_ASSERT_EQUAL_HEX8(0x04U, version);

    /* Just the 3 header bytes are enough to tell. */
    TEST_ASSERT_EQUAL(COMM_RX_VERSION_MISMATCH, comm_check_received(new_packet, 3, NULL));
}

static void test_payload_fields_round_trip(void)
{
    trailer_message_t msg = make_packet();
    msg.msg_type = (uint8_t)COMM_MSG_TELEMTRY;
    (void)memset(&msg.payload, 0, sizeof(msg.payload));
    msg.payload.telemetry.lamp_fault = true;
    msg.payload.telemetry.battery_mv = 4870U;
    msg.payload.telemetry.feeds = (uint8_t)(COMM_FEED_A | COMM_FEED_B);
    msg.checksum = comm_calc_checksum(&msg);

    trailer_message_t copy;
    (void)memcpy(&copy, &msg, sizeof(copy));   /* as it arrives over the air */
    TEST_ASSERT_EQUAL(COMM_RX_OK, check(&copy, (int)sizeof(copy), NULL));
    TEST_ASSERT_TRUE(copy.payload.telemetry.lamp_fault);
    TEST_ASSERT_EQUAL_UINT16(4870U, copy.payload.telemetry.battery_mv);
    TEST_ASSERT_EQUAL_HEX8(COMM_FEED_A | COMM_FEED_B, copy.payload.telemetry.feeds);

    (void)memset(&msg.payload, 0, sizeof(msg.payload));
    (void)strncpy(msg.payload.boot_info.fw_version, FIRMWARE_VERSION, COMM_FW_VERSION_LEN - 1U);
    TEST_ASSERT_EQUAL_STRING(FIRMWARE_VERSION, msg.payload.boot_info.fw_version);
}

/* ---------------------------------------------------------------------------
 * Runner
 * ------------------------------------------------------------------------- */

void app_main(void)
{
    vTaskDelay(pdMS_TO_TICKS(2000));   /* give the serial monitor time to connect */

    UNITY_BEGIN();
    RUN_TEST(test_layout);
    RUN_TEST(test_good_packet_ok);
    RUN_TEST(test_null_or_short_invalid);
    RUN_TEST(test_wrong_id_invalid);
    RUN_TEST(test_wrong_size_invalid);
    RUN_TEST(test_bad_checksum_invalid);
    RUN_TEST(test_other_version_is_mismatch_not_invalid);
    RUN_TEST(test_payload_fields_round_trip);
    UNITY_END();
}
