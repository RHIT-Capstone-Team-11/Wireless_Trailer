/*
 * On-board tests for app_config (saved settings). No wiring needed.
 *
 *   ICM: pio test -e icm_test -f test_app_config
 *   OTM: pio test -e otm_test -f test_app_config
 *
 * WARNING: these tests erase everything app_config has saved on the board (NVS namespace
 * "trailer_cfg"): pairing, keys, name and trip number. Use a bench board, not a paired unit.
 *
 * Each environment builds this file for its role (ROLE_ICM or ROLE_OTM in platformio.ini): the shared
 * tests run in both, plus that role's own tests. "Reload" (app_config_test_reload) stands in for a
 * reboot, so the tests can check that saved data comes back.
 *
 * Tests run in order: the "before init" test must run before anything calls app_config_init(). Every
 * later test starts from an erased board (fresh_board()).
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <unity.h>

#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs_flash.h"

#include "app_config.h"
#include "firmware_version.h"

#if !defined(ROLE_ICM) && !defined(ROLE_OTM)
#error "test_app_config needs ROLE_ICM or ROLE_OTM in the environment's build_flags"
#endif

/* ---------------------------------------------------------------------------
 * Helpers
 * ------------------------------------------------------------------------- */

static esp_err_t s_nvs_init_result = ESP_FAIL;   /* set in app_main, checked by the first test */

void setUp(void)
{
}

void tearDown(void)
{
}

/* Erase all saved settings and reload: the board looks brand new. */
static void fresh_board(void)
{
    TEST_ASSERT_EQUAL(ESP_OK, app_config_test_erase_all());
}

static void fill_bytes(uint8_t *bytes, size_t length, uint8_t seed)
{
    for (size_t i = 0U; i < length; i++) {
        bytes[i] = (uint8_t)(seed + (uint8_t)i);
    }
}

/* ---------------------------------------------------------------------------
 * Shared tests (both roles)
 * ------------------------------------------------------------------------- */

static void test_nvs_ready(void)
{
    TEST_ASSERT_EQUAL_MESSAGE(ESP_OK, s_nvs_init_result, "nvs_flash_init failed");
}

static void test_labels(void)
{
    char longest[APP_CONFIG_LABEL_MAX_LEN + 2U];

    TEST_ASSERT_TRUE(app_config_label_is_valid("A"));
    TEST_ASSERT_TRUE(app_config_label_is_valid("left turn and brake light"));
    TEST_ASSERT_TRUE(app_config_label_is_valid("Rear 2 - L/R & Joe's"));

    (void)memset(longest, 'a', sizeof(longest));
    longest[APP_CONFIG_LABEL_MAX_LEN] = '\0';                      /* 48 characters */
    TEST_ASSERT_TRUE(app_config_label_is_valid(longest));
    longest[APP_CONFIG_LABEL_MAX_LEN] = 'a';
    longest[APP_CONFIG_LABEL_MAX_LEN + 1U] = '\0';                 /* 49 characters */
    TEST_ASSERT_FALSE(app_config_label_is_valid(longest));

    TEST_ASSERT_FALSE(app_config_label_is_valid(NULL));
    TEST_ASSERT_FALSE(app_config_label_is_valid(""));
    TEST_ASSERT_FALSE(app_config_label_is_valid(" front"));          /* leading space */
    TEST_ASSERT_FALSE(app_config_label_is_valid("front "));          /* trailing space */
    TEST_ASSERT_FALSE(app_config_label_is_valid("front  left"));     /* double space */
    TEST_ASSERT_FALSE(app_config_label_is_valid("front_left"));      /* not an allowed character */
    TEST_ASSERT_FALSE(app_config_label_is_valid("front!"));
    TEST_ASSERT_FALSE(app_config_label_is_valid("caf\xC3\xA9"));     /* non-ASCII */
}

static void test_names(void)
{
    TEST_ASSERT_TRUE(app_config_name_is_valid("Trailer 12"));
    TEST_ASSERT_TRUE(app_config_name_is_valid("123456789012345678901234"));    /* 24 */
    TEST_ASSERT_FALSE(app_config_name_is_valid("1234567890123456789012345"));  /* 25 */
    TEST_ASSERT_FALSE(app_config_name_is_valid(""));
    TEST_ASSERT_FALSE(app_config_name_is_valid(NULL));
    TEST_ASSERT_FALSE(app_config_name_is_valid("Trailer  12"));
}

