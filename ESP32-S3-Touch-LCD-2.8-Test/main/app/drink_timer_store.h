/** @file
 * @brief App-owned NVS storage for reminder timing across power loss.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "drink_fsm.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint64_t last_saved;
    bool writable;
} drink_timer_store_t;

/**
 * @brief Load the last timer checkpoint for the active reminder interval.
 * @param[out] store Receives the state needed for later checkpoint writes.
 * @param[in] minutes Active user interval in minutes.
 * @param[out] checkpoint Receives the saved timing on success.
 * @return True if a compatible checkpoint is available.
 * @note Call after the settings module has initialized NVS.
 */
bool drink_timer_load(drink_timer_store_t *store, uint8_t minutes, drink_fsm_checkpoint_t *checkpoint);

/**
 * @brief Persist changed timing for the normal reminder mode.
 * @param[in,out] store Initialized checkpoint store, or zero-initialized if NVS is unavailable.
 * @param[in] minutes Active user interval in minutes.
 * @param[in] state Current FSM snapshot after processing time and events.
 * @note Call only with the normal minute interval active. Errors leave the timer running.
 */
void drink_timer_save(drink_timer_store_t *store, uint8_t minutes, const drink_fsm_snapshot_t *state);

#ifdef __cplusplus
}
#endif
