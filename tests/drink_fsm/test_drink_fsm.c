/** @file
 * @brief Host-side tests for drink reminder state transitions and boundaries.
 */
#include "drink_fsm.h"
#include <assert.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>

#define MIN INT64_C(60000)
/**
 * @brief Read the test state snapshot.
 * @param[in] f Initialized test state machine.
 * @return A copy of the current state.
 * @note The test aborts if the snapshot call fails.
 */
static drink_fsm_snapshot_t snap(drink_fsm_t *f) { drink_fsm_snapshot_t s; assert(drink_fsm_snapshot(f, &s)); return s; }
/**
 * @brief Read the next test state transition.
 * @param[in] f Initialized test state machine.
 * @return Next deadline in monotonic milliseconds.
 * @note The test aborts if no deadline is available.
 */
static int64_t next(drink_fsm_t *f) { int64_t t; assert(drink_fsm_next_deadline(f, &t)); return t; }
/**
 * @brief Construct and submit a test event.
 * @param[in,out] f Initialized test state machine.
 * @param[in] t Event time in monotonic milliseconds.
 * @param[in] type Event type.
 * @param[in] round Round identifier for confirmation or snooze.
 * @param[in] interval New interval in milliseconds for a set-interval event.
 * @return The result returned by drink_fsm_handle.
 */
static drink_fsm_result_t event(drink_fsm_t *f, int64_t t, drink_fsm_event_type_t type, uint64_t round, int64_t interval) {
    drink_fsm_event_t e = {.type = type, .round = round, .interval_ms = interval};
    return drink_fsm_handle(f, t, &e);
}
/**
 * @brief Check reminder timing, brightness, and repeated wakeups.
 */
static void timing(void) {
    drink_fsm_t f; assert(drink_fsm_init(&f, 0, 10 * MIN) == DRINK_FSM_OK);
    assert(next(&f) == 10 * MIN);
    assert(drink_fsm_advance(&f, 10 * MIN - 1) == DRINK_FSM_OK && snap(&f).phase == DRINK_FSM_COUNTING);
    assert(drink_fsm_advance(&f, 10 * MIN) == DRINK_FSM_OK && snap(&f).bright);
    assert(next(&f) == 10 * MIN + 30000);
    assert(drink_fsm_advance(&f, 10 * MIN + 30000) == DRINK_FSM_OK && !snap(&f).bright);
    assert(next(&f) == 15 * MIN);
    assert(drink_fsm_advance(&f, 25 * MIN + 1000) == DRINK_FSM_OK);
    drink_fsm_snapshot_t s = snap(&f);
    assert(s.bright && s.reminder_start_ms == 10 * MIN && s.bright_start_ms == 25 * MIN && s.confirmed_count == 0);
    assert(event(&f, 25 * MIN + 1000, DRINK_FSM_SNOOZE, 1, 0) == DRINK_FSM_OK);
    s = snap(&f); assert(s.phase == DRINK_FSM_SNOOZED && !s.bright && s.snooze_sequence == 1);
    assert(next(&f) == 30 * MIN + 1000);
    assert(drink_fsm_advance(&f, 30 * MIN + 1000) == DRINK_FSM_OK);
    s = snap(&f); assert(s.bright && s.reminder_start_ms == 30 * MIN + 1000);
    assert(drink_fsm_advance(&f, 35 * MIN + 1000) == DRINK_FSM_OK);
    s = snap(&f); assert(s.reminder_start_ms == 30 * MIN + 1000 && s.bright_start_ms == 35 * MIN + 1000);
}
/**
 * @brief Check snooze timing and reminder restart.
 */
static void snooze_example(void) {
    drink_fsm_t f; assert(drink_fsm_init(&f, 0, 10 * MIN) == DRINK_FSM_OK);
    assert(event(&f, 13 * MIN, DRINK_FSM_SNOOZE, 1, 0) == DRINK_FSM_OK);
    assert(drink_fsm_advance(&f, 15 * MIN) == DRINK_FSM_OK);
    assert(snap(&f).phase == DRINK_FSM_SNOOZED && next(&f) == 18 * MIN);
    assert(event(&f, 16 * MIN, DRINK_FSM_CONFIRM, 1, 0) == DRINK_FSM_OK);
    assert(drink_fsm_advance(&f, 18 * MIN) == DRINK_FSM_OK);
    assert(snap(&f).phase == DRINK_FSM_COUNTING && !snap(&f).bright);
}
/**
 * @brief Check early confirmation, round changes, and stale events.
 */
static void confirmation(void) {
    drink_fsm_t f; assert(drink_fsm_init(&f, 0, 10 * MIN) == DRINK_FSM_OK);
    assert(event(&f, 2 * MIN, DRINK_FSM_CONFIRM, 1, 0) == DRINK_FSM_OK);
    assert(snap(&f).round == 2 && snap(&f).confirmed_count == 1 && next(&f) == 12 * MIN);
    assert(event(&f, 2 * MIN, DRINK_FSM_CONFIRM, 1, 0) == DRINK_FSM_IGNORED);
    assert(drink_fsm_advance(&f, 12 * MIN) == DRINK_FSM_OK);
    assert(event(&f, 12 * MIN, DRINK_FSM_SNOOZE, 2, 0) == DRINK_FSM_OK);
    assert(event(&f, 13 * MIN, DRINK_FSM_CONFIRM, 2, 0) == DRINK_FSM_OK);
    assert(drink_fsm_advance(&f, 17 * MIN) == DRINK_FSM_OK);
    assert(snap(&f).phase == DRINK_FSM_COUNTING && snap(&f).confirmed_count == 2 && next(&f) == 23 * MIN);
}
/**
 * @brief Check interval updates against elapsed round time.
 */
