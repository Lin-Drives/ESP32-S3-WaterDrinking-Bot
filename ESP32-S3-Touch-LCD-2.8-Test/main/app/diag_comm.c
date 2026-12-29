/** @file
 * @brief FreeRTOS event and snapshot queues and the diagnostic App task.
 */
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "diag_comm.h"
#include "drink_clock_ble.h"
#include "drink_confirmation.h"
#include "drink_power_board.h"
#include "drink_rtc.h"
#include "drink_timer_store.h"
#include "drink_voice.h"

#ifdef CONFIG_GUDU_WIFI_LAN
#include "drink_lan_app.h"
#endif

#define DIAG_SHORT_INTERVAL_MS INT64_C(10000)
#define TIMER_CHECKPOINT_US INT64_C(60000000)
#define FIRST_CONFIRM_WRITE_US INT64_C(80000)
#define CONFIRM_STAGE_GAP_US INT64_C(20000)
#define CONFIRM_RETRY_US INT64_C(5000000)
#define POWER_LOG_SECONDS 30
#define SHUTDOWN_TRIAL_MS 350

static const char *TAG = "M2.5-app";
static const char *CLOCK_TAG = "M3.1-clock";
static const char *RECORD_TAG = "M3.4-record";
static const char *POWER_TAG = "M4.1-power";

typedef struct {
    drink_confirmation_t transaction;
    drink_fsm_t next_round;
    drink_clock_reading_t first_calendar;
    drink_record_date_anchor_t anchor;
    int64_t first_calendar_ms;
    int64_t service_us;
    int64_t accepted_us;
    uint32_t confirm_sequence;
    uint32_t history_edit_sequence;
    bool local_confirm;
} record_app_t;

QueueHandle_t diag_events;
QueueHandle_t diag_latest;

/**
 * @brief Create the event and latest-snapshot queues.
 * @return True if both queues were created; false if allocation failed.
 */
bool diag_comm_init(void)
{
    diag_events = xQueueCreate(8, sizeof(diag_event_t));
    diag_latest = xQueueCreate(1, sizeof(diag_snapshot_t));
    return diag_events && diag_latest;
}

/**
 * @brief Convert a validated user interval to the state machine's time unit.
 * @param[in] settings Active user settings.
 * @return Interval in milliseconds.
 */
static int64_t interval_ms(drink_settings_t settings)
{
    return settings.interval_minutes * INT64_C(60000);
}

/**
 * @brief Refresh the local wall-clock snapshot from the RTC.
 * @param[out] clock Latest valid reading, or an invalid reading on failure.
 * @return Monotonic time in microseconds at completion of the RTC read.
 */
static int64_t read_calendar(drink_clock_reading_t *clock)
{
    static bool bus_ready;
    static esp_err_t previous = ESP_FAIL;
    esp_err_t result = ESP_OK;
    if (!bus_ready) {
        result = drink_rtc_init();
        bus_ready = result == ESP_OK;
    }
    *clock = (drink_clock_reading_t){0};
    if (bus_ready) result = drink_rtc_read(&clock->local);
    int64_t sample_us = esp_timer_get_time();
    clock->valid = result == ESP_OK;
    if (result != previous) {
        ESP_LOGI(CLOCK_TAG, "RTC read: %s", esp_err_to_name(result));
        previous = result;
    }
    return sample_us;
}

/**
 * @brief Keep the first valid sample of this physical boot for pending attribution.
 * @param[in,out] records App-owned history and calendar context.
 * @param[in] clock Current RTC sample.
 * @param[in] sample_ms Monotonic sample time in milliseconds.
 */
static void observe_calendar(record_app_t *records, const drink_clock_reading_t *clock, int64_t sample_ms)
{
    if (!records->first_calendar.valid && clock->valid) {
        records->first_calendar = *clock;
        records->first_calendar_ms = sample_ms;
    }
    drink_record_date_latch_anchor(&records->anchor, records->transaction.boot, records->first_calendar_ms,
                                   &records->first_calendar);
}

/**
 * @brief Publish a result identified by the original UI request.
 * @param[in,out] snapshot App snapshot.
 * @param[in] sequence Original request sequence.
 * @param[in] result Confirmation outcome.
 */
static void acknowledge_confirm(diag_snapshot_t *snapshot, uint32_t sequence, drink_fsm_result_t result)
{
    snapshot->has_confirm_result = true;
    snapshot->confirm_sequence = sequence;
    snapshot->confirm_result = result;
}

/**
 * @brief Stage a daily confirmation without changing the authoritative round.
 * @param[in,out] records App-owned transaction and proposed round.
 * @param[in,out] snapshot Current App snapshot.
 * @param[in] fsm Current daily reminder.
 * @param[in] timer Initialized timer store.
 * @param[in] amount_ml Default serving at acceptance, or zero for unknown.
 * @param[in] event Confirmation tagged by the UI with its visible round.
 * @return The outcome of accepting the request for persistence.
 */
static drink_fsm_result_t prepare_confirm(record_app_t *records, diag_snapshot_t *snapshot, const drink_fsm_t *fsm,
                                         const drink_timer_store_t *timer, uint16_t amount_ml, const diag_event_t *event)
{
    if (event->round != snapshot->drink.round) return DRINK_FSM_IGNORED;
    if (records->transaction.stage != DRINK_CONFIRM_IDLE) return DRINK_FSM_IGNORED;

    int64_t accepted_us = read_calendar(&snapshot->clock);
    int64_t accepted_ms = accepted_us / 1000;
    observe_calendar(records, &snapshot->clock, accepted_ms);
    records->next_round = *fsm;
    drink_fsm_advance(&records->next_round, accepted_ms);
    drink_fsm_snapshot_t at_acceptance;
    drink_fsm_snapshot(&records->next_round, &at_acceptance);
    drink_history_source_t source = at_acceptance.phase == DRINK_FSM_COUNTING ?
                                    DRINK_HISTORY_EARLY : DRINK_HISTORY_REMINDER;
    drink_fsm_event_t op = { .type = DRINK_FSM_CONFIRM, .round = event->round };
    drink_fsm_result_t result = drink_fsm_handle(&records->next_round, accepted_ms, &op);
    if (result != DRINK_FSM_OK) return result;
    drink_history_result_t prepared = drink_confirmation_prepare(&records->transaction, timer,
                                      snapshot->settings.interval_minutes, accepted_ms, &snapshot->clock, source, amount_ml);
    if (prepared != DRINK_HISTORY_OK) {
        snapshot->record_status = prepared == DRINK_HISTORY_FULL ? DIAG_RECORD_FULL :
                                  prepared == DRINK_HISTORY_EXPIRED ? DIAG_RECORD_EXPIRED : DIAG_RECORD_UNAVAILABLE;
        ESP_LOGW(RECORD_TAG, "confirmation rejected result=%d", prepared);
        return DRINK_FSM_INVALID;
    }
    records->service_us = accepted_us + FIRST_CONFIRM_WRITE_US;
    records->accepted_us = accepted_us;
    records->confirm_sequence = event->sequence;
    records->local_confirm = true;
    snapshot->record_status = DIAG_RECORD_WAITING;
    ESP_LOGI(RECORD_TAG, "accepted seq=%lu enqueue_to_accept_us=%lld", (unsigned long)event->sequence,
             (long long)(accepted_us - event->sent_us));
    return DRINK_FSM_OK;
}

