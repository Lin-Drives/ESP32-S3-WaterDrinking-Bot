/** @file
 * @brief Exercise history with isolated atomic NVS keys and deterministic write failures.
 */
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "drink_history.h"
#include "history_v1_fixture.h"

#define KEY_COUNT (DRINK_HISTORY_WITNESS_KEY + 1)
#define ENTRIES_USABLE 630U
#define BASELINE_ENTRIES 176U
#define RESERVED_ENTRIES 48U
#define DATA_ENTRIES_PER_CHUNK 125U
#define OLD_SETTINGS UINT32_C(0xd701020f)
#define OLD_TIMER UINT64_C(0xd8010f0000029b00)

typedef struct {
    size_t size;
    uint8_t bytes[DRINK_HISTORY_SNAPSHOT_BYTES];
} value_t;

typedef struct {
    value_t values[KEY_COUNT];
    unsigned writes;
    unsigned fail_write;
    bool fail_after_publish;
    size_t capacity;
    size_t peak;
    uint32_t legacy_settings;
    uint64_t legacy_timer;
} simulated_nvs_t;

static simulated_nvs_t flash;
static simulated_nvs_t saved;

/**
 * @brief Count the entry cost of a scalar or a blob packed into NVS pages.
 * @param[in] key Logical history key.
 * @param[in] bytes Stored value size.
 * @return Entry count including the blob index and at least one header per chunk.
 */
static size_t value_entries(unsigned key, size_t bytes)
{
    if (key == DRINK_HISTORY_WITNESS_KEY) return 1;
    size_t data = (bytes + 31) / 32;
    size_t chunks = (data + DATA_ENTRIES_PER_CHUNK - 1) / DATA_ENTRIES_PER_CHUNK;
    return data + chunks + 1;
}

/**
 * @brief Return occupied entries including index/header overhead and legacy data.
 * @param[in] storage Isolated flash model.
 * @return Occupied entry count.
 */
static size_t occupied(const simulated_nvs_t *storage)
{
    size_t entries = BASELINE_ENTRIES + 1; /* Existing keys plus the history namespace. */
    for (unsigned i = 0; i < KEY_COUNT; ++i) {
        size_t bytes = storage->values[i].size;
        if (bytes == 0) continue;
        entries += value_entries(i, bytes);
    }
    return entries;
}

/**
 * @brief Read a complete modeled value.
 * @param[in] context Flash model.
 * @param[in] key Logical key.
 * @param[out] output Destination.
 * @param[in] size Exact read size.
 * @return Simulated read result.
 */
static drink_history_result_t read_value(void *context, unsigned key, void *output, size_t size)
{
    const simulated_nvs_t *storage = context;
    const value_t *value = &storage->values[key];
    if (!value->size) return DRINK_HISTORY_NOT_FOUND;
    if (value->size != size) return DRINK_HISTORY_CORRUPT;
    memcpy(output, value->bytes, size);
    return DRINK_HISTORY_OK;
}

/**
 * @brief Atomically replace a value or inject failure around publication.
 * @param[in,out] context Flash model.
 * @param[in] key Logical key.
 * @param[in] input Value to persist.
 * @param[in] size Encoded byte count.
 * @return Simulated write result.
 */
static drink_history_result_t write_value(void *context, unsigned key, const void *input, size_t size)
{
    simulated_nvs_t *storage = context;
    value_t *value = &storage->values[key];
    assert(size <= sizeof(value->bytes));
    size_t required = occupied(storage) + value_entries(key, size);
    if (required > storage->capacity) return DRINK_HISTORY_FULL;
    if (required > storage->peak) storage->peak = required;
    bool fail = ++storage->writes == storage->fail_write;
    if (!fail || storage->fail_after_publish) {
        value->size = size;
        memcpy(value->bytes, input, size);
    }
    return fail ? DRINK_HISTORY_IO : DRINK_HISTORY_OK;
}

