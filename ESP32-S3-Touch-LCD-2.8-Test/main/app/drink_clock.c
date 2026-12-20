/** @file
 * @brief Gregorian calendar helpers and the bounded approval window.
 */
#include "drink_clock.h"

#define FIRST_YEAR 2000U
#define LAST_YEAR 2099U
#define SECONDS_PER_DAY 86400U
#define CALENDAR_DAYS 36525U

/**
 * @brief Find the length of a valid month in the supported century.
 * @param[in] year Year between 2000 and 2099.
 * @param[in] month Month from 1 to 12.
 * @return Days in the month.
 */
static unsigned month_days(unsigned year, unsigned month)
{
    static const uint8_t days[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    return days[month - 1] + (month == 2 && year % 4 == 0);
}

/**
 * @brief Validate a Gregorian local date and time in the RTC's supported century.
 * @param[in] local Calendar value to check.
 * @return True for a representable calendar value.
 */
bool drink_datetime_valid(drink_datetime_t local)
{
    drink_local_date_t date = local.date;
    return date.year >= FIRST_YEAR && date.year <= LAST_YEAR && date.month >= 1 && date.month <= 12 &&
           date.day >= 1 && date.day <= month_days(date.year, date.month) &&
           local.hour < 24 && local.minute < 60 && local.second < 60;
}

/**
 * @brief Count days since January 1, 2000.
 * @param[in] date Valid local date.
 * @return Zero-based day index.
 */
static unsigned day_index(drink_local_date_t date)
{
    unsigned years = date.year - FIRST_YEAR;
    unsigned days = 365U * years + (years + 3U) / 4U;
    for (unsigned month = 1; month < date.month; ++month) {
        days += month_days(date.year, month);
    }
    return days + date.day - 1;
}

/**
 * @brief Find the weekday of a validated local date.
 * @param[in] date Valid local date.
 * @return Weekday from Sunday (0) to Saturday (6).
 */
unsigned drink_date_weekday(drink_local_date_t date)
{
    return (day_index(date) + 6U) % 7U;
}

/**
 * @brief Count whole seconds since the start of a validated local day.
 * @param[in] local Valid local date and time.
 * @return Seconds from 0 to 86399.
 */
static unsigned seconds_of_day(drink_datetime_t local)
{
    return local.hour * 3600U + local.minute * 60U + local.second;
}

/**
 * @brief Convert a supported day index and seconds within that day into a local calendar.
 * @param[in] days Days since January 1, 2000, below CALENDAR_DAYS.
 * @param[in] seconds Seconds since midnight, below SECONDS_PER_DAY.
 * @return Corresponding local date and time.
 */
static drink_datetime_t datetime_from_index(unsigned days, unsigned seconds)
{
    unsigned year = FIRST_YEAR;
    unsigned year_days = 366;
    while (days >= year_days) {
        days -= year_days;
        year_days = 365U + (++year % 4 == 0);
    }
    unsigned month = 1;
    while (days >= month_days(year, month)) {
        days -= month_days(year, month);
        ++month;
    }
    return (drink_datetime_t){
        .date = { .year = year, .month = month, .day = days + 1 },
        .hour = seconds / 3600U,
        .minute = seconds / 60U % 60U,
        .second = seconds % 60U,
    };
}

/**
 * @brief Advance a local calendar by elapsed seconds.
 * @param[in,out] local Calendar value, updated only on success.
 * @param[in] seconds Elapsed seconds.
 * @return True if advanced within the supported century.
 */
bool drink_datetime_add(drink_datetime_t *local, uint32_t seconds)
{
    if (local == NULL || !drink_datetime_valid(*local)) return false;
    uint64_t elapsed = (uint64_t)seconds_of_day(*local) + seconds;
    unsigned days = day_index(local->date) + (unsigned)(elapsed / SECONDS_PER_DAY);
    if (days >= CALENDAR_DAYS) return false;

    *local = datetime_from_index(days, elapsed % SECONDS_PER_DAY);
    return true;
}

/**
 * @brief Subtract whole seconds using the same local calendar as forward stepping.
 * @param[in,out] local Calendar value, updated only on success.
 * @param[in] seconds Elapsed seconds to subtract.
 * @return True if the input and result are both in range.
 */
bool drink_datetime_subtract(drink_datetime_t *local, uint32_t seconds)
{
    if (local == NULL || !drink_datetime_valid(*local)) return false;
    uint32_t elapsed = day_index(local->date) * SECONDS_PER_DAY + seconds_of_day(*local);
    if (seconds > elapsed) return false;

    elapsed -= seconds;
    *local = datetime_from_index(elapsed / SECONDS_PER_DAY, elapsed % SECONDS_PER_DAY);
    return true;
}

/**
 * @brief Get the local natural day from a trusted, representable clock reading.
 * @param[in] reading App-owned clock snapshot, or NULL when unavailable.
 * @param[out] date Local day, written only for a valid reading with an output.
 * @return True when a trusted local date is available.
 */
bool drink_clock_local_date(const drink_clock_reading_t *reading, drink_local_date_t *date)
{
    if (reading == NULL || date == NULL || !reading->valid || !drink_datetime_valid(reading->local)) {
        return false;
    }
    *date = reading->local.date;
    return true;
}

/**
 * @brief Validate the compact version-one calendar packet.
 * @param[in] packet Candidate bytes received over GATT.
 * @param[in] size Number of bytes received.
 * @param[out] local Validated decoded value.
 * @return True when length, version and calendar fields are valid.
 */
bool drink_clock_decode(const uint8_t *packet, size_t size, drink_datetime_t *local)
{
    if (size != DRINK_CLOCK_PACKET_SIZE || packet[0] != 1) return false;
    drink_datetime_t decoded = {
        .date = { .year = (uint16_t)(packet[1] | (packet[2] << 8)),
                  .month = packet[3], .day = packet[4] },
        .hour = packet[5],
        .minute = packet[6],
        .second = packet[7],
    };
    if (!drink_datetime_valid(decoded)) return false;
    *local = decoded;
    return true;
}

/**
 * @brief Open a fresh local approval window.
 * @param[out] sync App-owned window state.
 * @param[in] request UI sequence identifying this opening.
 * @param[in] now_ms Current monotonic milliseconds.
 */
void drink_clock_open(drink_clock_sync_t *sync, uint32_t request, int64_t now_ms)
{
    *sync = (drink_clock_sync_t){
        .phase = DRINK_CLOCK_WAITING,
        .request = request,
        .deadline_ms = now_ms + DRINK_CLOCK_WINDOW_MS,
    };
}

/**
 * @brief Tell whether a window is still in progress.
 * @param[in] sync App-owned window state.
 * @return True during waiting or approval.
 */
bool drink_clock_active(const drink_clock_sync_t *sync)
{
    return sync->phase == DRINK_CLOCK_WAITING || sync->phase == DRINK_CLOCK_CANDIDATE;
}

/**
 * @brief Latch a single in-window proposal for display.
 * @param[in,out] sync App-owned window state.
 * @param[in] local Candidate wall time.
 * @param[in] received_ms Monotonic receipt time in milliseconds.
 * @return True if the proposal was accepted for display.
 */
bool drink_clock_propose(drink_clock_sync_t *sync, drink_datetime_t local, int64_t received_ms)
{
    if (sync->phase != DRINK_CLOCK_WAITING || received_ms >= sync->deadline_ms ||
        received_ms < sync->deadline_ms - DRINK_CLOCK_WINDOW_MS || !drink_datetime_valid(local)) {
        return false;
    }
    sync->candidate = local;
    sync->received_ms = received_ms;
    sync->phase = DRINK_CLOCK_CANDIDATE;
    return true;
}

/**
 * @brief Consume an unexpired proposal matching the UI's window.
 * @param[in,out] sync App-owned window state.
 * @param[in] request UI sequence shown with the candidate.
 * @param[in] now_ms Current monotonic milliseconds.
 * @param[out] local Candidate advanced by elapsed whole seconds.
 * @return True once per valid approval.
 */
bool drink_clock_confirm(drink_clock_sync_t *sync, uint32_t request, int64_t now_ms,
                         drink_datetime_t *local)
{
    if (sync->phase != DRINK_CLOCK_CANDIDATE || request != sync->request ||
        now_ms < sync->received_ms || now_ms >= sync->deadline_ms) {
        return false;
    }
    *local = sync->candidate;
    bool valid = drink_datetime_add(local, (uint32_t)((now_ms - sync->received_ms) / 1000));
    drink_clock_close(sync, valid ? DRINK_CLOCK_IDLE : DRINK_CLOCK_RTC_ERROR);
    return valid;
}

/**
 * @brief Close a window and discard its candidate.
 * @param[in,out] sync App-owned window state.
 * @param[in] phase Reason to display after closing.
 */
void drink_clock_close(drink_clock_sync_t *sync, drink_clock_phase_t phase)
{
    *sync = (drink_clock_sync_t){ .phase = phase };
}