/**
 * @brief Advance persistence while allowing UI and timer updates between stages.
 * @param[in,out] records App-owned transaction.
 * @param[in,out] snapshot Latest complete App view.
 * @param[in,out] timer Active timer store.
 * @param[in,out] fsm Authoritative reminder state.
 * @param[in] now App monotonic time in microseconds.
 * @return True when a next-round timer checkpoint has just been finalized.
 */
static bool service_records(record_app_t *records, diag_snapshot_t *snapshot, drink_timer_store_t *timer,
                            drink_fsm_t *fsm, int64_t now)
{
    drink_confirmation_t *transaction = &records->transaction;
    drink_confirm_stage_t stage = transaction->stage;
    if (snapshot->short_mode || now < records->service_us ||
        (stage == DRINK_CONFIRM_IDLE && transaction->history != NULL && transaction->boot != 0)) return false;
    uint8_t minutes = snapshot->settings.interval_minutes;
    drink_history_result_t result = drink_confirmation_step(transaction, timer, minutes);
    int64_t ended = esp_timer_get_time();
    records->service_us = ended + (result == DRINK_HISTORY_OK ? CONFIRM_STAGE_GAP_US : CONFIRM_RETRY_US);
    if (result != DRINK_HISTORY_OK) {
        ESP_LOGW(RECORD_TAG, "stage=%d error=%d duration_us=%lld", stage, result, (long long)(ended - now));
        if (result == DRINK_HISTORY_NOT_FOUND && records->local_confirm && transaction->stage == DRINK_CONFIRM_IDLE) {
            snapshot->record_status = DIAG_RECORD_FAILED;
            acknowledge_confirm(snapshot, records->confirm_sequence, DRINK_FSM_INVALID);
            records->local_confirm = false;
        } else {
            snapshot->record_status = transaction->stage == DRINK_CONFIRM_IDLE ?
                                      DIAG_RECORD_UNAVAILABLE : DIAG_RECORD_RECOVERING;
        }
        return false;
    }
    if (stage == DRINK_CONFIRM_IDLE) {
        observe_calendar(records, &snapshot->clock, ended / 1000);
        if (snapshot->record_status == DIAG_RECORD_UNAVAILABLE) snapshot->record_status = DIAG_RECORD_IDLE;
    }
    if (stage != DRINK_CONFIRM_CLEAR) {
        if (!records->local_confirm && transaction->stage == DRINK_CONFIRM_APPEND) {
            snapshot->record_status = DIAG_RECORD_RECOVERING;
        }
        return false;
    }

    snapshot->record_status = DIAG_RECORD_IDLE;
    if (records->local_confirm) {
        *fsm = records->next_round;
        acknowledge_confirm(snapshot, records->confirm_sequence, DRINK_FSM_OK);
        ESP_LOGI(RECORD_TAG, "committed seq=%lu accept_to_commit_us=%lld", (unsigned long)records->confirm_sequence,
                 (long long)(ended - records->accepted_us));
        records->local_confirm = false;
    } else {
        drink_fsm_checkpoint_t checkpoint = { DRINK_FSM_COUNTING, interval_ms(snapshot->settings) };
        drink_fsm_resume(fsm, ended / 1000, interval_ms(snapshot->settings), checkpoint);
        ESP_LOGI(RECORD_TAG, "replayed confirmation");
    }
    return true;
}

/**
 * @brief Infer at most one pending record using this boot's immutable calendar anchor.
 * @param[in,out] records App-owned history and anchor.
 */
static void resolve_one(record_app_t *records)
{
    drink_confirmation_t *transaction = &records->transaction;
    if (records->anchor.boot_id == 0 || transaction->stage != DRINK_CONFIRM_IDLE ||
        transaction->history == NULL || transaction->boot == 0) return;
    for (size_t i = 0; i < DRINK_HISTORY_MAX_PENDING; ++i) {
        drink_history_event_t event;
        if (drink_history_pending(transaction->history, i, &event) != DRINK_HISTORY_OK) return;
        if (!drink_record_date_resolve(&event.when, &records->anchor)) continue;
        drink_history_result_t result = drink_history_resolve(transaction->history, event.id, &records->anchor);
        if (result == DRINK_HISTORY_OK) return;
        drink_history_id_t last;
        if (drink_history_watermark(transaction->history, &last) != DRINK_HISTORY_OK) {
            drink_confirmation_reopen(transaction);
            records->service_us = esp_timer_get_time() + CONFIRM_RETRY_US;
            ESP_LOGW(RECORD_TAG, "date inference write failed result=%d", result);
            return;
        }
    }
}

/**
 * @brief Publish committed day totals and the number of records awaiting a trusted date.
 * @param[in,out] snapshot App snapshot.
 * @param[in] records App-owned history and confirmation state.
 * @param[in] intake Current goal and serving configuration.
 */
static void update_history(diag_snapshot_t *snapshot, const record_app_t *records,
                           const drink_intake_store_t *intake)
{
    const drink_confirmation_t *transaction = &records->transaction;
    const drink_history_t *history = transaction->stage == DRINK_CONFIRM_IDLE ? transaction->history : NULL;
    snapshot->today = drink_intake_today(intake, history, &snapshot->clock, snapshot->short_mode);
    snapshot->today_available = snapshot->today.status == DRINK_INTAKE_TODAY_READY;
    snapshot->today_count = snapshot->today.count;
    snapshot->pending_count = 0;
    if (snapshot->short_mode || history == NULL) return;

    drink_history_event_t event;
    while (snapshot->pending_count < DRINK_HISTORY_MAX_PENDING &&
           drink_history_pending(history, snapshot->pending_count, &event) == DRINK_HISTORY_OK) {
        ++snapshot->pending_count;
    }
}

