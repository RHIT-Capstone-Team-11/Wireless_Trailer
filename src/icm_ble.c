#include "icm_ble.h"
#include "sdkconfig.h"

#ifdef CONFIG_BT_NIMBLE_ENABLED
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include "esp_log.h"
#include "esp_mac.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "host/ble_hs.h"
#include "host/util/util.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"

/*
 * MISRA C:2025 deviations in this file:
 * - ESP-IDF / Apache NimBLE headers and APIs use standard `int` return/parameter types
 *   and macros (e.g. BLE_UUID128_INIT, OS_MBUF_PKTLEN) as adopted code.
 */

static const char *TAG = "ICM_BLE";

#define ICM_BLE_ADV_ITVL_MIN      (800U)  /* 500 ms in 0.625 ms units */
#define ICM_BLE_ADV_ITVL_MAX      (1600U) /* 1000 ms in 0.625 ms units */
#define ICM_BLE_MAX_NAME_LEN      (24U)
#define ICM_BLE_MAX_CMD_BYTES     (128U)
#define ICM_BLE_DEFAULT_MTU       (23U)
#define ICM_BLE_PREFERRED_MTU     (517U)
#define ICM_BLE_MAC_LEN           (6U)
#define ICM_BLE_MFG_DATA_LEN      (8U)    /* 2-byte company ID + 6-byte MAC */
#define ICM_BLE_COMPANY_ID_LO     (0xFFU)
#define ICM_BLE_COMPANY_ID_HI     (0xFFU)

/* NimBLE NVS bond store init (defined in ESP-IDF ble_store_config.c). */
void ble_store_config_init(void);

/* 128-bit UUIDs in little-endian byte order per NimBLE BLE_UUID128_INIT. */
static const ble_uuid128_t s_ble_svc_uuid = BLE_UUID128_INIT(
    0x32U, 0xFEU, 0x2BU, 0x8BU, 0x6CU, 0xFCU, 0xE7U, 0x93U,
    0x2BU, 0x44U, 0x18U, 0x0EU, 0xEEU, 0x76U, 0xDEU, 0x09U
);
static const ble_uuid128_t s_ble_cmd_chr_uuid = BLE_UUID128_INIT(
    0xF9U, 0x42U, 0x16U, 0x9BU, 0x76U, 0x3BU, 0xD8U, 0x9CU,
    0x28U, 0x47U, 0x88U, 0x0AU, 0x29U, 0xCDU, 0xAFU, 0x08U
);
static const ble_uuid128_t s_ble_events_chr_uuid = BLE_UUID128_INIT(
    0xC5U, 0x96U, 0xF7U, 0x76U, 0xB5U, 0xCCU, 0x07U, 0x86U,
    0x35U, 0x49U, 0xC8U, 0xBEU, 0xA6U, 0xA3U, 0x67U, 0x08U
);
static const ble_uuid128_t s_ble_data_chr_uuid = BLE_UUID128_INIT(
    0x12U, 0xBDU, 0x21U, 0x3AU, 0xF7U, 0x7CU, 0xF8U, 0x8CU,
    0xFCU, 0x49U, 0x00U, 0xFBU, 0xBEU, 0x31U, 0xECU, 0xDAU
);

static uint8_t s_ble_own_addr_type = 0U;
static uint16_t s_ble_conn_handle = BLE_HS_CONN_HANDLE_NONE;
static uint16_t s_ble_conn_mtu = ICM_BLE_DEFAULT_MTU;
static bool s_ble_events_subscribed = false;
static bool s_ble_data_subscribed = false;
static uint16_t s_ble_events_val_handle = 0U;
static uint16_t s_ble_data_val_handle = 0U;
static char s_ble_device_name[ICM_BLE_MAX_NAME_LEN + 1U];
static uint8_t s_ble_mfg_data[ICM_BLE_MFG_DATA_LEN];
static icm_ble_cmd_cb_t s_ble_cmd_cb = NULL;

static int ble_gap_event(struct ble_gap_event *event, void *arg);

