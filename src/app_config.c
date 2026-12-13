/*
 * app_config: saved settings (NVS) for the ICM and OTM. API and behavior: include/app_config.h.
 *
 * Design:
 * - Everything is loaded into RAM at init. Reads copy from RAM under a short spinlock (s_lock), so they
 *   are quick enough for radio callbacks.
 * - Saves take a mutex (one save at a time), write NVS first, and only then update RAM, so RAM always
 *   matches what is in flash.
 * - Each record is one NVS entry (a blob), so a power cut leaves the old or the new record, not a mix.
 * - Stored records start with a format number. If a future firmware changes a record, it bumps
 *   STORED_FORMAT and older records are logged and treated as missing instead of misread.
 */

#include "app_config.h"

#include <stddef.h>
#include <string.h>

#include "esp_log.h"
#include "esp_mac.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "nvs.h"

#include "firmware_version.h"

/* ---------------------------------------------------------------------------
 * Private definitions
 * ------------------------------------------------------------------------- */

#define NVS_NAMESPACE   "trailer_cfg"
#define STORED_FORMAT   (1U)

static const char *TAG = "APP_CONFIG";

/* ---------------------------------------------------------------------------
 * Private state (both roles)
 * s_initialized is read and written under s_lock. The role data below is written only during init
 * (before s_initialized is set) or under s_lock, and read under s_lock.
 * ------------------------------------------------------------------------- */

static portMUX_TYPE       s_lock        = portMUX_INITIALIZER_UNLOCKED;
static SemaphoreHandle_t  s_write_mutex = NULL;
static StaticSemaphore_t  s_write_mutex_buffer;      /* static: no heap */
static nvs_handle_t       s_nvs;
static bool               s_nvs_open    = false;
static bool               s_initialized = false;

/* ---------------------------------------------------------------------------
 * Private helpers (both roles)
 * ------------------------------------------------------------------------- */

static bool is_initialized(void)
{
    bool ready;

    portENTER_CRITICAL(&s_lock);
    ready = s_initialized;
    portEXIT_CRITICAL(&s_lock);
    return ready;
}

#if defined(ROLE_ICM) || defined(ROLE_OTM)
/* Start a save: one at a time, and only after init. Returns false (nothing held) before init. */
static bool begin_write(void)
{
    bool started = false;

    if (s_write_mutex != NULL) {
        if (xSemaphoreTake(s_write_mutex, portMAX_DELAY) == pdTRUE) {
            if (is_initialized()) {
                started = true;
            } else {
                (void)xSemaphoreGive(s_write_mutex);
            }
        }
    }
    return started;
}

static void end_write(void)
{
    (void)xSemaphoreGive(s_write_mutex);
}
#endif /* ROLE_ICM || ROLE_OTM: saves exist only in role builds */

/* Length of text, counting at most max_len + 1 characters (max_len + 1 means "too long"). */
static size_t bounded_length(const char *text, size_t max_len)
{
    size_t len = 0U;

    while ((len <= max_len) && (text[len] != '\0')) {
        len++;
    }
    return len;
}

/* A-Z a-z 0-9, space, - ' / & (app_protocol.md 5.3). */
static bool char_is_allowed(char c)
{
    return ((c >= 'A') && (c <= 'Z')) || ((c >= 'a') && (c <= 'z')) || ((c >= '0') && (c <= '9')) ||
           (c == ' ') || (c == '-') || (c == '\'') || (c == '/') || (c == '&');
}

/* 1 to max_len allowed characters; no leading, trailing or double spaces. */
static bool text_is_valid(const char *text, size_t max_len)
{
    bool valid = (text != NULL);
    size_t len = 0U;

    if (valid) {
        len = bounded_length(text, max_len);
        valid = (len >= 1U) && (len <= max_len);
    }
    if (valid) {
        valid = (text[0] != ' ') && (text[len - 1U] != ' ');
    }
    for (size_t i = 0U; valid && (i < len); i++) {
        if (!char_is_allowed(text[i])) {
            valid = false;
        } else if ((i > 0U) && (text[i] == ' ') && (text[i - 1U] == ' ')) {
            valid = false;
        } else {
            /* allowed character */
        }
    }
    return valid;
}

/* ---------------------------------------------------------------------------
 * ICM
 * ------------------------------------------------------------------------- */
#if defined(ROLE_ICM)

#define NVS_KEY_TRAILER_KEY     "trailer_key"
#define NVS_KEY_TRAILER_NAME    "trailer_name"
#define NVS_KEY_TRIP            "trip"
#define DEFAULT_NAME_PREFIX     "New Trailer "

/* One saved lamp. Only byte-sized fields, so the layout has no padding and doesn't depend on the
 * compiler. */
typedef struct {
    uint8_t format;
    uint8_t mac[APP_CONFIG_MAC_LEN];
    uint8_t signals;
    uint8_t key_pending;                         /* 0 or 1 */
    uint8_t link_key[APP_CONFIG_LINK_KEY_LEN];
    char    label[APP_CONFIG_LABEL_MAX_LEN + 1U];
} stored_lamp_t;

/* One NVS entry per lamp slot, so saving one lamp never touches the others. */
static const char *const k_lamp_keys[APP_CONFIG_MAX_LAMPS] = {
    "lamp0", "lamp1", "lamp2",  "lamp3",  "lamp4",  "lamp5",  "lamp6",  "lamp7",
    "lamp8", "lamp9", "lamp10", "lamp11", "lamp12", "lamp13", "lamp14", "lamp15",
};

static const char k_hex_digits[] = "0123456789ABCDEF";