/**
 * @brief Reset the isolated test model to a legacy-only partition.
 */
static void reset(void)
{
    memset(&flash, 0, sizeof(flash));
    flash.capacity = ENTRIES_USABLE;
    flash.legacy_settings = OLD_SETTINGS;
    flash.legacy_timer = OLD_TIMER;
}

/**
 * @brief Open history on the isolated modeled flash.
 * @return Recovered history.
 */
static drink_history_t *open_history(void)
{
    drink_history_t *history;
    assert(drink_history_open((drink_history_backend_t){ &flash, read_value, write_value }, &history) ==
           DRINK_HISTORY_OK);
    return history;
}

/**
 * @brief Verify that recovery refuses damaged data without writing any keys.
 * @param[in] expected Expected recovery error.
 */
static void expect_open_failure(drink_history_result_t expected)
{
    unsigned writes = flash.writes;
    drink_history_t *history;
    assert(drink_history_open((drink_history_backend_t){ &flash, read_value, write_value }, &history) == expected);
    assert(history == NULL && flash.writes == writes);
}

/**
 * @brief Create a trusted December 2026 test reading.
 * @param[in] day Calendar day.
 * @return Test clock reading at 12:34:56.
 */
static drink_clock_reading_t reading_at(unsigned day)
{
    return (drink_clock_reading_t){ true, { { 2026, 12, day }, 12, 34, 56 } };
}

/**
 * @brief Capture a new event with optional wall-clock time and amount.
 * @param[in] history Open state with an active boot.
 * @param[in] day Test date, or zero for pending.
 * @param[in] stamp Monotonic milliseconds.
 * @param[in] ml Optional amount.
 * @return Uncommitted test event.
 */
static drink_history_event_t next_event(drink_history_t *history, unsigned day, int64_t stamp, uint16_t ml)
{
    drink_history_event_t event = { .source = DRINK_HISTORY_REMINDER, .amount_ml = ml };
    drink_clock_reading_t reading = reading_at(day);
    assert(drink_history_next_id(history, &event.id) == DRINK_HISTORY_OK);
    assert(drink_record_date_capture(&event.when, event.id.boot, stamp, day ? &reading : NULL));
    return event;
}

/**
 * @brief Query and validate the basic overviews of an accumulated day.
 * @param[in] history Open state.
 * @param[in] day Requested date.
 * @param[in] count Expected number of confirmations.
 * @param[in] measured Expected number with recorded amounts.
 * @param[in] ml Expected total amount.
 * @param[in] details Expected number with retained details.
 */
static void expect_day(drink_history_t *history, unsigned day, uint32_t count,
                       uint32_t measured, uint64_t ml, uint8_t details)
{
    drink_history_day_t summary;
    assert(drink_history_day(history, reading_at(day).local.date, &summary) == DRINK_HISTORY_OK);
    assert(summary.count == count && summary.measured_count == measured &&
           summary.total_ml == ml && summary.detail_count == details);
}

/**
 * @brief Exercise maximal daily traffic, seven stored days, coverage, correction and retention.
 */
