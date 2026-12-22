/** @file
 * @brief Versioned history checkpoints and a bounded mutation journal.
 */
#include "drink_history.h"

#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#define HISTORY_FORMAT_V1 UINT32_C(0x44524801)
#define HISTORY_FORMAT_V2 UINT32_C(0x44524802)
#define HISTORY_FORMAT_MASK UINT32_C(0xffffff00)
#define SNAPSHOT_V1_MAX_PENDING 16U

typedef struct {
    uint64_t boot;
    int64_t stamp_ms;
    uint32_t sequence;
    uint32_t second_of_day;
    uint16_t amount;
    uint8_t source;
    uint8_t date_status;
    uint32_t reserved;
} entry_t;

typedef struct {
    uint64_t total_ml;
    uint32_t count;
    uint32_t measured;
    uint16_t date;
    uint8_t detail_count;
    uint8_t reserved[5];
    entry_t details[DRINK_HISTORY_DETAILS_PER_DAY];
} day_t;

typedef struct {
    uint64_t revision;
    uint64_t boot;
    uint32_t sequence;
    uint16_t cutoff;
    uint8_t pending_count;
    day_t days[DRINK_RECORD_RECENT_DAYS];
    entry_t pending[DRINK_HISTORY_MAX_PENDING];
} snapshot_t;

typedef struct {
    uint64_t revision;
    uint64_t boot;
    uint32_t sequence;
    uint32_t format;
    uint32_t crc;
    uint16_t cutoff;
    uint8_t pending_count;
    uint8_t reserved;
} snapshot_header_t;

typedef struct {
    snapshot_header_t header;
    day_t days[DRINK_RECORD_RECENT_DAYS];
    entry_t pending[SNAPSHOT_V1_MAX_PENDING];
} snapshot_v1_t;

typedef struct __attribute__((packed)) {
    uint64_t boot;
    int64_t stamp_ms;
    uint32_t sequence;
    uint16_t amount;
    uint8_t source;
} stored_event_t;

typedef struct __attribute__((packed)) {
    stored_event_t event;
    uint32_t second_of_day;
    uint8_t date_status;
} stored_detail_t;

typedef struct __attribute__((packed)) {
    uint64_t total_ml;
    uint32_t count;
    uint32_t measured;
    uint16_t date;
    uint8_t detail_count;
    stored_detail_t details[DRINK_HISTORY_DETAILS_PER_DAY];
} stored_day_t;

typedef struct __attribute__((packed)) {
    snapshot_header_t header;
    stored_day_t days[DRINK_RECORD_RECENT_DAYS];
    stored_event_t pending[DRINK_HISTORY_MAX_PENDING];
} snapshot_v2_t;

typedef union {
    snapshot_v1_t v1;
    snapshot_v2_t v2;
} snapshot_buffer_t;

typedef enum {
    CHANGE_BOOT = 1,
    CHANGE_APPEND,
    CHANGE_RESOLVE,
    CHANGE_AMOUNT,
    CHANGE_ROTATE,
} change_kind_t;

typedef struct {
    uint64_t revision;
    entry_t entry;
    uint32_t format;
    uint32_t crc;
    uint16_t date;
    uint8_t kind;
    uint8_t reserved[5];
} change_t;

/* Storage records use fixed, little-endian fields. The journal retains its v1 layout. */
_Static_assert(__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__, "history requires little-endian fields");
_Static_assert(sizeof(entry_t) == 32 && offsetof(entry_t, reserved) == 28, "invalid entry layout");
_Static_assert(sizeof(day_t) == 408 && offsetof(day_t, details) == 24, "invalid day layout");
_Static_assert(sizeof(snapshot_header_t) == 32 && offsetof(snapshot_header_t, crc) == 24,
               "invalid snapshot header layout");
_Static_assert(sizeof(snapshot_v1_t) == 3400 && offsetof(snapshot_v1_t, days) == 32,
               "invalid v1 snapshot layout");
_Static_assert(sizeof(snapshot_v2_t) == DRINK_HISTORY_SNAPSHOT_BYTES && offsetof(snapshot_v2_t, days) == 32,
               "invalid v2 snapshot layout");
_Static_assert(sizeof(change_t) == DRINK_HISTORY_DELTA_BYTES && offsetof(change_t, kind) == 50,
               "invalid journal layout");

struct drink_history {
    drink_history_backend_t backend;
    snapshot_t state;
    uint64_t checkpoint;
    uint64_t witness;
    bool base_exists;
    bool active_boot;
    bool faulted;
};

/**
 * @brief Compute the record's CRC-32 with the CRC field omitted.
 * @param[in] record On-flash value.
 * @param[in] length Record size in bytes.
 * @param[in] crc_offset Offset of the four checksum bytes.
 * @return CRC-32 of the remaining bytes.
 */
static uint32_t checksum(const void *record, size_t length, size_t crc_offset)
{
    const uint8_t *bytes = record;
    uint32_t crc = UINT32_MAX;
    for (size_t i = 0; i < length; ++i) {
        if (i >= crc_offset && i < crc_offset + sizeof(crc)) continue;
        crc ^= bytes[i];
        for (unsigned bit = 0; bit < 8; ++bit) {
            crc = (crc >> 1) ^ (UINT32_C(0xedb88320) & (0U - (crc & 1U)));
        }
    }
    return ~crc;
}

/**
 * @brief Check whether a record uses the expected representation.
 * @param[in] format Stored magic and version.
 * @param[in] expected Magic and version for the record's layout.
 * @return Success, an unknown version, or corruption.
 */
