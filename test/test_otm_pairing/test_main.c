/*
 * On-board tests for the OTM side of pairing in trailer_wireless.c: boot into pairing mode, PAIR_RESP saves the pairing, UNPAIR and
 * trailer_wireless_forget_pairing() clear it. No wiring needed (the SW3 button is checked by hand:
 * docs/tests/pairing.md).
 *
 *   pio test -e otm_test -f test_otm_pairing
 *
 * WARNING: erases everything app_config has saved on the board. Use a bench board.
 *
 * The ICM is played by trailer_wireless_test_receive(). The OTM's replies (PAIR_ACK, BOOT_INFO) go to a
 * MAC with no board behind it, which is fine: only the OTM's own state is checked.
 */

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include <unity.h>

#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs_flash.h"

#include "app_config.h"
#include "light_outputs.h"
#include "trailer_wireless.h"

#if !defined(ROLE_OTM)
#error "test_otm_pairing needs ROLE_OTM (pio test -e otm_test)"
#endif

#define DEFERRED_WORK_MS    (200U)   /* saves run on the FreeRTOS timer task */

static const uint8_t s_icm[APP_CONFIG_MAC_LEN]   = { 0x24U, 0x0AU, 0xC4U, 0x11U, 0x22U, 0x33U };
static const uint8_t s_other[APP_CONFIG_MAC_LEN] = { 0x24U, 0x0AU, 0xC4U, 0x44U, 0x55U, 0x66U };

static esp_err_t s_nvs_init_result = ESP_FAIL;

void setUp(void) {}
void tearDown(void) {}

static void icm_sends(const uint8_t *from, uint8_t msg_type, trailer_signal_mask_t signals)
{
    trailer_payload_t payload;
    (void)memset(&payload, 0, sizeof(payload));
    payload.pair_info.signals = (uint8_t)signals;
    trailer_wireless_test_receive(from, msg_type, &payload);
}

static void wait_deferred(void)
{
    vTaskDelay(pdMS_TO_TICKS(DEFERRED_WORK_MS));
}

static bool saved_icm_is(const uint8_t *expected)
{
    uint8_t mac[APP_CONFIG_MAC_LEN];
    return app_config_get_icm_mac(mac) && (memcmp(mac, expected, APP_CONFIG_MAC_LEN) == 0);
}

/* ---------------------------------------------------------------------------
 * Tests (in order)
 * ------------------------------------------------------------------------- */

static void test_boot_unpaired_starts_pairing(void)
{
    TEST_ASSERT_EQUAL(ESP_OK, s_nvs_init_result);
    TEST_ASSERT_EQUAL(ESP_OK, app_config_test_erase_all());
    TEST_ASSERT_EQUAL(ESP_OK, trailer_wireless_init());
    TEST_ASSERT_EQUAL(ESP_OK, light_outputs_init());
    TEST_ASSERT_EQUAL(ESP_OK, trailer_wireless_pairing_init());

    TEST_ASSERT_TRUE(trailer_wireless_is_pairing());
    TEST_ASSERT_FALSE(trailer_wireless_is_paired());
    TEST_ASSERT_EQUAL_HEX8(TRAILER_SIGNAL_NONE, app_config_get_signal_mask());
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, trailer_wireless_send_boot_info());   /* no ICM yet */
}

static void test_flash_then_pair_resp_saves(void)
{
    icm_sends(s_icm, COMM_MSG_FLASH, TRAILER_SIGNAL_NONE);
    TEST_ASSERT_TRUE(light_outputs_is_identifying());   /* blinking so the user can find it */

    icm_sends(s_icm, COMM_MSG_PAIR_RESP, TRAILER_SIGNAL_RUN | TRAILER_SIGNAL_RIGHT);
    wait_deferred();

    TEST_ASSERT_TRUE(saved_icm_is(s_icm));
    TEST_ASSERT_EQUAL_HEX8(TRAILER_SIGNAL_RUN | TRAILER_SIGNAL_RIGHT, app_config_get_signal_mask());
    TEST_ASSERT_TRUE(trailer_wireless_is_paired());
    TEST_ASSERT_FALSE(trailer_wireless_is_pairing());
    TEST_ASSERT_FALSE(light_outputs_is_identifying());  /* blink stops once saved */
}

