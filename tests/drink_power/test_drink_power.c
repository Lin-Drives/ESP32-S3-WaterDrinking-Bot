/** @file
 * @brief Inject battery-terminal samples and power-button edges into the portable power policy.
 */
#include <assert.h>
#include <stdio.h>

#include "drink_power.h"

/**
 * @brief Feed one voltage measurement to the monitor.
 * @param[in,out] monitor Voltage filter state.
 * @param[in] mv Terminal voltage in millivolts.
 * @param[in] now_ms Sample time in milliseconds.
 * @return Resulting filtered view.
 */
static drink_power_view_t sample_at(drink_power_monitor_t *monitor, uint16_t mv, int64_t now_ms)
{
    return drink_power_observe(monitor, &drink_power_limits,
                               (drink_power_sample_t){ DRINK_POWER_VALID, DRINK_POWER_SOURCE_UNKNOWN, mv },
                               now_ms);
}

/**
 * @brief Hold one terminal voltage across a run of 100 ms samples.
 * @param[in,out] monitor Voltage filter state.
 * @param[in] mv Terminal voltage in millivolts.
 * @param[in,out] now_ms Next sample timestamp in milliseconds.
 * @param[in] duration_ms Inclusive span of this hold, in milliseconds.
 * @return Last filtered view in the hold.
 */
static drink_power_view_t hold(drink_power_monitor_t *monitor, uint16_t mv, int64_t *now_ms, int duration_ms)
{
    drink_power_view_t view = {0};
    int64_t end_ms = *now_ms + duration_ms;
    for (; *now_ms <= end_ms; *now_ms += DRINK_POWER_SAMPLE_MS) {
        view = sample_at(monitor, mv, *now_ms);
    }
    return view;
}

/**
 * @brief Keep sampling until the published level changes or the wait expires.
 * @param[in,out] monitor Voltage filter state.
 * @param[in] mv Terminal voltage in millivolts.
 * @param[in,out] now_ms Next sample timestamp in milliseconds.
 * @param[in] level Level to leave.
 * @param[in] limit_ms Maximum wait after the first sample of this hold.
 * @return Last filtered view.
 */
static drink_power_view_t hold_until_level(drink_power_monitor_t *monitor, uint16_t mv, int64_t *now_ms,
                                           drink_power_level_t level, int limit_ms)
{
    drink_power_view_t view = sample_at(monitor, mv, *now_ms);
    int64_t start_ms = *now_ms;
    *now_ms += DRINK_POWER_SAMPLE_MS;
    while (view.quality == DRINK_POWER_VALID && view.level == level && *now_ms - start_ms <= limit_ms) {
        view = sample_at(monitor, mv, *now_ms);
        *now_ms += DRINK_POWER_SAMPLE_MS;
    }
    return view;
}