/* RAM copy, indexed by NVS slot. A slot is in use when s_slot_used[slot] is true. */
static app_config_lamp_t s_lamps[APP_CONFIG_MAX_LAMPS];
static bool              s_slot_used[APP_CONFIG_MAX_LAMPS];
static uint8_t           s_trailer_key[APP_CONFIG_TRAILER_KEY_LEN];
static bool              s_has_trailer_key = false;
static char              s_trailer_name[APP_CONFIG_NAME_MAX_LEN + 1U];
static bool              s_has_trailer_name = false;
static uint32_t          s_saved_trip   = 0U;   /* last trip number saved in NVS */
static uint32_t          s_current_trip = 0U;   /* this power-up's trip; 0 until started */

/* Copy text into dst (dst_size including the terminator), cutting it short if needed. */
static void copy_text(char *dst, size_t dst_size, const char *src)
{
    size_t i = 0U;

    while (((i + 1U) < dst_size) && (src[i] != '\0')) {
        dst[i] = src[i];
        i++;
    }
    dst[i] = '\0';
}

/* s_lock must be held. Returns APP_CONFIG_MAX_LAMPS if that MAC isn't paired. */
static uint8_t find_slot_locked(const uint8_t mac[APP_CONFIG_MAC_LEN])
{
    uint8_t found = (uint8_t)APP_CONFIG_MAX_LAMPS;

    for (uint8_t slot = 0U; (slot < APP_CONFIG_MAX_LAMPS) && (found == APP_CONFIG_MAX_LAMPS); slot++) {
        if (s_slot_used[slot] && (memcmp(s_lamps[slot].mac, mac, APP_CONFIG_MAC_LEN) == 0)) {
            found = slot;
        }
    }
    return found;
}

/* s_lock must be held. Returns APP_CONFIG_MAX_LAMPS if all 16 slots are in use. */
static uint8_t free_slot_locked(void)
{
    uint8_t found = (uint8_t)APP_CONFIG_MAX_LAMPS;

    for (uint8_t slot = 0U; (slot < APP_CONFIG_MAX_LAMPS) && (found == APP_CONFIG_MAX_LAMPS); slot++) {
        if (!s_slot_used[slot]) {
            found = slot;
        }
    }
    return found;
}

/* Write one lamp to its NVS slot. Call between begin_write() and end_write(). */
static esp_err_t save_lamp_slot(uint8_t slot, const app_config_lamp_t *lamp)
{
    stored_lamp_t record;
    esp_err_t err;

    (void)memset(&record, 0, sizeof(record));
    record.format      = (uint8_t)STORED_FORMAT;
    (void)memcpy(record.mac, lamp->mac, APP_CONFIG_MAC_LEN);
    record.signals     = lamp->signals;
    record.key_pending = lamp->key_pending ? (uint8_t)1U : (uint8_t)0U;
    (void)memcpy(record.link_key, lamp->link_key, APP_CONFIG_LINK_KEY_LEN);
    copy_text(record.label, sizeof(record.label), lamp->label);

    err = nvs_set_blob(s_nvs, k_lamp_keys[slot], &record, sizeof(record));
    if (err == ESP_OK) {
        err = nvs_commit(s_nvs);
    }
    (void)memset(&record, 0, sizeof(record));   /* don't leave the link key on the stack */
    return err;
}

/* Erase one lamp slot. Call between begin_write() and end_write(). */
static esp_err_t erase_lamp_slot(uint8_t slot)
{
    esp_err_t err = nvs_erase_key(s_nvs, k_lamp_keys[slot]);

    if (err == ESP_ERR_NVS_NOT_FOUND) {
        err = ESP_OK;   /* already gone */
    }
    if (err == ESP_OK) {
        err = nvs_commit(s_nvs);
    }
    return err;
}

/* Init only: load one lamp slot. A missing or unreadable record leaves the slot empty. */
static esp_err_t load_lamp_slot(uint8_t slot)
{
    stored_lamp_t record;
    size_t length = sizeof(record);
    esp_err_t err = nvs_get_blob(s_nvs, k_lamp_keys[slot], &record, &length);

    if (err == ESP_OK) {
        record.label[APP_CONFIG_LABEL_MAX_LEN] = '\0';
        if ((length != sizeof(record)) || (record.format != (uint8_t)STORED_FORMAT) ||
            !app_config_label_is_valid(record.label) || !app_config_signals_are_valid(record.signals)) {
            ESP_LOGE(TAG, "Saved lamp in %s can't be read; ignoring it", k_lamp_keys[slot]);
        } else {
            (void)memcpy(s_lamps[slot].mac, record.mac, APP_CONFIG_MAC_LEN);
            s_lamps[slot].signals     = record.signals;
            copy_text(s_lamps[slot].label, sizeof(s_lamps[slot].label), record.label);
            (void)memcpy(s_lamps[slot].link_key, record.link_key, APP_CONFIG_LINK_KEY_LEN);
            s_lamps[slot].key_pending = (record.key_pending != 0U);
            s_slot_used[slot]         = true;
        }
    } else if ((err == ESP_ERR_NVS_NOT_FOUND) || (err == ESP_ERR_NVS_INVALID_LENGTH)) {
        if (err == ESP_ERR_NVS_INVALID_LENGTH) {
            ESP_LOGE(TAG, "Saved lamp in %s has the wrong size; ignoring it", k_lamp_keys[slot]);
        }
        err = ESP_OK;
    } else {
        ESP_LOGE(TAG, "Reading %s failed: %s", k_lamp_keys[slot], esp_err_to_name(err));
    }
    (void)memset(&record, 0, sizeof(record));
    return err;
}