static void capacity_and_rotation(void)
{
    reset();
    drink_history_t *history = open_history();
    assert(flash.writes == 0);
    uint64_t boot;
    assert(drink_history_begin_boot(history, &boot) == DRINK_HISTORY_OK && boot == 1);
    unsigned writes = flash.writes;
    assert(drink_history_begin_boot(history, &boot) == DRINK_HISTORY_OK && boot == 1 && writes == flash.writes);

    drink_history_event_t first;
    drink_history_event_t last;
    for (unsigned day = 1; day <= 7; ++day) {
        for (unsigned i = 0; i < 144; ++i) {
            last = next_event(history, day, (day - 1) * INT64_C(86400000) + i * INT64_C(600000), i % 2 ? 200 : 0);
            if (day == 1 && i == 0) first = last;
            assert(drink_history_append(history, &last) == DRINK_HISTORY_OK);
        }
        expect_day(history, day, 144, 72, 14400, 12);
        /* The legacy timer can keep replacing its one scalar throughout the workload. */
        for (unsigned tick = 0; tick < 1440; ++tick) flash.legacy_timer = OLD_TIMER - tick;
    }
    writes = flash.writes;
    assert(drink_history_append(history, &first) == DRINK_HISTORY_DUPLICATE && writes == flash.writes);
    drink_history_event_t queried;
    assert(drink_history_detail(history, reading_at(7).local.date, 0, &queried) == DRINK_HISTORY_OK);
    assert(queried.id.sequence == last.id.sequence && queried.amount_ml == 200 &&
           queried.when.local.hour == 12 && queried.when.local.minute == 34 && queried.when.local.second == 56);
    assert(drink_history_detail(history, reading_at(7).local.date, 12, &queried) == DRINK_HISTORY_NOT_FOUND);
    assert(drink_history_correct(history, first.id, 300) == DRINK_HISTORY_NOT_FOUND);
    assert(drink_history_correct(history, last.id, 0) == DRINK_HISTORY_OK);
    assert(drink_history_correct(history, last.id, 0) == DRINK_HISTORY_DUPLICATE);
    expect_day(history, 7, 144, 71, 14200, 12);
    assert(drink_history_correct(history, last.id, 275) == DRINK_HISTORY_OK);

    /* Exercise snapshot replacement while all daily buckets and pending slots are occupied. */
    for (unsigned i = 0; i < DRINK_HISTORY_MAX_PENDING; ++i) {
        drink_history_event_t pending = next_event(history, 0, INT64_C(604699000) + i * 1000, 175);
        assert(drink_history_append(history, &pending) == DRINK_HISTORY_OK);
    }

    drink_history_event_t eighth = next_event(history, 8, INT64_C(604800000), 300);
    assert(drink_history_append(history, &eighth) == DRINK_HISTORY_FULL);
    expect_day(history, 1, 144, 72, 14400, 12);
    expect_day(history, 8, 0, 0, 0, 0);
    expect_day(history, 7, 144, 72, 14475, 12);
    drink_clock_reading_t eighth_reading = reading_at(8);
    assert(drink_history_rotate(history, &eighth_reading) == DRINK_HISTORY_OK);
    assert(drink_history_rotate(history, &eighth_reading) == DRINK_HISTORY_DUPLICATE);
    assert(drink_history_append(history, &eighth) == DRINK_HISTORY_OK);
    drink_history_event_t late = next_event(history, 1, INT64_C(604800001), 250);
    assert(drink_history_append(history, &late) == DRINK_HISTORY_EXPIRED);
    drink_history_close(history);
    history = open_history();
    drink_history_day_t expired;
    assert(drink_history_day(history, reading_at(1).local.date, &expired) == DRINK_HISTORY_EXPIRED);
    expect_day(history, 2, 144, 72, 14400, 12);
    expect_day(history, 8, 1, 1, 300, 1);
    assert(drink_history_replay(history, &eighth) == DRINK_HISTORY_DUPLICATE);
    assert(drink_history_begin_boot(history, &boot) == DRINK_HISTORY_OK && boot == 2);
    assert(drink_history_append(history, &first) == DRINK_HISTORY_STALE);
    assert(flash.legacy_settings == OLD_SETTINGS && flash.legacy_timer == OLD_TIMER - 1439);
    assert(flash.peak + RESERVED_ENTRIES <= ENTRIES_USABLE);
    printf("capacity model: live=%zu peak=%zu / %u entries\n", occupied(&flash), flash.peak, ENTRIES_USABLE);
    drink_history_close(history);
}

/**
 * @brief Bound storage at the UI's one-second admission limit and exercise 64-bit daily totals.
 */