static void test_signals(void)
{
    TEST_ASSERT_TRUE(app_config_signals_are_valid(TRAILER_SIGNAL_RUN));
    TEST_ASSERT_TRUE(app_config_signals_are_valid(TRAILER_SIGNAL_LEFT));
    TEST_ASSERT_TRUE(app_config_signals_are_valid(TRAILER_SIGNAL_RIGHT));
    TEST_ASSERT_TRUE(app_config_signals_are_valid((trailer_signal_mask_t)(TRAILER_SIGNAL_RUN | TRAILER_SIGNAL_LEFT)));
    TEST_ASSERT_TRUE(app_config_signals_are_valid((trailer_signal_mask_t)(TRAILER_SIGNAL_RUN | TRAILER_SIGNAL_RIGHT)));

    TEST_ASSERT_FALSE(app_config_signals_are_valid(TRAILER_SIGNAL_NONE));
    TEST_ASSERT_FALSE(app_config_signals_are_valid((trailer_signal_mask_t)(TRAILER_SIGNAL_LEFT | TRAILER_SIGNAL_RIGHT)));
    TEST_ASSERT_FALSE(app_config_signals_are_valid(TRAILER_SIGNAL_BACKUP));
    TEST_ASSERT_FALSE(app_config_signals_are_valid((trailer_signal_mask_t)(TRAILER_SIGNAL_RUN | TRAILER_SIGNAL_BACKUP)));
    TEST_ASSERT_FALSE(app_config_signals_are_valid((trailer_signal_mask_t)0x10U));   /* unknown bit */
}

static void test_firmware_version(void)
{
    const char *version = app_config_get_firmware_version();

    TEST_ASSERT_EQUAL_STRING(FIRMWARE_VERSION, version);
    /* YYYY.MM.DD (optionally .N): digits with dots at positions 4 and 7 */
    TEST_ASSERT_TRUE(strlen(version) >= 10U);
    TEST_ASSERT_EQUAL_INT((int)'.', (int)version[4]);
    TEST_ASSERT_EQUAL_INT((int)'.', (int)version[7]);
}

static void test_serial(void)
{
    uint8_t serial[APP_CONFIG_MAC_LEN] = { 0U };
    const uint8_t zero[APP_CONFIG_MAC_LEN] = { 0U };

    TEST_ASSERT_EQUAL(ESP_OK, app_config_get_serial(serial));
    TEST_ASSERT_TRUE(memcmp(serial, zero, sizeof(serial)) != 0);
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, app_config_get_serial(NULL));
}

static void test_init_twice_ok(void)
{
    fresh_board();
    TEST_ASSERT_EQUAL(ESP_OK, app_config_init());
    TEST_ASSERT_EQUAL(ESP_OK, app_config_init());
}

#if defined(ROLE_ICM)
/* ---------------------------------------------------------------------------
 * ICM tests
 * ------------------------------------------------------------------------- */

/* A lamp with MAC 11:22:33:44:55:<n> and a link key filled from n. */
static app_config_lamp_t make_lamp(uint8_t n, trailer_signal_mask_t signals, const char *label)
{
    app_config_lamp_t lamp;

    (void)memset(&lamp, 0, sizeof(lamp));
    lamp.mac[0] = 0x11U;
    lamp.mac[1] = 0x22U;
    lamp.mac[2] = 0x33U;
    lamp.mac[3] = 0x44U;
    lamp.mac[4] = 0x55U;
    lamp.mac[5] = n;
    lamp.signals = signals;
    (void)strncpy(lamp.label, label, APP_CONFIG_LABEL_MAX_LEN);
    fill_bytes(lamp.link_key, APP_CONFIG_LINK_KEY_LEN, n);
    lamp.key_pending = false;
    return lamp;
}

static void assert_lamp_equal(const app_config_lamp_t *expected, const app_config_lamp_t *actual)
{
    TEST_ASSERT_EQUAL_HEX8_ARRAY(expected->mac, actual->mac, APP_CONFIG_MAC_LEN);
    TEST_ASSERT_EQUAL_HEX8(expected->signals, actual->signals);
    TEST_ASSERT_EQUAL_STRING(expected->label, actual->label);
    TEST_ASSERT_EQUAL_HEX8_ARRAY(expected->link_key, actual->link_key, APP_CONFIG_LINK_KEY_LEN);
    TEST_ASSERT_EQUAL(expected->key_pending, actual->key_pending);
}

/* Fill all 16 slots: lamps n = 1..16, labels "Lamp 1".."Lamp 16". */
static void add_sixteen_lamps(void)
{
    for (uint8_t n = 1U; n <= APP_CONFIG_MAX_LAMPS; n++) {
        char label[16];
        app_config_lamp_t lamp;

        (void)snprintf(label, sizeof(label), "Lamp %u", (unsigned int)n);
        lamp = make_lamp(n, TRAILER_SIGNAL_RUN, label);
        TEST_ASSERT_EQUAL(ESP_OK, app_config_add_lamp(&lamp));
    }
}

