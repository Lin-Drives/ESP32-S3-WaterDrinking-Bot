/** @file
 * @brief Local calendar values and the approval state for on-demand clock setting.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define DRINK_CLOCK_PACKET_SIZE 8
#define DRINK_CLOCK_WINDOW_MS INT64_C(60000)

typedef struct {
    uint16_t year;
    uint8_t month;
    uint8_t day;
} drink_local_date_t;

typedef struct {
    drink_local_date_t date;
    uint8_t hour;
    uint8_t minute;
    uint8_t second;
} drink_datetime_t;

typedef struct {
    bool valid;
    drink_datetime_t local;
} drink_clock_reading_t;

typedef enum {
    DRINK_CLOCK_IDLE,
    DRINK_CLOCK_WAITING,
    DRINK_CLOCK_CANDIDATE,
    DRINK_CLOCK_EXPIRED,
    DRINK_CLOCK_SAVED,
    DRINK_CLOCK_RADIO_ERROR,
    DRINK_CLOCK_RTC_ERROR,
} drink_clock_phase_t;

typedef struct {
    drink_clock_phase_t phase;
    uint32_t request;
    int64_t deadline_ms;
    int64_t received_ms;
    drink_datetime_t candidate;
} drink_clock_sync_t;

/**
 * @brief Validate a Gregorian local date and time in the RTC's 2000–2099 range.
 * @param[in] local Calendar value to check.
 * @return True for a representable calendar value.
 */
bool drink_datetime_valid(drink_datetime_t local);

/**
 * @brief Get the weekday of a validated date.
 * @param[in] date Valid local date.
 * @return Weekday from Sunday (0) to Saturday (6).
 */
unsigned drink_date_weekday(drink_local_date_t date);

/**
 * @brief Advance a local calendar by elapsed seconds with no timezone conversion.
 * @param[in,out] local Calendar value to advance.
 * @param[in] seconds Elapsed seconds.
 * @return True if the result is still within the supported calendar.
 */
bool drink_datetime_add(drink_datetime_t *local, uint32_t seconds);

/**
 * @brief Move a local calendar backward by whole seconds with no timezone conversion.
 * @param[in,out] local Calendar value, updated only on success.
 * @param[in] seconds Elapsed seconds to subtract.
 * @return True if the input and result are both in the supported calendar.
 */
bool drink_datetime_subtract(drink_datetime_t *local, uint32_t seconds);

/**
 * @brief Get the local natural day from a trusted, representable clock reading.
 * @param[in] reading App-owned clock snapshot, or NULL when unavailable.
 * @param[out] date Local day, written only when a valid reading and output are provided.
 * @return True when a trusted local date is available.
 */
bool drink_clock_local_date(const drink_clock_reading_t *reading, drink_local_date_t *date);

/**
 * @brief Decode the version-one BLE packet as a local calendar value.
 * @param[in] packet Bytes starting with version and little-endian year.
 * @param[in] size Number of bytes received.
 * @param[out] local Validated decoded value.
 * @return True when the packet and calendar fields are valid.
 */
bool drink_clock_decode(const uint8_t *packet, size_t size, drink_datetime_t *local);

/**
 * @brief Open a new local approval window.
 * @param[out] sync App-owned window state.
 * @param[in] request UI sequence identifying this opening.
 * @param[in] now_ms Current monotonic milliseconds.
 */
void drink_clock_open(drink_clock_sync_t *sync, uint32_t request, int64_t now_ms);

/**
 * @brief Check whether the current phase allows submission or approval.
 * @param[in] sync App-owned window state.
 * @return True throughout the waiting and candidate phases.
 */
bool drink_clock_active(const drink_clock_sync_t *sync);

/**
 * @brief Keep the first valid proposal immutable for local approval.
 * @param[in,out] sync App-owned window state.
 * @param[in] local Candidate wall time.
 * @param[in] received_ms Monotonic receipt time in milliseconds.
 * @return True if the proposal was accepted for display.
 */
bool drink_clock_propose(drink_clock_sync_t *sync, drink_datetime_t local, int64_t received_ms);

/**
 * @brief Consume the shown candidate after approval of this exact window.
 * @param[in,out] sync App-owned window state.
 * @param[in] request UI sequence shown with this candidate.
 * @param[in] now_ms Current monotonic milliseconds.
 * @param[out] local Candidate advanced by elapsed whole seconds.
 * @return True once per valid, unexpired approval.
 */
bool drink_clock_confirm(drink_clock_sync_t *sync, uint32_t request, int64_t now_ms,
                         drink_datetime_t *local);

/**
 * @brief Close a window and discard its candidate.
 * @param[in,out] sync App-owned window state.
 * @param[in] phase Reason to display after closing.
 */
void drink_clock_close(drink_clock_sync_t *sync, drink_clock_phase_t phase);

#ifdef __cplusplus
}
#endif
