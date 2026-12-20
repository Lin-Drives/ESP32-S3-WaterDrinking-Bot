/** @file
 * @brief Persist one confirmation intent before touching history or the reminder checkpoint.
 */
#include <stddef.h>

#include "nvs.h"

#include "drink_confirmation.h"
#include "drink_settings.h"

#define INTENT_NAMESPACE "drink"
#define INTENT_KEY "confirm"
#define INTENT_FORMAT_V1 UINT32_C(0x44524301)
#define INTENT_FORMAT_V2 UINT32_C(0x44524302)

typedef struct {
    uint64_t boot;
    int64_t stamp_ms;
    uint32_t sequence;
    uint32_t format;
    uint16_t year;
    uint8_t month;
    uint8_t day;
    uint8_t hour;
    uint8_t minute;
    uint8_t second;
    uint8_t source;
    uint8_t minutes;
    uint8_t reserved;
    uint16_t amount_ml;
    uint8_t reserved_tail[4];
} intent_t;

_Static_assert(__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__, "intent uses little-endian integers");
_Static_assert(sizeof(intent_t) == 40 && offsetof(intent_t, minutes) == 32 &&
               offsetof(intent_t, amount_ml) == 34, "unexpected intent layout");

/**
 * @brief Translate NVS outcomes without treating format mismatches as missing keys.
 * @param[in] error NVS status.
 * @return Matching transaction result.
 */
static drink_history_result_t nvs_result(esp_err_t error)
{
    switch (error) {
    case ESP_OK: return DRINK_HISTORY_OK;
    case ESP_ERR_NVS_NOT_FOUND: return DRINK_HISTORY_NOT_FOUND;
    case ESP_ERR_NVS_NOT_ENOUGH_SPACE:
    case ESP_ERR_NVS_NO_FREE_PAGES: return DRINK_HISTORY_FULL;
    case ESP_ERR_NVS_INVALID_LENGTH:
    case ESP_ERR_NVS_TYPE_MISMATCH: return DRINK_HISTORY_CORRUPT;
    default: return DRINK_HISTORY_IO;
    }
}

/**
 * @brief Read and validate the complete intent, leaving stored data intact on errors.
 * @param[out] intent Encoded record on success.
 * @return Success, absence, or a storage or format failure.
 */
static drink_history_result_t read_intent(intent_t *intent)
{
    nvs_handle_t handle;
    esp_err_t result = nvs_open(INTENT_NAMESPACE, NVS_READONLY, &handle);
    if (result != ESP_OK) return nvs_result(result);
    size_t size = sizeof(*intent);
    result = nvs_get_blob(handle, INTENT_KEY, intent, &size);
    nvs_close(handle);
    if (result != ESP_OK) return nvs_result(result);
    if (size != sizeof(*intent)) return DRINK_HISTORY_CORRUPT;
    if (intent->format != INTENT_FORMAT_V1 && intent->format != INTENT_FORMAT_V2) return DRINK_HISTORY_VERSION;
    return DRINK_HISTORY_OK;
}

/**
 * @brief Restore the exact ID, date, interval and serving from a durable intent.
 * @param[in,out] confirmation App state to receive the replay data.
 * @param[in] intent Record read from NVS.
 * @return True for a valid original confirmation.
 */
static bool decode_intent(drink_confirmation_t *confirmation, const intent_t *intent)
{
    if (intent->boot == 0 || intent->sequence == 0 || intent->stamp_ms < 0 ||
        (intent->source != DRINK_HISTORY_EARLY && intent->source != DRINK_HISTORY_REMINDER) ||
        intent->minutes < DRINK_SETTINGS_MIN_MINUTES || intent->minutes > DRINK_SETTINGS_MAX_MINUTES ||
        intent->minutes % DRINK_SETTINGS_STEP_MINUTES != 0) return false;

    drink_clock_reading_t reading = {
        .valid = intent->year != 0,
        .local = { { intent->year, intent->month, intent->day }, intent->hour, intent->minute, intent->second },
    };
    if (reading.valid && !drink_datetime_valid(reading.local)) return false;
    confirmation->event = (drink_history_event_t){
        .id = { intent->boot, intent->sequence },
        .source = intent->source,
        .amount_ml = intent->format == INTENT_FORMAT_V2 ? intent->amount_ml : 0,
    };
    confirmation->minutes = intent->minutes;
    return drink_record_date_capture(&confirmation->event.when, intent->boot, intent->stamp_ms, &reading);
}