static drink_history_result_t format_status(uint32_t format, uint32_t expected)
{
    if (format == expected) return DRINK_HISTORY_OK;
    return (format & HISTORY_FORMAT_MASK) == (expected & HISTORY_FORMAT_MASK)
        ? DRINK_HISTORY_VERSION : DRINK_HISTORY_CORRUPT;
}

/**
 * @brief Pack a calendar date into a sortable day identifier.
 * @param[in] date Candidate date.
 * @return Nonzero identifier, or zero for an invalid date.
 */
static uint16_t pack_date(drink_local_date_t date)
{
    if (!drink_datetime_valid((drink_datetime_t){ .date = date })) return 0;
    return (uint16_t)((date.year - 2000U) << 9 | date.month << 5 | date.day);
}

/**
 * @brief Expand a stored day identifier.
 * @param[in] date Packed day.
 * @return Local calendar fields.
 */
static drink_local_date_t unpack_date(uint16_t date)
{
    return (drink_local_date_t){ 2000U + (date >> 9), (date >> 5) & 15U, date & 31U };
}

/**
 * @brief Map a nonzero mutation revision to a rotating journal key.
 * @param[in] revision Mutation revision.
 * @return Key from 1 through DRINK_HISTORY_DELTA_SLOTS.
 */
static unsigned delta_key(uint64_t revision)
{
    return 1 + (unsigned)((revision - 1) % DRINK_HISTORY_DELTA_SLOTS);
}

/**
 * @brief Compare a stored event with an identity in acceptance order.
 * @param[in] entry Stored event.
 * @param[in] id Event identity.
 * @return Negative, zero, or positive according to chronological acceptance order.
 */
static int compare_id(const entry_t *entry, drink_history_id_t id)
{
    if (entry->boot != id.boot) return entry->boot < id.boot ? -1 : 1;
    return (entry->sequence > id.sequence) - (entry->sequence < id.sequence);
}

/**
 * @brief Find retained detail by its original acceptance identity.
 * @param[in,out] state Working snapshot.
 * @param[in] id Event identity.
 * @param[out] day Owning day, or NULL for a pending event.
 * @return Stored entry, or NULL.
 */
static entry_t *find_entry(snapshot_t *state, drink_history_id_t id, day_t **day)
{
    for (size_t i = 0; i < state->pending_count; ++i) {
        if (compare_id(&state->pending[i], id) == 0) {
            *day = NULL;
            return &state->pending[i];
        }
    }
    for (size_t i = 0; i < DRINK_RECORD_RECENT_DAYS; ++i) {
        day_t *bucket = &state->days[i];
        for (size_t j = 0; j < bucket->detail_count; ++j) {
            if (compare_id(&bucket->details[j], id) == 0) {
                *day = bucket;
                return &bucket->details[j];
            }
        }
    }
    return NULL;
}

/**
 * @brief Add a dated event to its aggregates and retain the most recent detail.
 * @param[in,out] state Working snapshot.
 * @param[in] date Packed local date.
 * @param[in] entry Confirmation to record.
 * @return Success or a retention/capacity rejection, with no mutation on rejection.
 */
static drink_history_result_t add_dated(snapshot_t *state, uint16_t date, const entry_t *entry)
{
    if (date < state->cutoff) return DRINK_HISTORY_EXPIRED;
    day_t *day = NULL;
    for (size_t i = 0; i < DRINK_RECORD_RECENT_DAYS; ++i) {
        if (state->days[i].date == date) {
            day = &state->days[i];
            break;
        }
        if (!state->days[i].date && day == NULL) day = &state->days[i];
    }
    if (day == NULL || day->count == UINT32_MAX) return DRINK_HISTORY_FULL;

    day->date = date;
    ++day->count;
    day->measured += entry->amount != 0;
    day->total_ml += entry->amount;
    drink_history_id_t id = { entry->boot, entry->sequence };
    size_t at = 0;
    while (at < day->detail_count && compare_id(&day->details[at], id) > 0) ++at;
    if (at < DRINK_HISTORY_DETAILS_PER_DAY) {
        if (day->detail_count < DRINK_HISTORY_DETAILS_PER_DAY) ++day->detail_count;
        memmove(&day->details[at + 1], &day->details[at],
                (day->detail_count - at - 1) * sizeof(*entry));
        day->details[at] = *entry;
    }
    return DRINK_HISTORY_OK;
}

/**
 * @brief Check the on-flash fields of an original event.
 * @param[in] entry Stored event.
 * @param[in] date Packed date, or zero for pending.
 * @return True for a representable original event.
 */
static bool valid_entry(const entry_t *entry, uint16_t date)
{
    if (entry->boot == 0 || entry->sequence == 0 || entry->stamp_ms < 0 ||
        (entry->source != DRINK_HISTORY_EARLY && entry->source != DRINK_HISTORY_REMINDER)) return false;
    if (entry->date_status == DRINK_RECORD_DATE_PENDING) return date == 0 && entry->second_of_day == 0;
    return (entry->date_status == DRINK_RECORD_DATE_OBSERVED ||
            entry->date_status == DRINK_RECORD_DATE_INFERRED) &&
           pack_date(unpack_date(date)) == date && date != 0 && entry->second_of_day < 86400U;
}

/**
 * @brief Apply an event, date assignment or amount update to a recovered snapshot.
 * @param[in,out] state Working snapshot, updated only on success.
 * @param[in] change Proposed journal mutation.
 * @return Success or a specific logical rejection.
 */
