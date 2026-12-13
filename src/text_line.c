/*
 * text_line.c - builds and reads protocol text lines. See text_line.h.
 *
 * MISRA C:2025. No standard I/O (Rule 21.6), no dynamic memory, fixed-width types.
 */

#include "text_line.h"

#include <stddef.h>
#include <string.h>

/* ---------------------------------------------------------------------------
 * Private definitions
 * ------------------------------------------------------------------------- */

#define U32_MAX_DIGITS      (10U)   /* 4294967295 */
#define SIGNAL_NAME_COUNT   (4U)
#define SIGNAL_NAME_MAX_LEN (6U)    /* "BACKUP" */

typedef struct {
    const char           *name;
    trailer_signal_mask_t bit;
} signal_name_t;

/* Protocol order (app_protocol.md 5.4). */
static const signal_name_t s_signal_names[SIGNAL_NAME_COUNT] = {
    { "RUN",    TRAILER_SIGNAL_RUN },
    { "LEFT",   TRAILER_SIGNAL_LEFT },
    { "RIGHT",  TRAILER_SIGNAL_RIGHT },
    { "BACKUP", TRAILER_SIGNAL_BACKUP },
};

static const char s_hex_digits[] = "0123456789ABCDEF";

/* ---------------------------------------------------------------------------
 * Private helpers
 * ------------------------------------------------------------------------- */

/* Append count bytes, or nothing (and mark overflow) if they don't all fit. */
static void add_bytes(text_line_t *line, const char *bytes, size_t count)
{
    if ((line != NULL) && (bytes != NULL) && !line->overflow) {
        if (((size_t)line->len + count) > (size_t)TEXT_LINE_MAX_LEN) {
            line->overflow = true;
        } else {
            (void)memcpy(&line->text[line->len], bytes, count);
            line->len = (uint16_t)((size_t)line->len + count);
            line->text[line->len] = '\0';
        }
    }
}

static void add_char(text_line_t *line, char c)
{
    add_bytes(line, &c, 1U);
}

/* Digits of value, without a leading space. */
static void add_u32_digits(text_line_t *line, uint32_t value)
{
    char     digits[U32_MAX_DIGITS];
    uint32_t count = 0U;
    uint32_t rest  = value;

    do {
        digits[count] = (char)((uint32_t)'0' + (rest % 10U));
        rest /= 10U;
        count++;
    } while ((rest > 0U) && (count < U32_MAX_DIGITS));

    while (count > 0U) {
        count--;
        add_char(line, digits[count]);
    }
}

/*
 * A field is several appends (space, then its characters). If any of them doesn't fit, put the line
 * back to where the field started, so a field is either added whole or not at all.
 */
static uint16_t field_start(const text_line_t *line)
{
    return (line != NULL) ? line->len : 0U;
}

static void field_end(text_line_t *line, uint16_t start)
{
    if ((line != NULL) && line->overflow && (start <= line->len)) {
        line->len = start;
        line->text[start] = '\0';
    }
}

/* ---------------------------------------------------------------------------
 * Public API
 * ------------------------------------------------------------------------- */

void text_line_init(text_line_t *line)
{
    if (line != NULL) {
        line->text[0]  = '\0';
        line->len      = 0U;
        line->overflow = false;
    }
}

bool text_line_is_ok(const text_line_t *line)
{
    return (line != NULL) && !line->overflow && (line->len > 0U);
}

void text_line_add_str(text_line_t *line, const char *str)
{
    if (str != NULL) {
        add_bytes(line, str, strlen(str));
    }
}

void text_line_add_field(text_line_t *line, const char *str)
{
    const uint16_t start = field_start(line);
    add_char(line, ' ');
    text_line_add_str(line, str);
    field_end(line, start);
}

void text_line_add_u32(text_line_t *line, uint32_t value)
{
    const uint16_t start = field_start(line);
    add_char(line, ' ');
    add_u32_digits(line, value);
    field_end(line, start);
}

void text_line_add_i32(text_line_t *line, int32_t value)
{
    const uint16_t start = field_start(line);
    add_char(line, ' ');
    if (value < 0) {
        add_char(line, '-');
        /* -(value + 1) + 1 avoids overflow for INT32_MIN. */
        add_u32_digits(line, (uint32_t)(-(value + 1)) + 1U);
    } else {
        add_u32_digits(line, (uint32_t)value);
    }
    field_end(line, start);
}

void text_line_add_mac(text_line_t *line, const uint8_t mac[APP_CONFIG_MAC_LEN])
{
    const uint16_t start = field_start(line);
    if (mac == NULL) {
        text_line_add_field(line, "-");
    } else {
        add_char(line, ' ');
        for (uint32_t i = 0U; i < APP_CONFIG_MAC_LEN; i++) {
            if (i > 0U) {
                add_char(line, ':');
            }
            add_char(line, s_hex_digits[(mac[i] >> 4U) & 0x0FU]);
            add_char(line, s_hex_digits[mac[i] & 0x0FU]);
        }
    }
    field_end(line, start);
}

void text_line_add_signals(text_line_t *line, trailer_signal_mask_t mask)
{
    const uint16_t start = field_start(line);
    bool first = true;

    add_char(line, ' ');
    for (uint32_t i = 0U; i < SIGNAL_NAME_COUNT; i++) {
        if ((mask & s_signal_names[i].bit) != 0U) {
            if (!first) {
                add_char(line, ',');
            }
            text_line_add_str(line, s_signal_names[i].name);
            first = false;
        }
    }
    if (first) {
        add_char(line, '-');
    }
    field_end(line, start);
}

void text_line_err(text_line_t *line, const char *command, const char *reason)
{
    text_line_init(line);
    text_line_add_str(line, "ERR");
    text_line_add_field(line, command);
    text_line_add_field(line, reason);
}

void text_line_fail(text_line_t *line, const uint8_t mac[APP_CONFIG_MAC_LEN], const char *reason)
{
    text_line_init(line);
    text_line_add_str(line, "FAIL");
    text_line_add_mac(line, mac);
    text_line_add_field(line, reason);
}

bool text_parse_signals(const char *text, trailer_signal_mask_t *out_mask)
{
    bool                  ok   = (text != NULL) && (out_mask != NULL) && (text[0] != '\0');
    trailer_signal_mask_t mask = TRAILER_SIGNAL_NONE;
    size_t                pos  = 0U;

    while (ok && (text[pos] != '\0')) {
        /* One item: up to the next ',' or the end. */
        size_t item_len = 0U;
        while ((text[pos + item_len] != '\0') && (text[pos + item_len] != ',')) {
            item_len++;
        }

        bool found = false;
        if ((item_len > 0U) && (item_len <= SIGNAL_NAME_MAX_LEN)) {
            for (uint32_t i = 0U; i < SIGNAL_NAME_COUNT; i++) {
                const char *name = s_signal_names[i].name;
                if ((strlen(name) == item_len) && (strncmp(&text[pos], name, item_len) == 0)) {
                    if ((mask & s_signal_names[i].bit) == 0U) {   /* not named twice */
                        mask |= s_signal_names[i].bit;
                        found = true;
                    }
                }
            }
        }
        ok = found;

        pos += item_len;
        if (ok && (text[pos] == ',')) {
            pos++;
            ok = (text[pos] != '\0');   /* no trailing comma */
        }
    }

    if (ok) {
        *out_mask = mask;
    }
    return ok;
}