static int ble_gatt_access_cb(uint16_t conn_handle,
                              uint16_t attr_handle,
                              struct ble_gatt_access_ctxt *ctxt,
                              void *arg) {
    (void)conn_handle;
    (void)attr_handle;
    (void)arg;

    if (ctxt == NULL) {
        return BLE_ATT_ERR_UNLIKELY;
    }

    switch (ctxt->op) {
        case BLE_GATT_ACCESS_OP_WRITE_CHR: {
            const uint16_t pkt_len = OS_MBUF_PKTLEN(ctxt->om);
            if (ble_uuid_cmp(ctxt->chr->uuid, &s_ble_cmd_chr_uuid.u) == 0) {
                if (pkt_len > ICM_BLE_MAX_CMD_BYTES) {
                    ESP_LOGW(TAG, "BLE command too long (%u bytes)", (unsigned int)pkt_len);
                    return 0;
                }
                uint8_t cmd_buf[ICM_BLE_MAX_CMD_BYTES + 1U];
                uint16_t copied_len = 0U;
                const int rc = ble_hs_mbuf_to_flat(ctxt->om, cmd_buf, ICM_BLE_MAX_CMD_BYTES, &copied_len);
                if (rc != 0) {
                    return BLE_ATT_ERR_UNLIKELY;
                }
                cmd_buf[copied_len] = (uint8_t)'\0';
                ESP_LOGI(TAG, "BLE command rx (%u bytes): %s", (unsigned int)copied_len, (const char *)cmd_buf);
                if (s_ble_cmd_cb != NULL) {
                    s_ble_cmd_cb((const char *)cmd_buf, copied_len);
                }
                return 0;
            }
            if (ble_uuid_cmp(ctxt->chr->uuid, &s_ble_data_chr_uuid.u) == 0) {
                ESP_LOGI(TAG, "BLE data rx (%u bytes)", (unsigned int)pkt_len);
                return 0;
            }
            return BLE_ATT_ERR_UNLIKELY;
        }
        default:
            return BLE_ATT_ERR_UNLIKELY;
    }
}

static const struct ble_gatt_chr_def s_ble_gatt_chrs[] = {
    {
        .uuid = &s_ble_cmd_chr_uuid.u,
        .access_cb = ble_gatt_access_cb,
        .flags = BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_ENC,
    },
    {
        .uuid = &s_ble_events_chr_uuid.u,
        .access_cb = ble_gatt_access_cb,
        .flags = BLE_GATT_CHR_F_NOTIFY | BLE_GATT_CHR_F_NOTIFY_INDICATE_ENC,
        .val_handle = &s_ble_events_val_handle,
    },
    {
        .uuid = &s_ble_data_chr_uuid.u,
        .access_cb = ble_gatt_access_cb,
        .flags = BLE_GATT_CHR_F_WRITE_NO_RSP | BLE_GATT_CHR_F_WRITE_ENC |
                 BLE_GATT_CHR_F_NOTIFY | BLE_GATT_CHR_F_NOTIFY_INDICATE_ENC,
        .val_handle = &s_ble_data_val_handle,
    },
    {
        .uuid = NULL,
    },
};

static const struct ble_gatt_svc_def s_ble_gatt_svcs[] = {
    {
        .type = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid = &s_ble_svc_uuid.u,
        .characteristics = s_ble_gatt_chrs,
    },
    {
        .type = 0,
    },
};

static void ble_init_identity(void) {
    static const char s_hex_digits[] = "0123456789ABCDEF";
    static const char s_name_prefix[] = "New Trailer ";
    uint8_t base_mac[ICM_BLE_MAC_LEN];
    (void)memset(base_mac, 0, sizeof(base_mac));

    const esp_err_t mac_err = esp_read_mac(base_mac, ESP_MAC_EFUSE_FACTORY);
    if (mac_err != ESP_OK) {
        ESP_LOGW(TAG, "esp_read_mac failed: %s", esp_err_to_name(mac_err));
    }

    s_ble_mfg_data[0] = ICM_BLE_COMPANY_ID_LO;
    s_ble_mfg_data[1] = ICM_BLE_COMPANY_ID_HI;
    (void)memcpy(&s_ble_mfg_data[2], base_mac, ICM_BLE_MAC_LEN);

    const size_t prefix_len = sizeof(s_name_prefix) - 1U;
    (void)memcpy(s_ble_device_name, s_name_prefix, prefix_len);
    s_ble_device_name[prefix_len]      = s_hex_digits[(base_mac[4] >> 4U) & 0x0FU];
    s_ble_device_name[prefix_len + 1U] = s_hex_digits[base_mac[4] & 0x0FU];
    s_ble_device_name[prefix_len + 2U] = s_hex_digits[(base_mac[5] >> 4U) & 0x0FU];
    s_ble_device_name[prefix_len + 3U] = s_hex_digits[base_mac[5] & 0x0FU];
    s_ble_device_name[prefix_len + 4U] = '\0';
}