static void test_before_init_icm(void)
{
    const app_config_lamp_t lamp = make_lamp(1U, TRAILER_SIGNAL_RUN, "front left");
    uint8_t key[APP_CONFIG_TRAILER_KEY_LEN];
    uint32_t trip = 0U;

    TEST_ASSERT_EQUAL_UINT8(0U, app_config_lamp_count());
    TEST_ASSERT_FALSE(app_config_find_lamp(lamp.mac, NULL));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, app_config_add_lamp(&lamp));
    TEST_ASSERT_EQUAL(ESP_ERR_NOT_FOUND, app_config_get_trailer_key(key));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, app_config_start_trip(&trip));
    TEST_ASSERT_EQUAL_UINT32(0U, app_config_get_trip());
}

static void test_new_board_is_empty(void)
{
    uint8_t key[APP_CONFIG_TRAILER_KEY_LEN];
    app_config_lamp_t lamp;

    fresh_board();
    TEST_ASSERT_EQUAL_UINT8(0U, app_config_lamp_count());
    TEST_ASSERT_FALSE(app_config_get_lamp(0U, &lamp));
    TEST_ASSERT_EQUAL(ESP_ERR_NOT_FOUND, app_config_get_trailer_key(key));
    TEST_ASSERT_EQUAL_UINT32(0U, app_config_get_trip());
}

static void test_default_name(void)
{
    uint8_t serial[APP_CONFIG_MAC_LEN];
    char expected[APP_CONFIG_NAME_MAX_LEN + 1U];
    char name[APP_CONFIG_NAME_MAX_LEN + 1U];

    fresh_board();
    TEST_ASSERT_EQUAL(ESP_OK, app_config_get_serial(serial));
    (void)snprintf(expected, sizeof(expected), "New Trailer %02X%02X", serial[4], serial[5]);
    app_config_get_trailer_name(name);
    TEST_ASSERT_EQUAL_STRING(expected, name);
    TEST_ASSERT_TRUE(app_config_name_is_valid(name));
}

static void test_add_find_get(void)
{
    const app_config_lamp_t a = make_lamp(1U, TRAILER_SIGNAL_RUN, "front left marker");
    const app_config_lamp_t b = make_lamp(2U, (trailer_signal_mask_t)(TRAILER_SIGNAL_RUN | TRAILER_SIGNAL_LEFT),
                                          "left tail and brake");
    app_config_lamp_t out;

    fresh_board();
    TEST_ASSERT_EQUAL(ESP_OK, app_config_add_lamp(&a));
    TEST_ASSERT_EQUAL(ESP_OK, app_config_add_lamp(&b));
    TEST_ASSERT_EQUAL_UINT8(2U, app_config_lamp_count());

    TEST_ASSERT_TRUE(app_config_find_lamp(b.mac, &out));
    assert_lamp_equal(&b, &out);
    TEST_ASSERT_TRUE(app_config_find_lamp(a.mac, NULL));

    TEST_ASSERT_TRUE(app_config_get_lamp(0U, &out));
    assert_lamp_equal(&a, &out);
    TEST_ASSERT_TRUE(app_config_get_lamp(1U, &out));
    assert_lamp_equal(&b, &out);
    TEST_ASSERT_FALSE(app_config_get_lamp(2U, &out));
}

static void test_add_rejects_bad_input(void)
{
    const app_config_lamp_t good = make_lamp(1U, TRAILER_SIGNAL_RUN, "front left");
    app_config_lamp_t bad_label  = make_lamp(2U, TRAILER_SIGNAL_RUN, "front left");
    const app_config_lamp_t bad_signals =
        make_lamp(3U, (trailer_signal_mask_t)(TRAILER_SIGNAL_LEFT | TRAILER_SIGNAL_RIGHT), "both turns");

    fresh_board();
    bad_label.label[0] = ' ';   /* leading space */
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, app_config_add_lamp(NULL));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, app_config_add_lamp(&bad_label));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, app_config_add_lamp(&bad_signals));
    TEST_ASSERT_EQUAL_UINT8(0U, app_config_lamp_count());

    TEST_ASSERT_EQUAL(ESP_OK, app_config_add_lamp(&good));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, app_config_add_lamp(&good));   /* already paired */
    TEST_ASSERT_EQUAL_UINT8(1U, app_config_lamp_count());
}

