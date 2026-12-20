/** @file
 * @brief Types and interfaces for diagnostic inter-task communication.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"

#include "drink_clock.h"
#include "drink_fsm.h"
#include "drink_intake.h"
#include "drink_settings.h"

#ifdef __cplusplus
extern "C" {
#endif

#define DIAG_SHORT_SNOOZE_SECONDS 15
#define DIAG_SHORT_SNOOZE_MS (DIAG_SHORT_SNOOZE_SECONDS * INT64_C(1000))

typedef enum {
    DIAG_EVENT_PING,
    DIAG_EVENT_CONFIRM,
    DIAG_EVENT_SNOOZE,
    DIAG_EVENT_SAVE_SETTINGS,
    DIAG_EVENT_SHORT_MODE,
    DIAG_EVENT_CLOCK_OPEN,
    DIAG_EVENT_CLOCK_CANCEL,
    DIAG_EVENT_CLOCK_CONFIRM,
    DIAG_EVENT_SAVE_INTAKE,
} diag_event_kind_t;

typedef struct {
    diag_event_kind_t kind;
    uint64_t round;
    uint32_t sequence;
    int64_t sent_us;
    drink_settings_t settings;
    bool short_mode;
    uint32_t clock_request;
    drink_intake_settings_t intake;
} diag_event_t;

typedef enum {
    DIAG_RECORD_IDLE,
    DIAG_RECORD_WAITING,
    DIAG_RECORD_RECOVERING,
    DIAG_RECORD_FAILED,
    DIAG_RECORD_FULL,
    DIAG_RECORD_EXPIRED,
    DIAG_RECORD_UNAVAILABLE,
} diag_record_status_t;

typedef struct {
    uint32_t processed;
    uint32_t last_sequence;
    uint32_t seconds;
    unsigned app_stack_free;
    int64_t sent_us;
    int64_t processed_us;
    drink_fsm_snapshot_t drink;
    drink_fsm_result_t result;
    diag_event_kind_t last_kind;
    bool has_confirm_result;
    uint32_t confirm_sequence;
    drink_fsm_result_t confirm_result;
    diag_record_status_t record_status;
    bool today_available;
    uint32_t today_count;
    unsigned pending_count;
    drink_settings_t settings;
    drink_settings_load_result_t settings_load_result;
    bool short_mode;
    bool has_save_result;
    uint32_t save_sequence;
    drink_settings_save_result_t save_result;
    drink_clock_reading_t clock;
    drink_clock_sync_t clock_sync;
    uint32_t clock_sequence;
    drink_intake_settings_t intake;
    drink_intake_load_result_t intake_load_result;
    uint32_t intake_save_sequence;
    drink_intake_save_result_t intake_save_result;
    drink_intake_today_t today;
} diag_snapshot_t;

extern QueueHandle_t diag_events;
extern QueueHandle_t diag_latest;

/**
 * @brief Create the event and latest-snapshot queues.
 * @return True if both queues were created; false if allocation failed.
 */
bool diag_comm_init(void);

/**
 * @brief Process queued events and deadlines, and publish current snapshots.
 * @param[in] arg Unused task argument.
 * @note Runs continuously unless FSM initialization fails.
 */
void diag_app_task(void *arg);

#ifdef __cplusplus
}
#endif
