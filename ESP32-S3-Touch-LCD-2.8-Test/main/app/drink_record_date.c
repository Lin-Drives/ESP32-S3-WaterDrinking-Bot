/** @file
 * @brief Attribute confirmations and enumerate recent days without changing clocks or reminder timing.
 */
#include "drink_record_date.h"

#define MS_PER_SECOND 1000
#define SECONDS_PER_DAY 86400U

/**
 * @brief Capture an accepted event's local calendar or its pending monotonic stamp.
 * @param[in,out] record Attribution slot belonging to this event.
 * @param[in] boot_id Identity of the monotonic clock epoch, or zero if unavailable.
 * @param[in] monotonic_ms Nonnegative monotonic milliseconds at acceptance.
 * @param[in] reading Wall-clock reading for the same instant, or NULL if unavailable.
 * @return True only when an empty attribution was initialized.
 */
bool drink_record_date_capture(drink_record_date_t *record, uint64_t boot_id, int64_t monotonic_ms,
                               const drink_clock_reading_t *reading)
{
    if (record == NULL || record->status != DRINK_RECORD_DATE_EMPTY || monotonic_ms < 0) return false;

    *record = (drink_record_date_t){
        .boot_id = boot_id,
        .monotonic_ms = monotonic_ms,
        .status = DRINK_RECORD_DATE_PENDING,
    };
    if (reading != NULL && reading->valid && drink_datetime_valid(reading->local)) {
        record->local = reading->local;
        record->status = DRINK_RECORD_DATE_OBSERVED;
    }
    return true;
}

/**
 * @brief Pair the first trusted local calendar reading with its monotonic stamp.
 * @param[in,out] anchor Boot-local storage, initially zeroed.
 * @param[in] boot_id Nonzero identity of the monotonic clock epoch.
 * @param[in] monotonic_ms Nonnegative monotonic milliseconds at sampling.
 * @param[in] reading Validated wall-clock reading for that sample.
 * @return True only when the anchor is latched.
 */
bool drink_record_date_latch_anchor(drink_record_date_anchor_t *anchor, uint64_t boot_id,
                                    int64_t monotonic_ms, const drink_clock_reading_t *reading)
{
    if (anchor == NULL || anchor->boot_id != 0 || boot_id == 0 || monotonic_ms < 0 ||
        reading == NULL || !reading->valid || !drink_datetime_valid(reading->local)) {
        return false;
    }

    *anchor = (drink_record_date_anchor_t){
        .boot_id = boot_id,
        .monotonic_ms = monotonic_ms,
        .local = reading->local,
    };
    return true;
}

/**
 * @brief Infer a pending event's local time when its possible seconds fall on a single date.
 * @param[in,out] record Pending attribution and the original monotonic stamp.
 * @param[in] anchor First trusted sample from the same boot.
 * @return True only when pending attribution becomes inferred.
 */
bool drink_record_date_resolve(drink_record_date_t *record, const drink_record_date_anchor_t *anchor)
{
    if (record == NULL || anchor == NULL || record->status != DRINK_RECORD_DATE_PENDING ||
        record->boot_id == 0 || record->boot_id != anchor->boot_id ||
        record->monotonic_ms < 0 || record->monotonic_ms > anchor->monotonic_ms) {
        return false;
    }

    int64_t elapsed_ms = anchor->monotonic_ms - record->monotonic_ms;
    bool fractional = elapsed_ms % MS_PER_SECOND != 0;
    int64_t seconds_back = elapsed_ms / MS_PER_SECOND + fractional;
    drink_datetime_t earliest = anchor->local;
    if (seconds_back > UINT32_MAX || !drink_datetime_subtract(&earliest, (uint32_t)seconds_back)) {
        return false;
    }
    if (fractional && earliest.hour == 23 && earliest.minute == 59 && earliest.second == 59) {
        return false;
    }

    record->local = earliest;
    record->status = DRINK_RECORD_DATE_INFERRED;
    return true;
}

/**
 * @brief Walk backward through today and the previous supported days.
 * @param[in] reading Current trusted clock reading, or NULL if unavailable.
 * @param[out] days Caller-owned output with room for seven dates.
 * @return Number of entries written, newest first.
 */
size_t drink_record_recent_dates(const drink_clock_reading_t *reading,
                                 drink_local_date_t days[DRINK_RECORD_RECENT_DAYS])
{
    drink_datetime_t day = {0};
    if (days == NULL || !drink_clock_local_date(reading, &day.date)) return 0;

    size_t count = 0;
    do {
        days[count++] = day.date;
    } while (count < DRINK_RECORD_RECENT_DAYS && drink_datetime_subtract(&day, SECONDS_PER_DAY));
    return count;
}
