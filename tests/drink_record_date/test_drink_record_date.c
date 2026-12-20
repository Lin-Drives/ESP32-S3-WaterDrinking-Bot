/** @file
 * @brief Injected clock regressions for record attribution and reminder timing.
 */
#include <assert.h>
#include <stdio.h>

#include "drink_fsm.h"
#include "drink_record_date.h"

#define HOUR_MS INT64_C(3600000)
#define MINUTE_MS INT64_C(60000)
#define BOOT_ID UINT64_C(11)

/**
 * @brief Check each field of two calendar dates.
 * @param[in] actual Date produced by the module.
 * @param[in] expected Expected local date.
 */
static void assert_date(drink_local_date_t actual, drink_local_date_t expected)
{
    assert(actual.year == expected.year && actual.month == expected.month && actual.day == expected.day);
}

/**
 * @brief Check each field of two whole-second calendar readings.
 * @param[in] actual Date and time produced by the module.
 * @param[in] expected Expected date and time.
 */
static void assert_local(drink_datetime_t actual, drink_datetime_t expected)
{
    assert_date(actual.date, expected.date);
    assert(actual.hour == expected.hour && actual.minute == expected.minute && actual.second == expected.second);
}

/** @brief Verify that new observations follow the current day and existing records keep their dates. */
static void test_midnight_and_rollback(void)
{
    const drink_clock_reading_t before = { .valid = true, .local = {{2026, 12, 31}, 23, 59, 59} };
    const drink_clock_reading_t midnight = { .valid = true, .local = {{2027, 1, 1}, 0, 0, 0} };
    const drink_clock_reading_t rollback = { .valid = true, .local = {{2026, 12, 31}, 19, 30, 0} };
    drink_record_date_t previous = {0};
    drink_record_date_t today = {0};
    assert(drink_record_date_capture(&previous, BOOT_ID, 1000, &before));
    assert(drink_record_date_capture(&today, BOOT_ID, 2000, &midnight));
    assert(previous.status == DRINK_RECORD_DATE_OBSERVED && today.status == DRINK_RECORD_DATE_OBSERVED);

    drink_record_date_anchor_t anchor = {0};
    assert(drink_record_date_latch_anchor(&anchor, BOOT_ID, 1000, &before));
    assert(!drink_record_date_latch_anchor(&anchor, BOOT_ID, 3000, &rollback));
    assert(!drink_record_date_capture(&today, BOOT_ID, 3000, &rollback));
    assert(!drink_record_date_resolve(&today, &anchor));

    drink_record_date_t new_after_rollback = {0};
    assert(drink_record_date_capture(&new_after_rollback, BOOT_ID, 3000, &rollback));
    drink_local_date_t days[DRINK_RECORD_RECENT_DAYS];
    assert(drink_record_recent_dates(&rollback, days) == DRINK_RECORD_RECENT_DAYS);
    assert_date(days[0], rollback.local.date);
    assert(drink_record_recent_dates(&midnight, days) == DRINK_RECORD_RECENT_DAYS);
    assert_date(days[0], midnight.local.date);
    assert(!drink_record_date_capture(&today, BOOT_ID, 4000, &midnight));
    assert_local(previous.local, before.local);
    assert_local(today.local, midnight.local);
    assert_local(new_after_rollback.local, rollback.local);
}