static void test_paired_ignores_other_icms(void)
{
    icm_sends(s_other, COMM_MSG_PAIR_RESP, TRAILER_SIGNAL_LEFT);
    icm_sends(s_other, COMM_MSG_UNPAIR, TRAILER_SIGNAL_NONE);
    wait_deferred();
    TEST_ASSERT_TRUE(saved_icm_is(s_icm));               /* still paired to the first ICM */
    TEST_ASSERT_EQUAL_HEX8(TRAILER_SIGNAL_RUN | TRAILER_SIGNAL_RIGHT, app_config_get_signal_mask());
}

static void test_repeated_pair_resp_keeps_pairing(void)
{
    /* The ICM resends PAIR_RESP when it missed our PAIR_ACK: still paired, nothing changes. */
    icm_sends(s_icm, COMM_MSG_PAIR_RESP, TRAILER_SIGNAL_RUN | TRAILER_SIGNAL_RIGHT);
    wait_deferred();
    TEST_ASSERT_TRUE(saved_icm_is(s_icm));
    TEST_ASSERT_TRUE(trailer_wireless_is_paired());
}

static void test_boot_info_sendable_when_paired(void)
{
    /* Queued to the radio; no ICM answers, which doesn't matter here. */
    TEST_ASSERT_EQUAL(ESP_OK, trailer_wireless_send_boot_info());
}

static void test_unpair_from_icm_forgets(void)
{
    icm_sends(s_icm, COMM_MSG_UNPAIR, TRAILER_SIGNAL_NONE);
    wait_deferred();
    TEST_ASSERT_FALSE(saved_icm_is(s_icm));
    TEST_ASSERT_EQUAL_HEX8(TRAILER_SIGNAL_NONE, app_config_get_signal_mask());
    TEST_ASSERT_FALSE(trailer_wireless_is_paired());
    TEST_ASSERT_TRUE(trailer_wireless_is_pairing());
}

static void test_save_rejects_bad_signals(void)
{
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG,
                      trailer_wireless_save_pairing(s_icm, TRAILER_SIGNAL_LEFT | TRAILER_SIGNAL_RIGHT));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, trailer_wireless_save_pairing(s_icm, TRAILER_SIGNAL_NONE));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, trailer_wireless_save_pairing(NULL, TRAILER_SIGNAL_LEFT));
    TEST_ASSERT_FALSE(saved_icm_is(s_icm));
}

static void test_save_and_forget_directly(void)
{
    /* What the button does: trailer_wireless_forget_pairing(). */
    icm_sends(s_icm, COMM_MSG_PAIR_RESP, TRAILER_SIGNAL_LEFT);
    wait_deferred();
    TEST_ASSERT_TRUE(saved_icm_is(s_icm));
    TEST_ASSERT_EQUAL_HEX8(TRAILER_SIGNAL_LEFT, app_config_get_signal_mask());

    TEST_ASSERT_EQUAL(ESP_OK, trailer_wireless_forget_pairing());
    TEST_ASSERT_FALSE(saved_icm_is(s_icm));
    TEST_ASSERT_TRUE(trailer_wireless_is_pairing());

    TEST_ASSERT_EQUAL(ESP_OK, trailer_wireless_forget_pairing());     /* again, while unpaired: harmless */
}

static void test_pairing_survives_reload(void)
{
    icm_sends(s_icm, COMM_MSG_PAIR_RESP, TRAILER_SIGNAL_RUN);
    wait_deferred();
    TEST_ASSERT_EQUAL(ESP_OK, app_config_test_reload());  /* as after a reboot */
    TEST_ASSERT_TRUE(saved_icm_is(s_icm));
    TEST_ASSERT_EQUAL_HEX8(TRAILER_SIGNAL_RUN, app_config_get_signal_mask());
    TEST_ASSERT_EQUAL(ESP_OK, trailer_wireless_forget_pairing());
}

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
    RUN_TEST(test_boot_unpaired_starts_pairing);   /* must stay first */
    RUN_TEST(test_flash_then_pair_resp_saves);
    RUN_TEST(test_paired_ignores_other_icms);
    RUN_TEST(test_repeated_pair_resp_keeps_pairing);
    RUN_TEST(test_boot_info_sendable_when_paired);
    RUN_TEST(test_unpair_from_icm_forgets);
    RUN_TEST(test_save_rejects_bad_signals);
    RUN_TEST(test_save_and_forget_directly);
    RUN_TEST(test_pairing_survives_reload);
    (void)app_config_test_erase_all();   /* leave the board clean */
    UNITY_END();
}
