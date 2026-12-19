/** @file
 * @brief Pure drink reminder state machine using monotonic milliseconds.
 */
#include "drink_fsm.h"
#include <limits.h>
#include <stddef.h>

/**
 * @brief Add nonnegative times without signed overflow.
 * @param[in] a First operand in milliseconds.
 * @param[in] b Second operand in milliseconds.
 * @param[out] out Receives the sum on success.
 * @return True if the sum is representable; otherwise false.
 */
static bool add_ms(int64_t a, int64_t b, int64_t *out)
{
    if (a < 0 || b < 0 || a > INT64_MAX - b) return false;
    *out = a + b;
    return true;
}

/**
 * @brief Enter the reminder phase and schedule its next repetition.
 * @param[in,out] s State to update.
 * @param[in] at Reminder start time in monotonic milliseconds.
 */
static void begin_reminder(drink_fsm_snapshot_t *s, int64_t at)
{
    s->phase = DRINK_FSM_REMINDING;
    s->reminder_start_ms = at;
    s->bright_start_ms = at;
    if (!add_ms(at, DRINK_FSM_REPEAT_MS, &s->next_reminder_ms))
        s->next_reminder_ms = -1;
}

/**
 * @brief Advance phase, brightness, and reminder times.
 * @param[in,out] s State to update.
 * @param[in] now Current monotonic time in milliseconds.
 */
static void update(drink_fsm_snapshot_t *s, int64_t now)
{
    if (s->phase != DRINK_FSM_REMINDING && now >= s->next_reminder_ms)
        begin_reminder(s, s->next_reminder_ms);
    if (s->phase == DRINK_FSM_REMINDING) {
        /* Coalesce missed repeats without loops, retaining their scheduled phase. */
        int64_t elapsed = now - s->reminder_start_ms;
        int64_t offset = elapsed - elapsed % DRINK_FSM_REPEAT_MS;
        s->bright_start_ms = s->reminder_start_ms + offset;
        s->bright = now - s->bright_start_ms < DRINK_FSM_BRIGHT_MS;
        if (!add_ms(s->bright_start_ms, DRINK_FSM_REPEAT_MS, &s->next_reminder_ms))
            s->next_reminder_ms = -1;
    } else {
        s->bright = false;
    }
    s->now_ms = now;
}

/**
 * @brief Initialize the first counting round.
 * @param[out] fsm State machine storage to initialize.
 * @param[in] now Nonnegative monotonic start time in milliseconds.
 * @param[in] interval Positive interval in milliseconds.
 * @return DRINK_FSM_OK on success; DRINK_FSM_INVALID for invalid inputs or an unrepresentable deadline.
 * @note On failure the state machine is unchanged.
 */
drink_fsm_result_t drink_fsm_init(drink_fsm_t *fsm, int64_t now, int64_t interval)
{
    int64_t deadline;
    if (!fsm || interval <= 0 || !add_ms(now, interval, &deadline)) return DRINK_FSM_INVALID;
    *fsm = (drink_fsm_t){ .state = {
        .phase = DRINK_FSM_COUNTING, .round = 1, .interval_ms = interval,
        .round_start_ms = now, .now_ms = now, .reminder_start_ms = -1,
        .bright_start_ms = -1, .next_reminder_ms = deadline,
        .last_confirm_ms = -1, .last_snooze_ms = -1
    }};
    return DRINK_FSM_OK;
}

/**
 * @brief Advance the state machine to the supplied time.
 * @param[in,out] fsm Initialized state machine.
 * @param[in] now Monotonic time in milliseconds, no earlier than the previous time.
 * @return DRINK_FSM_OK on success; DRINK_FSM_INVALID on invalid input.
 */
drink_fsm_result_t drink_fsm_advance(drink_fsm_t *fsm, int64_t now)
{
    if (!fsm || now < 0 || now < fsm->state.now_ms) return DRINK_FSM_INVALID;
    update(&fsm->state, now);
    return DRINK_FSM_OK;
}