/** @brief Verify warmup, the sliding average, three undervoltage bands, and their recovery. */
static void voltage_curve(void)
{
    drink_power_monitor_t monitor = {0};
    int64_t now_ms = 0;
    for (int i = 0; i < 4; ++i, now_ms += DRINK_POWER_SAMPLE_MS) {
        assert(sample_at(&monitor, 3900, now_ms).quality == DRINK_POWER_WAITING);
    }
    assert(sample_at(&monitor, 3900, now_ms).terminal_mv == 3900);
    now_ms += DRINK_POWER_SAMPLE_MS;
    assert(sample_at(&monitor, 2600, now_ms).terminal_mv == 3640);
    now_ms += DRINK_POWER_SAMPLE_MS;
    assert(hold(&monitor, 3900, &now_ms, 400).terminal_mv == 3900);

    int64_t qualified_ms = -1;
    drink_power_view_t view = {0};
    for (int i = 0; i < 5; ++i, now_ms += DRINK_POWER_SAMPLE_MS) {
        view = sample_at(&monitor, 3100, now_ms);
        if (qualified_ms < 0 && view.quality == DRINK_POWER_VALID && view.terminal_mv <= 3200) {
            qualified_ms = now_ms;
        }
    }
    assert(view.terminal_mv == 3100 && view.level == DRINK_POWER_NORMAL && qualified_ms >= 0);
    view = hold_until_level(&monitor, 3100, &now_ms, DRINK_POWER_NORMAL, 6000);
    assert(view.level == DRINK_POWER_LOW && now_ms - DRINK_POWER_SAMPLE_MS - qualified_ms >= 5000);
    assert(drink_power_economy(view) && !drink_power_cutoff(view));

    qualified_ms = -1;
    for (int i = 0; i < 5; ++i, now_ms += DRINK_POWER_SAMPLE_MS) {
        view = sample_at(&monitor, 2950, now_ms);
        if (qualified_ms < 0 && view.terminal_mv <= 3000) qualified_ms = now_ms;
    }
    assert(view.terminal_mv == 2950 && view.level == DRINK_POWER_LOW && qualified_ms >= 0);
    view = hold_until_level(&monitor, 2950, &now_ms, DRINK_POWER_LOW, 4000);
    assert(view.level == DRINK_POWER_CRITICAL && now_ms - DRINK_POWER_SAMPLE_MS - qualified_ms >= 3000);
    assert(!drink_power_cutoff(view));

    qualified_ms = -1;
    for (int i = 0; i < 5; ++i, now_ms += DRINK_POWER_SAMPLE_MS) {
        view = sample_at(&monitor, 2750, now_ms);
        if (qualified_ms < 0 && view.terminal_mv <= 2800) qualified_ms = now_ms;
    }
    assert(view.terminal_mv == 2750 && view.level == DRINK_POWER_CRITICAL && qualified_ms >= 0);
    view = hold_until_level(&monitor, 2750, &now_ms, DRINK_POWER_CRITICAL, 4000);
    assert(view.level == DRINK_POWER_CUTOFF && now_ms - DRINK_POWER_SAMPLE_MS - qualified_ms >= 3000);
    assert(drink_power_cutoff(view));

    qualified_ms = -1;
    for (int i = 0; i < 5; ++i, now_ms += DRINK_POWER_SAMPLE_MS) {
        view = sample_at(&monitor, 2950, now_ms);
        if (qualified_ms < 0 && view.level == DRINK_POWER_CUTOFF && view.terminal_mv >= 2920) {
            qualified_ms = now_ms;
        }
    }
    assert(view.terminal_mv == 2950);
    if (view.level == DRINK_POWER_CUTOFF) {
        view = hold_until_level(&monitor, 2950, &now_ms, DRINK_POWER_CUTOFF, 9000);
    }
    assert(view.level == DRINK_POWER_CRITICAL);
    if (qualified_ms >= 0) assert(now_ms - DRINK_POWER_SAMPLE_MS - qualified_ms >= 8000);

    qualified_ms = -1;
    for (int i = 0; i < 5; ++i, now_ms += DRINK_POWER_SAMPLE_MS) {
        view = sample_at(&monitor, 3200, now_ms);
        if (qualified_ms < 0 && view.level == DRINK_POWER_CRITICAL && view.terminal_mv >= 3120) {
            qualified_ms = now_ms;
        }
    }
    assert(view.terminal_mv == 3200);
    if (view.level == DRINK_POWER_CRITICAL) {
        view = hold_until_level(&monitor, 3200, &now_ms, DRINK_POWER_CRITICAL, 9000);
    }
    assert(view.level == DRINK_POWER_LOW);
    if (qualified_ms >= 0) assert(now_ms - DRINK_POWER_SAMPLE_MS - qualified_ms >= 8000);

    qualified_ms = -1;
    for (int i = 0; i < 5; ++i, now_ms += DRINK_POWER_SAMPLE_MS) {
        view = sample_at(&monitor, 3400, now_ms);
        if (qualified_ms < 0 && view.level == DRINK_POWER_LOW && view.terminal_mv >= 3320) {
            qualified_ms = now_ms;
        }
    }
    assert(view.terminal_mv == 3400);
    if (view.level == DRINK_POWER_LOW) {
        view = hold_until_level(&monitor, 3400, &now_ms, DRINK_POWER_LOW, 9000);
    }
    assert(view.level == DRINK_POWER_NORMAL);
    if (qualified_ms >= 0) assert(now_ms - DRINK_POWER_SAMPLE_MS - qualified_ms >= 8000);
}

