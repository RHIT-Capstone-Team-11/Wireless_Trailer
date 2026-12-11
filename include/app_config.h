#pragma once

/*
 * app_config: everything the ICM or OTM saves in flash (NVS), plus the firmware version and serial.
 *
 * Plan: docs/pairing.md, docs/system_plan.md items 22-25, docs/app_protocol.md sections 2, 5 and 6.
 * - Storage only: pairing, key generation and signing logic live elsewhere (link_security, the
 *   wireless modules, the Bluetooth module). Those call these functions to read and save.
 * - Call app_config_init() once at boot (after nvs_flash_init()). It loads the saved data into RAM, so
 *   the get/find functions never wait on flash and are cheap enough for radio callbacks.
 * - Safe to call from any task (not from interrupts). Saves are serialized; reads are short.
 * - Each saved record is written in one NVS write, so a power cut leaves either the old record or the
 *   new one, never half of each.
 * - ICM-only and OTM-only functions are built only for that role (ROLE_ICM / ROLE_OTM).
 */

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

/* ---------------------------------------------------------------------------
 * Signals
 * ------------------------------------------------------------------------- */

/*
 * Signal mask: which truck signals a lamp follows (set at pairing, changed by LABEL). A lamp can follow
 * more than one, e.g. RUN | LEFT for a combined tail/brake lamp. Bits line up with
 * trailer_light_state_t.flags (left = bit 0, right = bit 1, running = bit 2); BACKUP uses bit 3, which is
 * still a reserved bit in the light state.
 * 0 = follows nothing (not paired yet).
 */
typedef uint8_t trailer_signal_mask_t;

#define TRAILER_SIGNAL_LEFT     ((trailer_signal_mask_t)0x01U)
#define TRAILER_SIGNAL_RIGHT    ((trailer_signal_mask_t)0x02U)
#define TRAILER_SIGNAL_RUN      ((trailer_signal_mask_t)0x04U)
#define TRAILER_SIGNAL_BACKUP   ((trailer_signal_mask_t)0x08U)
#define TRAILER_SIGNAL_NONE     ((trailer_signal_mask_t)0x00U)

/* ---------------------------------------------------------------------------
 * Sizes
 * ------------------------------------------------------------------------- */

#define APP_CONFIG_MAC_LEN          (6U)
/* Per-lamp ESP-NOW link key (LMK), from the ECDH exchange at pairing. Fixed by ESP-NOW
 * (ESP_NOW_KEY_LEN). system_plan item 25. */
#define APP_CONFIG_LINK_KEY_LEN     (16U)
/* Trailer signing key for broadcast light packets (HMAC-SHA256). Proposed 2026-12-08, open to confirm:
 * change it here only. system_plan item 25. */
#define APP_CONFIG_TRAILER_KEY_LEN  (32U)
#define APP_CONFIG_LABEL_MAX_LEN    (48U)   /* app_protocol.md 5.3 */
#define APP_CONFIG_NAME_MAX_LEN     (24U)   /* app_protocol.md 5.3 */
#define APP_CONFIG_MAX_LAMPS        (16U)   /* app_protocol.md 12 */

/* ---------------------------------------------------------------------------
 * Both roles
 * ------------------------------------------------------------------------- */

/**
 * @brief Load the saved data into RAM. Call once at boot, after nvs_flash_init().
 *
 * Missing data (a new board) is not an error: the ICM starts with no lamps and the default name, an OTM
 * starts unpaired. A record that can't be read (wrong size or format) is logged and treated as missing.
 * Calling it again after success does nothing and returns ESP_OK; after a failure it retries.
 *
 * @return ESP_OK, or the NVS error if flash couldn't be opened or read.
 */
esp_err_t app_config_init(void);

/**
 * @brief Firmware version, e.g. "2026.12.08" (FIRMWARE_VERSION in firmware_version.h).
 */
const char *app_config_get_firmware_version(void);

/**
 * @brief Serial number: the chip's factory base MAC, most significant byte first (as printed
 * AA:BB:CC:DD:EE:FF). Works before app_config_init().
 */
esp_err_t app_config_get_serial(uint8_t out_mac[APP_CONFIG_MAC_LEN]);

/**
 * @brief True if label is a valid lamp label: 1-48 characters from A-Z a-z 0-9, space, - ' / &; no
 * leading, trailing or double spaces (app_protocol.md 5.3). NULL is invalid.
 */
bool app_config_label_is_valid(const char *label);

/**
 * @brief True if name is a valid trailer name: same characters as a label, 1-24 characters.
 */
bool app_config_name_is_valid(const char *name);