static drink_history_result_t apply_event(snapshot_t *state, const change_t *change)
{
    const entry_t *entry = &change->entry;
    drink_history_id_t id = { entry->boot, entry->sequence };
    if (change->kind == CHANGE_APPEND) {
        if (id.boot != state->boot || id.sequence == 0 || id.sequence - 1 != state->sequence ||
            !valid_entry(entry, change->date) || entry->date_status == DRINK_RECORD_DATE_INFERRED) {
            return DRINK_HISTORY_INVALID;
        }
        if (change->date == 0) {
            if (state->pending_count == DRINK_HISTORY_MAX_PENDING) return DRINK_HISTORY_FULL;
            state->pending[state->pending_count++] = *entry;
        } else {
            drink_history_result_t result = add_dated(state, change->date, entry);
            if (result != DRINK_HISTORY_OK) return result;
        }
        state->sequence = id.sequence;
        return DRINK_HISTORY_OK;
    }

    day_t *day;
    entry_t *target = find_entry(state, id, &day);
    if (target == NULL) return DRINK_HISTORY_NOT_FOUND;
    if (change->kind == CHANGE_AMOUNT) {
        if (target->amount == entry->amount) return DRINK_HISTORY_DUPLICATE;
        if (day != NULL) {
            day->total_ml = day->total_ml - target->amount + entry->amount;
            day->measured = day->measured - (target->amount != 0) + (entry->amount != 0);
        }
        target->amount = entry->amount;
        return DRINK_HISTORY_OK;
    }

    if (day != NULL || id.boot != state->boot || !valid_entry(entry, change->date) ||
        entry->date_status != DRINK_RECORD_DATE_INFERRED || target->amount != entry->amount ||
        target->source != entry->source || target->stamp_ms != entry->stamp_ms) return DRINK_HISTORY_INVALID;
    drink_history_result_t result = add_dated(state, change->date, entry);
    if (result != DRINK_HISTORY_OK) return result;
    --state->pending_count;
    size_t removed = (size_t)(target - state->pending);
    memmove(target, target + 1, (state->pending_count - removed) * sizeof(*entry));
    state->pending[state->pending_count] = (entry_t){0};
    return DRINK_HISTORY_OK;
}

/**
 * @brief Apply one validated journal operation in revision order.
 * @param[in,out] state Working snapshot.
 * @param[in] change Mutation following the working revision.
 * @return Success or a specific logical error with no mutation.
 */
static drink_history_result_t apply(snapshot_t *state, const change_t *change)
{
    switch (change->kind) {
    case CHANGE_BOOT:
        if (state->boot == UINT64_MAX || change->entry.boot != state->boot + 1) return DRINK_HISTORY_INVALID;
        state->boot = change->entry.boot;
        state->sequence = 0;
        break;
    case CHANGE_ROTATE:
        if (!change->date || pack_date(unpack_date(change->date)) != change->date) return DRINK_HISTORY_INVALID;
        if (change->date <= state->cutoff) return DRINK_HISTORY_DUPLICATE;
        state->cutoff = change->date;
        for (size_t i = 0; i < DRINK_RECORD_RECENT_DAYS; ++i) {
            day_t *day = &state->days[i];
            if (day->date && day->date < state->cutoff) memset(day, 0, sizeof(*day));
        }
        break;
    case CHANGE_APPEND:
    case CHANGE_RESOLVE:
    case CHANGE_AMOUNT: {
        drink_history_result_t result = apply_event(state, change);
        if (result != DRINK_HISTORY_OK) return result;
        break;
    }
    default:
        return DRINK_HISTORY_INVALID;
    }
    state->revision = change->revision;
    return DRINK_HISTORY_OK;
}

/**
 * @brief Validate bounds and consistency before indexing recovered arrays.
 * @param[in] state Snapshot with a verified CRC.
 * @return True if fixed fields and retained detail are coherent.
 */
static bool valid_snapshot(const snapshot_t *state)
{
    if (state->revision % DRINK_HISTORY_DELTA_SLOTS != 0 || state->boot > state->revision ||
        state->pending_count > DRINK_HISTORY_MAX_PENDING ||
        (state->cutoff && pack_date(unpack_date(state->cutoff)) != state->cutoff)) return false;
    for (size_t i = 0; i < state->pending_count; ++i) {
        if (!valid_entry(&state->pending[i], 0)) return false;
    }
    for (size_t i = 0; i < DRINK_RECORD_RECENT_DAYS; ++i) {
        const day_t *day = &state->days[i];
        if (day->detail_count > DRINK_HISTORY_DETAILS_PER_DAY || day->detail_count > day->count ||
            day->measured > day->count || day->total_ml > (uint64_t)day->measured * UINT16_MAX ||
            (day->date && (day->date < state->cutoff || pack_date(unpack_date(day->date)) != day->date)) ||
            ((day->date == 0) != (day->count == 0))) return false;
        for (size_t j = 0; j < day->detail_count; ++j) {
            if (!valid_entry(&day->details[j], day->date)) return false;
        }
    }
    return true;
}

/**
 * @brief Recover the revision, boot watermark and retention metadata shared by both formats.
 * @param[out] state Working snapshot.
 * @param[in] header Validated checkpoint header.
 */
static void unpack_header(snapshot_t *state, snapshot_header_t header)
{
    state->revision = header.revision;
    state->boot = header.boot;
    state->sequence = header.sequence;
    state->cutoff = header.cutoff;
    state->pending_count = header.pending_count;
}

/**
 * @brief Restore shared confirmation fields from a compact snapshot record.
 * @param[in] event Encoded confirmation provenance and amount.
 * @return Working entry initialized with its pending date attribution.
 */
static entry_t unpack_event(stored_event_t event)
{
    return (entry_t){
        .boot = event.boot,
        .stamp_ms = event.stamp_ms,
        .sequence = event.sequence,
        .amount = event.amount,
        .source = event.source,
        .date_status = DRINK_RECORD_DATE_PENDING,
    };
}