static void early_confirmation_limit(void)
{
    reset();
    drink_history_t *history = open_history();
    uint64_t boot;
    assert(drink_history_begin_boot(history, &boot) == DRINK_HISTORY_OK && boot == 1);
    drink_history_event_t pending = next_event(history, 0, 0, 1);
    assert(drink_history_append(history, &pending) == DRINK_HISTORY_OK);
    for (unsigned second = 1; second < 86400; ++second) {
        drink_history_event_t event = next_event(history, 1, second * INT64_C(1000), UINT16_MAX);
        event.source = DRINK_HISTORY_EARLY;
        assert(drink_history_append(history, &event) == DRINK_HISTORY_OK);
    }
    drink_record_date_anchor_t anchor = {0};
    drink_clock_reading_t reading = reading_at(1);
    assert(drink_record_date_latch_anchor(&anchor, boot, 1000, &reading));
    assert(drink_history_resolve(history, pending.id, &anchor) == DRINK_HISTORY_OK);
    assert(drink_history_pending(history, 0, &pending) == DRINK_HISTORY_NOT_FOUND);
    assert(drink_history_correct(history, pending.id, 100) == DRINK_HISTORY_NOT_FOUND);
    drink_history_close(history);
    history = open_history();
    expect_day(history, 1, 86400, 86400, UINT64_C(86399) * UINT16_MAX + 1, DRINK_HISTORY_DETAILS_PER_DAY);
    drink_history_close(history);
}

/**
 * @brief Validate pending capacity, cross-boot preservation and clock inference.
 */
static void pending_and_boots(void)
{
    reset();
    drink_history_t *history = open_history();
    uint64_t boot;
    assert(drink_history_begin_boot(history, &boot) == DRINK_HISTORY_OK && boot == 1);
    drink_history_event_t first;
    for (unsigned i = 1; i <= DRINK_HISTORY_MAX_PENDING; ++i) {
        drink_history_event_t event = next_event(history, 0, i * 1000, 40);
        if (i == 1) first = event;
        assert(drink_history_append(history, &event) == DRINK_HISTORY_OK);
    }
    int64_t after_last_ms = (DRINK_HISTORY_MAX_PENDING + 1) * 1000;
    drink_history_event_t overflow = next_event(history, 0, after_last_ms, 0);
    unsigned writes = flash.writes;
    assert(drink_history_append(history, &overflow) == DRINK_HISTORY_FULL);
    assert(flash.writes == writes);
    assert(drink_history_correct(history, first.id, 70) == DRINK_HISTORY_OK);

    drink_record_date_anchor_t anchor = {0};
    drink_clock_reading_t reading = reading_at(4);
    assert(drink_record_date_latch_anchor(&anchor, boot, after_last_ms + 1000, &reading));
    assert(drink_history_resolve(history, first.id, &anchor) == DRINK_HISTORY_OK);
    assert(drink_history_resolve(history, first.id, &anchor) == DRINK_HISTORY_DUPLICATE);
    expect_day(history, 4, 1, 1, 70, 1);
    assert(drink_history_append(history, &overflow) == DRINK_HISTORY_OK);

    /* Also follow the same-boot path to an empty queue and verify its daily totals. */
    saved = flash;
    drink_history_event_t pending;
    for (unsigned i = 0; i < DRINK_HISTORY_MAX_PENDING; ++i) {
        assert(drink_history_pending(history, 0, &pending) == DRINK_HISTORY_OK);
        assert(drink_history_resolve(history, pending.id, &anchor) == DRINK_HISTORY_OK);
    }
    assert(drink_history_pending(history, 0, &pending) == DRINK_HISTORY_NOT_FOUND);
    expect_day(history, 4, DRINK_HISTORY_MAX_PENDING + 1, DRINK_HISTORY_MAX_PENDING,
               70 + (DRINK_HISTORY_MAX_PENDING - 1) * 40, DRINK_HISTORY_DETAILS_PER_DAY);
    drink_history_event_t new_pending = next_event(history, 0, after_last_ms + 2000, 0);
    assert(drink_history_append(history, &new_pending) == DRINK_HISTORY_OK);
    drink_history_close(history);

    flash = saved;
    history = open_history();
    assert(drink_history_replay(history, &overflow) == DRINK_HISTORY_DUPLICATE);
    assert(drink_history_begin_boot(history, &boot) == DRINK_HISTORY_OK && boot == 2);
    assert(drink_history_pending(history, 0, &pending) == DRINK_HISTORY_OK);
    assert(pending.id.boot == 1 && pending.when.monotonic_ms == after_last_ms && pending.amount_ml == 0);
    assert(drink_history_pending(history, DRINK_HISTORY_MAX_PENDING, &pending) == DRINK_HISTORY_NOT_FOUND);
    assert(drink_history_resolve(history, overflow.id, &anchor) == DRINK_HISTORY_INVALID);
    drink_history_event_t event = next_event(history, 3, 1000, 180);
    assert(event.id.boot == 2 && event.id.sequence == 1 && drink_history_append(history, &event) == DRINK_HISTORY_OK);
    expect_day(history, 3, 1, 1, 180, 1);
    expect_day(history, 4, 1, 1, 70, 1);
    drink_clock_reading_t backwards = reading_at(2);
    assert(drink_history_rotate(history, &backwards) == DRINK_HISTORY_OK);
    expect_day(history, 4, 1, 1, 70, 1);
    drink_history_close(history);

    for (unsigned i = 3; i <= 40; ++i) {
        history = open_history();
        assert(drink_history_begin_boot(history, &boot) == DRINK_HISTORY_OK && boot == i);
        assert(drink_history_append(history, &first) == DRINK_HISTORY_DUPLICATE);
        drink_history_close(history);
    }
    history = open_history();
    assert(drink_history_pending(history, 0, &pending) == DRINK_HISTORY_OK && pending.id.boot == 1);
    expect_day(history, 4, 1, 1, 70, 1);
    drink_history_close(history);
}