/**
 * @brief True if mask is a signal set a lamp may follow today (app_protocol.md 5.4): at least one
 * signal; not LEFT and RIGHT together (both drive the stop/turn output); not BACKUP (input not wired
 * yet, system_plan item 20). Valid: RUN, LEFT, RIGHT, RUN|LEFT, RUN|RIGHT.
 */
bool app_config_signals_are_valid(trailer_signal_mask_t mask);

#if defined(ROLE_ICM)
/* ---------------------------------------------------------------------------
 * ICM: paired lamps
 * ------------------------------------------------------------------------- */

typedef struct {
    uint8_t               mac[APP_CONFIG_MAC_LEN];
    trailer_signal_mask_t signals;
    char                  label[APP_CONFIG_LABEL_MAX_LEN + 1U];   /* NUL-terminated */
    uint8_t               link_key[APP_CONFIG_LINK_KEY_LEN];
    bool                  key_pending;   /* still needs the current trailer key (re-key, item 25) */
} app_config_lamp_t;

/** @brief Number of paired lamps (0-16). 0 before init. */
uint8_t app_config_lamp_count(void);

/**
 * @brief Copy the lamp at index (0 to count - 1) into out_lamp.
 * @return false if index is out of range or out_lamp is NULL.
 */
bool app_config_get_lamp(uint8_t index, app_config_lamp_t *out_lamp);

/**
 * @brief Look up a paired lamp by MAC.
 * @param out_lamp Receives a copy of the record; may be NULL to only check that the lamp is paired.
 * @return true if the lamp is paired.
 */
bool app_config_find_lamp(const uint8_t mac[APP_CONFIG_MAC_LEN], app_config_lamp_t *out_lamp);

/**
 * @brief Save a newly paired lamp (pairing, at LABEL's OK).
 * @return ESP_OK; ESP_ERR_INVALID_ARG for a bad label or signal set; ESP_ERR_INVALID_STATE if that MAC is
 *         already paired (use app_config_edit_lamp); ESP_ERR_NO_MEM if 16 lamps are already paired;
 *         or an NVS error (nothing changed).
 */
esp_err_t app_config_add_lamp(const app_config_lamp_t *lamp);

/**
 * @brief Change a paired lamp's signals and label (LABEL outside pairing). Keys are unchanged.
 * @return ESP_OK; ESP_ERR_INVALID_ARG for a bad label or signal set; ESP_ERR_NOT_FOUND if not paired;
 *         or an NVS error (nothing changed).
 */
esp_err_t app_config_edit_lamp(const uint8_t mac[APP_CONFIG_MAC_LEN], trailer_signal_mask_t signals,
                               const char *label);

/**
 * @brief Forget one lamp (REMOVE). The caller then re-keys the trailer (item 25).
 * @return ESP_OK, ESP_ERR_NOT_FOUND if not paired, or an NVS error (nothing changed).
 */
esp_err_t app_config_remove_lamp(const uint8_t mac[APP_CONFIG_MAC_LEN]);

/**
 * @brief Forget every lamp (REMOVE ALL). Trailer name, key and trip are kept.
 * @return ESP_OK, or the first NVS error (lamps already removed stay removed).
 */
esp_err_t app_config_remove_all_lamps(void);

/**
 * @brief Mark every paired lamp as needing the current trailer key (after a re-key, item 25). Saved, so
 *        it survives a power cycle.
 * @return ESP_OK, or the first NVS error (lamps already marked stay marked).
 */
esp_err_t app_config_set_all_key_pending(void);

/**
 * @brief A lamp confirmed it has the current trailer key.
 * @return ESP_OK, ESP_ERR_NOT_FOUND if not paired, or an NVS error.
 */
esp_err_t app_config_clear_key_pending(const uint8_t mac[APP_CONFIG_MAC_LEN]);

/* ---------------------------------------------------------------------------
 * ICM: trailer-wide (the ICM travels with one trailer)
 * ------------------------------------------------------------------------- */

/**
 * @brief Copy the trailer signing key.
 * @return ESP_OK, or ESP_ERR_NOT_FOUND if none has been made yet (first pairing makes it).
 */
esp_err_t app_config_get_trailer_key(uint8_t out_key[APP_CONFIG_TRAILER_KEY_LEN]);

/** @brief Save a new trailer signing key (first pairing, or re-key after a removal). */
esp_err_t app_config_set_trailer_key(const uint8_t key[APP_CONFIG_TRAILER_KEY_LEN]);

/**
 * @brief Copy the trailer name, or the default "New Trailer XXXX" (last two serial bytes) if none is
 *        saved. out_name must hold APP_CONFIG_NAME_MAX_LEN + 1 characters.
 */