/**
 * @brief Decode the complete compact checkpoint ahead of logical validation.
 * @param[out] state Working snapshot.
 * @param[in] stored Compact checkpoint with a verified version and CRC.
 */
static void unpack_snapshot(snapshot_t *state, const snapshot_v2_t *stored)
{
    unpack_header(state, stored->header);
    for (size_t i = 0; i < DRINK_RECORD_RECENT_DAYS; ++i) {
        const stored_day_t *encoded = &stored->days[i];
        day_t *day = &state->days[i];
        day->total_ml = encoded->total_ml;
        day->count = encoded->count;
        day->measured = encoded->measured;
        day->date = encoded->date;
        day->detail_count = encoded->detail_count;
        for (size_t j = 0; j < DRINK_HISTORY_DETAILS_PER_DAY; ++j) {
            const stored_detail_t *detail = &encoded->details[j];
            day->details[j] = unpack_event(detail->event);
            day->details[j].second_of_day = detail->second_of_day;
            day->details[j].date_status = detail->date_status;
        }
    }
    for (size_t i = 0; i < DRINK_HISTORY_MAX_PENDING; ++i) {
        state->pending[i] = unpack_event(stored->pending[i]);
    }
}

/**
 * @brief Check the on-flash version and verify the entire encoded checkpoint.
 * @param[in] header Checkpoint header.
 * @param[in] record Full on-flash value.
 * @param[in] size Exact size of the value.
 * @param[in] expected Format corresponding to the size read.
 * @return Success, an unknown format version, or corruption.
 */
static drink_history_result_t verify_snapshot(snapshot_header_t header, const void *record,
                                               size_t size, uint32_t expected)
{
    drink_history_result_t result = format_status(header.format, expected);
    if (result != DRINK_HISTORY_OK) return result;
    return header.crc == checksum(record, size, offsetof(snapshot_header_t, crc)) ?
           DRINK_HISTORY_OK : DRINK_HISTORY_CORRUPT;
}

/**
 * @brief Load the compact checkpoint or its backward-compatible predecessor from the base key.
 * @param[in] backend Backend supporting exact-sized reads.
 * @param[out] state Zero-initialized working snapshot.
 * @return Success, no base key, or a specific recovery error.
 */
static drink_history_result_t read_snapshot(const drink_history_backend_t *backend, snapshot_t *state)
{
    snapshot_buffer_t *stored = malloc(sizeof(*stored));
    if (stored == NULL) return DRINK_HISTORY_NO_MEMORY;

    drink_history_result_t result = backend->read(backend->context, 0, &stored->v2, sizeof(stored->v2));
    if (result == DRINK_HISTORY_OK) {
        result = verify_snapshot(stored->v2.header, &stored->v2, sizeof(stored->v2), HISTORY_FORMAT_V2);
        if (result == DRINK_HISTORY_OK) unpack_snapshot(state, &stored->v2);
    } else if (result == DRINK_HISTORY_CORRUPT) {
        result = backend->read(backend->context, 0, &stored->v1, sizeof(stored->v1));
        if (result == DRINK_HISTORY_NOT_FOUND) result = DRINK_HISTORY_CORRUPT;
        if (result == DRINK_HISTORY_OK) {
            result = verify_snapshot(stored->v1.header, &stored->v1, sizeof(stored->v1), HISTORY_FORMAT_V1);
            if (result == DRINK_HISTORY_OK && stored->v1.header.pending_count > SNAPSHOT_V1_MAX_PENDING) {
                result = DRINK_HISTORY_CORRUPT;
            }
            if (result == DRINK_HISTORY_OK) {
                unpack_header(state, stored->v1.header);
                memcpy(state->days, stored->v1.days, sizeof(stored->v1.days));
                memcpy(state->pending, stored->v1.pending, sizeof(stored->v1.pending));
            }
        }
    }
    free(stored);
    if (result == DRINK_HISTORY_OK && !valid_snapshot(state)) return DRINK_HISTORY_CORRUPT;
    return result;
}

/**
 * @brief Load the baseline and replay journal keys while checking for holes and acknowledged loss.
 * @param[in,out] history Zeroed recovered state with its backend installed.
 * @return Success, read error, unknown version, or corruption.
 */
static drink_history_result_t recover(drink_history_t *history)
{
    drink_history_backend_t *backend = &history->backend;
    snapshot_t *state = &history->state;
    drink_history_result_t result = read_snapshot(backend, state);
    if (result != DRINK_HISTORY_OK && result != DRINK_HISTORY_NOT_FOUND) return result;
    history->base_exists = result == DRINK_HISTORY_OK;

    history->checkpoint = state->revision;
    unsigned first = delta_key(state->revision + 1);
    for (unsigned i = 0; i < DRINK_HISTORY_DELTA_SLOTS; ++i) {
        unsigned key = 1 + (first - 1 + i) % DRINK_HISTORY_DELTA_SLOTS;
        change_t change;
        result = backend->read(backend->context, key, &change, sizeof(change));
        if (result == DRINK_HISTORY_NOT_FOUND) continue;
        if (result != DRINK_HISTORY_OK) return result;
        result = format_status(change.format, HISTORY_FORMAT_V1);
        if (result != DRINK_HISTORY_OK) return result;
        if (!history->base_exists || !change.revision || delta_key(change.revision) != key ||
            change.crc != checksum(&change, sizeof(change), offsetof(change_t, crc))) return DRINK_HISTORY_CORRUPT;
        if (change.revision <= history->checkpoint) continue;
        if (change.revision - state->revision != 1 || apply(state, &change) != DRINK_HISTORY_OK) {
            return DRINK_HISTORY_CORRUPT;
        }
    }

    uint64_t witness = 0;
    result = backend->read(backend->context, DRINK_HISTORY_WITNESS_KEY, &witness, sizeof(witness));
    if (result != DRINK_HISTORY_OK && result != DRINK_HISTORY_NOT_FOUND) return result;
    if (witness > state->revision || state->revision - witness > 1 ||
        (result == DRINK_HISTORY_OK && witness == 0)) return DRINK_HISTORY_CORRUPT;
    history->witness = witness;
    return DRINK_HISTORY_OK;
}

