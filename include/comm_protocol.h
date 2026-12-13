#pragma once

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>   // size_t, NULL
#include "esp_now.h"  // ESP_NOW_ETH_ALEN

#define COMM_ID 0xA5 // identifier for our signals
/*
 * Protocol number: changes only when the packet layout changes (system_plan item 23).
 * 0x03 (2026-12-13): signals in pair_info, new status fields, BOOT_INFO and UNPAIR messages.
 */
#define COMM_PROTOCAL_VERSION 0x03 // protocal version

/*
 * Fixed header (system_plan item 23): in every layout, id stays at byte 0 and version at byte 2, so a
 * board can read the protocol number of a packet whose layout it doesn't know.
 */
#define COMM_HEADER_ID_INDEX        (0U)
#define COMM_HEADER_VERSION_INDEX   (2U)

#define COMM_PAYLOAD_LEN            (16U)   /* bytes in trailer_payload_t */
#define COMM_FW_VERSION_LEN         (16U)   /* FIRMWARE_VERSION text + NUL, e.g. "2026.12.08.2" */

/* telemetry.feeds bits: which 12 V feeds are present (system_plan item 13). Neither = POWER_LOST. */
#define COMM_FEED_A                 (0x01U)
#define COMM_FEED_B                 (0x02U)

/*
Instead of doing bit masking use union
Union handles the bit masking for use allowing for each flag to be called
Ex. turn left_turn on lights.flags.left_turn = 1
*/
typedef union {
    struct {
        uint8_t left:        1;
        uint8_t right:       1;
        uint8_t running:     1;
        uint8_t reserved:    5;
    } flags;
    uint8_t raw;
} trailer_light_state_t;

typedef union {
    trailer_light_state_t light_state;

    struct {
        uint8_t trailer_index; // which tailer 
        uint8_t pairing_token; // random handshake key
        uint8_t signals;       // signals this lamp follows (PAIR_RESP), TRAILER_SIGNAL_* bits (app_config.h)
    } pair_info;

    struct {
        bool lamp_fault; // 1 fault
        uint16_t battery_mv; //backup battery voltage
        uint8_t feeds;   // COMM_FEED_* bits: 12 V feeds present. Neither = POWER_LOST
    } telemetry;

    // OTM firmware version, sent at boot and at pairing (demo_plan.md, firmware decision 2)
    struct {
        char fw_version[COMM_FW_VERSION_LEN]; // FIRMWARE_VERSION, NUL-terminated
    } boot_info;

    struct {
        bool enable;
    } flash;

    uint8_t raw[COMM_PAYLOAD_LEN];
} trailer_payload_t;

_Static_assert(sizeof(trailer_payload_t) == COMM_PAYLOAD_LEN, "payload size is part of the protocol");

typedef enum {
    COMM_MSG_PAIR_REQ =     0x01,   // pairing request message
    COMM_MSG_PAIR_RESP =    0x02,   // connect and send MAC to join peer list
    COMM_MSG_PAIR_ACK =     0x03,   // handshake
    COMM_MSG_PAIR_INFO =    0X04,   // OTM info set from app comunicated to ICM which relays to OTM
    COMM_MSG_PAIR_TEMP =    0X05,   // ICM tells OTM that it is on temp list so it can stop pairing
    COMM_MSG_LIGHT_DATA =   0x10,   // light commands
    COMM_MSG_TELEMTRY =     0x20,   // light status
    COMM_MSG_BOOT_INFO =    0x21,   // OTM -> ICM at boot and at pairing: firmware version (payload.boot_info)
    COMM_MSG_FLASH =        0x30,   // message from app to ICM that tells the ICM to forward a flash command to OTM
    COMM_MSG_FLASH_STOP =   0X40,   // message from app to ICM telling it to forward a message to stop flashing OTM
    COMM_MSG_UNPAIR =       0x50,   // ICM -> OTM on REMOVE: forget the ICM and return to pairing mode
} comm_msg_type_t;