static void ble_start_advertising(void) {
    struct ble_hs_adv_fields fields;
    (void)memset(&fields, 0, sizeof(fields));
    fields.flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;
    fields.uuids128 = &s_ble_svc_uuid;
    fields.num_uuids128 = 1U;
    fields.uuids128_is_complete = 1U;
    fields.mfg_data = s_ble_mfg_data;
    fields.mfg_data_len = ICM_BLE_MFG_DATA_LEN;

    int rc = ble_gap_adv_set_fields(&fields);
    if (rc != 0) {
        ESP_LOGE(TAG, "ble_gap_adv_set_fields failed: %d", rc);
        return;
    }

    struct ble_hs_adv_fields rsp_fields;
    (void)memset(&rsp_fields, 0, sizeof(rsp_fields));
    rsp_fields.name = (const uint8_t *)s_ble_device_name;
    rsp_fields.name_len = (uint8_t)strlen(s_ble_device_name);
    rsp_fields.name_is_complete = 1U;

    rc = ble_gap_adv_rsp_set_fields(&rsp_fields);
    if (rc != 0) {
        ESP_LOGE(TAG, "ble_gap_adv_rsp_set_fields failed: %d", rc);
        return;
    }

    struct ble_gap_adv_params adv_params;
    (void)memset(&adv_params, 0, sizeof(adv_params));
    adv_params.conn_mode = BLE_GAP_CONN_MODE_UND;
    adv_params.disc_mode = BLE_GAP_DISC_MODE_GEN;
    adv_params.itvl_min = ICM_BLE_ADV_ITVL_MIN;
    adv_params.itvl_max = ICM_BLE_ADV_ITVL_MAX;

    rc = ble_gap_adv_start(s_ble_own_addr_type, NULL, BLE_HS_FOREVER, &adv_params, ble_gap_event, NULL);
    if (rc != 0) {
        ESP_LOGE(TAG, "ble_gap_adv_start failed: %d", rc);
    } else {
        ESP_LOGI(TAG, "BLE advertising started as \"%s\"", s_ble_device_name);
    }
}

static int ble_gap_event(struct ble_gap_event *event, void *arg) {
    (void)arg;
    if (event == NULL) {
        return 0;
    }

    switch (event->type) {
        case BLE_GAP_EVENT_CONNECT:
            if (event->connect.status == 0) {
                s_ble_conn_handle = event->connect.conn_handle;
                s_ble_conn_mtu = ICM_BLE_DEFAULT_MTU;
                s_ble_events_subscribed = false;
                s_ble_data_subscribed = false;
                ESP_LOGI(TAG, "BLE connected (handle=%u)", (unsigned int)s_ble_conn_handle);
            } else {
                ESP_LOGW(TAG, "BLE connect failed (status=%d)", event->connect.status);
                ble_start_advertising();
            }
            break;

        case BLE_GAP_EVENT_DISCONNECT:
            ESP_LOGI(TAG, "BLE disconnected (reason=%d)", event->disconnect.reason);
            s_ble_conn_handle = BLE_HS_CONN_HANDLE_NONE;
            s_ble_conn_mtu = ICM_BLE_DEFAULT_MTU;
            s_ble_events_subscribed = false;
            s_ble_data_subscribed = false;
            ble_start_advertising();
            break;

        case BLE_GAP_EVENT_MTU:
            s_ble_conn_mtu = event->mtu.value;
            ESP_LOGI(TAG, "BLE MTU updated: %u", (unsigned int)s_ble_conn_mtu);
            break;

        case BLE_GAP_EVENT_SUBSCRIBE:
            if (event->subscribe.attr_handle == s_ble_events_val_handle) {
                s_ble_events_subscribed = (event->subscribe.cur_notify != 0U);
            } else if (event->subscribe.attr_handle == s_ble_data_val_handle) {
                s_ble_data_subscribed = (event->subscribe.cur_notify != 0U);
            } else {
                /* Other attribute handles unused. */
            }
            break;

        case BLE_GAP_EVENT_ENC_CHANGE:
            ESP_LOGI(TAG, "BLE encryption change (status=%d)", event->enc_change.status);
            break;

        case BLE_GAP_EVENT_ADV_COMPLETE:
            if (s_ble_conn_handle == BLE_HS_CONN_HANDLE_NONE) {
                ble_start_advertising();
            }
            break;

        default:
            break;
    }
    return 0;
}

static void ble_on_reset(int reason) {
    ESP_LOGW(TAG, "NimBLE host reset (reason=%d)", reason);
}

static void ble_on_sync(void) {
    int rc = ble_hs_util_ensure_addr(0);
    if (rc != 0) {
        ESP_LOGE(TAG, "ble_hs_util_ensure_addr failed: %d", rc);
        return;
    }

    rc = ble_hs_id_infer_auto(0, &s_ble_own_addr_type);
    if (rc != 0) {
        ESP_LOGE(TAG, "ble_hs_id_infer_auto failed: %d", rc);
        return;
    }

    ble_start_advertising();
}

static void ble_host_task(void *param) {
    (void)param;
    ESP_LOGI(TAG, "BLE host task started");
    nimble_port_run();
    nimble_port_freertos_deinit();
}