void app_config_get_trailer_name(char out_name[APP_CONFIG_NAME_MAX_LEN + 1U]);

/**
 * @brief Save the trailer name (NAME). Advertised after the current phone disconnects.
 * @return ESP_OK, ESP_ERR_INVALID_ARG if not a valid name, or an NVS error.
 */
esp_err_t app_config_set_trailer_name(const char *name);

/**
 * @brief Start a new trip: add 1 to the saved trip number and return it. Call once per power-up.
 *        The first trip is 1.
 */
esp_err_t app_config_start_trip(uint32_t *out_trip);

/** @brief This power-up's trip number, or 0 if app_config_start_trip() hasn't succeeded. */
uint32_t app_config_get_trip(void);
#endif /* ROLE_ICM */

#if defined(ROLE_OTM)
/* ---------------------------------------------------------------------------
 * OTM: this lamp's pairing
 * ------------------------------------------------------------------------- */

/**
 * @brief Save everything from pairing in one write (at LABEL's OK): the ICM's MAC, this lamp's link
 *        key, the trailer signing key and the signals to follow. Replaces any earlier pairing.
 * @return ESP_OK, ESP_ERR_INVALID_ARG for NULL or an invalid signal set, or an NVS error.
 */
esp_err_t app_config_save_pairing(const uint8_t icm_mac[APP_CONFIG_MAC_LEN],
                                  const uint8_t link_key[APP_CONFIG_LINK_KEY_LEN],
                                  const uint8_t trailer_key[APP_CONFIG_TRAILER_KEY_LEN],
                                  trailer_signal_mask_t signals);

/** @brief Signals this lamp follows, or TRAILER_SIGNAL_NONE if not paired (all outputs off). */
trailer_signal_mask_t app_config_get_signal_mask(void);

/**
 * @brief Change the signals this lamp follows (LABEL edit after pairing). Updates the saved pairing.
 * @return ESP_OK, ESP_ERR_INVALID_ARG for an invalid signal set, ESP_ERR_INVALID_STATE if not paired,
 *         or an NVS error.
 */
esp_err_t app_config_set_signal_mask(trailer_signal_mask_t mask);

/**
 * @brief Copy the paired ICM's MAC.
 * @return false if not paired (the lamp should be in pairing mode) or out_mac is NULL.
 */
bool app_config_get_icm_mac(uint8_t out_mac[APP_CONFIG_MAC_LEN]);

/** @brief Copy this lamp's link key. @return false if not paired or out_key is NULL. */
bool app_config_get_link_key(uint8_t out_key[APP_CONFIG_LINK_KEY_LEN]);

/**
 * @brief Copy the trailer signing key.
 * @return ESP_OK, or ESP_ERR_NOT_FOUND if not paired.
 */
esp_err_t app_config_get_trailer_key(uint8_t out_key[APP_CONFIG_TRAILER_KEY_LEN]);

/**
 * @brief Save a new trailer signing key (re-key from the ICM, item 25). Updates the saved pairing.
 * @return ESP_OK, ESP_ERR_INVALID_STATE if not paired, or an NVS error.
 */
esp_err_t app_config_set_trailer_key(const uint8_t key[APP_CONFIG_TRAILER_KEY_LEN]);

/** @brief Newest ICM trip this lamp has accepted light packets from (replay check), or 0 if none. */
uint32_t app_config_get_last_trip(void);

/**
 * @brief Save the newest trip seen. Writes only when trip is newer than the saved one, so it costs one
 *        flash write per trip.
 * @return ESP_OK (also when nothing needed saving), ESP_ERR_INVALID_ARG if trip is older than the saved
 *         one, or an NVS error.
 */
esp_err_t app_config_set_last_trip(uint32_t trip);

/**
 * @brief Forget the ICM: clears the pairing (ICM MAC, keys, signals) and the last trip, so the lamp
 *        returns to pairing mode. Used when REMOVE reaches the lamp and by its pairing switch.
 */
esp_err_t app_config_clear_pairing(void);
#endif /* ROLE_OTM */

#ifdef UNIT_TEST
/* ---------------------------------------------------------------------------
 * Test hooks (UNIT_TEST builds only; single task, no concurrent saves)
 * ------------------------------------------------------------------------- */

/** @brief Erase everything app_config has saved and reload, as on a new board. Inits if needed. */
esp_err_t app_config_test_erase_all(void);

/** @brief Forget the RAM copy and load again from flash, as after a reboot. */
esp_err_t app_config_test_reload(void);
#endif /* UNIT_TEST */