/**
 * @brief Locate a selected calendar date in the current local seven-day window.
 * @param[in] days Recent dates in newest-first order.
 * @param[in] count Number of usable dates.
 * @param[in] target Selected absolute date, or zero to select today.
 * @return Date index, or count if the selected date is outside the window.
 */
static int history_day_index(const drink_local_date_t *days, int count, drink_local_date_t target)
{
    if (target.year == 0) return 0;
    for (int i = 0; i < count; ++i) {
        if (days[i].year == target.year && days[i].month == target.month && days[i].day == target.day) return i;
    }
    return count;
}

/**
 * @brief Find a retained detail by date and event ID even if its row has shifted.
 * @param[in] history App-owned history.
 * @param[in] request Date and identifier from the original edit.
 * @param[out] detail Original event when still retained.
 * @return True if the record is available on its original date.
 */
static bool find_history_detail(const drink_history_t *history, const diag_history_request_t *request,
                                drink_history_event_t *detail)
{
    for (size_t i = 0; i < DRINK_HISTORY_DETAILS_PER_DAY; ++i) {
        if (drink_history_detail(history, request->date, i, detail) != DRINK_HISTORY_OK) return false;
        if (detail->id.boot == request->id.boot && detail->id.sequence == request->id.sequence) return true;
    }
    return false;
}

/**
 * @brief Commit a single replacement amount and reconcile uncertain storage outcomes.
 * @param[in,out] records App-owned history and storage recovery state.
 * @param[in,out] timer Timer store passed to the existing history reopen path.
 * @param[in] minutes Current reminder interval, used by the storage coordinator.
 * @param[in] request Correction with original amount, date and ID.
 * @return Edit status backed by the durable history or its recovery outcome.
 */
static diag_history_edit_t correct_history(record_app_t *records, drink_timer_store_t *timer,
                                           uint8_t minutes, const diag_history_request_t *request)
{
    drink_confirmation_t *transaction = &records->transaction;
    drink_history_event_t detail;
    if (!find_history_detail(transaction->history, request, &detail)) return DIAG_HISTORY_EDIT_STALE;
    if (request->amount_ml > DRINK_AMOUNT_MAX_ML || request->amount_ml % DRINK_AMOUNT_STEP_ML != 0) {
        return DIAG_HISTORY_EDIT_FAILED;
    }
    if (detail.amount_ml == request->amount_ml) return DIAG_HISTORY_EDIT_SAVED;
    if (detail.amount_ml != request->original_ml) return DIAG_HISTORY_EDIT_STALE;

    drink_history_result_t result = drink_history_correct(transaction->history, request->id, request->amount_ml);
    if (result == DRINK_HISTORY_OK || result == DRINK_HISTORY_DUPLICATE) return DIAG_HISTORY_EDIT_SAVED;
    ESP_LOGW(RECORD_TAG, "history correction failed result=%d", result);
    drink_history_id_t watermark;
    if (drink_history_watermark(transaction->history, &watermark) == DRINK_HISTORY_OK) {
        return DIAG_HISTORY_EDIT_FAILED;
    }

    drink_confirmation_reopen(transaction);
    if (drink_confirmation_step(transaction, timer, minutes) != DRINK_HISTORY_OK) {
        records->service_us = esp_timer_get_time() + CONFIRM_RETRY_US;
        return DIAG_HISTORY_EDIT_UNVERIFIED;
    }
    return find_history_detail(transaction->history, request, &detail) && detail.amount_ml == request->amount_ml ?
           DIAG_HISTORY_EDIT_SAVED : DIAG_HISTORY_EDIT_FAILED;
}

/**
 * @brief Project one bounded page of committed history and handle an optional correction.
 * @param[in,out] snapshot App snapshot holding the calendar and active settings.
 * @param[in,out] records App-owned history and confirmation state.
 * @param[in,out] timer Timer store for storage recovery.
 * @param[in] event UI request, identified by its sequence.
 * @param[in,out] page Response destination for the requesting interface.
 */
static void process_history(diag_snapshot_t *snapshot, record_app_t *records,
                            drink_timer_store_t *timer, const diag_event_t *event, diag_history_page_t *page)
{
    const diag_history_request_t *request = &event->history;
    bool editing = event->kind == DIAG_EVENT_HISTORY_CORRECT;
    if (editing && event->sequence == records->history_edit_sequence && page->sequence == event->sequence) return;
    *page = (diag_history_page_t){ .sequence = event->sequence, .status = DIAG_HISTORY_UNAVAILABLE };
    if (snapshot->short_mode || event->short_mode) {
        page->status = DIAG_HISTORY_DIAGNOSTIC;
        return;
    }
    int64_t sampled_us = read_calendar(&snapshot->clock);
    observe_calendar(records, &snapshot->clock, sampled_us / 1000);
    if (editing) page->edit = DIAG_HISTORY_EDIT_FAILED;
    drink_local_date_t days[DRINK_RECORD_RECENT_DAYS];
    int count = (int)drink_record_recent_dates(&snapshot->clock, days);
    if (count == 0) {
        page->status = DIAG_HISTORY_UNDATED;
        return;
    }
    page->today = days[0];
    int index = history_day_index(days, count, request->date);
    if (index < count) index += request->day_step;
    if (index < 0 || index >= count) {
        page->status = DIAG_HISTORY_OUTSIDE_WINDOW;
        if (editing) page->edit = DIAG_HISTORY_EDIT_STALE;
        return;
    }
    page->date = days[index];
    page->days = (uint8_t)count;
    page->day_index = (uint8_t)index;
    drink_confirmation_t *transaction = &records->transaction;
    if (transaction->stage != DRINK_CONFIRM_IDLE || transaction->history == NULL || transaction->boot == 0) return;
    if (editing) {
        uint32_t difference = event->sequence - records->history_edit_sequence;
        bool fresh = event->sequence && (records->history_edit_sequence == 0 ||
                     (difference != 0 && difference <= INT32_MAX));
        if (fresh && request->date.year != 0 && request->day_step == 0) {
            records->history_edit_sequence = event->sequence;
            page->edit = correct_history(records, timer, snapshot->settings.interval_minutes, request);
        } else {
            page->edit = DIAG_HISTORY_EDIT_STALE;
        }
    }

    drink_history_result_t result = drink_history_day(transaction->history, page->date, &page->day);
    if (result != DRINK_HISTORY_OK) {
        if (result == DRINK_HISTORY_EXPIRED) page->status = DIAG_HISTORY_EXPIRED;
        return;
    }
    unsigned last_first = page->day.detail_count ? (page->day.detail_count - 1U) / DIAG_HISTORY_ROWS * DIAG_HISTORY_ROWS : 0;
    page->first = request->first > last_first ? (uint8_t)last_first : request->first;
    for (unsigned i = 0; i < DIAG_HISTORY_ROWS && page->first + i < page->day.detail_count; ++i) {
        drink_history_event_t detail;
        if (drink_history_detail(transaction->history, page->date, page->first + i, &detail) != DRINK_HISTORY_OK) return;
        page->rows[i] = (diag_history_row_t){
            .id = detail.id,
            .amount_ml = detail.amount_ml,
            .hour = detail.when.local.hour,
            .minute = detail.when.local.minute,
            .inferred = detail.when.status == DRINK_RECORD_DATE_INFERRED,
        };
        ++page->row_count;
    }
    page->status = DIAG_HISTORY_READY;
}