static void test_sixteen_lamps_max(void)
{
    const app_config_lamp_t extra = make_lamp(17U, TRAILER_SIGNAL_RUN, "one too many");

    fresh_board();
    add_sixteen_lamps();
    TEST_ASSERT_EQUAL_UINT8(APP_CONFIG_MAX_LAMPS, app_config_lamp_count());
    TEST_ASSERT_EQUAL(ESP_ERR_NO_MEM, app_config_add_lamp(&extra));
    TEST_ASSERT_EQUAL_UINT8(APP_CONFIG_MAX_LAMPS, app_config_lamp_count());
}

static void test_edit_lamp(void)
{
    const app_config_lamp_t original = make_lamp(1U, TRAILER_SIGNAL_RUN, "front left");
    const trailer_signal_mask_t new_signals = (trailer_signal_mask_t)(TRAILER_SIGNAL_RUN | TRAILER_SIGNAL_LEFT);
    const app_config_lamp_t unknown = make_lamp(9U, TRAILER_SIGNAL_RUN, "not paired");
    app_config_lamp_t out;

    fresh_board();
    TEST_ASSERT_EQUAL(ESP_OK, app_config_add_lamp(&original));
    TEST_ASSERT_EQUAL(ESP_OK, app_config_edit_lamp(original.mac, new_signals, "left tail"));

    TEST_ASSERT_TRUE(app_config_find_lamp(original.mac, &out));
    TEST_ASSERT_EQUAL_HEX8(new_signals, out.signals);
    TEST_ASSERT_EQUAL_STRING("left tail", out.label);
    TEST_ASSERT_EQUAL_HEX8_ARRAY(original.link_key, out.link_key, APP_CONFIG_LINK_KEY_LEN);   /* unchanged */

    TEST_ASSERT_EQUAL(ESP_ERR_NOT_FOUND, app_config_edit_lamp(unknown.mac, TRAILER_SIGNAL_RUN, "x"));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, app_config_edit_lamp(original.mac, TRAILER_SIGNAL_BACKUP, "x"));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, app_config_edit_lamp(original.mac, TRAILER_SIGNAL_RUN, "bad  label"));
    TEST_ASSERT_TRUE(app_config_find_lamp(original.mac, &out));
    TEST_ASSERT_EQUAL_STRING("left tail", out.label);   /* failed edits changed nothing */
}

static void test_remove_lamp_frees_slot(void)
{
    const app_config_lamp_t third = make_lamp(3U, TRAILER_SIGNAL_RUN, "Lamp 3");
    const app_config_lamp_t replacement = make_lamp(20U, TRAILER_SIGNAL_RIGHT, "replacement");

    fresh_board();
    add_sixteen_lamps();
    TEST_ASSERT_EQUAL(ESP_OK, app_config_remove_lamp(third.mac));
    TEST_ASSERT_EQUAL_UINT8(15U, app_config_lamp_count());
    TEST_ASSERT_FALSE(app_config_find_lamp(third.mac, NULL));
    TEST_ASSERT_EQUAL(ESP_ERR_NOT_FOUND, app_config_remove_lamp(third.mac));

    TEST_ASSERT_EQUAL(ESP_OK, app_config_add_lamp(&replacement));   /* uses the freed slot */
    TEST_ASSERT_EQUAL_UINT8(16U, app_config_lamp_count());
}

static void test_remove_all_keeps_trailer(void)
{
    uint8_t key[APP_CONFIG_TRAILER_KEY_LEN];
    uint8_t out_key[APP_CONFIG_TRAILER_KEY_LEN];
    char name[APP_CONFIG_NAME_MAX_LEN + 1U];

    fresh_board();
    fill_bytes(key, sizeof(key), 0xA0U);
    TEST_ASSERT_EQUAL(ESP_OK, app_config_set_trailer_key(key));
    TEST_ASSERT_EQUAL(ESP_OK, app_config_set_trailer_name("Trailer 7"));
    add_sixteen_lamps();

    TEST_ASSERT_EQUAL(ESP_OK, app_config_remove_all_lamps());
    TEST_ASSERT_EQUAL_UINT8(0U, app_config_lamp_count());
    TEST_ASSERT_EQUAL(ESP_OK, app_config_get_trailer_key(out_key));
    TEST_ASSERT_EQUAL_HEX8_ARRAY(key, out_key, sizeof(key));
    app_config_get_trailer_name(name);
    TEST_ASSERT_EQUAL_STRING("Trailer 7", name);
}

