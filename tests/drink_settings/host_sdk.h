/** @file
 * @brief ESP-IDF declarations used by the settings and App task host tests.
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef int esp_err_t;
typedef uint32_t nvs_handle_t;
typedef enum { NVS_READONLY, NVS_READWRITE } nvs_open_mode_t;
enum {
    ESP_OK, ESP_FAIL, ESP_ERR_NVS_NOT_FOUND, ESP_ERR_NVS_TYPE_MISMATCH, ESP_ERR_NVS_NOT_ENOUGH_SPACE,
    ESP_ERR_NVS_NO_FREE_PAGES, ESP_ERR_NVS_INVALID_LENGTH, ESP_ERR_NO_MEM,
    ESP_ERR_INVALID_ARG, ESP_ERR_INVALID_STATE, ESP_ERR_TIMEOUT,
};

typedef struct {
    size_t available_entries;
} nvs_stats_t;

/** @brief Report the fixture's free-entry budget.
 * @param[in] partition Partition under test.
 * @param[out] stats Available entries.
 * @return Test SDK status.
 */
esp_err_t nvs_get_stats(const char *partition, nvs_stats_t *stats);

/** @brief Open a namespace through a partition-specific handle.
 * @param[in] partition Partition under test.
 * @param[in] name Namespace.
 * @param[in] mode Read-only or read/write access.
 * @param[out] handle Open handle.
 * @return Lookup result.
 */
esp_err_t nvs_open_from_partition(const char *partition, const char *name, nvs_open_mode_t mode, nvs_handle_t *handle);

/** @brief Read a persisted blob.
 * @param[in] handle Open handle.
 * @param[in] key Blob key.
 * @param[out] value Blob bytes.
 * @param[in,out] size Capacity and resulting byte count.
 * @return Lookup or size result.
 */
esp_err_t nvs_get_blob(nvs_handle_t handle, const char *key, void *value, size_t *size);

/** @brief Stage a blob replacement.
 * @param[in] handle Open write handle.
 * @param[in] key Blob key.
 * @param[in] value Source bytes.
 * @param[in] size Byte count.
 * @return Test SDK status.
 */
esp_err_t nvs_set_blob(nvs_handle_t handle, const char *key, const void *value, size_t size);

/** @brief Stage deletion of a blob.
 * @param[in] handle Open write handle.
 * @param[in] key Blob key.
 * @return Test SDK status or absent key.
 */
esp_err_t nvs_erase_key(nvs_handle_t handle, const char *key);

/** @brief Return the fixture's configured NVS initialization result.
 * @return Injected SDK status.
 */
esp_err_t nvs_flash_init(void);

/** @brief Open the test namespace.
 * @param[in] name Namespace name.
 * @param[in] mode Read-only or read/write access.
 * @param[out] handle Open handle on success.
 * @return Injected SDK status or result of lookup.
 */
esp_err_t nvs_open(const char *name, nvs_open_mode_t mode, nvs_handle_t *handle);

/** @brief Read the fixture's stored record.
 * @param[in] handle Open handle.
 * @param[in] key Record key.
 * @param[out] value Stored value on success.
 * @return Injected SDK status or result of lookup.
 */
esp_err_t nvs_get_u32(nvs_handle_t handle, const char *key, uint32_t *value);

/** @brief Read the fixture's saved timer record.
 * @param[in] handle Open handle.
 * @param[in] key Timer record key.
 * @param[out] value Stored timer value on success.
 * @return Injected SDK status or result of lookup.
 */
esp_err_t nvs_get_u64(nvs_handle_t handle, const char *key, uint64_t *value);

/** @brief Stage a test record for commit.
 * @param[in] handle Open read/write handle.
 * @param[in] key Record key.
 * @param[in] value Raw value to stage.
 * @return Injected SDK status.
 */
esp_err_t nvs_set_u32(nvs_handle_t handle, const char *key, uint32_t value);

/** @brief Stage a timer record separately from user settings.
 * @param[in] handle Open read/write handle.
 * @param[in] key Timer record key.
 * @param[in] value Raw timer value to stage.
 * @return Injected SDK status.
 */
esp_err_t nvs_set_u64(nvs_handle_t handle, const char *key, uint64_t value);

/** @brief Commit the staged record when the fixture allows it.
 * @param[in] handle Open read/write handle.
 * @return Injected SDK status.
 */
esp_err_t nvs_commit(nvs_handle_t handle);

/** @brief Close a fixture handle.
 * @param[in] handle Open handle to close.
 */
void nvs_close(nvs_handle_t handle);

/** @brief Translate an injected error for logging.
 * @param[in] err SDK status.
 * @return Static fixture text.
 */
const char *esp_err_to_name(esp_err_t err);

/** @brief Consume log arguments without emitting test output.
 * @param[in] tag Log tag.
 * @param[in] format Printf format.
 * @param[in] ... Values for the format.
 */
void test_log(const char *tag, const char *format, ...) __attribute__((format(printf, 2, 3)));

#define ESP_LOGW test_log
#define ESP_LOGE test_log
#define ESP_LOGI test_log

typedef unsigned TickType_t;
typedef void *QueueHandle_t;
#define pdTRUE 1
#define portTICK_PERIOD_MS 10
#define pdMS_TO_TICKS(ms) ((ms) / portTICK_PERIOD_MS)

/** @brief Return a simulated monotonic clock reading.
 * @return Microseconds on the script clock.
 */
int64_t esp_timer_get_time(void);

/** @brief Create a fixture queue identified by item size.
 * @param[in] length Queue depth.
 * @param[in] size Item size in bytes.
 * @return Opaque queue identifier.
 */
QueueHandle_t xQueueCreate(unsigned length, size_t size);

/** @brief Deliver the next scripted event or timeout.
 * @param[in] queue Event queue handle.
 * @param[out] item Event output when one is available.
 * @param[in] wait Requested timeout in ticks.
 * @return True for an event, zero for a timeout.
 */
int xQueueReceive(QueueHandle_t queue, void *item, TickType_t wait);

/** @brief Publish a snapshot to the host fixture.
 * @param[in] queue Snapshot queue handle.
 * @param[in] item Published snapshot.
 * @return True after capturing the snapshot.
 */
int xQueueOverwrite(QueueHandle_t queue, const void *item);

/** @brief Return a fixed App stack watermark for the host fixture.
 * @param[in] task Unused task handle.
 * @return Fixture watermark in bytes.
 */
unsigned uxTaskGetStackHighWaterMark(void *task);

/** @brief Fail the host test if the App unexpectedly deletes itself.
 * @param[in] task Unused task handle.
 */
void vTaskDelete(void *task);

/**
 * @brief Advance the fixture clock while testing a released battery latch.
 * @param[in] ticks Number of ticks to wait.
 */
void vTaskDelay(TickType_t ticks);

#ifdef __cplusplus
}
#endif