/** @brief Verify that invalid samples, gaps and source changes clear all stale readings. */
static void quality_and_source(void)
{
    drink_power_monitor_t monitor = {0};
    int64_t now_ms = 0;
    drink_power_view_t view = hold(&monitor, 3100, &now_ms, 400);
    assert(view.quality == DRINK_POWER_VALID);
    view = hold(&monitor, 3100, &now_ms, 5000);
    assert(drink_power_economy(view));

    drink_power_sample_t incoming = { DRINK_POWER_NO_CALIBRATION, DRINK_POWER_SOURCE_UNKNOWN, 3090 };
    view = drink_power_observe(&monitor, &drink_power_limits, incoming, now_ms);
    assert(view.quality == DRINK_POWER_NO_CALIBRATION && !view.terminal_mv && !drink_power_economy(view));
    now_ms += DRINK_POWER_SAMPLE_MS;
    assert(sample_at(&monitor, 3090, now_ms).quality == DRINK_POWER_WAITING);

    incoming.quality = DRINK_POWER_READ_ERROR;
    now_ms += DRINK_POWER_SAMPLE_MS;
    view = drink_power_observe(&monitor, &drink_power_limits, incoming, now_ms);
    assert(view.quality == DRINK_POWER_READ_ERROR && !view.terminal_mv);

    now_ms += DRINK_POWER_SAMPLE_MS;
    assert(sample_at(&monitor, 0, now_ms).quality == DRINK_POWER_OUT_OF_RANGE);
    now_ms += DRINK_POWER_SAMPLE_MS;
    assert(sample_at(&monitor, 5000, now_ms).quality == DRINK_POWER_OUT_OF_RANGE);
    now_ms += DRINK_POWER_SAMPLE_MS;
    assert(sample_at(&monitor, 3090, now_ms).quality == DRINK_POWER_WAITING);
    now_ms += 2600;
    assert(sample_at(&monitor, 3090, now_ms).quality == DRINK_POWER_WAITING);

    incoming.quality = DRINK_POWER_VALID;
    incoming.source = DRINK_POWER_SOURCE_NO_BATTERY;
    now_ms += DRINK_POWER_SAMPLE_MS;
    view = drink_power_observe(&monitor, &drink_power_limits, incoming, now_ms);
    assert(view.quality == DRINK_POWER_NO_BATTERY && !view.terminal_mv);

    incoming.source = DRINK_POWER_SOURCE_EXTERNAL;
    incoming.terminal_mv = 2950;
    view = hold(&monitor, 2950, &now_ms, 0);
    for (int i = 0; i < 4; ++i) {
        view = drink_power_observe(&monitor, &drink_power_limits, incoming, now_ms);
        now_ms += DRINK_POWER_SAMPLE_MS;
    }
    for (int elapsed = 0; elapsed <= 10000; elapsed += DRINK_POWER_SAMPLE_MS) {
        view = drink_power_observe(&monitor, &drink_power_limits, incoming, now_ms);
        now_ms += DRINK_POWER_SAMPLE_MS;
    }
    assert(view.quality == DRINK_POWER_VALID && view.level == DRINK_POWER_CRITICAL && view.terminal_mv == 2950);
    assert(!drink_power_economy(view) && !drink_power_cutoff(view));

    incoming.source = DRINK_POWER_SOURCE_UNKNOWN;
    view = drink_power_observe(&monitor, &drink_power_limits,
                               (drink_power_sample_t){ DRINK_POWER_VALID, DRINK_POWER_SOURCE_UNKNOWN, 3680 },
                               now_ms);
    assert(view.quality == DRINK_POWER_WAITING);
}

/**
 * @brief Hold the key level over consecutive UI polls.
 * @param[in,out] key Gesture state.
 * @param[in,out] now Next timestamp to sample in milliseconds.
 * @param[in] pressed Current physical key level as a press.
 * @param[in] duration Duration of this level in milliseconds.
 * @return Number of shutdown gestures emitted.
 */
static unsigned key_level(drink_power_key_t *key, int64_t *now, bool pressed, int duration)
{
    unsigned events = 0;
    for (int elapsed = 0; elapsed < duration; elapsed += DRINK_POWER_KEY_POLL_MS) {
        events += drink_power_key_update(key, pressed, *now);
        *now += DRINK_POWER_KEY_POLL_MS;
    }
    return events;
}

/** @brief Verify boot holds, debounce, the exact long-press boundary, and stalled sampling. */
static void key_gestures(void)
{
    drink_power_key_t key = {0};
    int64_t now = 0;
    assert(key_level(&key, &now, true, 3000) == 0);
    assert(key_level(&key, &now, false, 100) == 0);
    assert(key_level(&key, &now, true, 40) == 0);
    assert(key_level(&key, &now, false, 100) == 0);
    assert(key_level(&key, &now, true, DRINK_POWER_KEY_HOLD_MS - 20) == 0);
    assert(key_level(&key, &now, false, 100) == 0);
    assert(key_level(&key, &now, true, DRINK_POWER_KEY_HOLD_MS) == 0);
    assert(key_level(&key, &now, false, 60) == 0);
    assert(key_level(&key, &now, false, 200) == 1);
    assert(key_level(&key, &now, true, DRINK_POWER_KEY_HOLD_MS) == 0);
    now += 150;
    assert(key_level(&key, &now, false, 100) == 0);
    assert(key_level(&key, &now, true, DRINK_POWER_KEY_HOLD_MS) == 0);
    assert(key_level(&key, &now, false, 100) == 1);
}

/** @brief Execute the portable power tests.
 * @return Zero after all assertions pass.
 */
int main(void)
{
    voltage_curve();
    quality_and_source();
    key_gestures();
    puts("drink_power: voltage curve, quality, source uncertainty and key boundaries passed");
    return 0;
}