static void test_key_pending(void)
{
    const app_config_lamp_t a = make_lamp(1U, TRAILER_SIGNAL_RUN, "Lamp A");
    const app_config_lamp_t b = make_lamp(2U, TRAILER_SIGNAL_RUN, "Lamp B");
    const app_config_lamp_t unknown = make_lamp(9U, TRAILER_SIGNAL_RUN, "not paired");
    app_config_lamp_t out;

    fresh_board();
    TEST_ASSERT_EQUAL(ESP_OK, app_config_add_lamp(&a));
    TEST_ASSERT_EQUAL(ESP_OK, app_config_add_lamp(&b));

    TEST_ASSERT_EQUAL(ESP_OK, app_config_set_all_key_pending());
    TEST_ASSERT_TRUE(app_config_find_lamp(a.mac, &out));
    TEST_ASSERT_TRUE(out.key_pending);
    TEST_ASSERT_TRUE(app_config_find_lamp(b.mac, &out));
    TEST_ASSERT_TRUE(out.key_pending);

    TEST_ASSERT_EQUAL(ESP_OK, app_config_clear_key_pending(a.mac));
    TEST_ASSERT_TRUE(app_config_find_lamp(a.mac, &out));
    TEST_ASSERT_FALSE(out.key_pending);
    TEST_ASSERT_TRUE(app_config_find_lamp(b.mac, &out));
    TEST_ASSERT_TRUE(out.key_pending);   /* only the one that confirmed */

    TEST_ASSERT_EQUAL(ESP_OK, app_config_clear_key_pending(a.mac));   /* already clear: fine */
    TEST_ASSERT_EQUAL(ESP_ERR_NOT_FOUND, app_config_clear_key_pending(unknown.mac));
}

static void test_trailer_key(void)
{
    uint8_t key[APP_CONFIG_TRAILER_KEY_LEN];
    uint8_t out_key[APP_CONFIG_TRAILER_KEY_LEN];

    fresh_board();
    fill_bytes(key, sizeof(key), 0x10U);
    TEST_ASSERT_EQUAL(ESP_OK, app_config_set_trailer_key(key));
    TEST_ASSERT_EQUAL(ESP_OK, app_config_get_trailer_key(out_key));
    TEST_ASSERT_EQUAL_HEX8_ARRAY(key, out_key, sizeof(key));

    fill_bytes(key, sizeof(key), 0x80U);   /* re-key */
    TEST_ASSERT_EQUAL(ESP_OK, app_config_set_trailer_key(key));
    TEST_ASSERT_EQUAL(ESP_OK, app_config_get_trailer_key(out_key));
    TEST_ASSERT_EQUAL_HEX8_ARRAY(key, out_key, sizeof(key));

    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, app_config_set_trailer_key(NULL));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, app_config_get_trailer_key(NULL));
}

static void test_trailer_name(void)
{
    char name[APP_CONFIG_NAME_MAX_LEN + 1U];

    fresh_board();
    TEST_ASSERT_EQUAL(ESP_OK, app_config_set_trailer_name("Trailer 12"));
    app_config_get_trailer_name(name);
    TEST_ASSERT_EQUAL_STRING("Trailer 12", name);

    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, app_config_set_trailer_name(" bad"));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, app_config_set_trailer_name("1234567890123456789012345"));
    app_config_get_trailer_name(name);
    TEST_ASSERT_EQUAL_STRING("Trailer 12", name);   /* unchanged */
}

static void test_trip_counter(void)
{
    uint32_t trip = 0U;

    fresh_board();
    TEST_ASSERT_EQUAL_UINT32(0U, app_config_get_trip());
    TEST_ASSERT_EQUAL(ESP_OK, app_config_start_trip(&trip));
    TEST_ASSERT_EQUAL_UINT32(1U, trip);
    TEST_ASSERT_EQUAL(ESP_OK, app_config_start_trip(&trip));
    TEST_ASSERT_EQUAL_UINT32(2U, trip);
    TEST_ASSERT_EQUAL_UINT32(2U, app_config_get_trip());
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, app_config_start_trip(NULL));
}