/**
 * @brief Check old dated and pending records after loading either snapshot format.
 * @param[in] history Open state.
 * @param[in] newer_pending Count of new records preceding the old pending records.
 */
static void expect_legacy_records(const drink_history_t *history, unsigned newer_pending)
{
    for (unsigned day = 1; day <= 7; ++day) {
        drink_history_day_t summary;
        unsigned expected_count = day == 7 ? 2 : 1;
        unsigned expected_ml = 100 + day + (day == 7 ? 350 : 0);
        assert(drink_history_day(history, reading_at(day).local.date, &summary) == DRINK_HISTORY_OK);
        assert(summary.count == expected_count && summary.measured_count == expected_count &&
               summary.total_ml == expected_ml && summary.detail_count == expected_count);
    }
    drink_history_day_t expired;
    assert(drink_history_day(history, (drink_local_date_t){2026, 11, 30}, &expired) == DRINK_HISTORY_EXPIRED);
    drink_history_event_t event;
    assert(drink_history_detail(history, reading_at(7).local.date, 0, &event) == DRINK_HISTORY_OK);
    assert(event.id.boot == 1 && event.id.sequence == 24 && event.amount_ml == 350 &&
           event.source == DRINK_HISTORY_REMINDER && event.when.status == DRINK_RECORD_DATE_OBSERVED &&
           event.when.monotonic_ms == INT64_C(4294984296) && event.when.local.hour == 12 &&
           event.when.local.minute == 34 && event.when.local.second == 56);

    for (unsigned i = 0; i < 16; ++i) {
        unsigned original = 16 - i;
        uint16_t amount = 200 + original;
        if (original == 1) amount = 406;
        if (original == 5) amount = 0;
        if (original == 16) amount = 725;
        drink_history_source_t source = original % 2 ? DRINK_HISTORY_EARLY : DRINK_HISTORY_REMINDER;
        assert(drink_history_pending(history, newer_pending + i, &event) == DRINK_HISTORY_OK);
        assert(event.id.boot == 1 && event.id.sequence == 7 + original && event.when.boot_id == 1 &&
               event.when.monotonic_ms == INT64_C(4294967296) + original * 1000 &&
               event.when.status == DRINK_RECORD_DATE_PENDING && event.amount_ml == amount && event.source == source);
    }
    assert(drink_history_pending(history, newer_pending + 16, &event) == DRINK_HISTORY_NOT_FOUND);
}

