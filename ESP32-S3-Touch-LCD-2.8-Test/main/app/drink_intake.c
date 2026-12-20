/** @file
 * @brief Persist the intake configuration and derive today's display from dated history.
 */
#include "esp_log.h"
#include "nvs.h"

#include "drink_intake.h"

#define INTAKE_NAMESPACE "drink"
#define INTAKE_KEY "intake"
#define INTAKE_MAGIC UINT64_C(0xD8)
#define INTAKE_VERSION UINT64_C(1)

static const char *TAG = "drink_intake";

/**
 * @brief Encode an already validated date into a sortable value.
 * @param[in] date Date validated against the local RTC range.
 * @return Nonzero day code with year offset, month, and day.
 */
static uint16_t day_code(drink_local_date_t date)
{
    return (uint16_t)(((date.year - 2000U) << 9) | (date.month << 5) | date.day);
}

/**
 * @brief Validate the steps and upper bounds, with zero representing off.
 * @param[in] settings Proposed or decoded settings.
 * @return True when both values are supported.
 */
static bool valid_settings(drink_intake_settings_t settings)
{
    return settings.goal_ml <= DRINK_GOAL_MAX_ML && settings.goal_ml % DRINK_GOAL_STEP_ML == 0 &&
           settings.amount_ml <= DRINK_AMOUNT_MAX_ML && settings.amount_ml % DRINK_AMOUNT_STEP_ML == 0;
}

/**
 * @brief Validate and apply a stored value to a store initialized to the off defaults.
 * @param[in,out] store Store to update after successful validation.
 * @param[in] record Raw NVS integer containing magic, version, start day, goal and amount.
 * @return Format and validation outcome.
 */
static drink_intake_load_result_t decode(drink_intake_store_t *store, uint64_t record)
{
    if ((record >> 56) != INTAKE_MAGIC) return DRINK_INTAKE_INVALID_RECORD;
    if ((uint8_t)(record >> 48) != INTAKE_VERSION) return DRINK_INTAKE_NEWER_VERSION;
    uint16_t start = (uint16_t)(record >> 32);
    drink_intake_settings_t settings = {
        .goal_ml = (uint16_t)(record >> 16),
        .amount_ml = (uint16_t)record,
    };
    drink_local_date_t start_date = {2000U + (start >> 9), (start >> 5) & 15U, start & 31U};
    if (!valid_settings(settings) ||
        (start && (!settings.goal_ml || !drink_datetime_valid((drink_datetime_t){ .date = start_date })))) {
        return DRINK_INTAKE_INVALID_RECORD;
    }
    store->active = settings;
    store->goal_start_day = start;
    return DRINK_INTAKE_LOADED;
}

/**
 * @brief Read the intake record without creating keys or changing shared NVS.
 * @param[out] store Effective settings and read outcome.
 */
void drink_intake_load(drink_intake_store_t *store)
{
    *store = (drink_intake_store_t){ .load_result = DRINK_INTAKE_READ_FAILED };
    uint64_t record;
    nvs_handle_t handle;
    esp_err_t err = nvs_open(INTAKE_NAMESPACE, NVS_READONLY, &handle);
    if (err == ESP_OK) {
        err = nvs_get_u64(handle, INTAKE_KEY, &record);
        nvs_close(handle);
    }
    if (err == ESP_OK) {
        store->load_result = decode(store, record);
    } else if (err == ESP_ERR_NVS_NOT_FOUND) {
        store->load_result = DRINK_INTAKE_MISSING;
    } else if (err == ESP_ERR_NVS_TYPE_MISMATCH) {
        store->load_result = DRINK_INTAKE_INVALID_RECORD;
    } else {
        ESP_LOGW(TAG, "Intake read failed: %s", esp_err_to_name(err));
    }
}

/**
 * @brief Write one NVS integer and apply its values after a successful save.
 * @param[in,out] store App-owned intake state.
 * @param[in] proposed Goal and serving in mL.
 * @param[in] clock Trusted local reading if available.
 * @param[in] diagnostic True to reject writes from isolated diagnostics.
 * @return Outcome to acknowledge to the UI.
 */
