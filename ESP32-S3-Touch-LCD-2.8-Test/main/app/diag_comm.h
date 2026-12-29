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
#include "drink_power.h"
#include "drink_settings.h"

#ifdef __cplusplus
extern "C" {
#endif

#define DIAG_SHORT_SNOOZE_SECONDS 15
#define DIAG_SHORT_SNOOZE_MS (DIAG_SHORT_SNOOZE_SECONDS * INT64_C(1000))
#define DIAG_HISTORY_ROWS 3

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
    DIAG_EVENT_HISTORY_READ,
    DIAG_EVENT_HISTORY_CORRECT,
    DIAG_EVENT_SHUTDOWN,
    DIAG_EVENT_POWER_SIMULATION,
    DIAG_EVENT_LAN_HISTORY,
    DIAG_EVENT_LAN_CLOCK,
} diag_event_kind_t;

typedef struct {
    drink_history_id_t id; /* Used only for correction. */
    drink_local_date_t date; /* Zero for a query of today. */
    uint16_t amount_ml;
    uint16_t original_ml;
    uint8_t first;
    int8_t day_step; /* Positive toward older dates. */
} diag_history_request_t;

typedef struct {
    diag_event_kind_t kind;
    uint64_t round;
    uint32_t sequence;
    int64_t sent_us;
    bool short_mode;
    union {
        drink_settings_t settings;
        uint32_t clock_request;
        drink_intake_settings_t intake;
        diag_history_request_t history;
        uint16_t power_simulation_mv; /* 0 for ADC, or 4000, 3200, 3000 or 2800 mV. */
        drink_datetime_t lan_clock;
    };
} diag_event_t;

typedef enum {
    DIAG_HISTORY_READY,
    DIAG_HISTORY_UNDATED,
    DIAG_HISTORY_UNAVAILABLE,
    DIAG_HISTORY_OUTSIDE_WINDOW,
    DIAG_HISTORY_EXPIRED,
    DIAG_HISTORY_DIAGNOSTIC,
} diag_history_status_t;

typedef enum {
    DIAG_HISTORY_EDIT_NONE,
    DIAG_HISTORY_EDIT_SAVED,
    DIAG_HISTORY_EDIT_STALE,
    DIAG_HISTORY_EDIT_FAILED,
    DIAG_HISTORY_EDIT_UNVERIFIED,
} diag_history_edit_t;

typedef struct {
    drink_history_id_t id;
    uint16_t amount_ml;
    uint8_t hour;
    uint8_t minute;
    bool inferred;
} diag_history_row_t;

typedef struct {
    drink_history_day_t day;
    diag_history_row_t rows[DIAG_HISTORY_ROWS];
    uint32_t sequence;
    drink_local_date_t date;
    drink_local_date_t today;
    uint8_t day_index;
    uint8_t days;
    uint8_t first;
    uint8_t row_count;
    diag_history_status_t status;
    diag_history_edit_t edit;
} diag_history_page_t;

typedef enum {
    DIAG_RECORD_IDLE,
    DIAG_RECORD_WAITING,
    DIAG_RECORD_RECOVERING,
    DIAG_RECORD_FAILED,
    DIAG_RECORD_FULL,
    DIAG_RECORD_EXPIRED,
    DIAG_RECORD_UNAVAILABLE,
} diag_record_status_t;

typedef enum {
    DIAG_SHUTDOWN_NONE,
    DIAG_SHUTDOWN_DISABLED,
    DIAG_SHUTDOWN_BUSY,
    DIAG_SHUTDOWN_STALE,
    DIAG_SHUTDOWN_STORAGE_ERROR,
    DIAG_SHUTDOWN_RELEASE_ERROR,
    DIAG_SHUTDOWN_STILL_POWERED,
} diag_shutdown_result_t;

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
    bool clock_from_lan;
    uint32_t clock_sequence;
    drink_intake_settings_t intake;
    drink_intake_load_result_t intake_load_result;
    uint32_t intake_save_sequence;
    drink_intake_save_result_t intake_save_result;
    drink_intake_today_t today;
    diag_history_page_t history;
    drink_power_view_t power;
    uint16_t power_simulation_mv; /* Active simulated input, or 0 for ADC. */
    uint32_t shutdown_sequence;
    diag_shutdown_result_t shutdown_result;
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