/**
 * @brief Recover an image produced by V1 and append through V2 checkpoint replacements.
 */
static void legacy_snapshot_upgrade(void)
{
    reset();
    flash.values[0].size = sizeof(HISTORY_V1_BASE);
    memcpy(flash.values[0].bytes, HISTORY_V1_BASE, sizeof(HISTORY_V1_BASE));
    flash.values[1].size = sizeof(HISTORY_V1_DELTA_01);
    memcpy(flash.values[1].bytes, HISTORY_V1_DELTA_01, sizeof(HISTORY_V1_DELTA_01));
    flash.values[2].size = sizeof(HISTORY_V1_DELTA_02);
    memcpy(flash.values[2].bytes, HISTORY_V1_DELTA_02, sizeof(HISTORY_V1_DELTA_02));
    uint64_t witness = 34;
    flash.values[DRINK_HISTORY_WITNESS_KEY].size = sizeof(witness);
    memcpy(flash.values[DRINK_HISTORY_WITNESS_KEY].bytes, &witness, sizeof(witness));

    flash.values[0].bytes[1000] ^= 1;
    expect_open_failure(DRINK_HISTORY_CORRUPT);
    flash.values[0].bytes[1000] ^= 1;
    drink_history_t *history = open_history();
    assert(flash.writes == 0);
    expect_legacy_records(history, 0);
    drink_history_id_t watermark;
    assert(drink_history_watermark(history, &watermark) == DRINK_HISTORY_OK);
    assert(watermark.boot == 1 && watermark.sequence == 24);

    uint64_t boot;
    assert(drink_history_begin_boot(history, &boot) == DRINK_HISTORY_OK && boot == 2);
    const unsigned pre_checkpoint = 13; /* Revision 35 allocated boot 2. */
    for (unsigned i = 1; i <= pre_checkpoint; ++i) {
        drink_history_event_t event = next_event(history, 0, i * 1000, 250);
        assert(drink_history_append(history, &event) == DRINK_HISTORY_OK);
    }
    drink_history_event_t at_checkpoint = next_event(history, 0, (pre_checkpoint + 1) * 1000, 250);
    drink_history_close(history);
    saved = flash;

    /* The next mutation replaces the V1 base before publishing its own delta. */
    for (unsigned published = 0; published <= 1; ++published) {
        flash = saved;
        flash.fail_write = flash.writes + 1;
        flash.fail_after_publish = published != 0;
        history = open_history();
        assert(drink_history_replay(history, &at_checkpoint) == DRINK_HISTORY_IO);
        drink_history_close(history);
        size_t expected_size = published ? DRINK_HISTORY_SNAPSHOT_BYTES : sizeof(HISTORY_V1_BASE);
        assert(flash.values[0].size == expected_size);

        history = open_history();
        expect_legacy_records(history, pre_checkpoint);
        assert(drink_history_replay(history, &at_checkpoint) == DRINK_HISTORY_OK);
        assert(drink_history_replay(history, &at_checkpoint) == DRINK_HISTORY_DUPLICATE);
        drink_history_close(history);
    }

    history = open_history();
    assert(drink_history_resume_boot(history, boot) == DRINK_HISTORY_OK);
    const unsigned added = DRINK_HISTORY_MAX_PENDING - 16;
    for (unsigned i = pre_checkpoint + 2; i <= added; ++i) {
        drink_history_event_t event = next_event(history, 0, i * 1000, 250);
        assert(drink_history_append(history, &event) == DRINK_HISTORY_OK);
    }
    assert(flash.values[0].size == DRINK_HISTORY_SNAPSHOT_BYTES);
    assert(flash.values[0].size > sizeof(HISTORY_V1_BASE));
    drink_history_close(history);

    history = open_history();
    for (unsigned i = 0; i < added; ++i) {
        drink_history_event_t event;
        unsigned original = added - i;
        assert(drink_history_pending(history, i, &event) == DRINK_HISTORY_OK);
        assert(event.id.boot == 2 && event.id.sequence == original && event.when.monotonic_ms == original * 1000 &&
               event.when.status == DRINK_RECORD_DATE_PENDING && event.amount_ml == 250);
    }
    expect_legacy_records(history, added);
    drink_history_close(history);
}

