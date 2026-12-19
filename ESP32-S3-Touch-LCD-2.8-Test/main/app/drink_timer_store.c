/** @file
 * @brief Save a versioned timer checkpoint independently of user settings.
 */
#include "esp_log.h"
#include "nvs.h"

#include "drink_timer_store.h"

#define TIMER_NAMESPACE "drink"
#define TIMER_KEY "timer"
#define TIMER_MAGIC UINT8_C(0xD8)
#define TIMER_VERSION UINT8_C(1)

static const char *TAG = "drink_timer";

/**
 * @brief Read a checkpoint and keep unknown versions intact for other firmware versions.
 * @param[out] store Receives the write permission and last stored value.
 * @param[in] minutes Active user interval in minutes.
 * @param[out] checkpoint Receives the saved phase and remaining time on success.
 * @return True if the record matches the active interval and supported format.
 */
bool drink_timer_load(drink_timer_store_t *store, uint8_t minutes, drink_fsm_checkpoint_t *checkpoint)
{
    *store = (drink_timer_store_t){ .writable = true };
    nvs_handle_t handle;
    uint64_t record;
    esp_err_t err = nvs_open(TIMER_NAMESPACE, NVS_READONLY, &handle);
    if (err == ESP_OK) {
        err = nvs_get_u64(handle, TIMER_KEY, &record);
        nvs_close(handle);
    }
    if (err == ESP_ERR_NVS_NOT_FOUND || err == ESP_ERR_NVS_TYPE_MISMATCH) return false;
    if (err != ESP_OK) {
        store->writable = false;
        ESP_LOGW(TAG, "checkpoint read failed: %s", esp_err_to_name(err));
        return false;
    }
    if ((uint8_t)(record >> 56) != TIMER_MAGIC) return false;
    if ((uint8_t)(record >> 48) != TIMER_VERSION) {
        store->writable = false;
        ESP_LOGW(TAG, "unsupported checkpoint version");
        return false;
    }
    if ((uint8_t)(record >> 40) != minutes) return false;

    store->last_saved = record;
    *checkpoint = (drink_fsm_checkpoint_t){
        .phase = (drink_fsm_phase_t)(uint8_t)(record >> 32),
        .remaining_ms = (uint32_t)record,
    };
    return true;
}

/**
 * @brief Encode and commit one changed checkpoint record.
 * @param[in,out] store Store state for skipping identical records and retaining write status.
 * @param[in] minutes Active user interval in minutes.
 * @param[in] state Current snapshot with the normal interval active.
 */
void drink_timer_save(drink_timer_store_t *store, uint8_t minutes, const drink_fsm_snapshot_t *state)
{
    if (!store->writable || state->interval_ms != minutes * INT64_C(60000)) return;

    /* A pending reminder is restored immediately, with a fresh bright period. */
    int64_t remaining_ms = state->phase == DRINK_FSM_REMINDING ? 0 : state->next_reminder_ms - state->now_ms;
    if (remaining_ms < 0 || remaining_ms > UINT32_MAX) return;
    uint64_t record = (uint64_t)TIMER_MAGIC << 56 | (uint64_t)TIMER_VERSION << 48 |
                      (uint64_t)minutes << 40 | (uint64_t)state->phase << 32 | (uint32_t)remaining_ms;
    if (record == store->last_saved) return;

    nvs_handle_t handle;
    esp_err_t err = nvs_open(TIMER_NAMESPACE, NVS_READWRITE, &handle);
    if (err == ESP_OK) {
        err = nvs_set_u64(handle, TIMER_KEY, record);
        if (err == ESP_OK) err = nvs_commit(handle);
        nvs_close(handle);
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "checkpoint save failed: %s", esp_err_to_name(err));
        return;
    }
    store->last_saved = record;
    ESP_LOGI(TAG, "saved phase=%d remaining_ms=%lld", state->phase, (long long)remaining_ms);
}