/**
 * @brief Recover the versioned history without modifying storage.
 * @param[in] backend Backend with exact-sized reads and durable replacement writes.
 * @param[out] history Allocated state or NULL.
 * @return Recovery outcome.
 */
drink_history_result_t drink_history_open(drink_history_backend_t backend, drink_history_t **history)
{
    if (history == NULL) return DRINK_HISTORY_INVALID;
    *history = NULL;
    if (backend.read == NULL || backend.write == NULL) return DRINK_HISTORY_INVALID;
    drink_history_t *opened = calloc(1, sizeof(*opened));
    if (opened == NULL) return DRINK_HISTORY_NO_MEMORY;
    opened->backend = backend;
    drink_history_result_t result = recover(opened);
    if (result == DRINK_HISTORY_OK) {
        *history = opened;
    } else {
        free(opened);
    }
    return result;
}

/**
 * @brief Release an opened history.
 * @param[in] history Owned state or NULL.
 */
void drink_history_close(drink_history_t *history)
{
    free(history);
}

/**
 * @brief Check that the in-memory state agrees with the last acknowledged operation.
 * @param[in] history Open state.
 * @return Success or the reason the state cannot be used.
 */
static drink_history_result_t usable(const drink_history_t *history)
{
    if (history == NULL) return DRINK_HISTORY_INVALID;
    return history->faulted ? DRINK_HISTORY_REOPEN : DRINK_HISTORY_OK;
}

/**
 * @brief Write one backend key and require recovery after any ambiguous failure.
 * @param[in,out] history Open state.
 * @param[in] key Logical storage key.
 * @param[in] value Bytes to store.
 * @param[in] size Exact byte count.
 * @return Backend outcome.
 */
static drink_history_result_t write_key(drink_history_t *history, unsigned key, const void *value, size_t size)
{
    drink_history_result_t result = history->backend.write(history->backend.context, key, value, size);
    if (result != DRINK_HISTORY_OK) history->faulted = true;
    return result;
}

/**
 * @brief Pack all fields shared by retained dated and undated confirmations.
 * @param[in] entry Working entry.
 * @return Compact confirmation provenance and amount.
 */
static stored_event_t pack_event(const entry_t *entry)
{
    return (stored_event_t){
        .boot = entry->boot,
        .stamp_ms = entry->stamp_ms,
        .sequence = entry->sequence,
        .amount = entry->amount,
        .source = entry->source,
    };
}

/**
 * @brief Write an atomic v2 checkpoint before a covered journal slot is reused.
 * @param[in,out] history Open state with a sealed revision.
 * @return Success, allocation failure or a storage failure requiring reopening.
 */
static drink_history_result_t write_snapshot(drink_history_t *history)
{
    snapshot_v2_t *stored = calloc(1, sizeof(*stored));
    if (stored == NULL) return DRINK_HISTORY_NO_MEMORY;

    const snapshot_t *state = &history->state;
    stored->header = (snapshot_header_t){
        .revision = state->revision,
        .boot = state->boot,
        .sequence = state->sequence,
        .format = HISTORY_FORMAT_V2,
        .cutoff = state->cutoff,
        .pending_count = state->pending_count,
    };
    for (size_t i = 0; i < DRINK_RECORD_RECENT_DAYS; ++i) {
        const day_t *day = &state->days[i];
        stored_day_t *encoded = &stored->days[i];
        encoded->total_ml = day->total_ml;
        encoded->count = day->count;
        encoded->measured = day->measured;
        encoded->date = day->date;
        encoded->detail_count = day->detail_count;
        for (size_t j = 0; j < day->detail_count; ++j) {
            const entry_t *detail = &day->details[j];
            encoded->details[j] = (stored_detail_t){
                .event = pack_event(detail),
                .second_of_day = detail->second_of_day,
                .date_status = detail->date_status,
            };
        }
    }
    for (size_t i = 0; i < state->pending_count; ++i) {
        stored->pending[i] = pack_event(&state->pending[i]);
    }
    stored->header.crc = checksum(stored, sizeof(*stored), offsetof(snapshot_header_t, crc));
    drink_history_result_t result = write_key(history, 0, stored, sizeof(*stored));
    free(stored);
    return result;
}

/**
 * @brief Publish an independent witness of the latest committed journal revision.
 * @param[in,out] history Open state.
 * @return Success or a storage failure.
 */
static drink_history_result_t seal(drink_history_t *history)
{
    uint64_t revision = history->state.revision;
    drink_history_result_t result = write_key(history, DRINK_HISTORY_WITNESS_KEY, &revision, sizeof(revision));
    if (result == DRINK_HISTORY_OK) history->witness = revision;
    return result;
}

/**
 * @brief Checkpoint a full journal before overwriting one of its entries, then commit the mutation.
 * @param[in,out] history Usable state.
 * @param[in,out] change Proposed operation, stamped with version and revision on success.
 * @return Success, logical rejection, or a write failure requiring reopening.
 */
