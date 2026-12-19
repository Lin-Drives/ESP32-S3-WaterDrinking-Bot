/** @file
 * @brief Public types and operations for the drink reminder state machine.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* All times are nonnegative monotonic milliseconds from the same clock. */
#define DRINK_FSM_SNOOZE_MS INT64_C(300000)
#define DRINK_FSM_REPEAT_MS INT64_C(300000)
#define DRINK_FSM_BRIGHT_MS INT64_C(30000)

typedef enum {
    DRINK_FSM_COUNTING,
    DRINK_FSM_REMINDING,
    DRINK_FSM_SNOOZED,
} drink_fsm_phase_t;

typedef enum {
    DRINK_FSM_OK,
    DRINK_FSM_IGNORED,
    DRINK_FSM_INVALID,
} drink_fsm_result_t;

typedef enum {
    DRINK_FSM_CONFIRM,
    DRINK_FSM_SNOOZE,
    DRINK_FSM_SET_INTERVAL,
} drink_fsm_event_type_t;

typedef struct {
    drink_fsm_phase_t phase;
    int64_t remaining_ms; /* Time until countdown or snooze expires; zero for a pending reminder. */
} drink_fsm_checkpoint_t;

typedef struct {
    drink_fsm_event_type_t type;
    uint64_t round;      /* required for CONFIRM and SNOOZE */
    int64_t interval_ms; /* required for SET_INTERVAL, positive */
    int64_t snooze_ms;   /* optional for SNOOZE, zero uses DRINK_FSM_SNOOZE_MS */
} drink_fsm_event_t;

typedef struct {
    drink_fsm_phase_t phase;
    uint64_t round; /* starts at 1; confirmation increments it */
    uint64_t confirmed_count;
    int64_t interval_ms;
    int64_t round_start_ms;
    int64_t round_elapsed_before_start_ms; /* Countdown time carried over from a saved round. */
    int64_t now_ms;
    int64_t reminder_start_ms; /* continuous reminder segment; -1 if none */
    int64_t bright_start_ms;   /* most recent scheduled brightening; -1 if none */
    int64_t next_reminder_ms;  /* counting deadline, repeat or snooze deadline */
    int64_t last_confirm_ms; /* -1 until first confirmation */
    int64_t last_snooze_ms;  /* -1 until first snooze */
    uint64_t snooze_sequence;
    bool bright;
} drink_fsm_snapshot_t;

/* Caller owns storage; treat contents as private and read via snapshot(). */
typedef struct {
    drink_fsm_snapshot_t state;
} drink_fsm_t;

/**
 * @brief Initialize the first counting round.
 * @param[out] fsm State machine storage to initialize.
 * @param[in] now_ms Nonnegative monotonic start time in milliseconds.
 * @param[in] interval_ms Positive interval in milliseconds.
 * @return DRINK_FSM_OK on success; DRINK_FSM_INVALID for invalid inputs or an unrepresentable deadline.
 * @note On failure the state machine is unchanged.
 */
drink_fsm_result_t drink_fsm_init(drink_fsm_t *fsm, int64_t now_ms, int64_t interval_ms);

/**
 * @brief Resume saved timing in a new monotonic clock epoch.
 * @param[out] fsm State machine storage to initialize.
 * @param[in] now_ms Nonnegative monotonic start time in milliseconds.
 * @param[in] interval_ms Positive configured interval in milliseconds.
 * @param[in] checkpoint Saved phase and remaining time from the same configured interval.
 * @return DRINK_FSM_OK on success; DRINK_FSM_INVALID when the saved timing cannot be restored.
 * @note Starts with a fresh round identifier and confirmation count. On failure the FSM is unchanged.
 */
drink_fsm_result_t drink_fsm_resume(drink_fsm_t *fsm, int64_t now_ms, int64_t interval_ms,
                                    drink_fsm_checkpoint_t checkpoint);

/**
 * @brief Advance time and process a confirmation, snooze, or interval event.
 * @param[in,out] fsm Initialized state machine.
 * @param[in] now_ms Monotonic time in milliseconds, no earlier than the previous time.
 * @param[in] event Event to process; confirmation and snooze carry a round number.
 * @return DRINK_FSM_OK if applied, DRINK_FSM_IGNORED if inapplicable, or DRINK_FSM_INVALID on invalid input.
 * @note Ignored events still advance time; invalid events leave the state unchanged.
 */
drink_fsm_result_t drink_fsm_handle(drink_fsm_t *fsm, int64_t now_ms, const drink_fsm_event_t *event);

/**
 * @brief Advance the state machine to the supplied time.
 * @param[in,out] fsm Initialized state machine.
 * @param[in] now_ms Monotonic time in milliseconds, no earlier than the previous time.
 * @return DRINK_FSM_OK on success; DRINK_FSM_INVALID on invalid input.
 */
drink_fsm_result_t drink_fsm_advance(drink_fsm_t *fsm, int64_t now_ms);

/**
 * @brief Find the next business or brightness transition.
 * @param[in] fsm Initialized state machine.
 * @param[out] deadline_ms Receives the transition time in monotonic milliseconds on success.
 * @return True if a transition is representable; false for null arguments or no representable deadline.
 * @note Countdown display refresh deadlines are managed by the caller.
 */
bool drink_fsm_next_deadline(const drink_fsm_t *fsm, int64_t *deadline_ms);

/**
 * @brief Copy the current state to caller-owned storage.
 * @param[in] fsm Initialized state machine.
 * @param[out] out Receives the state snapshot.
 * @return True on success; false if either pointer is null.
 */
bool drink_fsm_snapshot(const drink_fsm_t *fsm, drink_fsm_snapshot_t *out);

#ifdef __cplusplus
}
#endif
