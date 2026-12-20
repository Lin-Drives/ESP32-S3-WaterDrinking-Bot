/** @file
 * @brief Daily goal, default serving, and projection of trusted history totals.
 */
#pragma once

#include "drink_history.h"

#ifdef __cplusplus
extern "C" {
#endif

#define DRINK_GOAL_STEP_ML 100
#define DRINK_GOAL_MAX_ML 10000
#define DRINK_AMOUNT_STEP_ML 25
#define DRINK_AMOUNT_MAX_ML 2000

typedef struct {
    uint16_t goal_ml;
    uint16_t amount_ml;
} drink_intake_settings_t;

typedef enum {
    DRINK_INTAKE_LOADED,
    DRINK_INTAKE_MISSING,
    DRINK_INTAKE_INVALID_RECORD,
    DRINK_INTAKE_NEWER_VERSION,
    DRINK_INTAKE_READ_FAILED,
} drink_intake_load_result_t;

typedef enum {
    DRINK_INTAKE_SAVED,
    DRINK_INTAKE_UNCHANGED,
    DRINK_INTAKE_INVALID,
    DRINK_INTAKE_WRITE_UNAVAILABLE,
    DRINK_INTAKE_WRITE_FAILED,
    DRINK_INTAKE_TEST_MODE,
} drink_intake_save_result_t;

/* App-owned configuration. Each zero setting independently disables that feature. */
typedef struct {
    drink_intake_settings_t active;
    uint16_t goal_start_day;
    drink_intake_load_result_t load_result;
    bool retry_write;
} drink_intake_store_t;

typedef enum {
    DRINK_INTAKE_TODAY_UNAVAILABLE,
    DRINK_INTAKE_TODAY_UNDATED,
    DRINK_INTAKE_TODAY_READY,
    DRINK_INTAKE_TODAY_DIAGNOSTIC,
} drink_intake_today_status_t;

typedef struct {
    uint64_t total_ml;
    uint32_t count;
    uint32_t measured_count;
    uint16_t goal_ml;
    uint8_t bar_percent;
    drink_intake_today_status_t status;
} drink_intake_today_t;

/**
 * @brief Load the independent intake record, with both settings disabled on fallback.
 * @param[out] store Active settings and read outcome.
 * @note Initialize shared NVS before calling. This function never erases the partition.
 */
void drink_intake_load(drink_intake_store_t *store);

/**
 * @brief Save both settings as one record before publishing them to future requests.
 * @param[in,out] store App-owned state initialized by drink_intake_load().
 * @param[in] proposed Goal and serving in mL, each independently zero or on its supported step.
 * @param[in] clock Fresh trusted reading if available when changing the goal.
 * @param[in] diagnostic True if this request or the current App mode is diagnostic.
 * @return Save outcome. Failures leave active settings unchanged for the current boot.
 */
drink_intake_save_result_t drink_intake_save(drink_intake_store_t *store, drink_intake_settings_t proposed,
                                             const drink_clock_reading_t *clock, bool diagnostic);

/**
 * @brief Get the serving amount for a newly accepted daily confirmation.
 * @param[in] store Active App-owned settings.
 * @return Amount to capture in drink_history_event_t.amount_ml, or zero for unknown.
 * @note Capture once before serializing the intent. Recovery uses the serialized event unchanged.
 *       The confirmation owner must exclude diagnostic confirmations before creating an event.
 */
uint16_t drink_intake_confirmation_amount(const drink_intake_store_t *store);

/**
 * @brief Project a trusted day's aggregates and current goal without altering history.
 * @param[in] store Active App-owned settings.
 * @param[in] history Authoritative recovered history, or NULL when unavailable.
 * @param[in] clock Latest trusted calendar reading, or NULL while awaiting clock setup.
 * @param[in] diagnostic True to suppress daily data during an isolated diagnostic.
 * @return Display snapshot with numeric fields valid only for DRINK_INTAKE_TODAY_READY.
 * @note Unassigned history is excluded. The bar caps at 100; total_ml preserves the actual sum.
 */
drink_intake_today_t drink_intake_today(const drink_intake_store_t *store, const drink_history_t *history,
                                       const drink_clock_reading_t *clock, bool diagnostic);

#ifdef __cplusplus
}
#endif
