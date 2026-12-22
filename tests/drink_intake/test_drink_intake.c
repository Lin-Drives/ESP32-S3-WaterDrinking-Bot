/** @file
 * @brief Exercise intake settings across reloads and a production history backend interface.
 */
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "host_sdk.h"

#include "drink_intake.h"

static struct {
    uint64_t active;
    uint64_t staged;
    esp_err_t open_error;
    esp_err_t get_error;
    esp_err_t set_error;
    esp_err_t commit_error;
    unsigned writes;
    bool present;
} flash;

typedef struct {
    size_t size;
    uint8_t data[DRINK_HISTORY_SNAPSHOT_BYTES];
} history_slot_t;

static history_slot_t history_slots[DRINK_HISTORY_WITNESS_KEY + 1];

static const drink_clock_reading_t day_one = { .valid = true, .local = { .date = {2026, 12, 20} } };
static const drink_clock_reading_t day_two = { .valid = true, .local = { .date = {2026, 12, 21} } };

/**
 * @brief Open the existing settings namespace with configurable failure.
 * @param[in] name Expected production namespace.
 * @param[in] mode Access mode.
 * @param[out] handle Fixture handle on success.
 * @return The configured error or success.
 */
esp_err_t nvs_open(const char *name, nvs_open_mode_t mode, nvs_handle_t *handle)
{
    assert(strcmp(name, "drink") == 0);
    *handle = mode + 1;
    return flash.open_error;
}

/**
 * @brief Return the stored intake record.
 * @param[in] handle Fixture read handle.
 * @param[in] key Expected intake key.
 * @param[out] value Persisted fixture record.
 * @return Success, absence, or an injected error.
 */
esp_err_t nvs_get_u64(nvs_handle_t handle, const char *key, uint64_t *value)
{
    assert(handle == NVS_READONLY + 1 && strcmp(key, "intake") == 0);
    if (flash.get_error) return flash.get_error;
    if (!flash.present) return ESP_ERR_NVS_NOT_FOUND;
    *value = flash.active;
    return ESP_OK;
}

/**
 * @brief Stage one intake value for the commit fixture.
 * @param[in] handle Fixture write handle.
 * @param[in] key Expected intake key.
 * @param[in] value Proposed intake record.
 * @return Configured write status.
 */
esp_err_t nvs_set_u64(nvs_handle_t handle, const char *key, uint64_t value)
{
    assert(handle == NVS_READWRITE + 1 && strcmp(key, "intake") == 0);
    ++flash.writes;
    flash.staged = value;
    return flash.set_error;
}

/**
 * @brief Publish staged NVS data if committing is enabled.
 * @param[in] handle Fixture write handle.
 * @return Configured commit status.
 */
esp_err_t nvs_commit(nvs_handle_t handle)
{
    assert(handle == NVS_READWRITE + 1 && !flash.set_error);
    if (flash.commit_error) return flash.commit_error;
    flash.active = flash.staged;
    flash.present = true;
    return ESP_OK;
}

/**
 * @brief Validate and close an issued fixture handle.
 * @param[in] handle Fixture handle.
 */
void nvs_close(nvs_handle_t handle)
{
    assert(handle == NVS_READONLY + 1 || handle == NVS_READWRITE + 1);
}

/**
 * @brief Provide an error name for fixture logging.
 * @param[in] err SDK status.
 * @return Static test name.
 */
const char *esp_err_to_name(esp_err_t err)
{
    (void)err;
    return "fixture error";
}

/**
 * @brief Discard SDK logs while preserving compiler checks on the format.
 * @param[in] tag Log tag.
 * @param[in] format Log format.
 * @param[in] ... Arguments described by the format.
 */
void test_log(const char *tag, const char *format, ...)
{
    (void)tag;
    (void)format;
}

/**
 * @brief Supply persisted bytes to the real history decoder.
 * @param[in] context Array of history fixture keys.
 * @param[in] key Requested key.
 * @param[out] value Exact-width output buffer.
 * @param[in] size Expected byte count.
 * @return Success, absent key, or mismatched size.
 */
static drink_history_result_t history_read(void *context, unsigned key, void *value, size_t size)
{
    assert(key <= DRINK_HISTORY_WITNESS_KEY);
    const history_slot_t *slot = (const history_slot_t *)context + key;
    if (!slot->size) return DRINK_HISTORY_NOT_FOUND;
    if (slot->size != size) return DRINK_HISTORY_CORRUPT;
    memcpy(value, slot->data, size);
    return DRINK_HISTORY_OK;
}

/**
 * @brief Store one serialized history key durably in the fixture.
 * @param[in,out] context Array of history fixture keys.
 * @param[in] key Key to replace.
 * @param[in] value Serialized history data.
 * @param[in] size Number of bytes to store.
 * @return Success after replacing the key.
 */
static drink_history_result_t history_write(void *context, unsigned key, const void *value, size_t size)
{
    assert(key <= DRINK_HISTORY_WITNESS_KEY);
    history_slot_t *slot = (history_slot_t *)context + key;
    assert(size <= sizeof(slot->data));
    memcpy(slot->data, value, size);
    slot->size = size;
    return DRINK_HISTORY_OK;
}