/* Init only: load the ICM's lamps, trailer key, name and trip number. */
static esp_err_t load_role_data(void)
{
    esp_err_t err = ESP_OK;

    /* Start from empty, so a retried init (or a test reload) never keeps stale data. */
    (void)memset(s_lamps, 0, sizeof(s_lamps));
    (void)memset(s_slot_used, 0, sizeof(s_slot_used));
    (void)memset(s_trailer_key, 0, sizeof(s_trailer_key));
    s_has_trailer_key = false;
    (void)memset(s_trailer_name, 0, sizeof(s_trailer_name));
    s_has_trailer_name = false;
    s_saved_trip   = 0U;
    s_current_trip = 0U;

    for (uint8_t slot = 0U; (slot < APP_CONFIG_MAX_LAMPS) && (err == ESP_OK); slot++) {
        err = load_lamp_slot(slot);
    }

    if (err == ESP_OK) {
        size_t length = sizeof(s_trailer_key);
        err = nvs_get_blob(s_nvs, NVS_KEY_TRAILER_KEY, s_trailer_key, &length);
        if ((err == ESP_OK) && (length == sizeof(s_trailer_key))) {
            s_has_trailer_key = true;
        } else if ((err == ESP_OK) || (err == ESP_ERR_NVS_INVALID_LENGTH)) {
            ESP_LOGE(TAG, "Saved trailer key has the wrong size; ignoring it");
            (void)memset(s_trailer_key, 0, sizeof(s_trailer_key));
            err = ESP_OK;
        } else if (err == ESP_ERR_NVS_NOT_FOUND) {
            err = ESP_OK;   /* not made yet: the first pairing makes it */
        } else {
            ESP_LOGE(TAG, "Reading trailer key failed: %s", esp_err_to_name(err));
        }
    }

    if (err == ESP_OK) {
        size_t length = sizeof(s_trailer_name);
        err = nvs_get_str(s_nvs, NVS_KEY_TRAILER_NAME, s_trailer_name, &length);
        if ((err == ESP_OK) && app_config_name_is_valid(s_trailer_name)) {
            s_has_trailer_name = true;
        } else if ((err == ESP_OK) || (err == ESP_ERR_NVS_INVALID_LENGTH)) {
            ESP_LOGE(TAG, "Saved trailer name can't be read; using the default");
            err = ESP_OK;
        } else if (err == ESP_ERR_NVS_NOT_FOUND) {
            err = ESP_OK;   /* not named yet: default name */
        } else {
            ESP_LOGE(TAG, "Reading trailer name failed: %s", esp_err_to_name(err));
        }
    }

    if (err == ESP_OK) {
        err = nvs_get_u32(s_nvs, NVS_KEY_TRIP, &s_saved_trip);
        if (err == ESP_ERR_NVS_NOT_FOUND) {
            s_saved_trip = 0U;   /* first power-up: the first trip will be 1 */
            err = ESP_OK;
        } else if (err != ESP_OK) {
            ESP_LOGE(TAG, "Reading trip number failed: %s", esp_err_to_name(err));
        } else {
            /* loaded */
        }
    }
    return err;
}

uint8_t app_config_lamp_count(void)
{
    uint8_t count = 0U;

    portENTER_CRITICAL(&s_lock);
    if (s_initialized) {
        for (uint8_t slot = 0U; slot < APP_CONFIG_MAX_LAMPS; slot++) {
            if (s_slot_used[slot]) {
                count++;
            }
        }
    }
    portEXIT_CRITICAL(&s_lock);
    return count;
}

bool app_config_get_lamp(uint8_t index, app_config_lamp_t *out_lamp)
{
    bool found = false;
    uint8_t seen = 0U;

    if (out_lamp != NULL) {
        portENTER_CRITICAL(&s_lock);
        if (s_initialized) {
            for (uint8_t slot = 0U; (slot < APP_CONFIG_MAX_LAMPS) && !found; slot++) {
                if (s_slot_used[slot]) {
                    if (seen == index) {
                        *out_lamp = s_lamps[slot];
                        found = true;
                    } else {
                        seen++;
                    }
                }
            }
        }
        portEXIT_CRITICAL(&s_lock);
    }
    return found;
}

bool app_config_find_lamp(const uint8_t mac[APP_CONFIG_MAC_LEN], app_config_lamp_t *out_lamp)
{
    bool found = false;

    if (mac != NULL) {
        portENTER_CRITICAL(&s_lock);
        if (s_initialized) {
            const uint8_t slot = find_slot_locked(mac);
            if (slot < APP_CONFIG_MAX_LAMPS) {
                found = true;
                if (out_lamp != NULL) {
                    *out_lamp = s_lamps[slot];
                }
            }
        }
        portEXIT_CRITICAL(&s_lock);
    }
    return found;
}

esp_err_t app_config_add_lamp(const app_config_lamp_t *lamp)
{
    esp_err_t err = ESP_OK;

    if ((lamp == NULL) || !app_config_label_is_valid(lamp->label) ||
        !app_config_signals_are_valid(lamp->signals)) {
        err = ESP_ERR_INVALID_ARG;
    } else if (!begin_write()) {
        err = ESP_ERR_INVALID_STATE;   /* not initialized */
    } else {
        uint8_t existing;
        uint8_t slot;

        portENTER_CRITICAL(&s_lock);
        existing = find_slot_locked(lamp->mac);
        slot     = free_slot_locked();
        portEXIT_CRITICAL(&s_lock);

        if (existing < APP_CONFIG_MAX_LAMPS) {
            err = ESP_ERR_INVALID_STATE;
        } else if (slot >= APP_CONFIG_MAX_LAMPS) {
            err = ESP_ERR_NO_MEM;
        } else {
            err = save_lamp_slot(slot, lamp);
            if (err == ESP_OK) {
                portENTER_CRITICAL(&s_lock);
                s_lamps[slot]     = *lamp;
                s_slot_used[slot] = true;
                portEXIT_CRITICAL(&s_lock);
                ESP_LOGI(TAG, "Lamp %02X:%02X:%02X:%02X:%02X:%02X saved (slot %u)", lamp->mac[0],
                         lamp->mac[1], lamp->mac[2], lamp->mac[3], lamp->mac[4], lamp->mac[5],
                         (unsigned int)slot);
            } else {
                ESP_LOGE(TAG, "Saving lamp failed: %s", esp_err_to_name(err));
            }
        }
        end_write();
    }
    return err;
}