/**
 * @brief Inject interruptions around checkpoint, delta and witness publication.
 */
static void interruptions(void)
{
    reset();
    drink_history_t *history = open_history();
    uint64_t boot;
    assert(drink_history_begin_boot(history, &boot) == DRINK_HISTORY_OK);
    for (unsigned i = 0; i < 15; ++i) {
        drink_history_event_t event = next_event(history, 1, i, 30);
        assert(drink_history_append(history, &event) == DRINK_HISTORY_OK);
    }
    drink_history_event_t interrupted = next_event(history, 1, 16, 80);
    drink_history_close(history);
    saved = flash;
    for (unsigned stage = 1; stage <= 3; ++stage) {
        for (unsigned after = 0; after <= 1; ++after) {
            flash = saved;
            flash.fail_write = flash.writes + stage;
            flash.fail_after_publish = after;
            history = open_history();
            assert(drink_history_replay(history, &interrupted) == DRINK_HISTORY_IO);
            drink_history_id_t last;
            assert(drink_history_watermark(history, &last) == DRINK_HISTORY_REOPEN);
            drink_history_close(history);

            history = open_history();
            bool published = stage == 3 || (stage == 2 && after);
            expect_day(history, 1, published ? 16 : 15, published ? 16 : 15, published ? 530 : 450, 12);
            assert(drink_history_replay(history, &interrupted) ==
                   (published ? DRINK_HISTORY_DUPLICATE : DRINK_HISTORY_OK));
            assert(drink_history_replay(history, &interrupted) == DRINK_HISTORY_DUPLICATE);
            expect_day(history, 1, 16, 16, 530, 12);
            drink_history_close(history);
        }
    }

    flash = saved;
    flash.capacity = occupied(&flash);
    history = open_history();
    assert(drink_history_replay(history, &interrupted) == DRINK_HISTORY_FULL);
    drink_history_close(history);
    history = open_history();
    expect_day(history, 1, 15, 15, 450, 12);
    flash.capacity = ENTRIES_USABLE;
    assert(drink_history_replay(history, &interrupted) == DRINK_HISTORY_OK);
    drink_history_close(history);
}

/**
 * @brief Check failed boot allocation never reuses an acknowledged boot identity.
 */
static void boot_interruption(void)
{
    for (unsigned stage = 1; stage <= 3; ++stage) {
        for (unsigned after = 0; after <= 1; ++after) {
            reset();
            flash.fail_write = stage;
            flash.fail_after_publish = after;
            drink_history_t *history = open_history();
            uint64_t boot = 0;
            assert(drink_history_begin_boot(history, &boot) == DRINK_HISTORY_IO && boot == 0);
            drink_history_close(history);
            history = open_history();
            assert(drink_history_begin_boot(history, &boot) == DRINK_HISTORY_OK);
            assert(boot == ((stage == 3 || (stage == 2 && after)) ? 2 : 1));
            drink_history_close(history);
        }
    }
}