static void test_survives_reboot_icm(void)
{
    app_config_lamp_t a = make_lamp(1U, TRAILER_SIGNAL_RUN, "front left");
    app_config_lamp_t b = make_lamp(2U, (trailer_signal_mask_t)(TRAILER_SIGNAL_RUN | TRAILER_SIGNAL_RIGHT),
                                    "right tail");
    uint8_t key[APP_CONFIG_TRAILER_KEY_LEN];
    uint8_t out_key[APP_CONFIG_TRAILER_KEY_LEN];
    char name[APP_CONFIG_NAME_MAX_LEN + 1U];
    app_config_lamp_t out;
    uint32_t trip = 0U;

    fresh_board();
    fill_bytes(key, sizeof(key), 0x33U);
    TEST_ASSERT_EQUAL(ESP_OK, app_config_add_lamp(&a));
    TEST_ASSERT_EQUAL(ESP_OK, app_config_add_lamp(&b));
    TEST_ASSERT_EQUAL(ESP_OK, app_config_set_all_key_pending());
    TEST_ASSERT_EQUAL(ESP_OK, app_config_set_trailer_key(key));
    TEST_ASSERT_EQUAL(ESP_OK, app_config_set_trailer_name("Yard 4"));
    TEST_ASSERT_EQUAL(ESP_OK, app_config_start_trip(&trip));

    TEST_ASSERT_EQUAL(ESP_OK, app_config_test_reload());   /* "reboot" */

    a.key_pending = true;
    b.key_pending = true;
    TEST_ASSERT_EQUAL_UINT8(2U, app_config_lamp_count());
    TEST_ASSERT_TRUE(app_config_find_lamp(a.mac, &out));
    assert_lamp_equal(&a, &out);
    TEST_ASSERT_TRUE(app_config_find_lamp(b.mac, &out));
    assert_lamp_equal(&b, &out);
    TEST_ASSERT_EQUAL(ESP_OK, app_config_get_trailer_key(out_key));
    TEST_ASSERT_EQUAL_HEX8_ARRAY(key, out_key, sizeof(key));
    app_config_get_trailer_name(name);
    TEST_ASSERT_EQUAL_STRING("Yard 4", name);

    TEST_ASSERT_EQUAL_UINT32(0U, app_config_get_trip());   /* new power-up: not started yet */
    TEST_ASSERT_EQUAL(ESP_OK, app_config_start_trip(&trip));
    TEST_ASSERT_EQUAL_UINT32(2U, trip);                    /* continues from the saved trip */
}
#endif /* ROLE_ICM */

#if defined(ROLE_OTM)
/* ---------------------------------------------------------------------------
 * OTM tests
 * ------------------------------------------------------------------------- */

static const uint8_t k_icm_mac[APP_CONFIG_MAC_LEN] = { 0xA0U, 0xB1U, 0xC2U, 0xD3U, 0xE4U, 0xF5U };

/* Pair with k_icm_mac using keys filled from 0x40 (link) and 0x70 (trailer). */
static void pair(trailer_signal_mask_t signals)
{
    uint8_t link_key[APP_CONFIG_LINK_KEY_LEN];
    uint8_t trailer_key[APP_CONFIG_TRAILER_KEY_LEN];

    fill_bytes(link_key, sizeof(link_key), 0x40U);
    fill_bytes(trailer_key, sizeof(trailer_key), 0x70U);
    TEST_ASSERT_EQUAL(ESP_OK, app_config_save_pairing(k_icm_mac, link_key, trailer_key, signals));
}

static void assert_unpaired(void)
{
    uint8_t mac[APP_CONFIG_MAC_LEN];
    uint8_t link_key[APP_CONFIG_LINK_KEY_LEN];
    uint8_t trailer_key[APP_CONFIG_TRAILER_KEY_LEN];

    TEST_ASSERT_EQUAL_HEX8(TRAILER_SIGNAL_NONE, app_config_get_signal_mask());
    TEST_ASSERT_FALSE(app_config_get_icm_mac(mac));
    TEST_ASSERT_FALSE(app_config_get_link_key(link_key));
    TEST_ASSERT_EQUAL(ESP_ERR_NOT_FOUND, app_config_get_trailer_key(trailer_key));
    TEST_ASSERT_EQUAL_UINT32(0U, app_config_get_last_trip());
}

static void test_before_init_otm(void)
{
    uint8_t link_key[APP_CONFIG_LINK_KEY_LEN] = { 0U };
    uint8_t trailer_key[APP_CONFIG_TRAILER_KEY_LEN] = { 0U };

    assert_unpaired();
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE,
                      app_config_save_pairing(k_icm_mac, link_key, trailer_key, TRAILER_SIGNAL_RUN));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, app_config_set_last_trip(1U));
}

static void test_new_board_is_unpaired(void)
{
    fresh_board();
    assert_unpaired();
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, app_config_set_signal_mask(TRAILER_SIGNAL_RUN));
}