esp_err_t app_config_edit_lamp(const uint8_t mac[APP_CONFIG_MAC_LEN], trailer_signal_mask_t signals,
                               const char *label)
{
    esp_err_t err = ESP_OK;

    if ((mac == NULL) || !app_config_label_is_valid(label) || !app_config_signals_are_valid(signals)) {
        err = ESP_ERR_INVALID_ARG;
    } else if (!begin_write()) {
        err = ESP_ERR_INVALID_STATE;
    } else {
        app_config_lamp_t updated;
        uint8_t slot;

        (void)memset(&updated, 0, sizeof(updated));
        portENTER_CRITICAL(&s_lock);
        slot = find_slot_locked(mac);
        if (slot < APP_CONFIG_MAX_LAMPS) {
            updated = s_lamps[slot];
        }
        portEXIT_CRITICAL(&s_lock);

        if (slot >= APP_CONFIG_MAX_LAMPS) {
            err = ESP_ERR_NOT_FOUND;
        } else {
            updated.signals = signals;
            copy_text(updated.label, sizeof(updated.label), label);
            err = save_lamp_slot(slot, &updated);
            if (err == ESP_OK) {
                portENTER_CRITICAL(&s_lock);
                s_lamps[slot] = updated;
                portEXIT_CRITICAL(&s_lock);
            } else {
                ESP_LOGE(TAG, "Saving lamp edit failed: %s", esp_err_to_name(err));
            }
            (void)memset(&updated, 0, sizeof(updated));
        }
        end_write();
    }
    return err;
}

esp_err_t app_config_remove_lamp(const uint8_t mac[APP_CONFIG_MAC_LEN])
{
    esp_err_t err = ESP_OK;

    if (mac == NULL) {
        err = ESP_ERR_INVALID_ARG;
    } else if (!begin_write()) {
        err = ESP_ERR_INVALID_STATE;
    } else {
        uint8_t slot;

        portENTER_CRITICAL(&s_lock);
        slot = find_slot_locked(mac);
        portEXIT_CRITICAL(&s_lock);

        if (slot >= APP_CONFIG_MAX_LAMPS) {
            err = ESP_ERR_NOT_FOUND;
        } else {
            err = erase_lamp_slot(slot);
            if (err == ESP_OK) {
                portENTER_CRITICAL(&s_lock);
                (void)memset(&s_lamps[slot], 0, sizeof(s_lamps[slot]));
                s_slot_used[slot] = false;
                portEXIT_CRITICAL(&s_lock);
                ESP_LOGI(TAG, "Lamp removed (slot %u)", (unsigned int)slot);
            } else {
                ESP_LOGE(TAG, "Removing lamp failed: %s", esp_err_to_name(err));
            }
        }
        end_write();
    }
    return err;
}

esp_err_t app_config_remove_all_lamps(void)
{
    esp_err_t err = ESP_OK;

    if (!begin_write()) {
        err = ESP_ERR_INVALID_STATE;
    } else {
        for (uint8_t slot = 0U; slot < APP_CONFIG_MAX_LAMPS; slot++) {
            bool used;

            portENTER_CRITICAL(&s_lock);
            used = s_slot_used[slot];
            portEXIT_CRITICAL(&s_lock);

            if (used) {
                const esp_err_t slot_err = erase_lamp_slot(slot);
                if (slot_err == ESP_OK) {
                    portENTER_CRITICAL(&s_lock);
                    (void)memset(&s_lamps[slot], 0, sizeof(s_lamps[slot]));
                    s_slot_used[slot] = false;
                    portEXIT_CRITICAL(&s_lock);
                } else if (err == ESP_OK) {
                    err = slot_err;   /* keep going; report the first failure */
                } else {
                    /* already reporting an earlier failure */
                }
            }
        }
        if (err == ESP_OK) {
            ESP_LOGI(TAG, "All lamps removed");
        } else {
            ESP_LOGE(TAG, "Removing all lamps failed: %s", esp_err_to_name(err));
        }
        end_write();
    }
    return err;
}

esp_err_t app_config_set_all_key_pending(void)
{
    esp_err_t err = ESP_OK;

    if (!begin_write()) {
        err = ESP_ERR_INVALID_STATE;
    } else {
        for (uint8_t slot = 0U; slot < APP_CONFIG_MAX_LAMPS; slot++) {
            app_config_lamp_t updated;
            bool needs_save = false;

            (void)memset(&updated, 0, sizeof(updated));
            portENTER_CRITICAL(&s_lock);
            if (s_slot_used[slot] && !s_lamps[slot].key_pending) {
                updated    = s_lamps[slot];
                needs_save = true;
            }
            portEXIT_CRITICAL(&s_lock);

            if (needs_save) {
                esp_err_t slot_err;

                updated.key_pending = true;
                slot_err = save_lamp_slot(slot, &updated);
                if (slot_err == ESP_OK) {
                    portENTER_CRITICAL(&s_lock);
                    s_lamps[slot].key_pending = true;
                    portEXIT_CRITICAL(&s_lock);
                } else if (err == ESP_OK) {
                    err = slot_err;
                } else {
                    /* already reporting an earlier failure */
                }
                (void)memset(&updated, 0, sizeof(updated));
            }
        }
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "Marking lamps for the new key failed: %s", esp_err_to_name(err));
        }
        end_write();
    }
    return err;
}