/** @brief Resolve earlier events with the immutable first sample and keep other boot epochs pending. */
static void test_pending_records(void)
{
    const drink_clock_reading_t untrusted = { .local = {{2026, 12, 20}, 9, 30, 0} };
    const drink_clock_reading_t first = { .valid = true, .local = {{2024, 3, 1}, 0, 0, 2} };
    const drink_clock_reading_t correction = { .valid = true, .local = {{2024, 3, 2}, 12, 0, 0} };
    drink_record_date_t pending = {0};
    drink_record_date_t fractional = {0};
    drink_record_date_t across_midnight = {0};
    drink_record_date_t previous_boot = {0};
    drink_record_date_t unknown_boot = {0};
    drink_record_date_t after_first_sample = {0};
    drink_record_date_anchor_t anchor = {0};

    assert(drink_record_date_capture(&pending, BOOT_ID, 500, &untrusted));
    assert(!drink_record_date_resolve(&pending, &anchor));
    assert(!drink_record_date_latch_anchor(&anchor, BOOT_ID, 1900, &untrusted));
    assert(drink_record_date_capture(&fractional, BOOT_ID, 1100, NULL));
    assert(drink_record_date_capture(&across_midnight, BOOT_ID, 2100, NULL));
    assert(drink_record_date_capture(&previous_boot, BOOT_ID - 1, 1000, NULL));
    assert(drink_record_date_capture(&unknown_boot, 0, 1000, NULL));
    assert(drink_record_date_latch_anchor(&anchor, BOOT_ID, 4500, &first));
    assert(anchor.monotonic_ms == 4500);
    assert(!drink_record_date_latch_anchor(&anchor, BOOT_ID, 5000, &correction));
    assert(!drink_record_date_capture(&pending, BOOT_ID, 5000, &correction));
    assert(pending.status == DRINK_RECORD_DATE_PENDING && pending.monotonic_ms == 500 && pending.boot_id == BOOT_ID);

    assert(drink_record_date_resolve(&pending, &anchor));
    assert(pending.status == DRINK_RECORD_DATE_INFERRED);
    assert_local(pending.local, (drink_datetime_t){{2024, 2, 29}, 23, 59, 58});
    assert(!drink_record_date_resolve(&pending, &anchor));
    assert(!drink_record_date_capture(&pending, BOOT_ID, 5000, &correction));
    assert_local(pending.local, (drink_datetime_t){{2024, 2, 29}, 23, 59, 58});
    assert(drink_record_date_resolve(&fractional, &anchor));
    assert_local(fractional.local, pending.local);

    assert(drink_record_date_capture(&after_first_sample, BOOT_ID, 4501, NULL));
    assert(!drink_record_date_resolve(&after_first_sample, &anchor));
    assert(!drink_record_date_resolve(&across_midnight, &anchor));
    assert(!drink_record_date_resolve(&previous_boot, &anchor));
    assert(!drink_record_date_resolve(&unknown_boot, &anchor));
    assert(after_first_sample.status == DRINK_RECORD_DATE_PENDING);
    assert(across_midnight.status == DRINK_RECORD_DATE_PENDING && across_midnight.monotonic_ms == 2100);
    assert(previous_boot.status == DRINK_RECORD_DATE_PENDING && previous_boot.boot_id == BOOT_ID - 1);
    assert(unknown_boot.status == DRINK_RECORD_DATE_PENDING);

    drink_record_date_t exact_midnight = {0};
    assert(drink_record_date_capture(&exact_midnight, BOOT_ID, 2500, NULL));
    assert(drink_record_date_resolve(&exact_midnight, &anchor));
    assert_local(exact_midnight.local, (drink_datetime_t){{2024, 3, 1}, 0, 0, 0});
}

/** @brief Check all seven days across month, leap day, non-leap February, and year boundaries. */
static void test_recent_days(void)
{
    const drink_local_date_t expected[][DRINK_RECORD_RECENT_DAYS] = {
        {{2024, 3, 2}, {2024, 3, 1}, {2024, 2, 29}, {2024, 2, 28}, {2024, 2, 27}, {2024, 2, 26}, {2024, 2, 25}},
        {{2025, 3, 2}, {2025, 3, 1}, {2025, 2, 28}, {2025, 2, 27}, {2025, 2, 26}, {2025, 2, 25}, {2025, 2, 24}},
        {{2026, 5, 2}, {2026, 5, 1}, {2026, 4, 30}, {2026, 4, 29}, {2026, 4, 28}, {2026, 4, 27}, {2026, 4, 26}},
        {{2027, 1, 3}, {2027, 1, 2}, {2027, 1, 1}, {2026, 12, 31}, {2026, 12, 30}, {2026, 12, 29}, {2026, 12, 28}},
    };
    drink_local_date_t days[DRINK_RECORD_RECENT_DAYS + 1] = { [DRINK_RECORD_RECENT_DAYS] = {1999, 12, 31} };
    for (size_t i = 0; i < sizeof(expected) / sizeof(expected[0]); ++i) {
        drink_clock_reading_t reading = { .valid = true, .local = {expected[i][0], 23, 59, 59} };
        assert(drink_record_recent_dates(&reading, days) == DRINK_RECORD_RECENT_DAYS);
        for (size_t day = 0; day < DRINK_RECORD_RECENT_DAYS; ++day) {
            assert_date(days[day], expected[i][day]);
        }
        assert_date(days[DRINK_RECORD_RECENT_DAYS], (drink_local_date_t){1999, 12, 31});
    }
}