/*
Message packet to be sent over ESP-NOW
__attribute__((packed)) prevents padding of our bytes
*/
typedef struct __attribute__((packed)) {
    uint8_t id;                         // verify it is from out system COMM_ID
    uint8_t truck_trailer_id;              // ID to group truck with trailer
    uint8_t version;                    // version of comm protocal COMM_PROTOCAL_VERSION
    uint8_t msg_type;                   // message type that is being sent
    uint8_t sequence_id;                // Changes with transmissions
    trailer_payload_t payload;          // data tdepending on msg_type
    uint8_t checksum;                   // XOR checksum to verify packets
} trailer_message_t;

_Static_assert(offsetof(trailer_message_t, id) == COMM_HEADER_ID_INDEX, "fixed header: id at byte 0");
_Static_assert(offsetof(trailer_message_t, version) == COMM_HEADER_VERSION_INDEX,
               "fixed header: version at byte 2");

/**
 * @brief Status and diagnostic data reported back from a trailer receiver node.
 */
typedef struct __attribute__((packed)) {
    uint8_t peer_mac[ESP_NOW_ETH_ALEN];   // MAC address of reporting trailer node
    bool bulb_fault_detected;             // Indicates bulb/circuit fault detected on trailer
    uint16_t battery_mv;                  // Battery / aux voltage in millivolts
    int8_t rssi;                          // Received signal strength
    uint8_t feeds;                        // COMM_FEED_* bits: 12 V feeds present
    char fw_version[COMM_FW_VERSION_LEN]; // From the OTM's BOOT_INFO; "" until it arrives
} trailer_status_t;

/** @brief Result of comm_check_received(). */
typedef enum {
    COMM_RX_OK = 0,              // from our system, this protocol version, size and checksum good
    COMM_RX_INVALID,             // not ours, too short, wrong size or bad checksum: drop it
    COMM_RX_VERSION_MISMATCH,    // ours, but another protocol version: don't act on its contents
} comm_rx_check_t;

static inline uint8_t comm_calc_checksum(const trailer_message_t *msg) { //look into size
    const uint8_t *bytes = (const uint8_t *) msg;
    size_t length = sizeof(trailer_message_t) - sizeof(uint8_t);

    uint8_t sum = 0;
    for (size_t i = 0; i < length; i++) {
        sum ^= bytes[i];
    }
    return sum;
}

static inline bool comm_validate_message(const trailer_message_t *msg) {
    if (msg == NULL) {
        return false;
    }
    if (msg->id != COMM_ID) {
        return false;
    }
    if (msg->version != COMM_PROTOCAL_VERSION) {
        return false;
    }
    return (msg->checksum == comm_calc_checksum(msg));
}

/**
 * @brief Check a received packet, reading the fixed header first (system_plan item 23).
 *        The ID and protocol number are read before the size and checksum, because another layout
 *        usually has another size: checked the other way round, a mismatch would just look invalid.
 *
 * @param data        Received bytes
 * @param data_len    Received length (ESP-NOW gives an int)
 * @param out_version Receives the packet's protocol number when the ID matched; may be NULL
 */
static inline comm_rx_check_t comm_check_received(const uint8_t *data, int data_len, uint8_t *out_version) {
    comm_rx_check_t result = COMM_RX_INVALID;

    if ((data != NULL) && (data_len > (int)COMM_HEADER_VERSION_INDEX) &&
        (data[COMM_HEADER_ID_INDEX] == (uint8_t)COMM_ID)) {
        if (out_version != NULL) {
            *out_version = data[COMM_HEADER_VERSION_INDEX];
        }
        if (data[COMM_HEADER_VERSION_INDEX] != (uint8_t)COMM_PROTOCAL_VERSION) {
            result = COMM_RX_VERSION_MISMATCH;
        } else if ((data_len == (int)sizeof(trailer_message_t)) &&
                   comm_validate_message((const trailer_message_t *)data)) {
            result = COMM_RX_OK;
        } else {
            result = COMM_RX_INVALID;
        }
    }
    return result;
}