esp_err_t app_config_clear_key_pending(const uint8_t mac[APP_CONFIG_MAC_LEN])
{
    esp_err_t err = ESP_OK;

    if (mac == NULL) {
        err = ESP_ERR_INVALID_ARG;
    } else if (!begin_write()) {
        err = ESP_ERR_INVALID_STATE;
    } else {
        app_config_lamp_t updated;
        uint8_t slot;

        (void)memset(&updated, 0, sizeof(updated));
        portENTER_CRITICAL(&s_lock);
        slot = find_slot_locked(mac);
        if (slot < APP_CONFIG_MAX_LAMPS) {
            updated = s_lamps[slot];
        }
        portEXIT_CRITICAL(&s_lock);

        if (slot >= APP_CONFIG_MAX_LAMPS) {
            err = ESP_ERR_NOT_FOUND;
        } else if (updated.key_pending) {
            updated.key_pending = false;
            err = save_lamp_slot(slot, &updated);
            if (err == ESP_OK) {
                portENTER_CRITICAL(&s_lock);
                s_lamps[slot].key_pending = false;
                portEXIT_CRITICAL(&s_lock);
            } else {
                ESP_LOGE(TAG, "Clearing key-pending failed: %s", esp_err_to_name(err));
            }
        } else {
            /* already up to date: nothing to save */
        }
        (void)memset(&updated, 0, sizeof(updated));
        end_write();
    }
    return err;
}

esp_err_t app_config_get_trailer_key(uint8_t out_key[APP_CONFIG_TRAILER_KEY_LEN])
{
    esp_err_t err = ESP_ERR_NOT_FOUND;

    if (out_key == NULL) {
        err = ESP_ERR_INVALID_ARG;
    } else {
        portENTER_CRITICAL(&s_lock);
        if (s_initialized && s_has_trailer_key) {
            (void)memcpy(out_key, s_trailer_key, APP_CONFIG_TRAILER_KEY_LEN);
            err = ESP_OK;
        }
        portEXIT_CRITICAL(&s_lock);
    }
    return err;
}

esp_err_t app_config_set_trailer_key(const uint8_t key[APP_CONFIG_TRAILER_KEY_LEN])
{
    esp_err_t err = ESP_OK;

    if (key == NULL) {
        err = ESP_ERR_INVALID_ARG;
    } else if (!begin_write()) {
        err = ESP_ERR_INVALID_STATE;
    } else {
        err = nvs_set_blob(s_nvs, NVS_KEY_TRAILER_KEY, key, APP_CONFIG_TRAILER_KEY_LEN);
        if (err == ESP_OK) {
            err = nvs_commit(s_nvs);
        }
        if (err == ESP_OK) {
            portENTER_CRITICAL(&s_lock);
            (void)memcpy(s_trailer_key, key, APP_CONFIG_TRAILER_KEY_LEN);
            s_has_trailer_key = true;
            portEXIT_CRITICAL(&s_lock);
            ESP_LOGI(TAG, "Trailer key saved");
        } else {
            ESP_LOGE(TAG, "Saving trailer key failed: %s", esp_err_to_name(err));
        }
        end_write();
    }
    return err;
}

void app_config_get_trailer_name(char out_name[APP_CONFIG_NAME_MAX_LEN + 1U])
{
    bool has_name = false;

    if (out_name != NULL) {
        portENTER_CRITICAL(&s_lock);
        if (s_initialized && s_has_trailer_name) {
            copy_text(out_name, APP_CONFIG_NAME_MAX_LEN + 1U, s_trailer_name);
            has_name = true;
        }
        portEXIT_CRITICAL(&s_lock);

        if (!has_name) {
            /* Default: "New Trailer XXXX", XXXX = last two serial bytes in uppercase hex. */
            uint8_t serial[APP_CONFIG_MAC_LEN] = { 0U };
            size_t i;

            (void)app_config_get_serial(serial);   /* on failure the default ends in 0000 */
            copy_text(out_name, APP_CONFIG_NAME_MAX_LEN + 1U, DEFAULT_NAME_PREFIX);
            i = bounded_length(out_name, APP_CONFIG_NAME_MAX_LEN);
            out_name[i]      = k_hex_digits[(serial[4] >> 4U) & 0x0FU];
            out_name[i + 1U] = k_hex_digits[serial[4] & 0x0FU];
            out_name[i + 2U] = k_hex_digits[(serial[5] >> 4U) & 0x0FU];
            out_name[i + 3U] = k_hex_digits[serial[5] & 0x0FU];
            out_name[i + 4U] = '\0';
        }
    }
}

esp_err_t app_config_set_trailer_name(const char *name)
{
    esp_err_t err = ESP_OK;

    if (!app_config_name_is_valid(name)) {
        err = ESP_ERR_INVALID_ARG;
    } else if (!begin_write()) {
        err = ESP_ERR_INVALID_STATE;
    } else {
        err = nvs_set_str(s_nvs, NVS_KEY_TRAILER_NAME, name);
        if (err == ESP_OK) {
            err = nvs_commit(s_nvs);
        }
        if (err == ESP_OK) {
            portENTER_CRITICAL(&s_lock);
            copy_text(s_trailer_name, sizeof(s_trailer_name), name);
            s_has_trailer_name = true;
            portEXIT_CRITICAL(&s_lock);
            ESP_LOGI(TAG, "Trailer name saved: %s", name);
        } else {
            ESP_LOGE(TAG, "Saving trailer name failed: %s", esp_err_to_name(err));
        }
        end_write();
    }
    return err;
}

