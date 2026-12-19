/** @file
 * @brief FreeRTOS event and snapshot queues and the diagnostic App task.
 */
#include "diag_comm.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/task.h"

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
 * @brief Process queued events and deadlines, and publish current snapshots.
 * @param[in] arg Unused task argument.
 * @note Runs continuously unless FSM initialization fails.
 */
void diag_app_task(void *arg)
{
    (void)arg;
    diag_snapshot_t snapshot = {0};
    drink_fsm_t fsm;
    int64_t start = esp_timer_get_time();
    // Ten seconds is a diagnostic interval, never a saved user setting.
    drink_fsm_result_t initialized = drink_fsm_init(&fsm, start / 1000, 10000);
    if (initialized != DRINK_FSM_OK) {
        ESP_LOGE("M2.2", "FSM initialization failed");
        vTaskDelete(NULL);
        return;
    }
    int64_t next_tick = start + 1000000;
    drink_fsm_snapshot(&fsm, &snapshot.drink);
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
        now = esp_timer_get_time();
        if (received) {
            snapshot.processed++;
            snapshot.last_kind = event.kind;
            snapshot.last_sequence = event.sequence;
            snapshot.sent_us = event.sent_us;
            snapshot.processed_us = now;
            if (event.kind != DIAG_EVENT_PING) {
                drink_fsm_event_t op = { .type = event.kind == DIAG_EVENT_CONFIRM ? DRINK_FSM_CONFIRM : DRINK_FSM_SNOOZE,
                                         .round = event.round };
                snapshot.result = drink_fsm_handle(&fsm, now / 1000, &op);
                if (event.kind == DIAG_EVENT_CONFIRM) {
                    snapshot.has_confirm_result = true;
                    snapshot.confirm_sequence = event.sequence;
                    snapshot.confirm_result = snapshot.result;
                }
            } else {
                drink_fsm_advance(&fsm, now / 1000);
            }
            ESP_LOGI("M2.2", "app seq=%lu kind=%d result=%d latency_us=%lld", (unsigned long)event.sequence,
                     event.kind, snapshot.result, (long long)(now - event.sent_us));
        } else {
            drink_fsm_advance(&fsm, now / 1000);
        }
        if (now >= next_tick) {
            snapshot.seconds = (uint32_t)((now - start) / 1000000);
            next_tick = start + ((int64_t)snapshot.seconds + 1) * 1000000;
        }
        drink_fsm_snapshot(&fsm, &snapshot.drink);
        snapshot.app_stack_free = uxTaskGetStackHighWaterMark(NULL);
        xQueueOverwrite(diag_latest, &snapshot);
    }
}
