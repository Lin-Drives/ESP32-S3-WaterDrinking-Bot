/** @file
 * @brief Local calendar attribution for accepted drink confirmations.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "drink_clock.h"

#ifdef __cplusplus
extern "C" {
#endif

#define DRINK_RECORD_RECENT_DAYS 7

typedef enum {
    DRINK_RECORD_DATE_EMPTY,
    DRINK_RECORD_DATE_PENDING,
    DRINK_RECORD_DATE_OBSERVED,
    DRINK_RECORD_DATE_INFERRED,
} drink_record_date_status_t;

/* Zero-initialize once per accepted event. Keep the boot stamp with pending records. */
typedef struct {
    uint64_t boot_id;
    int64_t monotonic_ms;
    drink_datetime_t local; /* Whole local seconds, usable in OBSERVED or INFERRED state. */
    drink_record_date_status_t status;
} drink_record_date_t;

/* Zero-initialize once per boot. A nonzero boot_id marks the immutable first sample. */
typedef struct {
    uint64_t boot_id;
    int64_t monotonic_ms;
    drink_datetime_t local;
} drink_record_date_anchor_t;

/**
 * @brief Capture the local time at acceptance, or retain the monotonic stamp for later inference.
 * @param[in,out] record Zero-initialized attribution for this event, or its existing attribution on retry.
 * @param[in] boot_id Identity unique to this monotonic clock epoch, or zero if unknown.
 * @param[in] monotonic_ms Nonnegative confirmation time in monotonic milliseconds.
 * @param[in] reading Calendar reading for the confirmation instant, or NULL if unavailable.
 * @return True on the initial transition to observed or pending.
 * @note The caller supplies one attribution per accepted daily-mode event and excludes diagnostics.
 *       Existing attribution is preserved on retry. Event identity and storage are caller-owned.
 */
bool drink_record_date_capture(drink_record_date_t *record, uint64_t boot_id, int64_t monotonic_ms,
                               const drink_clock_reading_t *reading);

/**
 * @brief Retain the first trusted wall-clock sample of this boot for pending records.
 * @param[in,out] anchor Boot-local storage kept for the entire boot, initially zeroed.
 * @param[in] boot_id Nonzero identity unique to this monotonic clock epoch.
 * @param[in] monotonic_ms Nonnegative monotonic milliseconds paired with this sample.
 * @param[in] reading First trusted reading, for example a validated RTC read or verified clock setting.
 * @return True only when the anchor is latched. Invalid and later samples leave it unchanged.
 */
bool drink_record_date_latch_anchor(drink_record_date_anchor_t *anchor, uint64_t boot_id,
                                    int64_t monotonic_ms, const drink_clock_reading_t *reading);

/**
 * @brief Infer a pending event's local date from the first trusted sample in its boot.
 * @param[in,out] record Existing attribution. Only pending attribution can change.
 * @param[in] anchor First trusted sample from the current boot.
 * @return True only on transition to inferred, with no change on failure or retry.
 * @note A missing or different boot ID, reversed stamp, out-of-range calendar, or subsecond
 *       ambiguity across midnight keeps the record pending. Within a single date, the earlier
 *       possible wall-clock second is stored. Inference assumes continuous local calendar time.
 */
bool drink_record_date_resolve(drink_record_date_t *record, const drink_record_date_anchor_t *anchor);

/**
 * @brief List up to seven local calendar dates, starting with today and moving backward.
 * @param[in] reading Current clock reading, or NULL if unavailable.
 * @param[out] days Caller-owned array with room for DRINK_RECORD_RECENT_DAYS dates.
 * @return Number of dates written. Zero for an invalid reading or missing output, and fewer than
 *         seven when the range reaches January 1, 2000.
 * @note The unwritten tail is unchanged. Any date can be viewed again after clock correction.
 */
size_t drink_record_recent_dates(const drink_clock_reading_t *reading,
                                 drink_local_date_t days[DRINK_RECORD_RECENT_DAYS]);

#ifdef __cplusplus
}
#endif
