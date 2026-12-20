/** @file
 * @brief FreeRTOS event and snapshot queues and the diagnostic App task.
 */
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "diag_comm.h"
#include "drink_clock_ble.h"
#include "drink_rtc.h"
#include "drink_timer_store.h"

#define DIAG_SHORT_INTERVAL_MS INT64_C(10000)
#define TIMER_CHECKPOINT_US INT64_C(60000000)

static const char *TAG = "M2.5-app";
static const char *CLOCK_TAG = "M3.1-clock";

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
 */
static void read_calendar(drink_clock_reading_t *clock)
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
    clock->valid = result == ESP_OK;
    if (result != previous) {
        ESP_LOGI(CLOCK_TAG, "RTC read: %s", esp_err_to_name(result));
        previous = result;
    }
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
        drink_clock_ble_close();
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
 * @param[in,out] snapshot Latest complete view of App state.
 * @param[in] event Received FIFO event.
 */
static void process_event(drink_fsm_t *fsm, drink_fsm_t *daily, drink_settings_store_t *store,
                          diag_snapshot_t *snapshot, const diag_event_t *event)
{
    int64_t now_ms = esp_timer_get_time() / 1000;
    snapshot->result = DRINK_FSM_OK;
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
        snapshot->result = event->short_mode == snapshot->short_mode ?
                           drink_fsm_handle(fsm, now_ms, &op) : DRINK_FSM_IGNORED;
        if (event->kind == DIAG_EVENT_CONFIRM) {
            snapshot->has_confirm_result = true;
            snapshot->confirm_sequence = event->sequence;
            snapshot->confirm_result = snapshot->result;
        }
        break;
    }
    case DIAG_EVENT_SAVE_SETTINGS: {
        uint8_t old_minutes = store->active.interval_minutes;
        snapshot->save_result = snapshot->short_mode || event->short_mode ? DRINK_SETTINGS_TEST_MODE :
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
    case DIAG_EVENT_SHORT_MODE:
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
 * @brief Process queued events and deadlines, and publish current snapshots.
 * @param[in] arg Unused task argument.
 * @note Runs continuously unless FSM initialization fails.
 */
void diag_app_task(void *arg)
{
    (void)arg;
    diag_snapshot_t snapshot = {0};
    drink_settings_store_t store;
    drink_settings_load(&store);
    snapshot.settings = store.active;
    snapshot.settings_load_result = store.load_result;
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
    int64_t next_checkpoint = start + TIMER_CHECKPOINT_US;
    drink_fsm_snapshot(&fsm, &snapshot.drink);
    read_calendar(&snapshot.clock);
    ESP_LOGI(TAG, "start load=%d minutes=%u style=%d resumed=%d phase=%d deadline_ms=%lld",
             store.load_result, (unsigned)store.active.interval_minutes, store.active.style, resumed,
             snapshot.drink.phase, (long long)snapshot.drink.next_reminder_ms);
    snapshot.app_stack_free = uxTaskGetStackHighWaterMark(NULL);
    xQueueOverwrite(diag_latest, &snapshot);
    for (;;) {
        int64_t now = esp_timer_get_time();
        int64_t deadline_ms;
        int64_t wake = next_tick;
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
        bool clock_event = received && event.kind >= DIAG_EVENT_CLOCK_OPEN;
        if (received && !clock_event) process_event(&fsm, &daily, &store, &snapshot, &event);
        now = esp_timer_get_time();
        drink_fsm_advance(&fsm, now / 1000);
        drink_fsm_snapshot_t previous = snapshot.drink;
        drink_fsm_snapshot(&fsm, &snapshot.drink);
        bool clock_interrupted = snapshot.short_mode || snapshot.drink.phase == DRINK_FSM_REMINDING;
        tick_clock(&snapshot.clock_sync, now / 1000, clock_interrupted);
        if (clock_event) {
            if (!clock_interrupted) process_clock(&snapshot, &event, now / 1000);
            snapshot.clock_sequence = event.sequence;
        }
        now = esp_timer_get_time();
        if (now >= next_tick) {
            snapshot.seconds = (uint32_t)((now - start) / 1000000);
            next_tick = start + ((int64_t)snapshot.seconds + 1) * 1000000;
            read_calendar(&snapshot.clock);
        }
        bool timer_changed = previous.phase != snapshot.drink.phase || previous.round != snapshot.drink.round ||
                             previous.interval_ms != snapshot.drink.interval_ms;
        if (!snapshot.short_mode && (timer_changed || now >= next_checkpoint)) {
            drink_timer_save(&timer_store, store.active.interval_minutes, &snapshot.drink);
            next_checkpoint = esp_timer_get_time() + TIMER_CHECKPOINT_US;
        }
        if (received && !clock_event) {
            ESP_LOGI(TAG, "app seq=%lu kind=%d result=%d latency_us=%lld", (unsigned long)event.sequence,
                     event.kind, snapshot.result, (long long)(snapshot.processed_us - event.sent_us));
            if (event.kind == DIAG_EVENT_SAVE_SETTINGS) {
                ESP_LOGI(TAG, "save seq=%lu result=%d minutes=%u style=%d",
                         (unsigned long)snapshot.save_sequence, snapshot.save_result,
                         (unsigned)snapshot.settings.interval_minutes, snapshot.settings.style);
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