/**
 * @brief Model the M3.4 intake seam for a freshly accepted daily intent.
 * @param[in] store Current persisted intake settings.
 * @param[in] history Production history state.
 * @param[in] clock Trusted confirmation sample, or NULL for pending.
 * @param[in] ms Monotonic confirmation milliseconds.
 * @param[in] source Early or reminder confirmation.
 * @return One fresh event ready for unchanged persistence and replay.
 */
static drink_history_event_t capture(const drink_intake_store_t *store, drink_history_t *history,
                                     const drink_clock_reading_t *clock, int64_t ms, drink_history_source_t source)
{
    drink_history_event_t event = { .source = source, .amount_ml = drink_intake_confirmation_amount(store) };
    assert(drink_history_next_id(history, &event.id) == DRINK_HISTORY_OK);
    assert(drink_record_date_capture(&event.when, event.id.boot, ms, clock));
    return event;
}

/** @brief Check defaults, independent options, write failures, reload and format handling. */
static void settings(void)
{
    drink_intake_store_t store;
    drink_intake_load(&store);
    assert(store.load_result == DRINK_INTAKE_MISSING && !store.active.goal_ml && !store.active.amount_ml);
    assert(drink_intake_save(&store, (drink_intake_settings_t){0}, NULL, false) == DRINK_INTAKE_UNCHANGED);
    assert(!flash.writes);
    assert(drink_intake_save(&store, (drink_intake_settings_t){3001, 250}, NULL, false) == DRINK_INTAKE_INVALID);
    assert(drink_intake_save(&store, (drink_intake_settings_t){3000, 2010}, NULL, false) == DRINK_INTAKE_INVALID);
    assert(drink_intake_save(&store, (drink_intake_settings_t){3000, 249}, NULL, false) == DRINK_INTAKE_INVALID);
    assert(drink_intake_save(&store, (drink_intake_settings_t){10100, 0}, NULL, false) == DRINK_INTAKE_INVALID);
    assert(drink_intake_save(&store, (drink_intake_settings_t){3000, 250}, NULL, true) == DRINK_INTAKE_TEST_MODE);
    assert(!flash.writes);
    assert(drink_intake_save(&store, (drink_intake_settings_t){3000, 0}, NULL, false) == DRINK_INTAKE_SAVED);
    drink_intake_load(&store);
    assert(store.load_result == DRINK_INTAKE_LOADED && store.active.goal_ml == 3000 && !store.active.amount_ml);
    uint64_t previous = flash.active;

    flash.set_error = ESP_FAIL;
    assert(drink_intake_save(&store, (drink_intake_settings_t){4000, 250}, &day_one, false) == DRINK_INTAKE_WRITE_FAILED);
    flash.set_error = ESP_OK;
    flash.commit_error = ESP_FAIL;
    assert(drink_intake_save(&store, (drink_intake_settings_t){4000, 250}, &day_one, false) == DRINK_INTAKE_WRITE_FAILED);
    assert(store.active.goal_ml == 3000 && !store.active.amount_ml && flash.active == previous);
    flash.commit_error = ESP_OK;
    assert(drink_intake_save(&store, (drink_intake_settings_t){4000, 250}, &day_one, false) == DRINK_INTAKE_SAVED);
    drink_intake_load(&store);
    assert(store.active.goal_ml == 4000 && store.active.amount_ml == 250 && store.goal_start_day);

    assert(drink_intake_save(&store, (drink_intake_settings_t){0, 250}, &day_one, false) == DRINK_INTAKE_SAVED);
    drink_intake_load(&store);
    assert(!store.active.goal_ml && store.active.amount_ml == 250 && !store.goal_start_day);
    flash.active ^= UINT64_C(3) << 48;
    drink_intake_load(&store);
    assert(store.load_result == DRINK_INTAKE_NEWER_VERSION);
    unsigned writes = flash.writes;
    assert(drink_intake_save(&store, (drink_intake_settings_t){2000, 500}, &day_one, false) ==
           DRINK_INTAKE_WRITE_UNAVAILABLE);
    assert(flash.writes == writes);
    flash.active = UINT64_MAX;
    drink_intake_load(&store);
    assert(store.load_result == DRINK_INTAKE_INVALID_RECORD && !store.active.goal_ml && !store.active.amount_ml);
    assert(drink_intake_save(&store, (drink_intake_settings_t){0}, NULL, false) == DRINK_INTAKE_SAVED);
    flash.open_error = ESP_FAIL;
    drink_intake_load(&store);
    assert(store.load_result == DRINK_INTAKE_READ_FAILED);
    assert(drink_intake_save(&store, (drink_intake_settings_t){2000, 500}, NULL, false) ==
           DRINK_INTAKE_WRITE_UNAVAILABLE);
    flash.open_error = ESP_OK;
}