/**
 * @brief Write the original intent, or remove it after both target writes have committed.
 * @param[in] confirmation Prepared confirmation.
 * @param[in] clear True to delete the completed intent.
 * @return Durable NVS result.
 */
static drink_history_result_t write_intent(const drink_confirmation_t *confirmation, bool clear)
{
    nvs_handle_t handle;
    esp_err_t result = nvs_open(INTENT_NAMESPACE, NVS_READWRITE, &handle);
    if (result != ESP_OK) return nvs_result(result);
    if (clear) {
        result = nvs_erase_key(handle, INTENT_KEY);
        if (result == ESP_ERR_NVS_NOT_FOUND) result = ESP_OK;
    } else {
        const drink_history_event_t *event = &confirmation->event;
        drink_datetime_t local = event->when.local;
        intent_t intent = {
            .boot = event->id.boot,
            .stamp_ms = event->when.monotonic_ms,
            .sequence = event->id.sequence,
            .format = INTENT_FORMAT_V2,
            .year = local.date.year,
            .month = local.date.month,
            .day = local.date.day,
            .hour = local.hour,
            .minute = local.minute,
            .second = local.second,
            .source = event->source,
            .minutes = confirmation->minutes,
            .amount_ml = event->amount_ml,
        };
        result = nvs_set_blob(handle, INTENT_KEY, &intent, sizeof(intent));
    }
    if (result == ESP_OK) result = nvs_commit(handle);
    nvs_close(handle);
    return nvs_result(result);
}

/**
 * @brief Discard a potentially faulted history cache.
 * @param[in,out] confirmation App state.
 */
void drink_confirmation_reopen(drink_confirmation_t *confirmation)
{
    drink_history_close(confirmation->history);
    confirmation->history = NULL;
}

/**
 * @brief Open history for replay or reattach to the allocated epoch.
 * @param[in,out] confirmation App transaction and cached history.
 * @return Success or a storage failure.
 */
static drink_history_result_t open_history(drink_confirmation_t *confirmation)
{
    if (confirmation->history != NULL) return DRINK_HISTORY_OK;
    drink_history_result_t result = drink_history_open(drink_history_nvs_backend(&confirmation->nvs),
                                                        &confirmation->history);
    if (result == DRINK_HISTORY_OK && confirmation->boot != 0) {
        result = drink_history_resume_boot(confirmation->history, confirmation->boot);
        if (result != DRINK_HISTORY_OK) drink_confirmation_reopen(confirmation);
    }
    return result;
}

/**
 * @brief Append the original event, reclaiming expired dates only when needed.
 * @param[in,out] confirmation App transaction with a durable intent.
 * @return Success (including a sealed duplicate) or an explicit history error.
 */
static drink_history_result_t append_event(drink_confirmation_t *confirmation)
{
    drink_history_result_t result = open_history(confirmation);
    if (result != DRINK_HISTORY_OK) return result;
    bool rotate;
    result = drink_history_plan_append(confirmation->history, &confirmation->event, &rotate);
    if (result != DRINK_HISTORY_OK) return result;
    if (rotate) {
        drink_clock_reading_t reading = { .valid = true, .local = confirmation->event.when.local };
        result = drink_history_rotate(confirmation->history, &reading);
        if (result != DRINK_HISTORY_OK) {
            drink_confirmation_reopen(confirmation);
            return result;
        }
        return DRINK_HISTORY_OK; /* Keep APPEND selected, and yield before appending. */
    }
    result = confirmation->boot == 0 ?
             drink_history_replay(confirmation->history, &confirmation->event) :
             drink_history_append(confirmation->history, &confirmation->event);
    if (result == DRINK_HISTORY_OK || result == DRINK_HISTORY_DUPLICATE) {
        confirmation->stage = DRINK_CONFIRM_TIMER;
        return DRINK_HISTORY_OK;
    }
    drink_confirmation_reopen(confirmation);
    return result;
}

/**
 * @brief Advance one persistence stage and preserve the intent on an ambiguous outcome.
 * @param[in,out] confirmation App-owned transaction.
 * @param[in,out] timer Existing timer store.
 * @param[in] minutes Effective reminder interval.
 * @return Stage outcome, with no success acknowledgement implied while a stage is outstanding.
 */