/**
 * @brief Advance time and process a confirmation, snooze, or interval event.
 * @param[in,out] fsm Initialized state machine.
 * @param[in] now Monotonic time in milliseconds, no earlier than the previous time.
 * @param[in] event Event to process; confirmation and snooze carry a round number.
 * @return DRINK_FSM_OK if applied, DRINK_FSM_IGNORED if inapplicable, or DRINK_FSM_INVALID on invalid input.
 * @note Ignored events still advance time; invalid events leave the state unchanged.
 */
drink_fsm_result_t drink_fsm_handle(drink_fsm_t *fsm, int64_t now, const drink_fsm_event_t *event)
{
    int64_t deadline;
    if (!fsm || !event || now < 0 || now < fsm->state.now_ms ||
        event->type < DRINK_FSM_CONFIRM || event->type > DRINK_FSM_SET_INTERVAL)
        return DRINK_FSM_INVALID;
    drink_fsm_snapshot_t s = fsm->state;
    update(&s, now);
    if (event->type != DRINK_FSM_SET_INTERVAL && event->round != s.round) {
        fsm->state = s;
        return DRINK_FSM_IGNORED;
    }
    switch (event->type) {
    case DRINK_FSM_CONFIRM:
        if (s.round == UINT64_MAX || s.confirmed_count == UINT64_MAX ||
            !add_ms(now, s.interval_ms, &deadline)) return DRINK_FSM_INVALID;
        s.round++;
        s.confirmed_count++;
        s.last_confirm_ms = now;
        s.round_start_ms = now;
        s.phase = DRINK_FSM_COUNTING;
        s.next_reminder_ms = deadline;
        s.reminder_start_ms = s.bright_start_ms = -1;
        s.bright = false;
        break;
    case DRINK_FSM_SNOOZE:
        if (s.phase != DRINK_FSM_REMINDING) {
            fsm->state = s;
            return DRINK_FSM_IGNORED;
        }
        if (s.snooze_sequence == UINT64_MAX || !add_ms(now, DRINK_FSM_SNOOZE_MS, &deadline))
            return DRINK_FSM_INVALID;
        s.phase = DRINK_FSM_SNOOZED;
        s.next_reminder_ms = deadline;
        s.last_snooze_ms = now;
        s.snooze_sequence++;
        s.reminder_start_ms = s.bright_start_ms = -1;
        s.bright = false;
        break;
    case DRINK_FSM_SET_INTERVAL:
        if (event->interval_ms <= 0 || !add_ms(s.round_start_ms, event->interval_ms, &deadline))
            return DRINK_FSM_INVALID;
        s.interval_ms = event->interval_ms;
        if (s.phase == DRINK_FSM_COUNTING) {
            s.next_reminder_ms = deadline;
            if (deadline <= now) begin_reminder(&s, now);
            update(&s, now);
        }
        break;
    }
    fsm->state = s;
    return DRINK_FSM_OK;
}

/**
 * @brief Find the next business or brightness transition.
 * @param[in] fsm Initialized state machine.
 * @param[out] deadline Receives the transition time in monotonic milliseconds on success.
 * @return True if a transition is representable; false for null arguments or no representable deadline.
 * @note Countdown display refresh deadlines are managed by the caller.
 */
bool drink_fsm_next_deadline(const drink_fsm_t *fsm, int64_t *deadline)
{
    if (!fsm || !deadline) return false;
    const drink_fsm_snapshot_t *s = &fsm->state;
    int64_t dim;
    int64_t next = s->next_reminder_ms;
    if (s->phase == DRINK_FSM_REMINDING && s->bright &&
        add_ms(s->bright_start_ms, DRINK_FSM_BRIGHT_MS, &dim) &&
        (next < 0 || dim < next)) next = dim;
    if (next < 0) return false;
    *deadline = next;
    return true;
}

/**
 * @brief Copy the current state to caller-owned storage.
 * @param[in] fsm Initialized state machine.
 * @param[out] out Receives the state snapshot.
 * @return True on success; false if either pointer is null.
 */
bool drink_fsm_snapshot(const drink_fsm_t *fsm, drink_fsm_snapshot_t *out)
{
    if (!fsm || !out) return false;
    *out = fsm->state;
    return true;
}