static drink_history_result_t commit_change(drink_history_t *history, change_t *change)
{
    snapshot_t *state = &history->state;
    if (state->revision == UINT64_MAX) return DRINK_HISTORY_FULL;

    if (history->witness != state->revision) {
        drink_history_result_t result = seal(history);
        if (result != DRINK_HISTORY_OK) return result;
    }
    if (!history->base_exists || state->revision - history->checkpoint == DRINK_HISTORY_DELTA_SLOTS) {
        drink_history_result_t result = write_snapshot(history);
        if (result != DRINK_HISTORY_OK) return result;
        history->checkpoint = state->revision;
        history->base_exists = true;
    }

    change->revision = state->revision + 1;
    drink_history_result_t result = apply(state, change);
    if (result != DRINK_HISTORY_OK) return result;
    change->format = HISTORY_FORMAT_V1;
    change->crc = checksum(change, sizeof(*change), offsetof(change_t, crc));
    result = write_key(history, delta_key(change->revision), change, sizeof(*change));
    return result == DRINK_HISTORY_OK ? seal(history) : result;
}

/**
 * @brief Return the last persisted identity watermark.
 * @param[in] history Open state.
 * @param[out] last Boot generation and last sequence.
 * @return Success or an invalid state.
 */
drink_history_result_t drink_history_watermark(const drink_history_t *history, drink_history_id_t *last)
{
    drink_history_result_t result = usable(history);
    if (result != DRINK_HISTORY_OK) return result;
    if (last == NULL) return DRINK_HISTORY_INVALID;
    *last = (drink_history_id_t){ history->state.boot, history->state.sequence };
    return DRINK_HISTORY_OK;
}

/**
 * @brief Commit a fresh boot identity before the caller uses it.
 * @param[in,out] history Recovered state.
 * @param[out] boot Current monotonic epoch identity.
 * @return Success or a specific storage error.
 */
drink_history_result_t drink_history_begin_boot(drink_history_t *history, uint64_t *boot)
{
    drink_history_result_t result = usable(history);
    if (result != DRINK_HISTORY_OK) return result;
    if (boot == NULL) return DRINK_HISTORY_INVALID;
    if (!history->active_boot) {
        if (history->state.boot == UINT64_MAX) return DRINK_HISTORY_FULL;
        change_t change = { .kind = CHANGE_BOOT, .entry.boot = history->state.boot + 1 };
        result = commit_change(history, &change);
        if (result != DRINK_HISTORY_OK) return result;
        history->active_boot = true;
    }
    *boot = history->state.boot;
    return DRINK_HISTORY_OK;
}

/**
 * @brief Resume the existing boot identity during an in-process storage retry.
 * @param[in,out] history Recovered state.
 * @param[in] boot Identity the caller allocated during this same boot.
 * @return Success or an explicit state error.
 */
drink_history_result_t drink_history_resume_boot(drink_history_t *history, uint64_t boot)
{
    drink_history_result_t result = usable(history);
    if (result != DRINK_HISTORY_OK) return result;
    if (boot == 0 || boot != history->state.boot) return DRINK_HISTORY_STALE;
    if (history->witness != history->state.revision) {
        result = seal(history);
        if (result != DRINK_HISTORY_OK) return result;
    }
    history->active_boot = true;
    return DRINK_HISTORY_OK;
}

/**
 * @brief Read the next available event identity for this boot.
 * @param[in] history Open state with an allocated boot identity.
 * @param[out] id Boot plus next event sequence.
 * @return Success, exhausted sequence, or state error.
 */
drink_history_result_t drink_history_next_id(const drink_history_t *history, drink_history_id_t *id)
{
    drink_history_result_t result = usable(history);
    if (result != DRINK_HISTORY_OK) return result;
    if (id == NULL || !history->active_boot) return DRINK_HISTORY_INVALID;
    if (history->state.sequence == UINT32_MAX) return DRINK_HISTORY_FULL;
    *id = (drink_history_id_t){ history->state.boot, history->state.sequence + 1 };
    return DRINK_HISTORY_OK;
}

/**
 * @brief Decide whether appending needs an explicit forward retention change.
 * @param[in] history Open state with the confirmation's original boot watermark.
 * @param[in] event Confirmation with its original time attribution.
 * @param[out] rotate True if forward reclamation would make space.
 * @return Success or the reason the confirmation cannot be recorded.
 */
drink_history_result_t drink_history_plan_append(const drink_history_t *history,
                                                  const drink_history_event_t *event, bool *rotate)
{
    drink_history_result_t result = usable(history);
    if (result != DRINK_HISTORY_OK) return result;
    if (event == NULL || rotate == NULL || event->id.boot == 0 || event->id.sequence == 0 ||
        event->when.boot_id != event->id.boot || event->when.monotonic_ms < 0) return DRINK_HISTORY_INVALID;
    const snapshot_t *state = &history->state;
    *rotate = false;
    if (event->id.boot != state->boot) return DRINK_HISTORY_STALE;
    if (event->id.sequence <= state->sequence) return DRINK_HISTORY_OK;
    if (event->id.sequence - 1 != state->sequence) return DRINK_HISTORY_INVALID;
    if (event->when.status == DRINK_RECORD_DATE_PENDING) {
        return state->pending_count < DRINK_HISTORY_MAX_PENDING ? DRINK_HISTORY_OK : DRINK_HISTORY_FULL;
    }
    if (event->when.status != DRINK_RECORD_DATE_OBSERVED) return DRINK_HISTORY_INVALID;
    drink_clock_reading_t reading = { .valid = true, .local = event->when.local };
    drink_local_date_t recent[DRINK_RECORD_RECENT_DAYS];
    size_t count = drink_record_recent_dates(&reading, recent);
    if (count == 0) return DRINK_HISTORY_INVALID;
    uint16_t date = pack_date(recent[0]);
    if (date < state->cutoff) return DRINK_HISTORY_EXPIRED;
    uint16_t cutoff = pack_date(recent[count - 1]);
    bool free_bucket = false;
    bool older_bucket = false;
    bool later_bucket = false;
    for (size_t i = 0; i < DRINK_RECORD_RECENT_DAYS; ++i) {
        const day_t *day = &state->days[i];
        if (day->date == date) return day->count < UINT32_MAX ? DRINK_HISTORY_OK : DRINK_HISTORY_FULL;
        free_bucket |= day->date == 0;
        older_bucket |= day->date != 0 && day->date < cutoff;
        later_bucket |= day->date > date;
    }
    if (free_bucket) return DRINK_HISTORY_OK;
    *rotate = older_bucket && !later_bucket;
    return *rotate ? DRINK_HISTORY_OK : DRINK_HISTORY_FULL;
}

