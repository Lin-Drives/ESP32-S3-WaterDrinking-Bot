/** @file
 * @brief Durable NVS key replacement for the seven-day history namespace.
 */
#include "nvs.h"

#include "drink_history_nvs.h"

#define HISTORY_NAMESPACE "drink_hist"
#define NVS_ENTRY_BYTES 32U
#define NVS_BLOB_PAGE_DATA_ENTRIES 125U
#define SHARED_RESERVE_ENTRIES 32U
#define ALLOCATION_MARGIN_ENTRIES 16U

static const char *const KEYS[] = {
    "base", "d01", "d02", "d03", "d04", "d05", "d06", "d07", "d08",
    "d09", "d10", "d11", "d12", "d13", "d14", "d15", "d16", "rev",
};

_Static_assert(sizeof(KEYS) / sizeof(KEYS[0]) == DRINK_HISTORY_WITNESS_KEY + 1, "wrong history key table");

/**
 * @brief Map an ESP-IDF storage result to the history contract.
 * @param[in] error ESP-IDF result from the underlying operation.
 * @return History result, including distinct capacity and corruption outcomes.
 */
static drink_history_result_t map_result(esp_err_t error)
{
    switch (error) {
    case ESP_OK:
        return DRINK_HISTORY_OK;
    case ESP_ERR_NVS_NOT_FOUND:
        return DRINK_HISTORY_NOT_FOUND;
    case ESP_ERR_NVS_NOT_ENOUGH_SPACE:
    case ESP_ERR_NVS_NO_FREE_PAGES:
        return DRINK_HISTORY_FULL;
    case ESP_ERR_NVS_INVALID_LENGTH:
    case ESP_ERR_NVS_TYPE_MISMATCH:
        return DRINK_HISTORY_CORRUPT;
    case ESP_ERR_NO_MEM:
        return DRINK_HISTORY_NO_MEMORY;
    default:
        return DRINK_HISTORY_IO;
    }
}

/**
 * @brief Open the isolated history namespace on the selected partition.
 * @param[in] config Backend configuration.
 * @param[in] mode NVS open mode.
 * @param[out] handle Handle to close after use.
 * @return ESP-IDF result.
 */
static esp_err_t open_namespace(const drink_history_nvs_t *config, nvs_open_mode_t mode, nvs_handle_t *handle)
{
    if (config->partition == NULL) return nvs_open(HISTORY_NAMESPACE, mode, handle);
    return nvs_open_from_partition(config->partition, HISTORY_NAMESPACE, mode, handle);
}

/**
 * @brief Read and check the complete stored value without creating the namespace.
 * @param[in] context NVS backend configuration.
 * @param[in] key Logical history key.
 * @param[out] value Destination buffer.
 * @param[in] size Required byte count.
 * @return Exact read outcome.
 */
static drink_history_result_t read_value(void *context, unsigned key, void *value, size_t size)
{
    nvs_handle_t handle;
    esp_err_t error = open_namespace(context, NVS_READONLY, &handle);
    if (error != ESP_OK) return map_result(error);
    if (key == DRINK_HISTORY_WITNESS_KEY) {
        error = nvs_get_u64(handle, KEYS[key], value);
    } else {
        size_t actual = size;
        error = nvs_get_blob(handle, KEYS[key], value, &actual);
        if (error == ESP_OK && actual != size) error = ESP_ERR_NVS_INVALID_LENGTH;
    }
    nvs_close(handle);
    return map_result(error);
}

/**
 * @brief Count blob data, chunk headers and the index using full pages.
 * @param[in] size Blob byte count.
 * @return Entry budget before the allocation margin for partially occupied pages.
 */
static size_t blob_entries(size_t size)
{
    size_t data = (size + NVS_ENTRY_BYTES - 1) / NVS_ENTRY_BYTES;
    size_t chunks = (data + NVS_BLOB_PAGE_DATA_ENTRIES - 1) / NVS_BLOB_PAGE_DATA_ENTRIES;
    return data + chunks + 1;
}

/**
 * @brief Leave allocation and shared reserves after the planned writes.
 * @param[in] config Initialized NVS partition configuration.
 * @param[in] entries Entries required before margins.
 * @return Success or a capacity or storage error.
 */
static drink_history_result_t reserve_entries(const drink_history_nvs_t *config, size_t entries)
{
    nvs_stats_t stats;
    esp_err_t error = nvs_get_stats(config->partition, &stats);
    if (error != ESP_OK) return map_result(error);
    return stats.available_entries >= entries + ALLOCATION_MARGIN_ENTRIES + SHARED_RESERVE_ENTRIES ?
           DRINK_HISTORY_OK : DRINK_HISTORY_FULL;
}

/**
 * @brief Replace one versioned value while holding a margin for settings and timer writes.
 * @param[in] context NVS backend configuration.
 * @param[in] key Logical history key.
 * @param[in] value Encoded storage value.
 * @param[in] size Byte count.
 * @return Durable write outcome or an explicit failure.
 */
static drink_history_result_t write_value(void *context, unsigned key, const void *value, size_t size)
{
    const drink_history_nvs_t *config = context;
    if (key != DRINK_HISTORY_WITNESS_KEY) {
        drink_history_result_t result = reserve_entries(config, blob_entries(size));
        if (result != DRINK_HISTORY_OK) return result;
    }

    nvs_handle_t handle;
    esp_err_t error = open_namespace(config, NVS_READWRITE, &handle);
    if (error != ESP_OK) return map_result(error);
    if (key == DRINK_HISTORY_WITNESS_KEY) {
        error = nvs_set_u64(handle, KEYS[key], *(const uint64_t *)value);
    } else {
        error = nvs_set_blob(handle, KEYS[key], value, size);
    }
    if (error == ESP_OK) error = nvs_commit(handle);
    nvs_close(handle);
    return map_result(error);
}

/**
 * @brief Create callbacks using the selected initialized NVS partition.
 * @param[in] config Backend configuration with stable lifetime.
 * @return Backend descriptor for drink_history_open.
 */
drink_history_backend_t drink_history_nvs_backend(drink_history_nvs_t *config)
{
    return (drink_history_backend_t){ config, read_value, write_value };
}

/**
 * @brief Account for the intent alongside a possible snapshot and rotation.
 * @param[in] config Active NVS partition.
 * @param[in] intent_bytes Encoded confirmation intent.
 * @param[in] rotate True if a retention delta precedes the append.
 * @return Success or an explicit budget or storage error.
 */
drink_history_result_t drink_history_nvs_reserve_confirmation(const drink_history_nvs_t *config,
                                                             size_t intent_bytes, bool rotate)
{
    size_t journal_entries = blob_entries(DRINK_HISTORY_DELTA_BYTES) + 1; /* Delta and witness. */
    size_t entries = blob_entries(DRINK_HISTORY_SNAPSHOT_BYTES) + blob_entries(intent_bytes) + journal_entries;
    if (rotate) entries += journal_entries;
    return reserve_entries(config, entries);
}