/**
 * @brief Close the active BLE window and publish the resulting UI phase.
 * @param[in,out] sync App-owned window state.
 * @param[in] phase Status to display after closing.
 */
static void close_clock(drink_clock_sync_t *sync, drink_clock_phase_t phase)
{
    drink_clock_ble_close();
    drink_clock_close(sync, phase);
    ESP_LOGI(CLOCK_TAG, "window closed phase=%d", phase);
}

/**
 * @brief Handle opening, cancellation, and explicit approval from the device UI.
 * @param[in,out] snapshot App-owned snapshot.
 * @param[in] event Local UI event that requested a clock operation.
 * @param[in] now_ms Current monotonic time in milliseconds.
 */
static void process_clock(diag_snapshot_t *snapshot, const diag_event_t *event, int64_t now_ms)
{
    drink_clock_sync_t *sync = &snapshot->clock_sync;
    if (snapshot->short_mode || event->short_mode) return;
    switch (event->kind) {
    case DIAG_EVENT_CLOCK_OPEN:
        if (drink_clock_active(sync)) return;
        snapshot->clock_from_lan = false;
        drink_clock_open(sync, event->sequence, now_ms);
        if (!drink_clock_ble_open(sync->deadline_ms)) {
            close_clock(sync, DRINK_CLOCK_RADIO_ERROR);
            return;
        }
        ESP_LOGI(CLOCK_TAG, "window opened");
        break;
    case DIAG_EVENT_CLOCK_CANCEL:
        if (drink_clock_active(sync) && sync->request == event->clock_request) {
            close_clock(sync, DRINK_CLOCK_IDLE);
        }
        break;
    case DIAG_EVENT_CLOCK_CONFIRM: {
        drink_datetime_t local;
        if (!drink_clock_confirm(sync, event->clock_request, now_ms, &local)) {
            if (sync->phase == DRINK_CLOCK_RTC_ERROR) close_clock(sync, DRINK_CLOCK_RTC_ERROR);
            return;
        }
        if (!snapshot->clock_from_lan) drink_clock_ble_close();
        esp_err_t result = drink_rtc_write(local, &snapshot->clock.local);
        snapshot->clock.valid = result == ESP_OK;
        sync->phase = snapshot->clock.valid ? DRINK_CLOCK_SAVED : DRINK_CLOCK_RTC_ERROR;
        ESP_LOGI(CLOCK_TAG, "approved RTC write: %s", esp_err_to_name(result));
        break;
    }
    default:
        break;
    }
}

#ifdef CONFIG_GUDU_WIFI_LAN
/**
 * @brief Handle authenticated LAN requests without replacing the screen history response.
 * @param[in,out] snapshot App state.
 * @param[in,out] records App-owned history and record service state.
 * @param[in,out] timer Timer store used by the common history path.
 * @param[in] event LAN request from the worker.
 * @param[in] now_us Current monotonic time.
 */
static void process_lan(diag_snapshot_t *snapshot, record_app_t *records, drink_timer_store_t *timer,
                        const diag_event_t *event, int64_t now_us)
{
    if (event->sent_us < 0 || event->sent_us > now_us ||
        now_us - event->sent_us >= DRINK_LAN_REQUEST_TIMEOUT_MS * INT64_C(1000)) {
        drink_lan_app_reply(event->sequence, ESP_ERR_TIMEOUT, NULL);
        return;
    }
    if (event->kind == DIAG_EVENT_LAN_HISTORY) {
        diag_history_page_t page;
        process_history(snapshot, records, timer, event, &page);
        drink_lan_app_reply(event->sequence, ESP_OK, &page);
        return;
    }
    if (snapshot->short_mode || snapshot->drink.phase == DRINK_FSM_REMINDING ||
        drink_clock_active(&snapshot->clock_sync)) {
        drink_lan_app_reply(event->sequence, ESP_ERR_INVALID_STATE, NULL);
        return;
    }
    int64_t received_ms = event->sent_us / 1000;
    drink_clock_sync_t proposed;
    drink_clock_open(&proposed, event->sequence | UINT32_C(0x80000000), received_ms);
    if (!drink_clock_propose(&proposed, event->lan_clock, received_ms)) {
        drink_lan_app_reply(event->sequence, ESP_ERR_INVALID_ARG, NULL);
        return;
    }
    snapshot->clock_sync = proposed;
    snapshot->clock_from_lan = true;
    drink_lan_app_reply(event->sequence, ESP_OK, NULL);
}
#endif

/**
 * @brief Collect a BLE proposal or end a window at its monotonic deadline.
 * @param[in,out] sync App-owned window state.
 * @param[in] now_ms Current monotonic time in milliseconds.
 * @param[in] interrupted True when a reminder or diagnostic interrupts the window.
 */
