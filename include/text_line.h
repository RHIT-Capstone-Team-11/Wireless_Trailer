#pragma once

/*
 * text_line: builds and reads the plain-text lines of the app <-> ICM protocol
 * (docs/app_protocol.md sections 5 and 9). Pure functions, no hardware, so they can be unit tested.
 *
 * - A line is at most TEXT_LINE_MAX_LEN (128) ASCII bytes, fields separated by one space (5.1).
 * - Built with appends instead of snprintf: MISRA C:2025 Rule 21.6 bans the standard I/O functions.
 * - An append that doesn't fit sets `overflow` and leaves the line as it was before that append (a
 *   field is added whole or not at all); check text_line_is_ok() before sending.
 */

#include <stdbool.h>
#include <stdint.h>

#include "app_config.h"   /* trailer_signal_mask_t, APP_CONFIG_MAC_LEN */

#define TEXT_LINE_MAX_LEN   (128U)   /* app_protocol.md 5.1 */

typedef struct {
    char     text[TEXT_LINE_MAX_LEN + 1U];   /* always NUL-terminated */
    uint16_t len;
    bool     overflow;
} text_line_t;

/** @brief Empty the line. */
void text_line_init(text_line_t *line);

/** @brief True if every append fit. */
bool text_line_is_ok(const text_line_t *line);

/** @brief Append a NUL-terminated string as it is (no space added). */
void text_line_add_str(text_line_t *line, const char *str);

/** @brief Append one space, then the string: the usual way to add a field. */
void text_line_add_field(text_line_t *line, const char *str);

/** @brief Append one space, then an unsigned decimal number. */
void text_line_add_u32(text_line_t *line, uint32_t value);

/** @brief Append one space, then a signed decimal number (leading '-' when negative). */
void text_line_add_i32(text_line_t *line, int32_t value);

/** @brief Append one space, then a MAC as AA:BB:CC:DD:EE:FF; "-" when mac is NULL. */
void text_line_add_mac(text_line_t *line, const uint8_t mac[APP_CONFIG_MAC_LEN]);

/**
 * @brief Append one space, then the signals as a comma list in protocol order (RUN,LEFT,RIGHT,BACKUP),
 *        or "-" when the mask is empty (app_protocol.md 5.4).
 */
void text_line_add_signals(text_line_t *line, trailer_signal_mask_t mask);

/**
 * @brief Build "ERR <command> <reason>" (app_protocol.md 9), e.g. ERR LOG UNKNOWN.
 *        command may hold two words (e.g. "PAIR START").
 */
void text_line_err(text_line_t *line, const char *command, const char *reason);

/** @brief Build "FAIL <MAC|-> <reason>" (app_protocol.md 9); mac NULL gives "-". */
void text_line_fail(text_line_t *line, const uint8_t mac[APP_CONFIG_MAC_LEN], const char *reason);

/**
 * @brief Read a signals field, e.g. "RUN,LEFT" (app_protocol.md 5.4). Names may come in any order but
 *        not twice. Doesn't check which sets are allowed: use app_config_signals_are_valid().
 * @return true and the mask in out_mask; false for NULL, "-", an empty item or an unknown name.
 */
bool text_parse_signals(const char *text, trailer_signal_mask_t *out_mask);
