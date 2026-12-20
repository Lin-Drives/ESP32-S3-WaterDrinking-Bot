/** @file
 * @brief Replayable transaction linking one drink event to its next timer checkpoint.
 */
#pragma once

#include "drink_history_nvs.h"
#include "drink_timer_store.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    DRINK_CONFIRM_READ_INTENT,
    DRINK_CONFIRM_IDLE,
    DRINK_CONFIRM_WRITE_INTENT,
    DRINK_CONFIRM_CHECK_INTENT,
    DRINK_CONFIRM_APPEND,
    DRINK_CONFIRM_TIMER,
    DRINK_CONFIRM_CLEAR,
} drink_confirm_stage_t;

/* Zero-initialize once at App startup. All operations belong to that App task. */
typedef struct {
    drink_history_nvs_t nvs;
    drink_history_t *history;
    drink_history_event_t event;
    uint64_t boot;
    drink_confirm_stage_t stage;
    uint8_t minutes;
} drink_confirmation_t;

/**
 * @brief Open or reopen history, replay an intent, or advance one transaction stage.
 * @param[in,out] confirmation App-owned transaction.
 * @param[in,out] timer Loaded legacy-compatible checkpoint store.
 * @param[in] minutes Active settings interval, required to match an existing intent.
 * @return Success, NOT_FOUND for an intent write proven absent, or an explicit storage failure.
 * @note An intent remains outstanding until the stage returns to IDLE. Call again while
 *       a stage is outstanding, or while idle with no opened history and allocated boot.
 */
drink_history_result_t drink_confirmation_step(drink_confirmation_t *confirmation,
                                               drink_timer_store_t *timer, uint8_t minutes);

/**
 * @brief Allocate and validate an event in RAM before scheduling its durable intent.
 * @param[in,out] confirmation Idle transaction with history and a boot ID.
 * @param[in] timer Loaded checkpoint store.
 * @param[in] minutes Active settings interval.
 * @param[in] monotonic_ms Time the App accepted the confirmation.
 * @param[in] reading Calendar sampled at acceptance.
 * @param[in] source Reminder or early confirmation.
 * @param[in] amount_ml Serving captured at acceptance, or zero for unknown.
 * @return Success or a rejection without an outstanding intent.
 */
drink_history_result_t drink_confirmation_prepare(drink_confirmation_t *confirmation,
                                                  const drink_timer_store_t *timer, uint8_t minutes,
                                                  int64_t monotonic_ms, const drink_clock_reading_t *reading,
                                                  drink_history_source_t source, uint16_t amount_ml);

/**
 * @brief Release the cached history without losing the current epoch or intent.
 * @param[in,out] confirmation App-owned transaction to reopen on its next step.
 */
void drink_confirmation_reopen(drink_confirmation_t *confirmation);

#ifdef __cplusplus
}
#endif