drink_intake_save_result_t drink_intake_save(drink_intake_store_t *store, drink_intake_settings_t proposed,
                                             const drink_clock_reading_t *clock, bool diagnostic)
{
    if (diagnostic) return DRINK_INTAKE_TEST_MODE;
    if (!valid_settings(proposed)) return DRINK_INTAKE_INVALID;
    if (store->load_result == DRINK_INTAKE_READ_FAILED || store->load_result == DRINK_INTAKE_NEWER_VERSION) {
        return DRINK_INTAKE_WRITE_UNAVAILABLE;
    }
    bool goal_changed = proposed.goal_ml != store->active.goal_ml;
    if (!goal_changed && proposed.amount_ml == store->active.amount_ml &&
        store->load_result != DRINK_INTAKE_INVALID_RECORD && !store->retry_write) {
        return DRINK_INTAKE_UNCHANGED;
    }
    uint16_t start = store->goal_start_day;
    if (goal_changed) {
        drink_local_date_t date;
        start = proposed.goal_ml && drink_clock_local_date(clock, &date) ? day_code(date) : 0;
    }
    uint64_t record = INTAKE_MAGIC << 56 | INTAKE_VERSION << 48 | (uint64_t)start << 32 |
                      (uint64_t)proposed.goal_ml << 16 | proposed.amount_ml;
    nvs_handle_t handle;
    esp_err_t err = nvs_open(INTAKE_NAMESPACE, NVS_READWRITE, &handle);
    if (err == ESP_OK) {
        err = nvs_set_u64(handle, INTAKE_KEY, record);
        if (err == ESP_OK) err = nvs_commit(handle);
        nvs_close(handle);
    }
    store->retry_write = err != ESP_OK;
    if (store->retry_write) {
        ESP_LOGW(TAG, "Intake save failed: %s", esp_err_to_name(err));
        return DRINK_INTAKE_WRITE_FAILED;
    }
    store->active = proposed;
    store->goal_start_day = start;
    store->load_result = DRINK_INTAKE_LOADED;
    return DRINK_INTAKE_SAVED;
}

/**
 * @brief Read the current serving for capture into a fresh confirmation intent.
 * @param[in] store Active App-owned intake state.
 * @return Milliliters, with zero meaning unknown.
 */
uint16_t drink_intake_confirmation_amount(const drink_intake_store_t *store)
{
    return store->active.amount_ml;
}

/**
 * @brief Read today's dated aggregate, keeping unknown and unavailable cases distinct.
 * @param[in] store Current intake configuration.
 * @param[in] history Recovered history or NULL.
 * @param[in] clock Latest calendar sample or NULL.
 * @param[in] diagnostic True to suppress the daily display.
 * @return Today's status and, when trusted, its aggregate and goal.
 */
drink_intake_today_t drink_intake_today(const drink_intake_store_t *store, const drink_history_t *history,
                                       const drink_clock_reading_t *clock, bool diagnostic)
{
    if (diagnostic) return (drink_intake_today_t){ .status = DRINK_INTAKE_TODAY_DIAGNOSTIC };
    drink_local_date_t date;
    if (!drink_clock_local_date(clock, &date)) {
        return (drink_intake_today_t){ .status = DRINK_INTAKE_TODAY_UNDATED };
    }
    drink_history_day_t day;
    if (!history || drink_history_day(history, date, &day) != DRINK_HISTORY_OK) {
        return (drink_intake_today_t){ .status = DRINK_INTAKE_TODAY_UNAVAILABLE };
    }
    drink_intake_today_t today = {
        .status = DRINK_INTAKE_TODAY_READY,
        .count = day.count,
        .measured_count = day.measured_count,
        .total_ml = day.total_ml,
        .goal_ml = day_code(date) >= store->goal_start_day ? store->active.goal_ml : 0,
    };
    if (today.goal_ml) {
        today.bar_percent = today.total_ml >= today.goal_ml ? 100 : (uint8_t)(today.total_ml * 100 / today.goal_ml);
    }
    return today;
}
