/** @file
 * @brief Store reminder settings in a single versioned NVS value.
 */
#include "esp_log.h"
#include "nvs.h"
#include "nvs_flash.h"

#include "drink_settings.h"

#define SETTINGS_NAMESPACE "drink"
#define SETTINGS_KEY "settings"
#define SETTINGS_MAGIC UINT8_C(0xD7)
#define SETTINGS_VERSION_LEGACY UINT8_C(1)
#define SETTINGS_VERSION_VOLUME UINT8_C(2)

_Static_assert(DRINK_STYLE_COUNT <= 16 && DRINK_VOLUME_COUNT <= 16, "Settings fields must fit in four bits");

static const char *TAG = "drink_settings";

/**
 * @brief Validate the supported interval steps, reminder styles, and volume levels.
 * @param[in] settings Candidate user settings.
 * @return True if every field is supported by this firmware.
 */
static bool valid_settings(drink_settings_t settings)
{
    return settings.interval_minutes >= DRINK_SETTINGS_MIN_MINUTES &&
           settings.interval_minutes <= DRINK_SETTINGS_MAX_MINUTES &&
           settings.interval_minutes % DRINK_SETTINGS_STEP_MINUTES == 0 &&
           settings.style >= DRINK_STYLE_GENTLE && settings.style < DRINK_STYLE_COUNT &&
           settings.volume >= DRINK_VOLUME_MEDIUM && settings.volume < DRINK_VOLUME_COUNT;
}

/**
 * @brief Pack settings as four fixed bytes, independent of C structure padding.
 * @param[in] settings Validated settings.
 * @return Value holding magic, version, packed volume and style, and interval.
 */
static uint32_t encode(drink_settings_t settings)
{
    uint8_t version = settings.volume == DRINK_VOLUME_MEDIUM ? SETTINGS_VERSION_LEGACY : SETTINGS_VERSION_VOLUME;
    return (uint32_t)SETTINGS_MAGIC << 24 | (uint32_t)version << 16 |
           (uint32_t)settings.volume << 12 | (uint32_t)settings.style << 8 | settings.interval_minutes;
}

/**
 * @brief Classify the stored value and apply it only if the format and fields are valid.
 * @param[in,out] store Store already holding defaults.
 * @param[in] record Raw NVS value.
 * @return Load outcome for the value.
 */
static drink_settings_load_result_t decode(drink_settings_store_t *store, uint32_t record)
{
    if ((uint8_t)(record >> 24) != SETTINGS_MAGIC) return DRINK_SETTINGS_DEFAULT_INVALID;
    uint8_t version = (uint8_t)(record >> 16);
    uint8_t fields = (uint8_t)(record >> 8);
    if (version != SETTINGS_VERSION_LEGACY && version != SETTINGS_VERSION_VOLUME)
        return DRINK_SETTINGS_DEFAULT_VERSION;
    drink_settings_t settings = {
        .interval_minutes = (uint8_t)record,
        .style = (drink_style_t)(version == SETTINGS_VERSION_LEGACY ? fields : fields & 0x0f),
        .volume = version == SETTINGS_VERSION_LEGACY ? DRINK_VOLUME_MEDIUM : (drink_volume_t)(fields >> 4),
    };
    if (!valid_settings(settings)) return DRINK_SETTINGS_DEFAULT_INVALID;
    store->active = settings;
    return DRINK_SETTINGS_LOADED;
}

/**
 * @brief Initialize NVS and read the user record with defaults as the fallback.
 * @param[out] store Receives effective settings and the load outcome.
 */
void drink_settings_load(drink_settings_store_t *store)
{
    *store = (drink_settings_store_t){
        .active = { DRINK_SETTINGS_DEFAULT_MINUTES, DRINK_STYLE_GENTLE, DRINK_VOLUME_MEDIUM },
        .load_result = DRINK_SETTINGS_DEFAULT_UNAVAILABLE,
    };
    esp_err_t err = nvs_flash_init();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "NVS init failed: %s", esp_err_to_name(err));
        return;
    }

    uint32_t record;
    nvs_handle_t handle;
    err = nvs_open(SETTINGS_NAMESPACE, NVS_READONLY, &handle);
    if (err == ESP_OK) {
        err = nvs_get_u32(handle, SETTINGS_KEY, &record);
        nvs_close(handle);
    }
    if (err == ESP_OK) {
        store->load_result = decode(store, record);
    } else if (err == ESP_ERR_NVS_NOT_FOUND) {
        store->load_result = DRINK_SETTINGS_DEFAULT_MISSING;
    } else if (err == ESP_ERR_NVS_TYPE_MISMATCH) {
        store->load_result = DRINK_SETTINGS_DEFAULT_INVALID;
    } else {
        ESP_LOGW(TAG, "NVS read failed: %s", esp_err_to_name(err));
    }
    store->needs_repair = store->load_result == DRINK_SETTINGS_DEFAULT_INVALID;
}

/**
 * @brief Save settings and adopt them only after NVS reports success.
 * @param[in,out] store Initialized store with the current active values.
 * @param[in] proposed User settings to validate and save.
 * @return Save outcome for display in the App snapshot.
 */
drink_settings_save_result_t drink_settings_save(drink_settings_store_t *store, drink_settings_t proposed)
{
    if (!valid_settings(proposed)) return DRINK_SETTINGS_INVALID;
    if (store->load_result == DRINK_SETTINGS_DEFAULT_UNAVAILABLE ||
        store->load_result == DRINK_SETTINGS_DEFAULT_VERSION)
        return DRINK_SETTINGS_WRITE_UNAVAILABLE;
    if (!store->needs_repair && proposed.interval_minutes == store->active.interval_minutes &&
        proposed.style == store->active.style && proposed.volume == store->active.volume)
        return DRINK_SETTINGS_UNCHANGED;

    nvs_handle_t handle;
    esp_err_t err = nvs_open(SETTINGS_NAMESPACE, NVS_READWRITE, &handle);
    if (err == ESP_OK) {
        err = nvs_set_u32(handle, SETTINGS_KEY, encode(proposed));
        if (err == ESP_OK) err = nvs_commit(handle);
        nvs_close(handle);
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "NVS save failed: %s", esp_err_to_name(err));
        store->needs_repair = true;
        return DRINK_SETTINGS_WRITE_FAILED;
    }
    store->active = proposed;
    store->needs_repair = false;
    return DRINK_SETTINGS_SAVED;
}
