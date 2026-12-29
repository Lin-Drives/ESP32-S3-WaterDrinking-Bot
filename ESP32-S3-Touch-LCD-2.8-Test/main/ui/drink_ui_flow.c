/** @file
 * @brief Platform-neutral presentation transitions and character fullness.
 */
#include "drink_ui_flow.h"

#include "drink_clock.h"

#define FIRST_REMINDER_FILL 65U
#define FULLNESS_STEP 5U

/**
 * @brief Navigate to a page and restart its inactivity clock.
 * @param[in,out] flow Current UI state.
 * @param[in] page New page.
 * @param[in] now_ms Current monotonic milliseconds.
 */
void drink_ui_open(drink_ui_flow_t *flow, drink_ui_page_t page, int64_t now_ms)
{
    flow->page = page;
    flow->activity_ms = now_ms;
}

/**
 * @brief Find the expression and text tier of a continuous reminder.
 * @param[in] drink Snapshot to display.
 * @return Tier from 0 at first reminder to 3 at thirty minutes.
 */
unsigned drink_ui_reminder_tier(const drink_fsm_snapshot_t *drink)
{
    int64_t elapsed = drink->now_ms - drink->reminder_start_ms;
    if (elapsed >= 1800000) return 3;
    if (elapsed >= 900000) return 2;
    return elapsed >= 300000 ? 1 : 0;
}

/**
 * @brief Compute the character's base fullness from the current round.
 * @param[in] flow Current UI state including the latched snooze fullness.
 * @param[in] drink Snapshot to display.
 * @return Fullness on a 0 to 100 scale in steps of five.
 */
unsigned drink_ui_fill(const drink_ui_flow_t *flow, const drink_fsm_snapshot_t *drink)
{
    /* Keep the usual silhouette at the deadline and the first repeat. */
    static const unsigned waiting_fill[] = {FIRST_REMINDER_FILL, FIRST_REMINDER_FILL, 45, 20};
    if (drink->phase == DRINK_FSM_REMINDING) {
        unsigned stage_fill = waiting_fill[drink_ui_reminder_tier(drink)];
        return flow->snoozed_fill < stage_fill ? flow->snoozed_fill : stage_fill;
    }
    if (drink->phase == DRINK_FSM_SNOOZED) return flow->snoozed_fill;
    if (drink->interval_ms <= 0) return 100;
    int64_t remaining = drink->next_reminder_ms - drink->now_ms;
    if (remaining >= drink->interval_ms) return 100;
    if (remaining <= 0) return FIRST_REMINDER_FILL;
    /* Remaining time in the supported rounds is at least millisecond precision. */
    const int64_t steps = (100 - FIRST_REMINDER_FILL) / FULLNESS_STEP;
    int64_t step_ms = drink->interval_ms / steps + (drink->interval_ms % steps != 0);
    return FIRST_REMINDER_FILL + FULLNESS_STEP * (unsigned)(remaining / step_ms);
}

/**
 * @brief Apply App state transitions before processing the next touch.
 * @param[in,out] flow Current UI state.
 * @param[in] previous Previous App snapshot, zero on boot or mode changes.
 * @param[in] current New App snapshot.
 * @param[in] now_ms Current monotonic milliseconds.
 */
void drink_ui_sync(drink_ui_flow_t *flow, const drink_fsm_snapshot_t *previous,
                   const drink_fsm_snapshot_t *current, int64_t now_ms)
{
    if (previous->round == 0) flow->snoozed_fill = FIRST_REMINDER_FILL;
    if (current->phase == DRINK_FSM_REMINDING) {
        if (flow->page < DRINK_UI_REMINDER || flow->page >= DRINK_UI_HISTORY) {
            flow->return_page = flow->page == DRINK_UI_CONTROLS ? DRINK_UI_HOME : flow->page;
        }
        if (flow->page != DRINK_UI_REMINDER) drink_ui_open(flow, DRINK_UI_REMINDER, now_ms);
        return;
    }

    if (previous->round != 0 && current->confirmed_count > previous->confirmed_count) {
        if (flow->page < DRINK_UI_REMINDER || flow->page >= DRINK_UI_HISTORY) {
            flow->return_page = flow->page == DRINK_UI_CONTROLS ? DRINK_UI_HOME : flow->page;
        }
        flow->feedback_fill = drink_ui_fill(flow, previous);
        flow->snoozed_fill = FIRST_REMINDER_FILL;
        flow->feedback_start_ms = now_ms;
        drink_ui_open(flow, DRINK_UI_CONFIRMED, now_ms);
    } else if (current->phase == DRINK_FSM_SNOOZED && current->snooze_sequence != previous->snooze_sequence) {
        flow->snoozed_fill = drink_ui_fill(flow, previous);
        flow->feedback_fill = flow->snoozed_fill;
        drink_ui_open(flow, DRINK_UI_SNOOZED, now_ms);
    }
}

/**
 * @brief Complete transient feedback or expire the currently visible editor or controls.
 * @param[in,out] flow Current UI state.
 * @param[in] drink Latest App snapshot.
 * @param[in] now_ms Current monotonic milliseconds.
 * @param[in] saving True while waiting for a settings save result.
 */
void drink_ui_tick(drink_ui_flow_t *flow, const drink_fsm_snapshot_t *drink, int64_t now_ms, bool saving)
{
    int64_t idle = now_ms - flow->activity_ms;
    switch (flow->page) {
    case DRINK_UI_CONTROLS:
        if (idle >= 15000) drink_ui_open(flow, DRINK_UI_HOME, now_ms);
        break;
    case DRINK_UI_SETTINGS:
    case DRINK_UI_INTAKE:
    case DRINK_UI_HISTORY:
    case DRINK_UI_HISTORY_EDIT:
    case DRINK_UI_WIFI:
        if (!saving && idle >= 60000) drink_ui_open(flow, DRINK_UI_HOME, now_ms);
        break;
    case DRINK_UI_CLOCK:
        if (idle >= DRINK_CLOCK_WINDOW_MS + 30000) drink_ui_open(flow, DRINK_UI_HOME, now_ms);
        break;
    case DRINK_UI_CONFIRMED:
        if (now_ms - flow->feedback_start_ms >= DRINK_UI_CONFIRM_MS)
            drink_ui_open(flow, flow->return_page, now_ms);
        break;
    case DRINK_UI_SNOOZED:
        if (now_ms - drink->last_snooze_ms >= DRINK_UI_NOD_MS)
            drink_ui_open(flow, flow->return_page, now_ms);
        break;
    default:
        break;
    }
}