static void test_save_pairing(void)
{
    const trailer_signal_mask_t signals = (trailer_signal_mask_t)(TRAILER_SIGNAL_RUN | TRAILER_SIGNAL_LEFT);
    uint8_t expected_link[APP_CONFIG_LINK_KEY_LEN];
    uint8_t expected_trailer[APP_CONFIG_TRAILER_KEY_LEN];
    uint8_t mac[APP_CONFIG_MAC_LEN];
    uint8_t link_key[APP_CONFIG_LINK_KEY_LEN];
    uint8_t trailer_key[APP_CONFIG_TRAILER_KEY_LEN];

    fresh_board();
    pair(signals);
    fill_bytes(expected_link, sizeof(expected_link), 0x40U);
    fill_bytes(expected_trailer, sizeof(expected_trailer), 0x70U);

    TEST_ASSERT_EQUAL_HEX8(signals, app_config_get_signal_mask());
    TEST_ASSERT_TRUE(app_config_get_icm_mac(mac));
    TEST_ASSERT_EQUAL_HEX8_ARRAY(k_icm_mac, mac, sizeof(mac));
    TEST_ASSERT_TRUE(app_config_get_link_key(link_key));
    TEST_ASSERT_EQUAL_HEX8_ARRAY(expected_link, link_key, sizeof(link_key));
    TEST_ASSERT_EQUAL(ESP_OK, app_config_get_trailer_key(trailer_key));
    TEST_ASSERT_EQUAL_HEX8_ARRAY(expected_trailer, trailer_key, sizeof(trailer_key));
}

static void test_save_pairing_rejects_bad_input(void)
{
    uint8_t link_key[APP_CONFIG_LINK_KEY_LEN] = { 0U };
    uint8_t trailer_key[APP_CONFIG_TRAILER_KEY_LEN] = { 0U };

    fresh_board();
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, app_config_save_pairing(NULL, link_key, trailer_key, TRAILER_SIGNAL_RUN));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, app_config_save_pairing(k_icm_mac, NULL, trailer_key, TRAILER_SIGNAL_RUN));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, app_config_save_pairing(k_icm_mac, link_key, NULL, TRAILER_SIGNAL_RUN));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG,
                      app_config_save_pairing(k_icm_mac, link_key, trailer_key, TRAILER_SIGNAL_NONE));
    assert_unpaired();
}

static void test_label_edit_changes_signals_only(void)
{
    uint8_t link_key[APP_CONFIG_LINK_KEY_LEN];
    uint8_t expected_link[APP_CONFIG_LINK_KEY_LEN];

    fresh_board();
    pair(TRAILER_SIGNAL_RUN);
    TEST_ASSERT_EQUAL(ESP_OK, app_config_set_signal_mask(TRAILER_SIGNAL_RIGHT));
    TEST_ASSERT_EQUAL_HEX8(TRAILER_SIGNAL_RIGHT, app_config_get_signal_mask());

    fill_bytes(expected_link, sizeof(expected_link), 0x40U);
    TEST_ASSERT_TRUE(app_config_get_link_key(link_key));
    TEST_ASSERT_EQUAL_HEX8_ARRAY(expected_link, link_key, sizeof(link_key));   /* unchanged */

    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG,
                      app_config_set_signal_mask((trailer_signal_mask_t)(TRAILER_SIGNAL_LEFT | TRAILER_SIGNAL_RIGHT)));
    TEST_ASSERT_EQUAL_HEX8(TRAILER_SIGNAL_RIGHT, app_config_get_signal_mask());
}

static void test_rekey(void)
{
    uint8_t new_key[APP_CONFIG_TRAILER_KEY_LEN];
    uint8_t out_key[APP_CONFIG_TRAILER_KEY_LEN];
    uint8_t mac[APP_CONFIG_MAC_LEN];

    fresh_board();
    fill_bytes(new_key, sizeof(new_key), 0xC0U);
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, app_config_set_trailer_key(new_key));   /* not paired */

    pair(TRAILER_SIGNAL_LEFT);
    TEST_ASSERT_EQUAL(ESP_OK, app_config_set_trailer_key(new_key));
    TEST_ASSERT_EQUAL(ESP_OK, app_config_get_trailer_key(out_key));
    TEST_ASSERT_EQUAL_HEX8_ARRAY(new_key, out_key, sizeof(new_key));
    TEST_ASSERT_EQUAL_HEX8(TRAILER_SIGNAL_LEFT, app_config_get_signal_mask());   /* unchanged */
    TEST_ASSERT_TRUE(app_config_get_icm_mac(mac));
    TEST_ASSERT_EQUAL_HEX8_ARRAY(k_icm_mac, mac, sizeof(mac));
}