/** @brief Reject malformed inputs and preserve pending attribution outside calendar and clock bounds. */
static void test_limits(void)
{
    const drink_clock_reading_t first = { .valid = true, .local = {{2000, 1, 1}, 0, 0, 0} };
    const drink_clock_reading_t last = { .valid = true, .local = {{2099, 12, 31}, 23, 59, 59} };
    const drink_clock_reading_t invalid = { .valid = true, .local = {{2100, 1, 1}, 0, 0, 0} };
    drink_datetime_t local = first.local;
    assert(!drink_datetime_subtract(NULL, 0));
    assert(!drink_datetime_subtract(&local, 1));
    assert_local(local, first.local);
    local = last.local;
    assert(!drink_datetime_subtract(&local, UINT32_MAX));
    assert_local(local, last.local);
    assert(drink_datetime_subtract(&local, UINT32_C(3155759999)));
    assert_local(local, first.local);

    drink_local_date_t days[DRINK_RECORD_RECENT_DAYS] = {{0}, {2000, 1, 2}};
    assert(drink_record_recent_dates(NULL, days) == 0);
    assert(drink_record_recent_dates(&first, NULL) == 0);
    assert(drink_record_recent_dates(&invalid, days) == 0 && days[0].year == 0);
    assert(drink_record_recent_dates(&first, days) == 1);
    assert_date(days[0], first.local.date);
    assert_date(days[1], (drink_local_date_t){2000, 1, 2});

    drink_record_date_t pending = {0};
    drink_record_date_anchor_t anchor = {0};
    assert(!drink_record_date_capture(NULL, BOOT_ID, 0, &first));
    assert(!drink_record_date_capture(&pending, BOOT_ID, -1, &first));
    assert(pending.status == DRINK_RECORD_DATE_EMPTY);
    assert(!drink_record_date_resolve(NULL, &anchor));
    assert(!drink_record_date_resolve(&pending, NULL));
    assert(drink_record_date_capture(&pending, BOOT_ID, 0, &invalid));
    assert(pending.status == DRINK_RECORD_DATE_PENDING);
    assert(!drink_record_date_latch_anchor(NULL, BOOT_ID, 0, &first));
    assert(!drink_record_date_latch_anchor(&anchor, 0, 0, &first));
    assert(!drink_record_date_latch_anchor(&anchor, BOOT_ID, -1, &first));
    assert(!drink_record_date_latch_anchor(&anchor, BOOT_ID, 0, NULL));
    assert(!drink_record_date_latch_anchor(&anchor, BOOT_ID, 0, &invalid));
    assert(drink_record_date_latch_anchor(&anchor, BOOT_ID, 1, &first));
    assert(!drink_record_date_resolve(&pending, &anchor));

    drink_record_date_anchor_t late = {0};
    assert(drink_record_date_latch_anchor(&late, BOOT_ID, INT64_MAX, &last));
    assert(!drink_record_date_resolve(&pending, &late));
    assert(pending.status == DRINK_RECORD_DATE_PENDING && pending.monotonic_ms == 0);
}