static void tick_clock(drink_clock_sync_t *sync, int64_t now_ms, bool interrupted)
{
    if (!drink_clock_active(sync)) return;
    if (now_ms >= sync->deadline_ms || interrupted) {
        close_clock(sync, interrupted ? DRINK_CLOCK_IDLE : DRINK_CLOCK_EXPIRED);
        return;
    }
    if (sync->phase != DRINK_CLOCK_WAITING) return;
    drink_datetime_t candidate;
    int64_t received_ms;
    drink_clock_ble_result_t result = drink_clock_ble_poll(&candidate, &received_ms);
    if (result == DRINK_BLE_FAILED) close_clock(sync, DRINK_CLOCK_RADIO_ERROR);
    if (result == DRINK_BLE_PROPOSAL && drink_clock_propose(sync, candidate, received_ms)) {
        ESP_LOGI(CLOCK_TAG, "calendar proposal waiting for local approval");
    }
}

/**
 * @brief Process an event and retain its acknowledgement in the current snapshot.
 * @param[in,out] fsm App-owned state machine.
 * @param[in,out] daily Holds the daily state while a diagnostic run is active.
 * @param[in,out] store App-owned settings store.
 * @param[in,out] records App-owned history and confirmation state.
 * @param[in,out] timer Timer store for daily confirmation checks and storage recovery.
 * @param[in,out] intake App-owned goal and serving configuration.
 * @param[in,out] snapshot Latest complete view of App state.
 * @param[in] event Received FIFO event.
 */
static void process_event(drink_fsm_t *fsm, drink_fsm_t *daily, drink_settings_store_t *store,
                          record_app_t *records, drink_timer_store_t *timer,
                          drink_intake_store_t *intake, diag_snapshot_t *snapshot, const diag_event_t *event)
{
    int64_t now_ms = esp_timer_get_time() / 1000;
    snapshot->result = DRINK_FSM_OK;
    bool blocked = !snapshot->short_mode && records->transaction.stage != DRINK_CONFIRM_IDLE;
    switch (event->kind) {
    case DIAG_EVENT_PING:
        break;
    case DIAG_EVENT_CONFIRM:
    case DIAG_EVENT_SNOOZE: {
        drink_fsm_event_t op = {
            .type = event->kind == DIAG_EVENT_CONFIRM ? DRINK_FSM_CONFIRM : DRINK_FSM_SNOOZE,
            .round = event->round,
            .snooze_ms = snapshot->short_mode ? DIAG_SHORT_SNOOZE_MS : 0,
        };
        bool daily_confirm = event->kind == DIAG_EVENT_CONFIRM && !snapshot->short_mode && !event->short_mode;
        if (event->short_mode != snapshot->short_mode || blocked) {
            snapshot->result = DRINK_FSM_IGNORED;
        } else if (daily_confirm) {
            snapshot->result = prepare_confirm(records, snapshot, fsm, timer,
                                               drink_intake_confirmation_amount(intake), event);
        } else {
            snapshot->result = drink_fsm_handle(fsm, now_ms, &op);
        }
        if (event->kind == DIAG_EVENT_CONFIRM) {
            bool replay_of_waiting_request = records->local_confirm && records->confirm_sequence == event->sequence;
            if (!replay_of_waiting_request && (!daily_confirm || snapshot->result != DRINK_FSM_OK)) {
                acknowledge_confirm(snapshot, event->sequence, snapshot->result);
            }
        }
        break;
    }
    case DIAG_EVENT_SAVE_SETTINGS: {
        uint8_t old_minutes = store->active.interval_minutes;
        snapshot->save_result = snapshot->short_mode || event->short_mode ? DRINK_SETTINGS_TEST_MODE :
                                blocked ? DRINK_SETTINGS_WRITE_UNAVAILABLE :
                                drink_settings_save(store, event->settings);
        snapshot->has_save_result = true;
        snapshot->save_sequence = event->sequence;
        snapshot->settings = store->active;
        if (!snapshot->short_mode && old_minutes != store->active.interval_minutes) {
            drink_fsm_event_t op = { .type = DRINK_FSM_SET_INTERVAL, .interval_ms = interval_ms(store->active) };
            snapshot->result = drink_fsm_handle(fsm, esp_timer_get_time() / 1000, &op);
        }
        break;
    }
    case DIAG_EVENT_SAVE_INTAKE: {
        bool diagnostic = snapshot->short_mode || event->short_mode;
        if (!diagnostic && !blocked && event->intake.goal_ml && event->intake.goal_ml != intake->active.goal_ml) {
            int64_t sample_us = read_calendar(&snapshot->clock);
            observe_calendar(records, &snapshot->clock, sample_us / 1000);
        }
        snapshot->intake_save_result = blocked && !diagnostic ? DRINK_INTAKE_WRITE_UNAVAILABLE :
                                       drink_intake_save(intake, event->intake, &snapshot->clock, diagnostic);
        snapshot->intake_save_sequence = event->sequence;
        snapshot->intake = intake->active;
        snapshot->intake_load_result = intake->load_result;
        break;
    }
    case DIAG_EVENT_HISTORY_READ:
    case DIAG_EVENT_HISTORY_CORRECT:
        process_history(snapshot, records, timer, event, &snapshot->history);
        break;
    case DIAG_EVENT_POWER_SIMULATION:
        switch (event->power_simulation_mv) {
        case 0:
        case 4000:
        case 3200:
        case 3000:
        case 2800:
            snapshot->power_simulation_mv = event->power_simulation_mv;
            break;
        default:
            snapshot->result = DRINK_FSM_INVALID;
            ESP_LOGW(POWER_TAG, "rejected simulation input_mv=%u", (unsigned)event->power_simulation_mv);
            break;
        }
        break;
    case DIAG_EVENT_SHORT_MODE:
        if (blocked) {
            snapshot->result = DRINK_FSM_IGNORED;
            break;
        }
        if (snapshot->short_mode != event->short_mode) {
            if (event->short_mode) {
                *daily = *fsm;
                snapshot->result = drink_fsm_init(fsm, now_ms, DIAG_SHORT_INTERVAL_MS);
            } else {
                *fsm = *daily;
                snapshot->result = drink_fsm_advance(fsm, now_ms);
            }
            if (snapshot->result == DRINK_FSM_OK) {
                snapshot->short_mode = event->short_mode;
                snapshot->history = (diag_history_page_t){ .status = DIAG_HISTORY_DIAGNOSTIC };
                ESP_LOGI(TAG, "short test=%d", snapshot->short_mode);
            }
        }
        break;
    default:
        return;
    }
    snapshot->processed++;
    snapshot->last_kind = event->kind;
    snapshot->last_sequence = event->sequence;
    snapshot->sent_us = event->sent_us;
    snapshot->processed_us = esp_timer_get_time();
}