esp_err_t app_config_start_trip(uint32_t *out_trip)
{
    esp_err_t err = ESP_OK;

    if (out_trip == NULL) {
        err = ESP_ERR_INVALID_ARG;
    } else if (!begin_write()) {
        err = ESP_ERR_INVALID_STATE;
    } else {
        uint32_t next;

        portENTER_CRITICAL(&s_lock);
        next = (s_saved_trip < UINT32_MAX) ? (s_saved_trip + 1U) : s_saved_trip;
        portEXIT_CRITICAL(&s_lock);

        err = nvs_set_u32(s_nvs, NVS_KEY_TRIP, next);
        if (err == ESP_OK) {
            err = nvs_commit(s_nvs);
        }
        if (err == ESP_OK) {
            portENTER_CRITICAL(&s_lock);
            s_saved_trip   = next;
            s_current_trip = next;
            portEXIT_CRITICAL(&s_lock);
            *out_trip = next;
        } else {
            ESP_LOGE(TAG, "Saving trip number failed: %s", esp_err_to_name(err));
        }
        end_write();
    }
    return err;
}

uint32_t app_config_get_trip(void)
{
    uint32_t trip;

    portENTER_CRITICAL(&s_lock);
    trip = s_current_trip;
    portEXIT_CRITICAL(&s_lock);
    return trip;
}

#endif /* ROLE_ICM */

/* ---------------------------------------------------------------------------
 * OTM
 * ------------------------------------------------------------------------- */
#if defined(ROLE_OTM)

#define NVS_KEY_PAIRING     "otm_pairing"
#define NVS_KEY_LAST_TRIP   "last_trip"

/* This lamp's pairing, saved as one record. Only byte-sized fields: no padding. */
typedef struct {
    uint8_t format;
    uint8_t icm_mac[APP_CONFIG_MAC_LEN];
    uint8_t signals;
    uint8_t link_key[APP_CONFIG_LINK_KEY_LEN];
    uint8_t trailer_key[APP_CONFIG_TRAILER_KEY_LEN];
} stored_pairing_t;

static stored_pairing_t s_pairing;            /* RAM copy; valid while s_paired */
static bool             s_paired    = false;
static uint32_t         s_last_trip = 0U;

/* Write the pairing record. Call between begin_write() and end_write(). */
static esp_err_t save_pairing_record(const stored_pairing_t *record)
{
    esp_err_t err = nvs_set_blob(s_nvs, NVS_KEY_PAIRING, record, sizeof(*record));

    if (err == ESP_OK) {
        err = nvs_commit(s_nvs);
    }
    return err;
}

/* Init only: load the pairing record and the last trip seen. */
static esp_err_t load_role_data(void)
{
    size_t length = sizeof(s_pairing);
    esp_err_t err;

    /* Start from unpaired, so a retried init (or a test reload) never keeps stale data. */
    (void)memset(&s_pairing, 0, sizeof(s_pairing));
    s_paired    = false;
    s_last_trip = 0U;

    err = nvs_get_blob(s_nvs, NVS_KEY_PAIRING, &s_pairing, &length);

    if (err == ESP_OK) {
        if ((length != sizeof(s_pairing)) || (s_pairing.format != (uint8_t)STORED_FORMAT) ||
            !app_config_signals_are_valid(s_pairing.signals)) {
            ESP_LOGE(TAG, "Saved pairing can't be read; starting unpaired");
            (void)memset(&s_pairing, 0, sizeof(s_pairing));
        } else {
            s_paired = true;
        }
    } else if ((err == ESP_ERR_NVS_NOT_FOUND) || (err == ESP_ERR_NVS_INVALID_LENGTH)) {
        if (err == ESP_ERR_NVS_INVALID_LENGTH) {
            ESP_LOGE(TAG, "Saved pairing has the wrong size; starting unpaired");
        }
        (void)memset(&s_pairing, 0, sizeof(s_pairing));
        err = ESP_OK;
    } else {
        ESP_LOGE(TAG, "Reading pairing failed: %s", esp_err_to_name(err));
    }

    if (err == ESP_OK) {
        err = nvs_get_u32(s_nvs, NVS_KEY_LAST_TRIP, &s_last_trip);
        if (err == ESP_ERR_NVS_NOT_FOUND) {
            s_last_trip = 0U;
            err = ESP_OK;
        } else if (err != ESP_OK) {
            s_last_trip = 0U;
            ESP_LOGE(TAG, "Reading last trip failed: %s", esp_err_to_name(err));
        } else {
            /* loaded */
        }
    }
    return err;
}

esp_err_t app_config_save_pairing(const uint8_t icm_mac[APP_CONFIG_MAC_LEN],
                                  const uint8_t link_key[APP_CONFIG_LINK_KEY_LEN],
                                  const uint8_t trailer_key[APP_CONFIG_TRAILER_KEY_LEN],
                                  trailer_signal_mask_t signals)
{
    esp_err_t err = ESP_OK;

    if ((icm_mac == NULL) || (link_key == NULL) || (trailer_key == NULL) ||
        !app_config_signals_are_valid(signals)) {
        err = ESP_ERR_INVALID_ARG;
    } else if (!begin_write()) {
        err = ESP_ERR_INVALID_STATE;
    } else {
        stored_pairing_t record;

        (void)memset(&record, 0, sizeof(record));
        record.format  = (uint8_t)STORED_FORMAT;
        (void)memcpy(record.icm_mac, icm_mac, APP_CONFIG_MAC_LEN);
        record.signals = signals;
        (void)memcpy(record.link_key, link_key, APP_CONFIG_LINK_KEY_LEN);
        (void)memcpy(record.trailer_key, trailer_key, APP_CONFIG_TRAILER_KEY_LEN);

        err = save_pairing_record(&record);
        if (err == ESP_OK) {
            portENTER_CRITICAL(&s_lock);
            s_pairing = record;
            s_paired  = true;
            portEXIT_CRITICAL(&s_lock);
            ESP_LOGI(TAG, "Paired with ICM %02X:%02X:%02X:%02X:%02X:%02X, signals 0x%02X", icm_mac[0],
                     icm_mac[1], icm_mac[2], icm_mac[3], icm_mac[4], icm_mac[5], (unsigned int)signals);
        } else {
            ESP_LOGE(TAG, "Saving pairing failed: %s", esp_err_to_name(err));
        }
        (void)memset(&record, 0, sizeof(record));
        end_write();
    }
    return err;
}