drink_history_result_t drink_confirmation_step(drink_confirmation_t *confirmation,
                                               drink_timer_store_t *timer, uint8_t minutes)
{
    switch (confirmation->stage) {
    case DRINK_CONFIRM_READ_INTENT:
    case DRINK_CONFIRM_CHECK_INTENT: {
        intent_t intent;
        drink_history_result_t result = read_intent(&intent);
        if (result == DRINK_HISTORY_NOT_FOUND) {
            bool initial = confirmation->stage == DRINK_CONFIRM_READ_INTENT;
            confirmation->stage = DRINK_CONFIRM_IDLE;
            return initial ? DRINK_HISTORY_OK : DRINK_HISTORY_NOT_FOUND;
        }
        if (result != DRINK_HISTORY_OK) return result;
        if (confirmation->stage == DRINK_CONFIRM_CHECK_INTENT &&
            (intent.boot != confirmation->event.id.boot || intent.sequence != confirmation->event.id.sequence)) {
            return DRINK_HISTORY_CORRUPT;
        }
        if (!decode_intent(confirmation, &intent)) return DRINK_HISTORY_CORRUPT;
        confirmation->stage = DRINK_CONFIRM_APPEND;
        return DRINK_HISTORY_OK;
    }
    case DRINK_CONFIRM_IDLE: {
        drink_history_result_t result = open_history(confirmation);
        if (result != DRINK_HISTORY_OK || confirmation->boot != 0) return result;
        result = drink_history_begin_boot(confirmation->history, &confirmation->boot);
        if (result != DRINK_HISTORY_OK) drink_confirmation_reopen(confirmation);
        return result;
    }
    case DRINK_CONFIRM_WRITE_INTENT: {
        drink_history_result_t result = write_intent(confirmation, false);
        confirmation->stage = result == DRINK_HISTORY_OK ? DRINK_CONFIRM_APPEND : DRINK_CONFIRM_CHECK_INTENT;
        return result;
    }
    case DRINK_CONFIRM_APPEND:
        if (confirmation->minutes != minutes || !timer->writable) return DRINK_HISTORY_INVALID;
        return append_event(confirmation);
    case DRINK_CONFIRM_TIMER:
        if (!drink_timer_save_next(timer, confirmation->minutes)) return DRINK_HISTORY_IO;
        confirmation->stage = DRINK_CONFIRM_CLEAR;
        return DRINK_HISTORY_OK;
    case DRINK_CONFIRM_CLEAR: {
        drink_history_result_t result = write_intent(confirmation, true);
        if (result == DRINK_HISTORY_OK) confirmation->stage = DRINK_CONFIRM_IDLE;
        return result;
    }
    }
    return DRINK_HISTORY_INVALID;
}

/**
 * @brief Set aside the next ID and immutable confirmation data before the first Flash write.
 * @param[in,out] confirmation Ready App-owned transaction.
 * @param[in] timer Initialized timer store.
 * @param[in] minutes Active reminder interval.
 * @param[in] monotonic_ms Acceptance timestamp in milliseconds.
 * @param[in] reading Calendar sampled at acceptance.
 * @param[in] source Reminder or early confirmation.
 * @param[in] amount_ml Serving captured at acceptance, or zero for unknown.
 * @return Success or a rejection with no writes.
 */
drink_history_result_t drink_confirmation_prepare(drink_confirmation_t *confirmation,
                                                  const drink_timer_store_t *timer, uint8_t minutes,
                                                  int64_t monotonic_ms, const drink_clock_reading_t *reading,
                                                  drink_history_source_t source, uint16_t amount_ml)
{
    if (confirmation->stage != DRINK_CONFIRM_IDLE || confirmation->boot == 0 ||
        confirmation->history == NULL || !timer->writable) return DRINK_HISTORY_IO;
    drink_history_event_t event = { .source = source, .amount_ml = amount_ml };
    drink_history_result_t result = drink_history_next_id(confirmation->history, &event.id);
    if (result != DRINK_HISTORY_OK) return result;
    if (!drink_record_date_capture(&event.when, event.id.boot, monotonic_ms, reading)) return DRINK_HISTORY_INVALID;
    bool rotate;
    result = drink_history_plan_append(confirmation->history, &event, &rotate);
    if (result != DRINK_HISTORY_OK) return result;

    result = drink_history_nvs_reserve_confirmation(&confirmation->nvs, sizeof(intent_t), rotate);
    if (result != DRINK_HISTORY_OK) return result;
    confirmation->event = event;
    confirmation->minutes = minutes;
    confirmation->stage = DRINK_CONFIRM_WRITE_INTENT;
    return DRINK_HISTORY_OK;
}