/** @brief Check dated totals, immutable servings, replay, and independent goal changes. */
static void history(void)
{
    drink_intake_store_t store;
    drink_intake_load(&store);
    assert(!store.active.goal_ml && !store.active.amount_ml);
    drink_history_backend_t backend = { history_slots, history_read, history_write };
    drink_history_t *history;
    uint64_t boot;
    assert(drink_history_open(backend, &history) == DRINK_HISTORY_OK);
    assert(drink_history_begin_boot(history, &boot) == DRINK_HISTORY_OK);
    drink_intake_today_t today = drink_intake_today(&store, history, &day_one, false);
    assert(today.status == DRINK_INTAKE_TODAY_READY && !today.count && !today.total_ml);
    assert(drink_intake_today(&store, history, NULL, false).status == DRINK_INTAKE_TODAY_UNDATED);
    assert(drink_intake_today(&store, NULL, &day_one, false).status == DRINK_INTAKE_TODAY_UNAVAILABLE);

    drink_history_event_t unknown = capture(&store, history, &day_one, 500, DRINK_HISTORY_EARLY);
    assert(!unknown.amount_ml && drink_history_append(history, &unknown) == DRINK_HISTORY_OK);
    today = drink_intake_today(&store, history, &day_one, false);
    assert(today.count == 1 && !today.measured_count && !today.total_ml);

    assert(drink_intake_save(&store, (drink_intake_settings_t){3000, 250}, &day_one, false) == DRINK_INTAKE_SAVED);
    drink_history_event_t intent = capture(&store, history, &day_one, 1000, DRINK_HISTORY_REMINDER);
    assert(intent.amount_ml == 250);
    assert(drink_intake_save(&store, (drink_intake_settings_t){4000, 500}, &day_one, false) == DRINK_INTAKE_SAVED);
    drink_history_close(history);
    drink_intake_load(&store);
    assert(store.active.goal_ml == 4000 && store.active.amount_ml == 500);
    assert(drink_history_open(backend, &history) == DRINK_HISTORY_OK);
    assert(drink_history_replay(history, &intent) == DRINK_HISTORY_OK);
    assert(drink_history_replay(history, &intent) == DRINK_HISTORY_DUPLICATE);
    assert(drink_history_begin_boot(history, &boot) == DRINK_HISTORY_OK);
    today = drink_intake_today(&store, history, &day_one, false);
    assert(today.count == 2 && today.measured_count == 1 && today.total_ml == 250);
    assert(today.goal_ml == 4000 && today.bar_percent == 6);
    assert(drink_intake_today(&store, history, &day_one, true).status == DRINK_INTAKE_TODAY_DIAGNOSTIC);
    assert(drink_intake_today(&store, history, &day_one, true).count == 0);

    assert(drink_intake_save(&store, (drink_intake_settings_t){3000, 2000}, &day_two, false) == DRINK_INTAKE_SAVED);
    today = drink_intake_today(&store, history, &day_one, false);
    assert(!today.goal_ml && today.total_ml == 250 && today.count == 2);
    today = drink_intake_today(&store, history, &day_two, false);
    assert(today.goal_ml == 3000 && !today.total_ml && !today.count);
    for (unsigned i = 0; i < 2; ++i) {
        drink_history_event_t event = capture(&store, history, &day_two, 2000 + i, DRINK_HISTORY_EARLY);
        assert(event.amount_ml == 2000 && drink_history_append(history, &event) == DRINK_HISTORY_OK);
    }
    drink_history_event_t pending = capture(&store, history, NULL, 3000, DRINK_HISTORY_EARLY);
    assert(drink_history_append(history, &pending) == DRINK_HISTORY_OK);
    today = drink_intake_today(&store, history, &day_two, false);
    assert(today.total_ml == 4000 && today.count == 2 && today.bar_percent == 100);
    assert(drink_intake_save(&store, (drink_intake_settings_t){3000, 0}, &day_two, false) == DRINK_INTAKE_SAVED);
    unknown = capture(&store, history, &day_two, 4000, DRINK_HISTORY_EARLY);
    assert(!unknown.amount_ml && drink_history_append(history, &unknown) == DRINK_HISTORY_OK);
    today = drink_intake_today(&store, history, &day_two, false);
    assert(today.count == 3 && today.measured_count == 2 && today.total_ml == 4000 && today.bar_percent == 100);
    drink_clock_reading_t resolved = day_two;
    resolved.local.second = 5;
    drink_record_date_anchor_t anchor = {0};
    assert(drink_record_date_latch_anchor(&anchor, boot, 5000, &resolved));
    assert(drink_history_resolve(history, pending.id, &anchor) == DRINK_HISTORY_OK);
    today = drink_intake_today(&store, history, &day_two, false);
    assert(today.count == 4 && today.measured_count == 3 && today.total_ml == 6000 && today.bar_percent == 100);
    drink_history_close(history);
}

/**
 * @brief Run intake persistence and confirmation-seam regressions.
 * @return Zero after all checks pass.
 */
int main(void)
{
    settings();
    history();
    puts("drink_intake: storage, reload, immutable servings, replay, and trusted daily totals passed");
    return 0;
}