trailer_signal_mask_t app_config_get_signal_mask(void)
{
    trailer_signal_mask_t mask = TRAILER_SIGNAL_NONE;

    portENTER_CRITICAL(&s_lock);
    if (s_initialized && s_paired) {
        mask = s_pairing.signals;
    }
    portEXIT_CRITICAL(&s_lock);
    return mask;
}

esp_err_t app_config_set_signal_mask(trailer_signal_mask_t mask)
{
    esp_err_t err = ESP_OK;

    if (!app_config_signals_are_valid(mask)) {
        err = ESP_ERR_INVALID_ARG;
    } else if (!begin_write()) {
        err = ESP_ERR_INVALID_STATE;
    } else {
        stored_pairing_t record;
        bool paired;

        portENTER_CRITICAL(&s_lock);
        paired = s_paired;
        record = s_pairing;
        portEXIT_CRITICAL(&s_lock);

        if (!paired) {
            err = ESP_ERR_INVALID_STATE;
        } else {
            record.signals = mask;
            err = save_pairing_record(&record);
            if (err == ESP_OK) {
                portENTER_CRITICAL(&s_lock);
                s_pairing.signals = mask;
                portEXIT_CRITICAL(&s_lock);
                ESP_LOGI(TAG, "Signals changed to 0x%02X", (unsigned int)mask);
            } else {
                ESP_LOGE(TAG, "Saving signals failed: %s", esp_err_to_name(err));
            }
        }
        (void)memset(&record, 0, sizeof(record));
        end_write();
    }
    return err;
}

bool app_config_get_icm_mac(uint8_t out_mac[APP_CONFIG_MAC_LEN])
{
    bool paired = false;

    if (out_mac != NULL) {
        portENTER_CRITICAL(&s_lock);
        if (s_initialized && s_paired) {
            (void)memcpy(out_mac, s_pairing.icm_mac, APP_CONFIG_MAC_LEN);
            paired = true;
        }
        portEXIT_CRITICAL(&s_lock);
    }
    return paired;
}

bool app_config_get_link_key(uint8_t out_key[APP_CONFIG_LINK_KEY_LEN])
{
    bool paired = false;

    if (out_key != NULL) {
        portENTER_CRITICAL(&s_lock);
        if (s_initialized && s_paired) {
            (void)memcpy(out_key, s_pairing.link_key, APP_CONFIG_LINK_KEY_LEN);
            paired = true;
        }
        portEXIT_CRITICAL(&s_lock);
    }
    return paired;
}

esp_err_t app_config_get_trailer_key(uint8_t out_key[APP_CONFIG_TRAILER_KEY_LEN])
{
    esp_err_t err = ESP_ERR_NOT_FOUND;

    if (out_key == NULL) {
        err = ESP_ERR_INVALID_ARG;
    } else {
        portENTER_CRITICAL(&s_lock);
        if (s_initialized && s_paired) {
            (void)memcpy(out_key, s_pairing.trailer_key, APP_CONFIG_TRAILER_KEY_LEN);
            err = ESP_OK;
        }
        portEXIT_CRITICAL(&s_lock);
    }
    return err;
}

esp_err_t app_config_set_trailer_key(const uint8_t key[APP_CONFIG_TRAILER_KEY_LEN])
{
    esp_err_t err = ESP_OK;

    if (key == NULL) {
        err = ESP_ERR_INVALID_ARG;
    } else if (!begin_write()) {
        err = ESP_ERR_INVALID_STATE;
    } else {
        stored_pairing_t record;
        bool paired;

        portENTER_CRITICAL(&s_lock);
        paired = s_paired;
        record = s_pairing;
        portEXIT_CRITICAL(&s_lock);

        if (!paired) {
            err = ESP_ERR_INVALID_STATE;
        } else {
            (void)memcpy(record.trailer_key, key, APP_CONFIG_TRAILER_KEY_LEN);
            err = save_pairing_record(&record);
            if (err == ESP_OK) {
                portENTER_CRITICAL(&s_lock);
                (void)memcpy(s_pairing.trailer_key, key, APP_CONFIG_TRAILER_KEY_LEN);
                portEXIT_CRITICAL(&s_lock);
                ESP_LOGI(TAG, "Trailer key updated");
            } else {
                ESP_LOGE(TAG, "Saving trailer key failed: %s", esp_err_to_name(err));
            }
        }
        (void)memset(&record, 0, sizeof(record));
        end_write();
    }
    return err;
}

uint32_t app_config_get_last_trip(void)
{
    uint32_t trip = 0U;

    portENTER_CRITICAL(&s_lock);
    if (s_initialized) {
        trip = s_last_trip;
    }
    portEXIT_CRITICAL(&s_lock);
    return trip;
}