/** @brief Verify midnight, correction, and time loss leave the FSM's deadlines and rounds intact. */
static void test_timer_isolation(void)
{
    const drink_clock_reading_t midnight = { .valid = true, .local = {{2027, 1, 1}, 0, 0, 0} };
    const drink_clock_reading_t after = { .valid = true, .local = {{2027, 1, 1}, 0, 2, 0} };
    const drink_clock_reading_t rollback = { .valid = true, .local = {{2026, 12, 31}, 19, 30, 0} };
    drink_fsm_t fsm;
    drink_fsm_snapshot_t state;
    drink_local_date_t days[DRINK_RECORD_RECENT_DAYS];
    const int64_t confirmation_ms = HOUR_MS + 3 * MINUTE_MS;
    const int64_t next_round_ms = confirmation_ms + HOUR_MS;
    const int64_t snooze_end_ms = next_round_ms + DRINK_FSM_SNOOZE_MS;

    assert(drink_fsm_init(&fsm, 0, HOUR_MS) == DRINK_FSM_OK);
    assert(drink_fsm_advance(&fsm, HOUR_MS) == DRINK_FSM_OK); /* 23:59 */
    assert(drink_record_recent_dates(&midnight, days) == DRINK_RECORD_RECENT_DAYS);
    assert(drink_fsm_advance(&fsm, HOUR_MS + MINUTE_MS) == DRINK_FSM_OK); /* 00:00 */
    assert(drink_fsm_snapshot(&fsm, &state));
    assert(state.phase == DRINK_FSM_REMINDING && state.round == 1 && state.confirmed_count == 0);
    assert(state.next_reminder_ms == HOUR_MS + DRINK_FSM_REPEAT_MS);

    const drink_fsm_event_t confirm = { .type = DRINK_FSM_CONFIRM, .round = state.round };
    assert(drink_fsm_handle(&fsm, confirmation_ms, &confirm) == DRINK_FSM_OK);
    drink_record_date_t record = {0};
    assert(drink_record_date_capture(&record, BOOT_ID, confirmation_ms, &after));
    assert_date(record.local.date, midnight.local.date);
    assert(drink_fsm_snapshot(&fsm, &state));
    assert(state.phase == DRINK_FSM_COUNTING && state.round == 2 && state.confirmed_count == 1);
    assert(state.next_reminder_ms == next_round_ms); /* 01:02 */
    assert(drink_record_recent_dates(&rollback, days) == DRINK_RECORD_RECENT_DAYS);
    assert(drink_fsm_advance(&fsm, next_round_ms - 1) == DRINK_FSM_OK);
    assert(drink_fsm_snapshot(&fsm, &state));
    assert(state.phase == DRINK_FSM_COUNTING && state.next_reminder_ms == next_round_ms);

    const drink_fsm_event_t snooze = { .type = DRINK_FSM_SNOOZE, .round = state.round };
    assert(drink_fsm_handle(&fsm, next_round_ms, &snooze) == DRINK_FSM_OK);
    assert(drink_record_recent_dates(NULL, days) == 0);
    assert(drink_record_recent_dates(&after, days) == DRINK_RECORD_RECENT_DAYS);
    assert(drink_fsm_advance(&fsm, snooze_end_ms - 1) == DRINK_FSM_OK);
    assert(drink_fsm_snapshot(&fsm, &state));
    assert(state.phase == DRINK_FSM_SNOOZED && state.next_reminder_ms == snooze_end_ms);
    assert(drink_fsm_advance(&fsm, snooze_end_ms) == DRINK_FSM_OK);
    assert(drink_fsm_snapshot(&fsm, &state));
    assert(state.phase == DRINK_FSM_REMINDING && state.round == 2 && state.confirmed_count == 1);
    assert_local(record.local, after.local);
}

/**
 * @brief Run record attribution regressions with sanitizer checks.
 * @return Zero after all assertions pass.
 */
int main(void)
{
    test_midnight_and_rollback();
    test_pending_records();
    test_recent_days();
    test_limits();
    test_timer_isolation();
    puts("drink record date tests passed");
    return 0;
}