/**
 * @brief Sample the battery terminal and log changes or a periodic ADC diagnostic.
 * @param[in,out] monitor App-owned voltage monitor.
 * @param[in] previous Previous real voltage view.
 * @param[in] now_us Monotonic time in microseconds.
 * @param[in] seconds Elapsed uptime in seconds.
 * @param[in,out] next_log Next periodic log time in uptime seconds.
 * @return Filtered real voltage view for protection.
 */
static drink_power_view_t sample_power(drink_power_monitor_t *monitor, drink_power_view_t previous,
                                       int64_t now_us, uint32_t seconds, uint32_t *next_log)
{
    drink_power_measurement_t reading = drink_power_board_measure();
    int64_t elapsed_us = esp_timer_get_time() - now_us;
    drink_power_view_t next = drink_power_observe(monitor, &drink_power_limits, reading.sample, now_us / 1000);
    if (seconds >= *next_log || next.quality != previous.quality ||
        next.level != previous.level || next.source != previous.source) {
        ESP_LOGI(POWER_TAG, "raw=%d adc_mv=%d terminal_mv=%u avg_mv=%u quality=%d level=%d "
                 "source=%d error=%s read_us=%lld", reading.raw, reading.adc_mv,
                 (unsigned)reading.sample.terminal_mv, (unsigned)next.terminal_mv, next.quality,
                 next.level, next.source, esp_err_to_name(reading.error), (long long)elapsed_us);
        *next_log = seconds + POWER_LOG_SECONDS;
    }
    return next;
}

/**
 * @brief Handle an explicit request between App-owned storage operations.
 * @param[in] snapshot Current App view including the daily timer.
 * @param[in,out] timer App-owned checkpoint store.
 * @param[in] records Confirmation transaction and history state.
 * @param[in] sent_us Monotonic time when UI queued the power key request.
 * @return The reason the request returned instead of removing power.
 */
static diag_shutdown_result_t request_shutdown(const diag_snapshot_t *snapshot, drink_timer_store_t *timer,
                                               const record_app_t *records, int64_t sent_us)
{
    if (!drink_power_board_shutdown_enabled()) return DIAG_SHUTDOWN_DISABLED;
    int64_t expires_us = sent_us + DRINK_POWER_REQUEST_MS * INT64_C(1000);
    int64_t now_us = esp_timer_get_time();
    if (now_us < sent_us || now_us > expires_us) return DIAG_SHUTDOWN_STALE;
    if (snapshot->short_mode || drink_clock_active(&snapshot->clock_sync) ||
        records->transaction.stage != DRINK_CONFIRM_IDLE) return DIAG_SHUTDOWN_BUSY;
    if (records->transaction.history == NULL || records->transaction.boot == 0 ||
        !drink_timer_save(timer, snapshot->settings.interval_minutes, &snapshot->drink)) {
        return DIAG_SHUTDOWN_STORAGE_ERROR;
    }
    if (esp_timer_get_time() > expires_us) return DIAG_SHUTDOWN_STALE;
    ESP_LOGI(POWER_TAG, "timer durable, releasing battery latch");
    if (!drink_power_board_release()) return DIAG_SHUTDOWN_RELEASE_ERROR;
    // Battery-only power should drop here. USB may keep the MCU running.
    vTaskDelay(pdMS_TO_TICKS(SHUTDOWN_TRIAL_MS));
    drink_power_board_restore();
    return DIAG_SHUTDOWN_STILL_POWERED;
}

/**
 * @brief Save the daily timer before a qualified cutoff.
 * @param[in] snapshot Current App view including the daily timer.
 * @param[in,out] timer App-owned checkpoint store.
 * @param[in] records Confirmation transaction and history state.
 * @return DIAG_SHUTDOWN_NONE if the checkpoint is durable, otherwise the blocker.
 */
static diag_shutdown_result_t checkpoint_cutoff(const diag_snapshot_t *snapshot, drink_timer_store_t *timer,
                                                const record_app_t *records)
{
    if (drink_clock_active(&snapshot->clock_sync) || records->transaction.stage != DRINK_CONFIRM_IDLE) {
        return DIAG_SHUTDOWN_BUSY;
    }
    if (records->transaction.history == NULL || records->transaction.boot == 0 ||
        !drink_timer_save(timer, snapshot->settings.interval_minutes, &snapshot->drink)) {
        return DIAG_SHUTDOWN_STORAGE_ERROR;
    }
    return DIAG_SHUTDOWN_NONE;
}

/**
 * @brief Release the battery latch after a qualified real ADC reading and durable checkpoint.
 * @param[in] real_power Filtered real ADC view that qualified for cutoff.
 * @return The reason the release returned instead of removing power.
 */
static diag_shutdown_result_t release_on_cutoff(drink_power_view_t real_power)
{
    ESP_LOGW(POWER_TAG, "cutoff avg_mv=%u, timer durable, releasing latch", (unsigned)real_power.terminal_mv);
    if (!drink_power_board_cut()) return DIAG_SHUTDOWN_RELEASE_ERROR;
    vTaskDelay(pdMS_TO_TICKS(SHUTDOWN_TRIAL_MS));
    drink_power_board_restore();
    return DIAG_SHUTDOWN_STILL_POWERED;
}

/**
 * @brief Process queued events and deadlines, and publish current snapshots.
 * @param[in] arg Unused task argument.
 * @note Runs continuously unless FSM initialization fails.
 */