/**
 * @brief Verify pending moves and amount corrections are recovered as complete mutations.
 */
static void update_interruption(void)
{
    reset();
    drink_history_t *history = open_history();
    uint64_t boot;
    assert(drink_history_begin_boot(history, &boot) == DRINK_HISTORY_OK);
    drink_history_event_t pending = next_event(history, 0, 1000, 130);
    assert(drink_history_append(history, &pending) == DRINK_HISTORY_OK);
    drink_clock_reading_t reading = reading_at(3);
    drink_record_date_anchor_t anchor = {0};
    assert(drink_record_date_latch_anchor(&anchor, boot, 2000, &reading));
    flash.fail_write = flash.writes + 1;
    flash.fail_after_publish = true;
    assert(drink_history_resolve(history, pending.id, &anchor) == DRINK_HISTORY_IO);
    drink_history_close(history);

    history = open_history();
    drink_history_event_t observed;
    assert(drink_history_pending(history, 0, &observed) == DRINK_HISTORY_NOT_FOUND);
    expect_day(history, 3, 1, 1, 130, 1);
    assert(drink_history_detail(history, reading.local.date, 0, &observed) == DRINK_HISTORY_OK);
    assert(observed.when.status == DRINK_RECORD_DATE_INFERRED && observed.when.local.second == 55);
    /* The new operation first seals the recovered resolution, then commits its own delta. */
    flash.fail_write = flash.writes + 3;
    flash.fail_after_publish = false;
    assert(drink_history_correct(history, pending.id, 0) == DRINK_HISTORY_IO);
    drink_history_close(history);

    history = open_history();
    expect_day(history, 3, 1, 0, 0, 1);
    assert(drink_history_correct(history, pending.id, 0) == DRINK_HISTORY_DUPLICATE);
    drink_history_close(history);
}

/**
 * @brief Reject damaged snapshots, holes, lost acknowledged tails and unsupported versions.
 */
static void corruption(void)
{
    reset();
    drink_history_t *history = open_history();
    uint64_t boot;
    assert(drink_history_begin_boot(history, &boot) == DRINK_HISTORY_OK);
    drink_history_event_t first = next_event(history, 1, 1, 100);
    assert(drink_history_append(history, &first) == DRINK_HISTORY_OK);
    drink_history_event_t second = next_event(history, 2, 2, 0);
    assert(drink_history_append(history, &second) == DRINK_HISTORY_OK);
    drink_history_close(history);
    saved = flash;

    flash.values[0].size = 0;
    expect_open_failure(DRINK_HISTORY_CORRUPT);
    flash = saved;
    flash.values[0].bytes[1000] ^= 1;
    expect_open_failure(DRINK_HISTORY_CORRUPT);
    flash = saved;
    flash.values[0].bytes[20] = 0x7f; /* An unsupported snapshot format version. */
    expect_open_failure(DRINK_HISTORY_VERSION);
    flash = saved;
    flash.values[2].size = 0;
    expect_open_failure(DRINK_HISTORY_CORRUPT);
    flash = saved;
    flash.values[3].size = 0;
    expect_open_failure(DRINK_HISTORY_CORRUPT);
    flash = saved;
    flash.values[3].bytes[24] ^= 1;
    expect_open_failure(DRINK_HISTORY_CORRUPT);
    flash = saved;
    flash.values[DRINK_HISTORY_WITNESS_KEY].size = 0;
    expect_open_failure(DRINK_HISTORY_CORRUPT);
}

/**
 * @brief Run all history model regressions.
 * @return Zero on success.
 */
int main(void)
{
    capacity_and_rotation();
    pending_and_boots();
    legacy_snapshot_upgrade();
    early_confirmation_limit();
    interruptions();
    boot_interruption();
    update_interruption();
    corruption();
    puts("drink history: capacity, coverage, rollover, boot identity, recovery and corruption passed");
    return 0;
}
