/** @file
 * @brief User settings and their App-owned NVS persistence interface.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define DRINK_SETTINGS_MIN_MINUTES 10
#define DRINK_SETTINGS_MAX_MINUTES 120
#define DRINK_SETTINGS_STEP_MINUTES 5
#define DRINK_SETTINGS_DEFAULT_MINUTES 60

typedef enum {
    DRINK_STYLE_GENTLE = 0,
    DRINK_STYLE_PLAYFUL = 1,
    DRINK_STYLE_BRIEF = 2,
    DRINK_STYLE_COUNT,
} drink_style_t;

typedef enum {
    DRINK_VOLUME_MEDIUM = 0,
    DRINK_VOLUME_LOW,
    DRINK_VOLUME_HIGH,
    DRINK_VOLUME_MUTED,
    DRINK_VOLUME_COUNT,
} drink_volume_t;

typedef struct {
    uint8_t interval_minutes;
    drink_style_t style;
    drink_volume_t volume;
} drink_settings_t;

typedef enum {
    DRINK_SETTINGS_LOADED,
    DRINK_SETTINGS_DEFAULT_MISSING,
    DRINK_SETTINGS_DEFAULT_INVALID,
    DRINK_SETTINGS_DEFAULT_VERSION,
    DRINK_SETTINGS_DEFAULT_UNAVAILABLE,
} drink_settings_load_result_t;

typedef enum {
    DRINK_SETTINGS_SAVED,
    DRINK_SETTINGS_UNCHANGED,
    DRINK_SETTINGS_INVALID,
    DRINK_SETTINGS_WRITE_UNAVAILABLE,
    DRINK_SETTINGS_WRITE_FAILED,
    DRINK_SETTINGS_TEST_MODE,
} drink_settings_save_result_t;

/* App-owned storage. Only modify its fields via the functions below. */
typedef struct {
    drink_settings_t active;
    drink_settings_load_result_t load_result;
    bool needs_repair;
} drink_settings_store_t;

/**
 * @brief Initialize NVS and load user settings, falling back to defaults on read failure.
 * @param[out] store Receives the active settings and diagnostic load result.
 * @note Call once from the owning task. This function never erases the NVS partition.
 */
void drink_settings_load(drink_settings_store_t *store);

/**
 * @brief Validate and persist the settings together, then update the active values.
 * @param[in,out] store Settings initialized by drink_settings_load().
 * @param[in] proposed User settings to save.
 * @return Save outcome. An error leaves the in-memory active values unchanged.
 * @note Unchanged settings skip writes unless repairing an invalid record or retrying a write.
 */
drink_settings_save_result_t drink_settings_save(drink_settings_store_t *store, drink_settings_t proposed);

#ifdef __cplusplus
}
#endif
