/** @file
 * @brief Seven-day drink history, persistence and retry contracts.
 */
#pragma once

#include "drink_record_date.h"

#ifdef __cplusplus
extern "C" {
#endif

#define DRINK_HISTORY_DETAILS_PER_DAY 12
#define DRINK_HISTORY_MAX_PENDING 100
#define DRINK_HISTORY_DELTA_SLOTS 16
#define DRINK_HISTORY_WITNESS_KEY (DRINK_HISTORY_DELTA_SLOTS + 1)
#define DRINK_HISTORY_SNAPSHOT_BYTES 4817U
#define DRINK_HISTORY_DELTA_BYTES 56U

typedef struct drink_history drink_history_t;

typedef enum {
    DRINK_HISTORY_OK,
    DRINK_HISTORY_NOT_FOUND,
    DRINK_HISTORY_DUPLICATE,
    DRINK_HISTORY_STALE,
    DRINK_HISTORY_INVALID,
    DRINK_HISTORY_EXPIRED,
    DRINK_HISTORY_FULL,
    DRINK_HISTORY_IO,
    DRINK_HISTORY_CORRUPT,
    DRINK_HISTORY_VERSION,
    DRINK_HISTORY_NO_MEMORY,
    DRINK_HISTORY_REOPEN,
} drink_history_result_t;

typedef enum {
    DRINK_HISTORY_EARLY = 1,
    DRINK_HISTORY_REMINDER,
} drink_history_source_t;

typedef struct {
    uint64_t boot;
    uint32_t sequence;
} drink_history_id_t;

typedef struct {
    drink_history_id_t id;
    drink_record_date_t when;
    drink_history_source_t source;
    uint16_t amount_ml; /* Zero encodes an unknown amount. */
} drink_history_event_t;

typedef struct {
    uint64_t total_ml;
    uint32_t count;
    uint32_t measured_count;
    uint8_t detail_count; /* A larger count indicates aggregate-only older entries. */
} drink_history_day_t;

/* Key 0 is the snapshot, keys 1–16 are deltas, and key 17 is the witness. */
typedef struct {
    void *context;
    drink_history_result_t (*read)(void *context, unsigned key, void *value, size_t size);
    drink_history_result_t (*write)(void *context, unsigned key, const void *value, size_t size);
} drink_history_backend_t;

/**
 * @brief Recover the snapshot and replay complete mutations.
 * @param[in] backend Read exact sizes; return NOT_FOUND only when absent and CORRUPT for a size
 *                    mismatch. Writes must replace a single key atomically and durably. Its
 *                    context must outlive the opened history.
 * @param[out] history Allocated state on success, NULL on failure.
 * @return Success or a specific read, corruption, version, or allocation failure.
 * @note Use from one owner task. Open is read-only.
 */
drink_history_result_t drink_history_open(drink_history_backend_t backend, drink_history_t **history);

/**
 * @brief Free the recovered state and its storage buffers.
 * @param[in] history State to release, or NULL.
 */
void drink_history_close(drink_history_t *history);

/**
 * @brief Return the persisted boot generation and its last committed sequence.
 * @param[in] history Recovered state.
 * @param[out] last Boot and sequence. Sequence zero means this epoch has no event.
 * @return Success or an explicit state error.
 */
drink_history_result_t drink_history_watermark(const drink_history_t *history, drink_history_id_t *last);

/**
 * @brief Durably allocate a boot generation before assigning fresh event IDs.
 * @param[in,out] history Recovered state after any prior intent has been replayed.
 * @param[out] boot New generation, or the same one on repeated calls on this instance.
 * @return Success or the storage failure.
 * @note Call once per monotonic epoch. Reopening and allocating again skips an ID safely.
 */
drink_history_result_t drink_history_begin_boot(drink_history_t *history, uint64_t *boot);

/**
 * @brief Reattach to the same monotonic epoch after reopening storage in this boot.
 * @param[in,out] history Newly opened history.
 * @param[in] boot Previously allocated boot identity retained in RAM.
 * @return Success or a stale or unavailable state.
 */
drink_history_result_t drink_history_resume_boot(drink_history_t *history, uint64_t boot);

/**
 * @brief Get the ID of the next accepted event.
 * @param[in] history State with a committed boot generation.
 * @param[out] id Next event identifier.
 * @return Success, exhaustion, or an explicit state error.
 * @note Keep one outstanding event. Keep and retry that ID before requesting another.
 */
drink_history_result_t drink_history_next_id(const drink_history_t *history, drink_history_id_t *id);

/**
 * @brief Check whether an original confirmation fits and can authorize retention.
 * @param[in] history Recovered history.
 * @param[in] event Valid original confirmation for this epoch.
 * @param[out] rotate Whether this confirmation needs to reclaim dates outside its seven-day window.
 * @return Success (including an already applied ID), or a logical rejection.
 * @note Only a new date later than every occupied date can authorize reclamation.
 */
drink_history_result_t drink_history_plan_append(const drink_history_t *history,
                                                  const drink_history_event_t *event, bool *rotate);

/**
 * @brief Append an accepted daily confirmation or classify a repeat by ID.
 * @param[in,out] history State with a committed boot generation.
 * @param[in] event Event with original date capture, source and optional amount.
 * @return Success, duplicate, stale, retention/capacity rejection, or a storage failure.
 * @note Capture with drink_record_date_capture and exclude diagnostic confirmations.
 */
drink_history_result_t drink_history_append(drink_history_t *history, const drink_history_event_t *event);

/**
 * @brief Replay a durable confirmation intent before allocating a fresh boot generation.
 * @param[in,out] history Newly recovered state before begin_boot.
 * @param[in] event Original event from the last boot generation.
 * @return Success, duplicate, stale, retention/capacity rejection, or a storage failure.
 * @note Only for recovery of a preserved intent. Its original confirmation stamp is required.
 */
drink_history_result_t drink_history_replay(drink_history_t *history, const drink_history_event_t *event);

/**
 * @brief Resolve one pending event using the first trusted local sample from the same boot.
 * @param[in,out] history State with the active boot generation.
 * @param[in] id Pending event identifier.
 * @param[in] anchor First sample latched by drink_record_date_latch_anchor.
 * @return Success, duplicate, not found, invalid inference, or a specific write failure.
 */
drink_history_result_t drink_history_resolve(drink_history_t *history, drink_history_id_t id,
                                             const drink_record_date_anchor_t *anchor);

/**
 * @brief Replace an individual amount and adjust its day's totals atomically.
 * @param[in,out] history Recovered state.
 * @param[in] id Identifier with retained detail.
 * @param[in] amount_ml Replacement amount, or zero to clear it.
 * @return Success, duplicate if unchanged, not found if detail is unavailable, or storage failure.
 */
drink_history_result_t drink_history_correct(drink_history_t *history, drink_history_id_t id, uint16_t amount_ml);

/**
 * @brief Permanently reclaim dates before an explicitly approved seven-day window.
 * @param[in,out] history Recovered state.
 * @param[in] approved_today Trusted day whose retention cutoff the caller approves advancing to.
 * @return Success, duplicate for an already covered cutoff, or an explicit failure.
 * @note Future dates and pending events survive. Querying and clock changes do not call this API.
 */
drink_history_result_t drink_history_rotate(drink_history_t *history, const drink_clock_reading_t *approved_today);

/**
 * @brief Read a day's aggregates and detail coverage.
 * @param[in] history Recovered state.
 * @param[in] date Requested local day.
 * @param[out] day Aggregates, all zero for an unused date within retention.
 * @return Success, expired for a reclaimed date, or invalid/reopen.
 */
drink_history_result_t drink_history_day(const drink_history_t *history, drink_local_date_t date,
                                         drink_history_day_t *day);

/**
 * @brief Read one dated confirmation.
 * @param[in] history Recovered state.
 * @param[in] date Requested local day.
 * @param[in] index Zero-based index, newest acceptance first.
 * @param[out] event Reconstructed event.
 * @return Success, not found, expired, or invalid/reopen.
 */
drink_history_result_t drink_history_detail(const drink_history_t *history, drink_local_date_t date,
                                            size_t index, drink_history_event_t *event);

/**
 * @brief Read one pending confirmation regardless of boot generation.
 * @param[in] history Recovered state.
 * @param[in] index Zero-based index, newest acceptance first.
 * @param[out] event Pending event including the original boot and monotonic stamp.
 * @return Success, not found at end, or invalid/reopen.
 */
drink_history_result_t drink_history_pending(const drink_history_t *history, size_t index,
                                             drink_history_event_t *event);

#ifdef __cplusplus
}
#endif