void diag_app_task(void *arg)
{
    (void)arg;
    static record_app_t records;
    drink_confirmation_reopen(&records.transaction);
    records = (record_app_t){0};
    diag_snapshot_t snapshot = {0};
    drink_power_monitor_t power = {0};
    drink_power_monitor_t simulated_monitor = {0};
    drink_power_view_t real_power = {0};
    diag_shutdown_result_t simulation_result = DIAG_SHUTDOWN_NONE;
    uint32_t next_power_log = 0;
    bool cutoff_held = false;
    drink_power_adc_init();
    drink_settings_store_t store;
    drink_settings_load(&store);
    snapshot.settings = store.active;
    snapshot.settings_load_result = store.load_result;
    drink_intake_store_t intake;
    drink_intake_load(&intake);
    snapshot.intake = intake.active;
    snapshot.intake_load_result = intake.load_result;
    drink_timer_store_t timer_store = {0};
    drink_fsm_checkpoint_t checkpoint;
    bool has_checkpoint = false;
    if (store.load_result != DRINK_SETTINGS_DEFAULT_UNAVAILABLE &&
        store.load_result != DRINK_SETTINGS_DEFAULT_VERSION) {
        has_checkpoint = drink_timer_load(&timer_store, store.active.interval_minutes, &checkpoint);
    }
    drink_fsm_t fsm;
    drink_fsm_t daily = {0};
    int64_t start = esp_timer_get_time();
    int64_t configured_interval = interval_ms(store.active);
    bool resumed = has_checkpoint &&
                   drink_fsm_resume(&fsm, start / 1000, configured_interval, checkpoint) == DRINK_FSM_OK;
    drink_fsm_result_t initialized = resumed ? DRINK_FSM_OK :
                                     drink_fsm_init(&fsm, start / 1000, configured_interval);
    if (initialized != DRINK_FSM_OK) {
        ESP_LOGE(TAG, "FSM initialization failed");
        vTaskDelete(NULL);
        return;
    }
    int64_t next_tick = start + 1000000;
    int64_t next_power = start + DRINK_POWER_SAMPLE_MS * INT64_C(1000);
    int64_t next_checkpoint = start + TIMER_CHECKPOINT_US;
    drink_fsm_snapshot(&fsm, &snapshot.drink);
    int64_t sample_us = read_calendar(&snapshot.clock);
    observe_calendar(&records, &snapshot.clock, sample_us / 1000);
    service_records(&records, &snapshot, &timer_store, &fsm, esp_timer_get_time());
    real_power = sample_power(&power, real_power, esp_timer_get_time(), snapshot.seconds, &next_power_log);
    snapshot.power = real_power;
    update_history(&snapshot, &records, &intake);
    ESP_LOGI(TAG, "start load=%d minutes=%u style=%d resumed=%d phase=%d deadline_ms=%lld",
             store.load_result, (unsigned)store.active.interval_minutes, store.active.style, resumed,
             snapshot.drink.phase, (long long)snapshot.drink.next_reminder_ms);
    snapshot.app_stack_free = uxTaskGetStackHighWaterMark(NULL);
    xQueueOverwrite(diag_latest, &snapshot);
#ifdef CONFIG_GUDU_WIFI_LAN
    if (store.load_result != DRINK_SETTINGS_DEFAULT_UNAVAILABLE) drink_lan_app_start();
#endif
    for (;;) {
        int64_t now = esp_timer_get_time();
        int64_t deadline_ms;
        int64_t wake = next_tick;
        if (next_power < wake) wake = next_power;
        if (!snapshot.short_mode && (records.transaction.stage != DRINK_CONFIRM_IDLE ||
            records.transaction.history == NULL || records.transaction.boot == 0) && records.service_us < wake) {
            wake = records.service_us;
        }
        if (drink_fsm_next_deadline(&fsm, &deadline_ms) && deadline_ms * 1000 < wake)
            wake = deadline_ms * 1000;
        if (drink_clock_active(&snapshot.clock_sync)) {
            int64_t clock_wake = snapshot.clock_sync.deadline_ms * 1000;
            if (snapshot.clock_sync.phase == DRINK_CLOCK_WAITING && now + 100000 < clock_wake) {
                clock_wake = now + 100000;
            }
            if (clock_wake < wake) wake = clock_wake;
        }
        int64_t remaining = wake - now;
        TickType_t wait = remaining > 0 ? (TickType_t)((remaining + portTICK_PERIOD_MS * 1000 - 1) / (portTICK_PERIOD_MS * 1000)) : 0;
        diag_event_t event;
        bool received = xQueueReceive(diag_events, &event, wait) == pdTRUE;
        bool clock_event = received && event.kind >= DIAG_EVENT_CLOCK_OPEN &&
                           event.kind <= DIAG_EVENT_CLOCK_CONFIRM;
        bool shutdown_event = received && event.kind == DIAG_EVENT_SHUTDOWN;
        bool lan_event = received && (event.kind == DIAG_EVENT_LAN_CLOCK || event.kind == DIAG_EVENT_LAN_HISTORY);
        bool app_event = received && !clock_event && !shutdown_event && !lan_event;
        uint16_t previous_simulation_mv = snapshot.power_simulation_mv;
        if (app_event) process_event(&fsm, &daily, &store, &records, &timer_store, &intake, &snapshot, &event);
        if (snapshot.power_simulation_mv != previous_simulation_mv) {
            if (snapshot.power_simulation_mv == 0) {
                simulated_monitor = (drink_power_monitor_t){0};
                simulation_result = DIAG_SHUTDOWN_NONE;
                snapshot.power = real_power;
                ESP_LOGI(POWER_TAG, "simulation off, showing real ADC");
            } else {
                if (previous_simulation_mv == 0) {
                    snapshot.power = (drink_power_view_t){ .quality = DRINK_POWER_WAITING };
                }
                ESP_LOGI(POWER_TAG, "simulation input_mv=%u, real ADC protection active",
                         (unsigned)snapshot.power_simulation_mv);
            }
        }
        now = esp_timer_get_time();
        bool finalized = service_records(&records, &snapshot, &timer_store, &fsm, now);
        now = esp_timer_get_time();
        drink_fsm_advance(&fsm, now / 1000);
        drink_fsm_snapshot_t previous = snapshot.drink;
        drink_fsm_snapshot(&fsm, &snapshot.drink);
        bool clock_interrupted = snapshot.short_mode || snapshot.drink.phase == DRINK_FSM_REMINDING;
        tick_clock(&snapshot.clock_sync, now / 1000, clock_interrupted);
        if (clock_event) {
            if (!clock_interrupted) process_clock(&snapshot, &event, now / 1000);
            observe_calendar(&records, &snapshot.clock, esp_timer_get_time() / 1000);
            snapshot.clock_sequence = event.sequence;
        }
#ifdef CONFIG_GUDU_WIFI_LAN
        if (lan_event) process_lan(&snapshot, &records, &timer_store, &event, now);
#endif
        now = esp_timer_get_time();
        bool simulated_checkpoint_saved = false;
        if (now >= next_power) {
            real_power = sample_power(&power, real_power, now, snapshot.seconds, &next_power_log);
            next_power = now + DRINK_POWER_SAMPLE_MS * INT64_C(1000);
            if (snapshot.power_simulation_mv != 0) {
                drink_power_sample_t input = {
                    .quality = DRINK_POWER_VALID,
                    .source = DRINK_POWER_SOURCE_UNKNOWN,
                    .terminal_mv = snapshot.power_simulation_mv,
                };
                drink_power_view_t simulated = drink_power_observe(&simulated_monitor, &drink_power_limits,
                                                                   input, now / 1000);
                if (simulated.quality != snapshot.power.quality || simulated.level != snapshot.power.level) {
                    ESP_LOGI(POWER_TAG, "simulation input_mv=%u avg_mv=%u quality=%d level=%d",
                             (unsigned)input.terminal_mv, (unsigned)simulated.terminal_mv,
                             simulated.quality, simulated.level);
                }
                snapshot.power = simulated;
                if (simulated.quality == DRINK_POWER_VALID && simulated.level != DRINK_POWER_CUTOFF) {
                    simulation_result = DIAG_SHUTDOWN_NONE;
                }
            } else {
                snapshot.power = real_power;
            }
            if (cutoff_held && real_power.quality == DRINK_POWER_VALID &&
                real_power.level != DRINK_POWER_CUTOFF) {
                cutoff_held = false;
            }
            if (drink_power_cutoff(real_power)) {
                if (!cutoff_held) {
                    snapshot.shutdown_result = checkpoint_cutoff(&snapshot, &timer_store, &records);
                    if (snapshot.shutdown_result == DIAG_SHUTDOWN_NONE) {
                        snapshot.shutdown_result = release_on_cutoff(real_power);
                    }
                    ESP_LOGW(POWER_TAG, "cutoff result=%d", snapshot.shutdown_result);
                    if (snapshot.shutdown_result == DIAG_SHUTDOWN_STILL_POWERED) cutoff_held = true;
                }
            } else if (snapshot.power_simulation_mv == drink_power_limits.cutoff.enter_mv &&
                       drink_power_cutoff(snapshot.power) && !shutdown_event &&
                       (simulation_result == DIAG_SHUTDOWN_NONE || simulation_result == DIAG_SHUTDOWN_BUSY)) {
                diag_shutdown_result_t result = snapshot.short_mode ? DIAG_SHUTDOWN_BUSY :
                                                checkpoint_cutoff(&snapshot, &timer_store, &records);
                if (result == DIAG_SHUTDOWN_NONE) {
                    ESP_LOGW(POWER_TAG, "simulated cutoff avg_mv=%u, timer durable, would release GPIO7, "
                             "staying powered", (unsigned)snapshot.power.terminal_mv);
                    result = DIAG_SHUTDOWN_STILL_POWERED;
                    simulated_checkpoint_saved = true;
                } else if (result != simulation_result) {
                    ESP_LOGW(POWER_TAG, "simulated cutoff checkpoint deferred or failed, result=%d", result);
                }
                simulation_result = result;
            }
        }
        if (now >= next_tick) {
            snapshot.seconds = (uint32_t)((now - start) / 1000000);
            next_tick = start + ((int64_t)snapshot.seconds + 1) * 1000000;
            sample_us = read_calendar(&snapshot.clock);
            observe_calendar(&records, &snapshot.clock, sample_us / 1000);
            if (!snapshot.short_mode && !received && !finalized) resolve_one(&records);
        }
        bool timer_changed = previous.phase != snapshot.drink.phase || previous.round != snapshot.drink.round ||
                             previous.interval_ms != snapshot.drink.interval_ms;
        if (previous.phase != DRINK_FSM_REMINDING && snapshot.drink.phase == DRINK_FSM_REMINDING &&
            snapshot.drink.bright && snapshot.drink.bright_start_ms == snapshot.drink.reminder_start_ms &&
            !shutdown_event && !drink_power_cutoff(real_power) && store.active.volume != DRINK_VOLUME_MUTED) {
            drink_voice_announce(store.active.volume);
        }
        if (finalized || simulated_checkpoint_saved) {
            next_checkpoint = esp_timer_get_time() + TIMER_CHECKPOINT_US;
        } else if (!shutdown_event && !snapshot.short_mode && records.transaction.stage == DRINK_CONFIRM_IDLE &&
                   (timer_changed || now >= next_checkpoint)) {
            drink_timer_save(&timer_store, store.active.interval_minutes, &snapshot.drink);
            next_checkpoint = esp_timer_get_time() + TIMER_CHECKPOINT_US;
        }
        if (shutdown_event) {
            snapshot.shutdown_result = request_shutdown(&snapshot, &timer_store, &records, event.sent_us);
            snapshot.shutdown_sequence = event.sequence;
            ESP_LOGI(POWER_TAG, "shutdown seq=%lu result=%d", (unsigned long)event.sequence,
                     snapshot.shutdown_result);

            // The request suppresses the usual checkpoint branch for this iteration.
            if (timer_changed && snapshot.shutdown_result != DIAG_SHUTDOWN_STILL_POWERED) {
                next_checkpoint = now;
            }
        }
        update_history(&snapshot, &records, &intake);
        if (app_event) {
            ESP_LOGI(TAG, "app seq=%lu kind=%d result=%d latency_us=%lld", (unsigned long)event.sequence,
                     event.kind, snapshot.result, (long long)(snapshot.processed_us - event.sent_us));
            if (event.kind == DIAG_EVENT_SAVE_SETTINGS) {
                ESP_LOGI(TAG, "save seq=%lu result=%d minutes=%u style=%d",
                         (unsigned long)snapshot.save_sequence, snapshot.save_result,
                         (unsigned)snapshot.settings.interval_minutes, snapshot.settings.style);
            } else if (event.kind == DIAG_EVENT_SAVE_INTAKE) {
                ESP_LOGI(TAG, "intake save seq=%lu result=%d", (unsigned long)snapshot.intake_save_sequence,
                         snapshot.intake_save_result);
            }
        }
        if (timer_changed) {
            ESP_LOGI(TAG, "timer phase=%d round=%llu drinks=%llu interval_ms=%lld start_ms=%lld deadline_ms=%lld",
                     snapshot.drink.phase, (unsigned long long)snapshot.drink.round,
                     (unsigned long long)snapshot.drink.confirmed_count, (long long)snapshot.drink.interval_ms,
                     (long long)snapshot.drink.round_start_ms, (long long)snapshot.drink.next_reminder_ms);
        }
        snapshot.app_stack_free = uxTaskGetStackHighWaterMark(NULL);
        xQueueOverwrite(diag_latest, &snapshot);
    }
}