esp_err_t icm_ble_init(void) {
    ble_init_identity();

    const esp_err_t port_err = nimble_port_init();
    if (port_err != ESP_OK) {
        ESP_LOGE(TAG, "nimble_port_init failed: %s", esp_err_to_name(port_err));
        return port_err;
    }

    ble_hs_cfg.reset_cb = ble_on_reset;
    ble_hs_cfg.sync_cb = ble_on_sync;
    ble_hs_cfg.store_status_cb = ble_store_util_status_rr;
    ble_hs_cfg.sm_io_cap = BLE_SM_IO_CAP_NO_IO;
    ble_hs_cfg.sm_bonding = 1U;
    ble_hs_cfg.sm_mitm = 0U;
    ble_hs_cfg.sm_sc = 1U;
    ble_hs_cfg.sm_our_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_hs_cfg.sm_their_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;

    int rc = ble_att_set_preferred_mtu(ICM_BLE_PREFERRED_MTU);
    if (rc != 0) {
        ESP_LOGE(TAG, "ble_att_set_preferred_mtu failed: %d", rc);
        return ESP_FAIL;
    }

    ble_svc_gap_init();
    ble_svc_gatt_init();

    rc = ble_gatts_count_cfg(s_ble_gatt_svcs);
    if (rc != 0) {
        ESP_LOGE(TAG, "ble_gatts_count_cfg failed: %d", rc);
        return ESP_FAIL;
    }

    rc = ble_gatts_add_svcs(s_ble_gatt_svcs);
    if (rc != 0) {
        ESP_LOGE(TAG, "ble_gatts_add_svcs failed: %d", rc);
        return ESP_FAIL;
    }

    rc = ble_svc_gap_device_name_set(s_ble_device_name);
    if (rc != 0) {
        ESP_LOGE(TAG, "ble_svc_gap_device_name_set failed: %d", rc);
        return ESP_FAIL;
    }

    ble_store_config_init();
    nimble_port_freertos_init(ble_host_task);
    return ESP_OK;
}

esp_err_t icm_ble_register_cmd_cb(icm_ble_cmd_cb_t cb) {
    s_ble_cmd_cb = cb;
    return ESP_OK;
}

esp_err_t icm_ble_send_event(const char *msg) {
    if (msg == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    const size_t msg_len = strlen(msg);
    if ((msg_len == 0U) || (msg_len > ICM_BLE_MAX_CMD_BYTES)) {
        return ESP_ERR_INVALID_SIZE;
    }

    if ((s_ble_conn_handle == BLE_HS_CONN_HANDLE_NONE) || (!s_ble_events_subscribed)) {
        return ESP_ERR_INVALID_STATE;
    }

    struct os_mbuf *om = ble_hs_mbuf_from_flat(msg, (uint16_t)msg_len);
    if (om == NULL) {
        return ESP_ERR_NO_MEM;
    }

    const int rc = ble_gatts_notify_custom(s_ble_conn_handle, s_ble_events_val_handle, om);
    if (rc != 0) {
        ESP_LOGW(TAG, "ble_gatts_notify_custom failed: %d", rc);
        return ESP_FAIL;
    }

    return ESP_OK;
}

#else

#ifdef UNIT_TEST
/* Test builds have Bluetooth off: replies are kept here so the tests can check them. */
#include <string.h>
#define ICM_BLE_TEST_MAX_EVENTS (24U)
static char s_test_events[ICM_BLE_TEST_MAX_EVENTS][129];
static uint32_t s_test_event_count = 0U;
#endif

esp_err_t icm_ble_init(void) {
    return ESP_OK;
}

esp_err_t icm_ble_register_cmd_cb(icm_ble_cmd_cb_t cb) {
    (void)cb;
    return ESP_OK;
}

esp_err_t icm_ble_send_event(const char *msg) {
#ifdef UNIT_TEST
    if (msg == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    const size_t msg_len = strlen(msg);
    if ((msg_len == 0U) || (msg_len > 128U)) {
        return ESP_ERR_INVALID_SIZE;
    }
    if (s_test_event_count >= ICM_BLE_TEST_MAX_EVENTS) {
        return ESP_ERR_NO_MEM;
    }
    (void)memcpy(s_test_events[s_test_event_count], msg, msg_len + 1U);
    s_test_event_count++;
    return ESP_OK;
#else
    (void)msg;
    return ESP_ERR_NOT_SUPPORTED;
#endif
}

#ifdef UNIT_TEST
uint32_t icm_ble_test_event_count(void) {
    return s_test_event_count;
}

const char *icm_ble_test_event(uint32_t index) {
    return (index < s_test_event_count) ? s_test_events[index] : NULL;
}

void icm_ble_test_clear_events(void) {
    s_test_event_count = 0U;
}
#endif

#endif /* CONFIG_BT_NIMBLE_ENABLED */
