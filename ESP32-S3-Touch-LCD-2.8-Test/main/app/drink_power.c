/** @file
 * @brief Filter calibrated battery-terminal samples and debounce the power button.
 */
#include "drink_power.h"

#define POWER_MAX_SAMPLE_GAP_MS (2 * DRINK_POWER_SAMPLE_MS + 500)
#define POWER_MAX_KEY_GAP_MS (5 * DRINK_POWER_KEY_POLL_MS)

const drink_power_limits_t drink_power_limits = {
    .minimum_mv = 2500,
    .maximum_mv = 4600,
    .low = { .enter_mv = 3500, .exit_mv = 3620, .enter_ms = 5000, .exit_ms = 8000 },
    .critical = { .enter_mv = 3300, .exit_mv = 3420, .enter_ms = 3000, .exit_ms = 8000 },
};

/**
 * @brief Pick the middle voltage without changing the sample ring.
 * @param[in] values Full sample ring in millivolts.
 * @return The median millivolts.
 */
static uint16_t median(const uint16_t values[DRINK_POWER_FILTER_SAMPLES])
{
    uint16_t sorted[DRINK_POWER_FILTER_SAMPLES];
    for (unsigned i = 0; i < DRINK_POWER_FILTER_SAMPLES; ++i) {
        unsigned j = i;
        while (j > 0 && sorted[j - 1] > values[i]) {
            sorted[j] = sorted[j - 1];
            --j;
        }
        sorted[j] = values[i];
    }
    return sorted[DRINK_POWER_FILTER_SAMPLES / 2];
}

/**
 * @brief Advance one hysteresis band only while its transition remains qualified.
 * @param[in,out] dwell Current band and pending transition.
 * @param[in] band Thresholds and qualification durations.
 * @param[in] mv Filtered terminal voltage in millivolts.
 * @param[in] now_ms Monotonic sample timestamp in milliseconds.
 */
static void update_band(drink_power_dwell_t *dwell, drink_power_band_t band, uint16_t mv, int64_t now_ms)
{
    bool qualifies = dwell->active ? mv >= band.exit_mv : mv <= band.enter_mv;
    if (!qualifies) {
        dwell->changing = false;
        return;
    }
    if (!dwell->changing) {
        dwell->changing = true;
        dwell->since_ms = now_ms;
    }
    if (now_ms - dwell->since_ms >= (dwell->active ? band.exit_ms : band.enter_ms)) {
        dwell->active = !dwell->active;
        dwell->changing = false;
    }
}

/**
 * @brief Publish filtered voltage only with a full window of calibrated, plausible samples.
 * @param[in,out] monitor Boot-local filter state.
 * @param[in] limits Plausible range and hysteresis bands in millivolts and milliseconds.
 * @param[in] sample Terminal measurement and independently established source, if available.
 * @param[in] now_ms Monotonic sample timestamp in milliseconds.
 * @return The current voltage quality and advisory state.
 */
drink_power_view_t drink_power_observe(drink_power_monitor_t *monitor, const drink_power_limits_t *limits,
                                      drink_power_sample_t sample, int64_t now_ms)
{
    drink_power_view_t result = { .quality = sample.quality, .source = sample.source };
    if (sample.source == DRINK_POWER_SOURCE_NO_BATTERY) {
        result.quality = DRINK_POWER_NO_BATTERY;
    } else if (sample.quality == DRINK_POWER_VALID &&
               (sample.terminal_mv < limits->minimum_mv || sample.terminal_mv > limits->maximum_mv)) {
        result.quality = DRINK_POWER_OUT_OF_RANGE;
    }

    if (result.quality != DRINK_POWER_VALID || sample.source != monitor->source ||
        now_ms < monitor->last_ms || now_ms - monitor->last_ms > POWER_MAX_SAMPLE_GAP_MS) {
        *monitor = (drink_power_monitor_t){ .source = sample.source };
    }
    if (result.quality != DRINK_POWER_VALID) return result;
    monitor->last_ms = now_ms;
    monitor->samples[monitor->next] = sample.terminal_mv;
    monitor->next = (monitor->next + 1) % DRINK_POWER_FILTER_SAMPLES;
    if (monitor->count < DRINK_POWER_FILTER_SAMPLES) ++monitor->count;
    if (monitor->count < DRINK_POWER_FILTER_SAMPLES) {
        result.quality = DRINK_POWER_WAITING;
        return result;
    }

    result.terminal_mv = median(monitor->samples);
    update_band(&monitor->low, limits->low, result.terminal_mv, now_ms);
    update_band(&monitor->critical, limits->critical, result.terminal_mv, now_ms);
    result.level = monitor->critical.active ? DRINK_POWER_CRITICAL :
                   monitor->low.active ? DRINK_POWER_LOW : DRINK_POWER_NORMAL;
    return result;
}

/**
 * @brief Check whether to reduce idle backlight based on qualified terminal voltage.
 * @param[in] view Published voltage and source confidence.
 * @return True when a possibly battery-powered device has a valid low or critical reading.
 */
bool drink_power_economy(drink_power_view_t view)
{
    return view.quality == DRINK_POWER_VALID && view.level != DRINK_POWER_NORMAL &&
           (view.source == DRINK_POWER_SOURCE_UNKNOWN || view.source == DRINK_POWER_SOURCE_BATTERY);
}

/**
 * @brief Debounce both edges and qualify a complete long-press gesture.
 * @param[in,out] key UI-owned key state.
 * @param[in] pressed Raw logical key input.
 * @param[in] now_ms Monotonic key sample time in milliseconds.
 * @return True only on the confirmed release of an armed long press.
 */
bool drink_power_key_update(drink_power_key_t *key, bool pressed, int64_t now_ms)
{
    if (!key->initialized || now_ms < key->last_ms || now_ms - key->last_ms > POWER_MAX_KEY_GAP_MS) {
        *key = (drink_power_key_t){
            .initialized = true,
            .raw_pressed = pressed,
            .pressed = true,
            .changed_ms = now_ms,
        };
    }
    key->last_ms = now_ms;
    if (key->raw_pressed != pressed) {
        key->raw_pressed = pressed;
        key->changed_ms = now_ms;
    }
    if (key->pressed == pressed || now_ms - key->changed_ms < DRINK_POWER_KEY_DEBOUNCE_MS) return false;

    key->pressed = pressed;
    if (pressed) {
        key->pressed_ms = key->changed_ms;
        return false;
    }
    bool requested = key->armed && key->changed_ms - key->pressed_ms >= DRINK_POWER_KEY_HOLD_MS;
    key->armed = true;
    return requested;
}