/**
 * @brief Convert a local time to its integral second within the recorded day.
 * @param[in] datetime Validated local time.
 * @return Seconds since local midnight.
 */
static uint32_t second_of_day(drink_datetime_t datetime)
{
    return datetime.hour * 3600U + datetime.minute * 60U + datetime.second;
}

/**
 * @brief Validate and commit an original attribution through either authorized append path.
 * @param[in,out] history Open state.
 * @param[in] event Original confirmation.
 * @param[in] replay True while recovering an intent before allocating a boot.
 * @return Success, existing/stale identity, or a failure with no acknowledged change.
 */
static drink_history_result_t append(drink_history_t *history, const drink_history_event_t *event, bool replay)
{
    drink_history_result_t result = usable(history);
    if (result != DRINK_HISTORY_OK) return result;
    if (event == NULL || replay == history->active_boot || event->id.boot == 0 ||
        event->id.sequence == 0 || event->id.boot != event->when.boot_id) return DRINK_HISTORY_INVALID;

    snapshot_t *state = &history->state;
    if (event->id.boot != state->boot) {
        day_t *day;
        return find_entry(state, event->id, &day) != NULL ? DRINK_HISTORY_DUPLICATE : DRINK_HISTORY_STALE;
    }
    if (event->id.sequence <= state->sequence) {
        if (history->witness != state->revision) {
            result = seal(history);
            if (result != DRINK_HISTORY_OK) return result;
        }
        return DRINK_HISTORY_DUPLICATE;
    }
    if (event->id.sequence - 1 != state->sequence) return DRINK_HISTORY_INVALID;
    if (event->source != DRINK_HISTORY_EARLY && event->source != DRINK_HISTORY_REMINDER) {
        return DRINK_HISTORY_INVALID;
    }
    if (event->when.status != DRINK_RECORD_DATE_PENDING &&
        (event->when.status != DRINK_RECORD_DATE_OBSERVED ||
         !drink_datetime_valid(event->when.local))) return DRINK_HISTORY_INVALID;
    if (event->when.monotonic_ms < 0) return DRINK_HISTORY_INVALID;
    if (event->when.status == DRINK_RECORD_DATE_PENDING &&
        state->pending_count == DRINK_HISTORY_MAX_PENDING) return DRINK_HISTORY_FULL;

    change_t change = {
        .kind = CHANGE_APPEND,
        .entry = {
            .boot = event->id.boot,
            .stamp_ms = event->when.monotonic_ms,
            .sequence = event->id.sequence,
            .amount = event->amount_ml,
            .source = event->source,
            .date_status = event->when.status,
        },
    };
    if (event->when.status == DRINK_RECORD_DATE_OBSERVED) {
        change.date = pack_date(event->when.local.date);
        change.entry.second_of_day = second_of_day(event->when.local);
    }
    return commit_change(history, &change);
}

/**
 * @brief Store a fresh event tagged with this monotonic epoch.
 * @param[in,out] history Open state with an active epoch.
 * @param[in] event Confirmation with an allocated identity.
 * @return Store outcome.
 */
drink_history_result_t drink_history_append(drink_history_t *history, const drink_history_event_t *event)
{
    return append(history, event, false);
}

/**
 * @brief Retry a durable intent from the previous session.
 * @param[in,out] history Newly opened state.
 * @param[in] event Original event captured before interruption.
 * @return Store outcome.
 */
drink_history_result_t drink_history_replay(drink_history_t *history, const drink_history_event_t *event)
{
    return append(history, event, true);
}

/**
 * @brief Reconstruct the public form of an event.
 * @param[in] entry Compact stored detail.
 * @param[in] date Packed local date or zero for pending.
 * @param[out] event Public event.
 */
static void decode_entry(const entry_t *entry, uint16_t date, drink_history_event_t *event)
{
    *event = (drink_history_event_t){
        .id = { entry->boot, entry->sequence },
        .when = {
            .boot_id = entry->boot,
            .monotonic_ms = entry->stamp_ms,
            .status = entry->date_status,
        },
        .source = entry->source,
        .amount_ml = entry->amount,
    };
    if (date) {
        event->when.local = (drink_datetime_t){
            .date = unpack_date(date),
            .hour = entry->second_of_day / 3600U,
            .minute = entry->second_of_day / 60U % 60U,
            .second = entry->second_of_day % 60U,
        };
    }
}

/**
 * @brief Convert one pending confirmation and its aggregates in a single journal operation.
 * @param[in,out] history Open state for the current epoch.
 * @param[in] id Original event identity.
 * @param[in] anchor First trusted clock sample.
 * @return Inference and persistence outcome.
 */
