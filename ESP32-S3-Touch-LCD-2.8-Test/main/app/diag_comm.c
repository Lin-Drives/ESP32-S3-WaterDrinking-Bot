/** @file
 * @brief FreeRTOS event and snapshot queues and the diagnostic App task.
 */
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "diag_comm.h"
#include "drink_timer_store.h"

#define DIAG_SHORT_INTERVAL_MS INT64_C(10000)
#define TIMER_CHECKPOINT_US INT64_C(60000000)

static const char *TAG = "M2.5-app";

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
        int64_t remaining = wake - now;
        TickType_t wait = remaining > 0 ? (TickType_t)((remaining + portTICK_PERIOD_MS * 1000 - 1) / (portTICK_PERIOD_MS * 1000)) : 0;
        diag_event_t event;
        bool received = xQueueReceive(diag_events, &event, wait) == pdTRUE;
        if (received) process_event(&fsm, &daily, &store, &snapshot, &event);
        now = esp_timer_get_time();
        drink_fsm_advance(&fsm, now / 1000);
        if (now >= next_tick) {
            snapshot.seconds = (uint32_t)((now - start) / 1000000);
            next_tick = start + ((int64_t)snapshot.seconds + 1) * 1000000;
        }
        drink_fsm_snapshot_t previous = snapshot.drink;
        drink_fsm_snapshot(&fsm, &snapshot.drink);
        bool timer_changed = previous.phase != snapshot.drink.phase || previous.round != snapshot.drink.round ||
                             previous.interval_ms != snapshot.drink.interval_ms;
        if (!snapshot.short_mode && (timer_changed || now >= next_checkpoint)) {
            drink_timer_save(&timer_store, store.active.interval_minutes, &snapshot.drink);
            next_checkpoint = esp_timer_get_time() + TIMER_CHECKPOINT_US;
        }
        if (received) {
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