static void intervals(void) {
    const int values[] = {45, 40, 10, 90};
    for (unsigned i = 0; i < 4; i++) {
        drink_fsm_t f; assert(drink_fsm_init(&f, 0, 60 * MIN) == DRINK_FSM_OK);
        assert(event(&f, 40 * MIN, DRINK_FSM_SET_INTERVAL, 0, values[i] * MIN) == DRINK_FSM_OK);
        drink_fsm_snapshot_t s = snap(&f);
        assert(s.round == 1 && s.confirmed_count == 0 && s.round_start_ms == 0);
        if (values[i] <= 40) assert(s.phase == DRINK_FSM_REMINDING && s.reminder_start_ms == 40 * MIN);
        else assert(s.phase == DRINK_FSM_COUNTING && next(&f) == values[i] * MIN);
    }
    drink_fsm_t f; assert(drink_fsm_init(&f, 0, MIN) == DRINK_FSM_OK);
    assert(event(&f, MIN, DRINK_FSM_SNOOZE, 1, 0) == DRINK_FSM_OK);
    assert(event(&f, 2 * MIN, DRINK_FSM_SET_INTERVAL, 0, 20 * MIN) == DRINK_FSM_OK);
    assert(snap(&f).phase == DRINK_FSM_SNOOZED && next(&f) == 6 * MIN);
}
/**
 * @brief Check invalid arguments, time ordering, and integer boundaries.
 */
static void boundaries(void) {
    drink_fsm_t f; assert(drink_fsm_init(&f, -1, 1) == DRINK_FSM_INVALID);
    assert(drink_fsm_init(&f, INT64_MAX, 1) == DRINK_FSM_INVALID);
    assert(drink_fsm_init(&f, INT64_MAX - 2, 1) == DRINK_FSM_OK);
    assert(drink_fsm_advance(&f, INT64_MAX - 1) == DRINK_FSM_OK);
    int64_t t; assert(!drink_fsm_next_deadline(&f, &t));
    drink_fsm_snapshot_t before = snap(&f);
    assert(event(&f, INT64_MAX, DRINK_FSM_CONFIRM, 1, 0) == DRINK_FSM_INVALID);
    drink_fsm_snapshot_t after = snap(&f);
    assert(memcmp(&before, &after, sizeof before) == 0);
    assert(drink_fsm_advance(&f, INT64_MAX) == DRINK_FSM_OK && snap(&f).bright);
    assert(drink_fsm_advance(&f, INT64_MAX - 1) == DRINK_FSM_INVALID);
    assert(event(&f, INT64_MAX, DRINK_FSM_SET_INTERVAL, 0, 0) == DRINK_FSM_INVALID);
    assert(!drink_fsm_snapshot(NULL, &after) && !drink_fsm_next_deadline(&f, NULL));
}

/** @brief Check resumed countdown, interval changes, snooze, reminder, and invalid checkpoints. */
static void restored_timing(void)
{
    drink_fsm_t f;
    drink_fsm_checkpoint_t checkpoint = { DRINK_FSM_COUNTING, 20 * MIN };
    assert(drink_fsm_resume(&f, 1000, 65 * MIN, checkpoint) == DRINK_FSM_OK);
    assert(next(&f) == 1000 + 20 * MIN && snap(&f).round_elapsed_before_start_ms == 45 * MIN);
    assert(event(&f, 1000 + 2 * MIN, DRINK_FSM_SET_INTERVAL, 0, 70 * MIN) == DRINK_FSM_OK);
    assert(next(&f) - snap(&f).now_ms == 23 * MIN);
    assert(event(&f, 1000 + 2 * MIN, DRINK_FSM_SET_INTERVAL, 0, 40 * MIN) == DRINK_FSM_OK);
    assert(snap(&f).phase == DRINK_FSM_REMINDING);
    assert(event(&f, 1000 + 2 * MIN, DRINK_FSM_CONFIRM, 1, 0) == DRINK_FSM_OK);
    assert(snap(&f).confirmed_count == 1 && snap(&f).round_elapsed_before_start_ms == 0);
    assert(next(&f) - snap(&f).now_ms == 40 * MIN);

    checkpoint = (drink_fsm_checkpoint_t){ DRINK_FSM_SNOOZED, 2 * MIN };
    assert(drink_fsm_resume(&f, 1000, 10 * MIN, checkpoint) == DRINK_FSM_OK);
    assert(snap(&f).phase == DRINK_FSM_SNOOZED && next(&f) == 1000 + 2 * MIN);
    assert(drink_fsm_advance(&f, 1000 + 2 * MIN) == DRINK_FSM_OK && snap(&f).phase == DRINK_FSM_REMINDING);
    checkpoint = (drink_fsm_checkpoint_t){ DRINK_FSM_REMINDING, 0 };
    assert(drink_fsm_resume(&f, 1000, 10 * MIN, checkpoint) == DRINK_FSM_OK);
    assert(snap(&f).phase == DRINK_FSM_REMINDING && snap(&f).bright && snap(&f).confirmed_count == 0);
    assert(drink_fsm_resume(&f, 1000, MIN, (drink_fsm_checkpoint_t){ DRINK_FSM_COUNTING, 2 * MIN }) == DRINK_FSM_INVALID);
    assert(drink_fsm_resume(&f, 1000, MIN, (drink_fsm_checkpoint_t){ DRINK_FSM_SNOOZED, 0 }) == DRINK_FSM_INVALID);
    assert(snap(&f).phase == DRINK_FSM_REMINDING);
}

/**
 * @brief Run the state-machine test suite.
 * @return Zero after all assertions pass.
 */
int main(void) { timing(); snooze_example(); confirmation(); intervals(); boundaries(); restored_timing(); puts("drink_fsm: all tests passed"); }
