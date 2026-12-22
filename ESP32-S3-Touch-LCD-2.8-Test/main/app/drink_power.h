/** @file
 * @brief Portable battery-terminal monitor and power-key gesture detection.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define DRINK_POWER_SAMPLE_MS 100
#define DRINK_POWER_FILTER_SAMPLES 5
#define DRINK_POWER_KEY_POLL_MS 20
#define DRINK_POWER_KEY_DEBOUNCE_MS 60
#define DRINK_POWER_KEY_HOLD_MS 2000
#define DRINK_POWER_REQUEST_MS 1500

typedef enum {
    DRINK_POWER_SOURCE_UNKNOWN,
    DRINK_POWER_SOURCE_BATTERY,
    DRINK_POWER_SOURCE_EXTERNAL,
    DRINK_POWER_SOURCE_NO_BATTERY,
} drink_power_source_t;

typedef enum {
    DRINK_POWER_WAITING,
    DRINK_POWER_VALID,
    DRINK_POWER_NO_CALIBRATION,
    DRINK_POWER_READ_ERROR,
    DRINK_POWER_OUT_OF_RANGE,
    DRINK_POWER_NO_BATTERY,
} drink_power_quality_t;

typedef enum {
    DRINK_POWER_NORMAL,
    DRINK_POWER_LOW,
    DRINK_POWER_CRITICAL,
    DRINK_POWER_CUTOFF,
} drink_power_level_t;

typedef struct {
    drink_power_quality_t quality;
    drink_power_source_t source;
    uint16_t terminal_mv;
} drink_power_sample_t;

typedef struct {
    uint16_t terminal_mv;
    drink_power_level_t level;
    drink_power_quality_t quality;
    drink_power_source_t source;
} drink_power_view_t;

typedef struct {
    uint16_t enter_mv;
    uint16_t exit_mv;
    uint16_t enter_ms;
    uint16_t exit_ms;
} drink_power_band_t;

typedef struct {
    uint16_t minimum_mv;
    uint16_t maximum_mv;
    drink_power_band_t low;
    drink_power_band_t critical;
    drink_power_band_t cutoff;
} drink_power_limits_t;

typedef struct {
    int64_t since_ms;
    bool active;
    bool changing;
} drink_power_dwell_t;

typedef struct {
    int64_t last_ms;
    drink_power_source_t source;
    uint16_t samples[DRINK_POWER_FILTER_SAMPLES];
    uint8_t count;
    uint8_t next;
    drink_power_dwell_t low;
    drink_power_dwell_t critical;
    drink_power_dwell_t cutoff;
} drink_power_monitor_t;

typedef struct {
    int64_t last_ms;
    int64_t changed_ms;
    int64_t pressed_ms;
    bool raw_pressed;
    bool pressed;
    bool armed;
    bool initialized;
} drink_power_key_t;

extern const drink_power_limits_t drink_power_limits;

/**
 * @brief Average a terminal sample window and qualify low-voltage states by time and hysteresis.
 * @param[in,out] monitor Boot-local, initially zeroed filter state.
 * @param[in] limits Board advisory thresholds in millivolts and milliseconds.
 * @param[in] sample Calibrated terminal voltage and independently established source, if any.
 * @param[in] now_ms Monotonic sample timestamp in milliseconds.
 * @return Voltage and advisory state for publication. Only valid views carry a voltage.
 */
drink_power_view_t drink_power_observe(drink_power_monitor_t *monitor, const drink_power_limits_t *limits,
                                      drink_power_sample_t sample, int64_t now_ms);

/**
 * @brief Check whether the current view calls for lower idle backlight brightness.
 * @param[in] view Published battery-terminal view.
 * @return True for a valid low, critical or cutoff reading when the source may be the battery.
 */
bool drink_power_economy(drink_power_view_t view);

/**
 * @brief Check whether the filtered terminal voltage has entered the cutoff band.
 * @param[in] view Published battery-terminal view.
 * @return True when a possibly battery-powered device should save state and release the latch.
 */
bool drink_power_cutoff(drink_power_view_t view);

/**
 * @brief Emit one shutdown gesture on release after a new, debounced long press.
 * @param[in,out] key Boot-local, initially zeroed key state.
 * @param[in] pressed Most recent physical key level as a logical press.
 * @param[in] now_ms Monotonic sample timestamp in milliseconds.
 * @return True once for a qualifying press followed by a stable release.
 * @note A boot hold and a gap in polling both require a new stable release before arming.
 */
bool drink_power_key_update(drink_power_key_t *key, bool pressed, int64_t now_ms);

#ifdef __cplusplus
}
#endif
