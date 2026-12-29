/** @file
 * @brief Clock-driven screen and feedback transitions for the drink UI.
 */
#pragma once

#include "drink_fsm.h"

#ifdef __cplusplus
extern "C" {
#endif

#define DRINK_UI_CONFIRM_MS 2000
#define DRINK_UI_NOD_MS 700

typedef enum {
    DRINK_UI_HOME,
    DRINK_UI_CONTROLS,
    DRINK_UI_SETTINGS,
    DRINK_UI_CLOCK,
    DRINK_UI_DIAGNOSTIC,
    DRINK_UI_INTAKE,
    DRINK_UI_REMINDER,
    DRINK_UI_CONFIRMED,
    DRINK_UI_SNOOZED,
    DRINK_UI_HISTORY,
    DRINK_UI_HISTORY_EDIT,
    DRINK_UI_WIFI,
    DRINK_UI_PAGE_COUNT,
} drink_ui_page_t;

typedef struct {
    drink_ui_page_t page;
    drink_ui_page_t return_page;
    int64_t activity_ms;
    int64_t feedback_start_ms;
    unsigned feedback_fill;
    unsigned snoozed_fill;
} drink_ui_flow_t;

/**
 * @brief Navigate to a page and restart its inactivity clock.
 * @param[in,out] flow Current UI state, zero-initialized at startup.
 * @param[in] page New page.
 * @param[in] now_ms Current monotonic milliseconds.
 */
void drink_ui_open(drink_ui_flow_t *flow, drink_ui_page_t page, int64_t now_ms);

/**
 * @brief Apply App state transitions before processing the next touch.
 * @param[in,out] flow Current UI state.
 * @param[in] previous Previous App snapshot, zero on boot or mode changes.
 * @param[in] current New App snapshot.
 * @param[in] now_ms Current monotonic milliseconds.
 */
void drink_ui_sync(drink_ui_flow_t *flow, const drink_fsm_snapshot_t *previous,
                   const drink_fsm_snapshot_t *current, int64_t now_ms);

/**
 * @brief Complete transient feedback or expire the currently visible editor or controls.
 * @param[in,out] flow Current UI state.
 * @param[in] drink Latest App snapshot.
 * @param[in] now_ms Current monotonic milliseconds.
 * @param[in] saving True while waiting for a settings save result.
 */
void drink_ui_tick(drink_ui_flow_t *flow, const drink_fsm_snapshot_t *drink, int64_t now_ms, bool saving);

/**
 * @brief Compute the character's base fullness from the current round.
 * @param[in] flow Current UI state including the latched snooze fullness.
 * @param[in] drink Snapshot to display.
 * @return Fullness on a 0 to 100 scale.
 */
unsigned drink_ui_fill(const drink_ui_flow_t *flow, const drink_fsm_snapshot_t *drink);

/**
 * @brief Find the expression and text tier of a continuous reminder.
 * @param[in] drink Snapshot to display.
 * @return Tier from 0 at first reminder to 3 at thirty minutes.
 */
unsigned drink_ui_reminder_tier(const drink_fsm_snapshot_t *drink);

#ifdef __cplusplus
}
#endif