drink_history_result_t drink_history_resolve(drink_history_t *history, drink_history_id_t id,
                                             const drink_record_date_anchor_t *anchor)
{
    drink_history_result_t result = usable(history);
    if (result != DRINK_HISTORY_OK) return result;
    if (!history->active_boot || id.boot != history->state.boot) return DRINK_HISTORY_INVALID;
    day_t *day;
    entry_t *entry = find_entry(&history->state, id, &day);
    if (entry == NULL) return DRINK_HISTORY_NOT_FOUND;
    if (day != NULL) return DRINK_HISTORY_DUPLICATE;

    drink_record_date_t when = {
        .boot_id = entry->boot,
        .monotonic_ms = entry->stamp_ms,
        .status = DRINK_RECORD_DATE_PENDING,
    };
    if (!drink_record_date_resolve(&when, anchor)) return DRINK_HISTORY_INVALID;
    change_t change = { .kind = CHANGE_RESOLVE, .date = pack_date(when.local.date), .entry = *entry };
    change.entry.date_status = DRINK_RECORD_DATE_INFERRED;
    change.entry.second_of_day = second_of_day(when.local);
    return commit_change(history, &change);
}

/**
 * @brief Persist a replacement amount for a retained detail.
 * @param[in,out] history Open state.
 * @param[in] id Original event identity.
 * @param[in] amount_ml New amount, with zero for unknown.
 * @return Update outcome.
 */
drink_history_result_t drink_history_correct(drink_history_t *history, drink_history_id_t id, uint16_t amount_ml)
{
    drink_history_result_t result = usable(history);
    if (result != DRINK_HISTORY_OK) return result;
    if (id.boot == 0 || id.sequence == 0) return DRINK_HISTORY_INVALID;
    change_t change = { .kind = CHANGE_AMOUNT, .entry = { .boot = id.boot, .sequence = id.sequence,
                                                        .amount = amount_ml } };
    return commit_change(history, &change);
}

/**
 * @brief Apply the chosen seven-day retention cutoff without using wall-clock time implicitly.
 * @param[in,out] history Open state.
 * @param[in] approved_today Explicitly approved local reading.
 * @return Retention outcome.
 */
drink_history_result_t drink_history_rotate(drink_history_t *history, const drink_clock_reading_t *approved_today)
{
    drink_history_result_t result = usable(history);
    if (result != DRINK_HISTORY_OK) return result;
    drink_local_date_t days[DRINK_RECORD_RECENT_DAYS];
    size_t count = drink_record_recent_dates(approved_today, days);
    if (count == 0) return DRINK_HISTORY_INVALID;
    change_t change = { .kind = CHANGE_ROTATE, .date = pack_date(days[count - 1]) };
    return commit_change(history, &change);
}

/**
 * @brief Find a date and distinguish an empty date from an expired one.
 * @param[in] history Open state.
 * @param[in] date Requested day.
 * @param[out] day Matching bucket or NULL for a retained day with zero entries.
 * @return Query outcome.
 */
static drink_history_result_t lookup_day(const drink_history_t *history, drink_local_date_t date, const day_t **day)
{
    drink_history_result_t result = usable(history);
    if (result != DRINK_HISTORY_OK) return result;
    uint16_t packed = pack_date(date);
    if (!packed) return DRINK_HISTORY_INVALID;
    if (packed < history->state.cutoff) return DRINK_HISTORY_EXPIRED;
    *day = NULL;
    for (size_t i = 0; i < DRINK_RECORD_RECENT_DAYS; ++i) {
        if (history->state.days[i].date == packed) {
            *day = &history->state.days[i];
            break;
        }
    }
    return DRINK_HISTORY_OK;
}

/**
 * @brief Read aggregates for a specific day.
 * @param[in] history Open state.
 * @param[in] date Requested local day.
 * @param[out] day Aggregates and detail coverage.
 * @return Query outcome.
 */
drink_history_result_t drink_history_day(const drink_history_t *history, drink_local_date_t date,
                                         drink_history_day_t *day)
{
    if (day == NULL) return DRINK_HISTORY_INVALID;
    const day_t *bucket;
    drink_history_result_t result = lookup_day(history, date, &bucket);
    if (result != DRINK_HISTORY_OK) return result;
    *day = (drink_history_day_t){0};
    if (bucket != NULL) {
        *day = (drink_history_day_t){ bucket->total_ml, bucket->count, bucket->measured, bucket->detail_count };
    }
    return DRINK_HISTORY_OK;
}

/**
 * @brief Read one dated detail in reverse acceptance order.
 * @param[in] history Open state.
 * @param[in] date Requested day.
 * @param[in] index Zero-based detail index.
 * @param[out] event Reconstructed event.
 * @return Query outcome.
 */
drink_history_result_t drink_history_detail(const drink_history_t *history, drink_local_date_t date,
                                            size_t index, drink_history_event_t *event)
{
    if (event == NULL) return DRINK_HISTORY_INVALID;
    const day_t *day;
    drink_history_result_t result = lookup_day(history, date, &day);
    if (result != DRINK_HISTORY_OK) return result;
    if (day == NULL || index >= day->detail_count) return DRINK_HISTORY_NOT_FOUND;
    decode_entry(&day->details[index], day->date, event);
    return DRINK_HISTORY_OK;
}

/**
 * @brief Read one pending detail in reverse acceptance order.
 * @param[in] history Open state.
 * @param[in] index Zero-based pending index.
 * @param[out] event Reconstructed pending event.
 * @return Query outcome.
 */
drink_history_result_t drink_history_pending(const drink_history_t *history, size_t index,
                                             drink_history_event_t *event)
{
    drink_history_result_t result = usable(history);
    if (result != DRINK_HISTORY_OK) return result;
    if (event == NULL) return DRINK_HISTORY_INVALID;
    if (index >= history->state.pending_count) return DRINK_HISTORY_NOT_FOUND;
    decode_entry(&history->state.pending[history->state.pending_count - index - 1], 0, event);
    return DRINK_HISTORY_OK;
}