esp_err_t app_config_set_last_trip(uint32_t trip)
{
    esp_err_t err = ESP_OK;

    if (!begin_write()) {
        err = ESP_ERR_INVALID_STATE;
    } else {
        uint32_t saved;

        portENTER_CRITICAL(&s_lock);
        saved = s_last_trip;
        portEXIT_CRITICAL(&s_lock);

        if (trip < saved) {
            err = ESP_ERR_INVALID_ARG;
        } else if (trip > saved) {
            err = nvs_set_u32(s_nvs, NVS_KEY_LAST_TRIP, trip);
            if (err == ESP_OK) {
                err = nvs_commit(s_nvs);
            }
            if (err == ESP_OK) {
                portENTER_CRITICAL(&s_lock);
                s_last_trip = trip;
                portEXIT_CRITICAL(&s_lock);
            } else {
                ESP_LOGE(TAG, "Saving last trip failed: %s", esp_err_to_name(err));
            }
        } else {
            /* same trip: already saved, no flash write */
        }
        end_write();
    }
    return err;
}

esp_err_t app_config_clear_pairing(void)
{
    esp_err_t err = ESP_OK;

    if (!begin_write()) {
        err = ESP_ERR_INVALID_STATE;
    } else {
        err = nvs_erase_key(s_nvs, NVS_KEY_PAIRING);
        if (err == ESP_ERR_NVS_NOT_FOUND) {
            err = ESP_OK;
        }
        if (err == ESP_OK) {
            err = nvs_erase_key(s_nvs, NVS_KEY_LAST_TRIP);
            if (err == ESP_ERR_NVS_NOT_FOUND) {
                err = ESP_OK;
            }
        }
        if (err == ESP_OK) {
            err = nvs_commit(s_nvs);
        }
        if (err == ESP_OK) {
            portENTER_CRITICAL(&s_lock);
            (void)memset(&s_pairing, 0, sizeof(s_pairing));
            s_paired    = false;
            s_last_trip = 0U;
            portEXIT_CRITICAL(&s_lock);
            ESP_LOGI(TAG, "Pairing cleared; back to pairing mode");
        } else {
            ESP_LOGE(TAG, "Clearing pairing failed: %s", esp_err_to_name(err));
        }
        end_write();
    }
    return err;
}

#endif /* ROLE_OTM */

#if !defined(ROLE_ICM) && !defined(ROLE_OTM)
/* Unit-test builds have no role: nothing role-specific to load. */
static esp_err_t load_role_data(void)
{
    return ESP_OK;
}
#endif

/* ---------------------------------------------------------------------------
 * Public: both roles
 * ------------------------------------------------------------------------- */

esp_err_t app_config_init(void)
{
    esp_err_t err = ESP_OK;

    if (!is_initialized()) {
        if (s_write_mutex == NULL) {
            s_write_mutex = xSemaphoreCreateMutexStatic(&s_write_mutex_buffer);
            if (s_write_mutex == NULL) {
                err = ESP_ERR_NO_MEM;
            }
        }
        if ((err == ESP_OK) && !s_nvs_open) {
            err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &s_nvs);
            if (err == ESP_OK) {
                s_nvs_open = true;
            } else {
                ESP_LOGE(TAG, "Opening saved settings failed: %s", esp_err_to_name(err));
            }
        }
        if (err == ESP_OK) {
            err = load_role_data();
        }
        if (err == ESP_OK) {
            portENTER_CRITICAL(&s_lock);
            s_initialized = true;
            portEXIT_CRITICAL(&s_lock);
            ESP_LOGI(TAG, "Initialized, firmware %s", FIRMWARE_VERSION);
        }
    }
    return err;
}

#ifdef UNIT_TEST
esp_err_t app_config_test_reload(void)
{
    portENTER_CRITICAL(&s_lock);
    s_initialized = false;
    portEXIT_CRITICAL(&s_lock);
    return app_config_init();
}

esp_err_t app_config_test_erase_all(void)
{
    esp_err_t err = app_config_init();   /* opens NVS if this is the first call */

    if (err == ESP_OK) {
        err = nvs_erase_all(s_nvs);
    }
    if (err == ESP_OK) {
        err = nvs_commit(s_nvs);
    }
    if (err == ESP_OK) {
        err = app_config_test_reload();
    }
    return err;
}
#endif /* UNIT_TEST */

const char *app_config_get_firmware_version(void)
{
    return FIRMWARE_VERSION;
}

esp_err_t app_config_get_serial(uint8_t out_mac[APP_CONFIG_MAC_LEN])
{
    esp_err_t err = ESP_ERR_INVALID_ARG;

    if (out_mac != NULL) {
        err = esp_efuse_mac_get_default(out_mac);
    }
    return err;
}

bool app_config_label_is_valid(const char *label)
{
    return text_is_valid(label, APP_CONFIG_LABEL_MAX_LEN);
}

bool app_config_name_is_valid(const char *name)
{
    return text_is_valid(name, APP_CONFIG_NAME_MAX_LEN);
}

bool app_config_signals_are_valid(trailer_signal_mask_t mask)
{
    const trailer_signal_mask_t known      = (trailer_signal_mask_t)(TRAILER_SIGNAL_LEFT | TRAILER_SIGNAL_RIGHT |
                                                                     TRAILER_SIGNAL_RUN | TRAILER_SIGNAL_BACKUP);
    const trailer_signal_mask_t both_turns = (trailer_signal_mask_t)(TRAILER_SIGNAL_LEFT | TRAILER_SIGNAL_RIGHT);
    bool valid = true;

    if (mask == TRAILER_SIGNAL_NONE) {
        valid = false;                                  /* at least one signal */
    } else if ((mask & known) != mask) {
        valid = false;                                  /* unknown bits */
    } else if ((mask & both_turns) == both_turns) {
        valid = false;                                  /* one lamp per OTM, on OUT2 or OUT3 */
    } else if ((mask & TRAILER_SIGNAL_BACKUP) != 0U) {
        valid = false;                                  /* backup input not wired yet (item 20) */
    } else {
        /* RUN, LEFT, RIGHT, RUN|LEFT or RUN|RIGHT */
    }
    return valid;
}