static void test_last_trip(void)
{
    fresh_board();
    TEST_ASSERT_EQUAL_UINT32(0U, app_config_get_last_trip());
    TEST_ASSERT_EQUAL(ESP_OK, app_config_set_last_trip(5U));
    TEST_ASSERT_EQUAL_UINT32(5U, app_config_get_last_trip());
    TEST_ASSERT_EQUAL(ESP_OK, app_config_set_last_trip(5U));               /* same trip: fine */
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, app_config_set_last_trip(4U));  /* older: rejected */
    TEST_ASSERT_EQUAL_UINT32(5U, app_config_get_last_trip());
    TEST_ASSERT_EQUAL(ESP_OK, app_config_set_last_trip(6U));
    TEST_ASSERT_EQUAL_UINT32(6U, app_config_get_last_trip());
}

static void test_survives_reboot_otm(void)
{
    uint8_t mac[APP_CONFIG_MAC_LEN];

    fresh_board();
    pair((trailer_signal_mask_t)(TRAILER_SIGNAL_RUN | TRAILER_SIGNAL_RIGHT));
    TEST_ASSERT_EQUAL(ESP_OK, app_config_set_last_trip(9U));

    TEST_ASSERT_EQUAL(ESP_OK, app_config_test_reload());   /* "reboot" */

    TEST_ASSERT_EQUAL_HEX8((trailer_signal_mask_t)(TRAILER_SIGNAL_RUN | TRAILER_SIGNAL_RIGHT),
                           app_config_get_signal_mask());
    TEST_ASSERT_TRUE(app_config_get_icm_mac(mac));
    TEST_ASSERT_EQUAL_HEX8_ARRAY(k_icm_mac, mac, sizeof(mac));
    TEST_ASSERT_EQUAL_UINT32(9U, app_config_get_last_trip());
}

static void test_clear_pairing(void)
{
    fresh_board();
    pair(TRAILER_SIGNAL_RUN);
    TEST_ASSERT_EQUAL(ESP_OK, app_config_set_last_trip(3U));

    TEST_ASSERT_EQUAL(ESP_OK, app_config_clear_pairing());
    assert_unpaired();

    TEST_ASSERT_EQUAL(ESP_OK, app_config_test_reload());   /* stays cleared after a reboot */
    assert_unpaired();
}
#endif /* ROLE_OTM */

/* ---------------------------------------------------------------------------
 * Runner
 * ------------------------------------------------------------------------- */

void app_main(void)
{
    vTaskDelay(pdMS_TO_TICKS(2000));   /* give the serial monitor time to connect */

    s_nvs_init_result = nvs_flash_init();
    if ((s_nvs_init_result == ESP_ERR_NVS_NO_FREE_PAGES) ||
        (s_nvs_init_result == ESP_ERR_NVS_NEW_VERSION_FOUND)) {
        (void)nvs_flash_erase();
        s_nvs_init_result = nvs_flash_init();
    }

    UNITY_BEGIN();

    RUN_TEST(test_nvs_ready);
#if defined(ROLE_ICM)
    RUN_TEST(test_before_init_icm);   /* must run before anything calls app_config_init() */
#else
    RUN_TEST(test_before_init_otm);   /* must run before anything calls app_config_init() */
#endif

    RUN_TEST(test_labels);
    RUN_TEST(test_names);
    RUN_TEST(test_signals);
    RUN_TEST(test_firmware_version);
    RUN_TEST(test_serial);
    RUN_TEST(test_init_twice_ok);

#if defined(ROLE_ICM)
    RUN_TEST(test_new_board_is_empty);
    RUN_TEST(test_default_name);
    RUN_TEST(test_add_find_get);
    RUN_TEST(test_add_rejects_bad_input);
    RUN_TEST(test_sixteen_lamps_max);
    RUN_TEST(test_edit_lamp);
    RUN_TEST(test_remove_lamp_frees_slot);
    RUN_TEST(test_remove_all_keeps_trailer);
    RUN_TEST(test_key_pending);
    RUN_TEST(test_trailer_key);
    RUN_TEST(test_trailer_name);
    RUN_TEST(test_trip_counter);
    RUN_TEST(test_survives_reboot_icm);
#endif

#if defined(ROLE_OTM)
    RUN_TEST(test_new_board_is_unpaired);
    RUN_TEST(test_save_pairing);
    RUN_TEST(test_save_pairing_rejects_bad_input);
    RUN_TEST(test_label_edit_changes_signals_only);
    RUN_TEST(test_rekey);
    RUN_TEST(test_last_trip);
    RUN_TEST(test_survives_reboot_otm);
    RUN_TEST(test_clear_pairing);
#endif

    UNITY_END();
}
