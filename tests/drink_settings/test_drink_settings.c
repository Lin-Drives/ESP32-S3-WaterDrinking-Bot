/** @file
 * @brief Verify settings record handling and real App snapshots with a scripted host clock.
 */
#include <assert.h>
#include <setjmp.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "diag_comm.h"
#include "drink_clock_ble.h"
#include "drink_rtc.h"
#include "drink_timer_store.h"
#include "host_sdk.h"

static struct {
    esp_err_t init_error;
    esp_err_t read_error;
    esp_err_t write_error;
    esp_err_t commit_error;
    bool has_record;
    uint32_t stored;
    uint32_t staged;
    bool has_timer;
    bool staging_timer;
    uint64_t timer_stored;
    uint64_t timer_staged;
    unsigned timer_writes;
    unsigned writes;
    unsigned commits;
} flash;

typedef struct {
    int64_t seconds;
    bool timeout;
    bool offer_clock;
    bool fail_clock_read;
    esp_err_t write_error;
    diag_event_t event;
} scripted_step_t;

static struct {
    int64_t ble_deadline_ms;
    bool offer;
    bool fail_read;
    unsigned writes;
    drink_datetime_t value;
} clock_fixture;

static const scripted_step_t script[] = {
    { .seconds = 2400, .event = { .kind = DIAG_EVENT_SAVE_SETTINGS, .sequence = 1, .settings = {45, DRINK_STYLE_GENTLE} } },
    { .seconds = 2401, .event = { .kind = DIAG_EVENT_SAVE_SETTINGS, .sequence = 2, .settings = {45, DRINK_STYLE_PLAYFUL} } },
    { .seconds = 2402, .timeout = true },
    { .seconds = 2403, .write_error = ESP_FAIL,
      .event = { .kind = DIAG_EVENT_SAVE_SETTINGS, .sequence = 3, .settings = {10, DRINK_STYLE_BRIEF} } },
    { .seconds = 2404, .event = { .kind = DIAG_EVENT_PING, .sequence = 4 } },
    { .seconds = 2405, .event = { .kind = DIAG_EVENT_SHORT_MODE, .sequence = 5, .short_mode = true } },
    { .seconds = 2406, .event = { .kind = DIAG_EVENT_CONFIRM, .sequence = 6, .round = 1 } },
    { .seconds = 2415, .timeout = true },
    { .seconds = 2416, .event = { .kind = DIAG_EVENT_CONFIRM, .sequence = 7, .round = 1, .short_mode = true } },
    { .seconds = 2417, .event = { .kind = DIAG_EVENT_SAVE_SETTINGS, .sequence = 8,
                                .settings = {120, DRINK_STYLE_BRIEF}, .short_mode = true } },
    { .seconds = 2426, .timeout = true },
    { .seconds = 2427, .event = { .kind = DIAG_EVENT_CONFIRM, .sequence = 9, .round = 2, .short_mode = true } },
    { .seconds = 2428, .event = { .kind = DIAG_EVENT_SHORT_MODE, .sequence = 10, .short_mode = false } },
    { .seconds = 2429, .event = { .kind = DIAG_EVENT_SAVE_SETTINGS, .sequence = 11, .settings = {120, DRINK_STYLE_BRIEF} } },
};

#define SCRIPT_LENGTH (sizeof(script) / sizeof(script[0]))

static const scripted_step_t power_loss_script[] = {
    { .seconds = 60, .timeout = true },
    { .seconds = 90, .timeout = true },
};

static const scripted_step_t snooze_script[] = {
    { .seconds = 1, .event = { .kind = DIAG_EVENT_SHORT_MODE, .sequence = 1, .short_mode = true } },
    { .seconds = 11, .timeout = true },
    { .seconds = 12, .event = { .kind = DIAG_EVENT_SNOOZE, .sequence = 2, .round = 1, .short_mode = true } },
    { .seconds = 26, .timeout = true },
    { .seconds = 27, .timeout = true },
    { .seconds = 28, .event = { .kind = DIAG_EVENT_SHORT_MODE, .sequence = 3 } },
    { .seconds = 3600, .timeout = true },
    { .seconds = 3601, .event = { .kind = DIAG_EVENT_SNOOZE, .sequence = 4, .round = 1 } },
};

static const scripted_step_t clock_script[] = {
    { .seconds = 1, .event = { .kind = DIAG_EVENT_CLOCK_OPEN, .sequence = 1 } },
    { .seconds = 2, .timeout = true, .offer_clock = true },
    { .seconds = 3, .event = { .kind = DIAG_EVENT_CLOCK_CANCEL, .sequence = 2, .clock_request = 1 } },
    { .seconds = 4, .event = { .kind = DIAG_EVENT_CLOCK_OPEN, .sequence = 3 } },
    { .seconds = 5, .timeout = true, .offer_clock = true },
    { .seconds = 64, .event = { .kind = DIAG_EVENT_CLOCK_CONFIRM, .sequence = 4, .clock_request = 3 } },
    { .seconds = 65, .event = { .kind = DIAG_EVENT_CLOCK_OPEN, .sequence = 5 } },
    { .seconds = 66, .timeout = true, .offer_clock = true },
    { .seconds = 67, .event = { .kind = DIAG_EVENT_CLOCK_CONFIRM, .sequence = 6, .clock_request = 3 } },
    { .seconds = 68, .event = { .kind = DIAG_EVENT_CLOCK_CONFIRM, .sequence = 7, .clock_request = 5 } },
    { .seconds = 69, .event = { .kind = DIAG_EVENT_SHORT_MODE, .sequence = 8, .short_mode = true } },
    { .seconds = 70, .event = { .kind = DIAG_EVENT_CLOCK_OPEN, .sequence = 9, .short_mode = true } },
    { .seconds = 79, .timeout = true, .fail_clock_read = true },
    { .seconds = 80, .event = { .kind = DIAG_EVENT_CONFIRM, .sequence = 10, .round = 1, .short_mode = true } },
};

static int event_queue;
static int snapshot_queue;
static const scripted_step_t *timeline = script;
static size_t timeline_length = SCRIPT_LENGTH;
static size_t step;
static size_t published;
static int64_t clock_us;
static diag_snapshot_t snapshots[SCRIPT_LENGTH + 1];
static unsigned timer_writes_by_snapshot[SCRIPT_LENGTH + 1];
static jmp_buf stop_task;

/** @brief Simulate NVS initialization.
 * @return Injected status.
 */
esp_err_t nvs_flash_init(void)
{
    return flash.init_error;
}

/** @brief Simulate opening the isolated settings namespace.
 * @param[in] name Expected firmware namespace.
 * @param[in] mode Access requested by the firmware.
 * @param[out] handle Receives the corresponding test handle.
 * @return Success or absent namespace.
 */
esp_err_t nvs_open(const char *name, nvs_open_mode_t mode, nvs_handle_t *handle)
{
    assert(strcmp(name, "drink") == 0 && flash.init_error == ESP_OK);
    if (mode == NVS_READONLY && !flash.has_record && !flash.has_timer) return ESP_ERR_NVS_NOT_FOUND;
    *handle = mode + 1;
    return ESP_OK;
}

/** @brief Return the test record or an injected read error.
 * @param[in] handle Read-only test handle.
 * @param[in] key Expected settings key.
 * @param[out] value Receives the raw record on success.
 * @return Injected status.
 */
esp_err_t nvs_get_u32(nvs_handle_t handle, const char *key, uint32_t *value)
{
    assert(handle == NVS_READONLY + 1 && strcmp(key, "settings") == 0);
    if (flash.read_error != ESP_OK) return flash.read_error;
    if (!flash.has_record) return ESP_ERR_NVS_NOT_FOUND;
    *value = flash.stored;
    return ESP_OK;
}

/** @brief Return the timer record or an injected read error.
 * @param[in] handle Read-only test handle.
 * @param[in] key Expected timer key.
 * @param[out] value Receives the raw timer record.
 * @return Injected status or record availability.
 */
esp_err_t nvs_get_u64(nvs_handle_t handle, const char *key, uint64_t *value)
{
    assert(handle == NVS_READONLY + 1 && strcmp(key, "timer") == 0);
    if (flash.read_error != ESP_OK) return flash.read_error;
    if (!flash.has_timer) return ESP_ERR_NVS_NOT_FOUND;
    *value = flash.timer_stored;
    return ESP_OK;
}

/** @brief Stage the proposed record and count write attempts.
 * @param[in] handle Read/write test handle.
 * @param[in] key Expected settings key.
 * @param[in] value Raw record value to stage.
 * @return Injected status.
 */
esp_err_t nvs_set_u32(nvs_handle_t handle, const char *key, uint32_t value)
{
    assert(handle == NVS_READWRITE + 1 && strcmp(key, "settings") == 0);
    flash.writes++;
    flash.staging_timer = false;
    flash.staged = value;
    return flash.write_error;
}

/** @brief Stage a timer record and count the attempt.
 * @param[in] handle Read/write test handle.
 * @param[in] key Expected timer key.
 * @param[in] value Raw timer record to stage.
 * @return Injected status.
 */
esp_err_t nvs_set_u64(nvs_handle_t handle, const char *key, uint64_t value)
{
    assert(handle == NVS_READWRITE + 1 && strcmp(key, "timer") == 0);
    flash.timer_writes++;
    flash.staging_timer = true;
    flash.timer_staged = value;
    return flash.write_error;
}

/** @brief Promote the staged record to persistent fixture state on success.
 * @param[in] handle Read/write test handle.
 * @return Injected status.
 */
esp_err_t nvs_commit(nvs_handle_t handle)
{
    assert(handle == NVS_READWRITE + 1 && flash.write_error == ESP_OK);
    if (flash.staging_timer) {
        if (flash.commit_error == ESP_OK) {
            flash.timer_stored = flash.timer_staged;
            flash.has_timer = true;
        }
        return flash.commit_error;
    }
    flash.commits++;
    if (flash.commit_error == ESP_OK) {
        flash.stored = flash.staged;
        flash.has_record = true;
    }
    return flash.commit_error;
}

/** @brief Check that the closed handle was issued by the fixture.
 * @param[in] handle Handle under test.
 */
void nvs_close(nvs_handle_t handle)
{
    assert(handle == NVS_READONLY + 1 || handle == NVS_READWRITE + 1);
}

/** @brief Provide placeholder error text.
 * @param[in] err Unused SDK status.
 * @return Static placeholder.
 */
const char *esp_err_to_name(esp_err_t err)
{
    (void)err;
    return "test error";
}

/** @brief Discard logs while retaining compiler format checking.
 * @param[in] tag Unused tag.
 * @param[in] format Unused format.
 * @param[in] ... Unused values.
 */
void test_log(const char *tag, const char *format, ...)
{
    (void)tag;
    (void)format;
}

/** @brief Read the time of the current script step.
 * @return Monotonic microseconds.
 */
int64_t esp_timer_get_time(void)
{
    return clock_us;
}

/** @brief Check the App queue sizes and assign diagnostic handles.
 * @param[in] length Queue depth.
 * @param[in] size Item size.
 * @return Fixture handle for the identified queue.
 */
QueueHandle_t xQueueCreate(unsigned length, size_t size)
{
    if (size == sizeof(diag_event_t)) {
        assert(length == 8);
        return &event_queue;
    }
    assert(length == 1 && size == sizeof(diag_snapshot_t));
    return &snapshot_queue;
}

/** @brief Advance to the next scripted event or timeout, or exit the App loop.
 * @param[in] queue Event queue handle.
 * @param[out] item Event output.
 * @param[in] wait App-requested timeout in ticks.
 * @return True if an event was delivered.
 * @note Script steps can elide intermediate countdown snapshots.
 */
int xQueueReceive(QueueHandle_t queue, void *item, TickType_t wait)
{
    assert(queue == &event_queue && wait <= 100);
    if (step == timeline_length) longjmp(stop_task, 1);
    clock_us = timeline[step].seconds * INT64_C(1000000);
    flash.write_error = timeline[step].write_error;
    clock_fixture.offer = timeline[step].offer_clock;
    clock_fixture.fail_read = timeline[step].fail_clock_read;
    *(diag_event_t *)item = timeline[step].event;
    ((diag_event_t *)item)->sent_us = clock_us;
    return timeline[step++].timeout ? 0 : pdTRUE;
}

/** @brief Record what the App publishes at the current step.
 * @param[in] queue Snapshot queue handle.
 * @param[in] item Complete App view.
 * @return True if captured.
 */
int xQueueOverwrite(QueueHandle_t queue, const void *item)
{
    assert(queue == &snapshot_queue && published <= SCRIPT_LENGTH);
    timer_writes_by_snapshot[published] = flash.timer_writes;
    snapshots[published++] = *(const diag_snapshot_t *)item;
    return pdTRUE;
}

/** @brief Return a placeholder stack watermark.
 * @param[in] task Unused task handle.
 * @return A nonzero value in bytes.
 */
unsigned uxTaskGetStackHighWaterMark(void *task)
{
    (void)task;
    return 1024;
}

/** @brief Trap unexpected App termination.
 * @param[in] task Unused task handle.
 */
void vTaskDelete(void *task)
{
    (void)task;
    assert(false);
}

/** @brief Simulate the clock's shared I2C bus.
 * @return ESP_OK for the test bus.
 */
esp_err_t drink_rtc_init(void)
{
    return ESP_OK;
}

/** @brief Read the fixture clock only after a successful approval.
 * @param[out] local Fake RTC calendar on success.
 * @return ESP_OK when valid, or an injected read error.
 */
esp_err_t drink_rtc_read(drink_datetime_t *local)
{
    if (clock_fixture.writes == 0 || clock_fixture.fail_read) return ESP_FAIL;
    *local = clock_fixture.value;
    return ESP_OK;
}

/** @brief Capture a confirmed RTC write and verify the transport was closed first.
 * @param[in] local Calendar requested by App.
 * @param[out] verified Simulated readback.
 * @return ESP_OK on successful write.
 */
esp_err_t drink_rtc_write(drink_datetime_t local, drink_datetime_t *verified)
{
    assert(clock_fixture.ble_deadline_ms == 0);
    ++clock_fixture.writes;
    clock_fixture.value = *verified = local;
    return ESP_OK;
}

/** @brief Set the BLE fixture deadline after a local open command.
 * @param[in] deadline_ms Absolute monotonic deadline in milliseconds.
 * @return True for an available radio.
 */
bool drink_clock_ble_open(int64_t deadline_ms)
{
    assert(clock_fixture.ble_deadline_ms == 0);
    clock_fixture.ble_deadline_ms = deadline_ms;
    return true;
}

/** @brief Close the BLE fixture window. */
void drink_clock_ble_close(void)
{
    clock_fixture.ble_deadline_ms = 0;
}

/** @brief Deliver a proposal only at the scripted time.
 * @param[out] local Candidate local time.
 * @param[out] received_ms Monotonic receipt time.
 * @return Fixture transport state.
 */
drink_clock_ble_result_t drink_clock_ble_poll(drink_datetime_t *local, int64_t *received_ms)
{
    if (!clock_fixture.offer) return DRINK_BLE_WAITING;
    assert(clock_fixture.ble_deadline_ms > clock_us / 1000);
    *local = (drink_datetime_t){ .date = {2026, 12, 20}, .hour = 13, .minute = 40, .second = 58 };
    *received_ms = clock_us / 1000;
    return DRINK_BLE_PROPOSAL;
}

/** @brief Check defaults, format compatibility, range and step validation, and failed saves. */
static void storage(void)
{
    drink_settings_store_t store;
    drink_settings_load(&store);
    assert(store.load_result == DRINK_SETTINGS_DEFAULT_MISSING);
    assert(store.active.interval_minutes == 60 && store.active.style == DRINK_STYLE_GENTLE);
    assert(drink_settings_save(&store, store.active) == DRINK_SETTINGS_UNCHANGED && flash.writes == 0);

    const drink_settings_t invalid[] = {{0, 0}, {9, 0}, {11, 0}, {121, 0}, {60, DRINK_STYLE_COUNT}};
    for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); ++i)
        assert(drink_settings_save(&store, invalid[i]) == DRINK_SETTINGS_INVALID);
    assert(flash.writes == 0);

    assert(drink_settings_save(&store, (drink_settings_t){10, DRINK_STYLE_PLAYFUL}) == DRINK_SETTINGS_SAVED);
    assert(flash.stored == UINT32_C(0xD701010A));
    drink_settings_load(&store);
    assert(store.load_result == DRINK_SETTINGS_LOADED && store.active.interval_minutes == 10);
    flash.commit_error = ESP_FAIL;
    assert(drink_settings_save(&store, (drink_settings_t){120, DRINK_STYLE_BRIEF}) == DRINK_SETTINGS_WRITE_FAILED);
    assert(store.active.interval_minutes == 10 && store.active.style == DRINK_STYLE_PLAYFUL);
    assert(flash.stored == UINT32_C(0xD701010A));
    flash.commit_error = ESP_OK;
    assert(drink_settings_save(&store, store.active) == DRINK_SETTINGS_SAVED && flash.writes == 3);

    const uint32_t corrupt[] = { UINT32_C(0x0701013C), UINT32_C(0xD7010110), UINT32_C(0xD701033C) };
    for (size_t i = 0; i < sizeof(corrupt) / sizeof(corrupt[0]); ++i) {
        flash.stored = corrupt[i];
        drink_settings_load(&store);
        assert(store.load_result == DRINK_SETTINGS_DEFAULT_INVALID);
        assert(store.active.interval_minutes == 60 && store.active.style == DRINK_STYLE_GENTLE);
        assert(flash.stored == corrupt[i]);
        assert(drink_settings_save(&store, store.active) == DRINK_SETTINGS_SAVED);
        assert(flash.stored == UINT32_C(0xD701003C));
    }
    flash.read_error = ESP_ERR_NVS_TYPE_MISMATCH;
    drink_settings_load(&store);
    assert(store.load_result == DRINK_SETTINGS_DEFAULT_INVALID);
    flash.read_error = ESP_OK;
    flash.stored = UINT32_C(0xD702013C);
    drink_settings_load(&store);
    assert(store.load_result == DRINK_SETTINGS_DEFAULT_VERSION);
    assert(drink_settings_save(&store, (drink_settings_t){90, DRINK_STYLE_PLAYFUL}) == DRINK_SETTINGS_WRITE_UNAVAILABLE);
    assert(flash.stored == UINT32_C(0xD702013C));
    flash.init_error = ESP_FAIL;
    drink_settings_load(&store);
    assert(store.load_result == DRINK_SETTINGS_DEFAULT_UNAVAILABLE);
    assert(store.active.interval_minutes == 60 && store.active.style == DRINK_STYLE_GENTLE);
    assert(drink_settings_save(&store, store.active) == DRINK_SETTINGS_WRITE_UNAVAILABLE);
}

/** @brief Verify App timing and acknowledgement behavior across events, refreshes, and reboot. */
static void app_snapshots(void)
{
    memset(&flash, 0, sizeof(flash));
    assert(diag_comm_init());
    if (setjmp(stop_task) == 0) diag_app_task(NULL);
    assert(published == SCRIPT_LENGTH + 1);
    assert(snapshots[0].settings_load_result == DRINK_SETTINGS_DEFAULT_MISSING);
    assert(!snapshots[0].short_mode && snapshots[0].drink.next_reminder_ms == 3600000);
    assert(snapshots[1].save_result == DRINK_SETTINGS_SAVED && snapshots[1].drink.next_reminder_ms == 2700000);
    assert(snapshots[1].drink.round_start_ms == 0 && snapshots[1].drink.round == 1);
    assert(snapshots[1].drink.confirmed_count == 0);
    assert(snapshots[2].drink.next_reminder_ms == snapshots[1].drink.next_reminder_ms);
    assert(snapshots[2].settings.style == DRINK_STYLE_PLAYFUL);
    assert(snapshots[3].has_save_result && snapshots[3].save_sequence == 2);
    assert(snapshots[3].save_result == DRINK_SETTINGS_SAVED && snapshots[3].seconds == 2402);
    assert(snapshots[4].settings.interval_minutes == 45 && snapshots[4].settings.style == DRINK_STYLE_PLAYFUL);
    assert(snapshots[4].drink.next_reminder_ms == 2700000);
    assert(snapshots[5].save_sequence == 3 && snapshots[5].save_result == DRINK_SETTINGS_WRITE_FAILED);
    assert(snapshots[6].short_mode && snapshots[6].drink.phase == DRINK_FSM_COUNTING);
    assert(snapshots[6].drink.confirmed_count == 0 && snapshots[6].drink.next_reminder_ms == 2415000);
    assert(snapshots[7].drink.confirmed_count == 0 && snapshots[7].confirm_result == DRINK_FSM_IGNORED);
    assert(snapshots[8].drink.phase == DRINK_FSM_REMINDING && snapshots[8].drink.confirmed_count == 0);
    assert(snapshots[9].drink.confirmed_count == 1 && snapshots[9].drink.next_reminder_ms == 2426000);
    assert(snapshots[10].save_result == DRINK_SETTINGS_TEST_MODE && snapshots[10].settings.interval_minutes == 45);
    assert(snapshots[11].drink.phase == DRINK_FSM_REMINDING && snapshots[11].drink.confirmed_count == 1);
    assert(snapshots[12].drink.round == 3 && snapshots[12].drink.confirmed_count == 2);
    assert(snapshots[12].confirm_sequence == 9 && snapshots[12].confirm_result == DRINK_FSM_OK);
    assert(timer_writes_by_snapshot[12] == timer_writes_by_snapshot[5]);
    assert(!snapshots[13].short_mode && snapshots[13].drink.confirmed_count == 0 && snapshots[13].drink.round == 1);
    assert(snapshots[13].drink.next_reminder_ms == 2700000);
    assert(snapshots[14].settings.interval_minutes == 120 && snapshots[14].drink.interval_ms == 7200000);
    assert(flash.writes == 4 && flash.commits == 3);

    clock_us = 0;
    published = 0;
    if (setjmp(stop_task) == 0) diag_app_task(NULL);
    assert(published == 1 && snapshots[0].settings_load_result == DRINK_SETTINGS_LOADED);
    assert(snapshots[0].settings.style == DRINK_STYLE_BRIEF && snapshots[0].settings.interval_minutes == 120);
    assert(!snapshots[0].short_mode && snapshots[0].drink.next_reminder_ms == 4771000);
    assert(!snapshots[0].has_save_result && snapshots[0].drink.confirmed_count == 0);
}

/** @brief Verify short-mode snooze expiry, isolation, and the daily snooze duration. */
static void snooze_timing(void)
{
    memset(&flash, 0, sizeof(flash));
    timeline = snooze_script;
    timeline_length = sizeof(snooze_script) / sizeof(snooze_script[0]);
    step = published = 0;
    clock_us = 0;
    if (setjmp(stop_task) == 0) diag_app_task(NULL);
    assert(published == timeline_length + 1);
    assert(snapshots[2].drink.phase == DRINK_FSM_REMINDING && snapshots[2].drink.bright);
    assert(snapshots[3].drink.phase == DRINK_FSM_SNOOZED && snapshots[3].drink.next_reminder_ms == 27000);
    assert(snapshots[4].drink.phase == DRINK_FSM_SNOOZED && !snapshots[4].drink.bright);
    assert(snapshots[5].drink.phase == DRINK_FSM_REMINDING && snapshots[5].drink.bright);
    assert(snapshots[5].drink.round == 1 && snapshots[5].drink.confirmed_count == 0);
    assert(timer_writes_by_snapshot[5] == 0);
    assert(!snapshots[6].short_mode && snapshots[6].drink.next_reminder_ms == 3600000);
    assert(snapshots[8].drink.phase == DRINK_FSM_SNOOZED && snapshots[8].drink.next_reminder_ms == 3901000);
}

/** @brief Check periodic progress writes, power loss recovery, and checkpoint write failures. */
static void timer_checkpoints(void)
{
    memset(&flash, 0, sizeof(flash));
    drink_settings_store_t settings;
    drink_settings_load(&settings);
    assert(drink_settings_save(&settings, (drink_settings_t){60, DRINK_STYLE_BRIEF}) == DRINK_SETTINGS_SAVED);
    uint32_t saved_settings = flash.stored;

    timeline = power_loss_script;
    timeline_length = sizeof(power_loss_script) / sizeof(power_loss_script[0]);
    step = published = 0;
    clock_us = 0;
    if (setjmp(stop_task) == 0) diag_app_task(NULL);
    assert(published == 3 && flash.timer_writes == 1);
    assert(flash.writes == 1 && flash.stored == saved_settings);
    assert(snapshots[2].drink.next_reminder_ms - snapshots[2].drink.now_ms == 3510000);

    clock_us = 0;
    published = 0;
    if (setjmp(stop_task) == 0) diag_app_task(NULL);
    assert(published == 1 && snapshots[0].drink.next_reminder_ms == 3540000);
    assert(snapshots[0].settings_load_result == DRINK_SETTINGS_LOADED);
    assert(snapshots[0].settings.style == DRINK_STYLE_BRIEF && snapshots[0].settings.interval_minutes == 60);
    assert(snapshots[0].drink.round_elapsed_before_start_ms == 60000);
    assert(snapshots[0].drink.confirmed_count == 0 && flash.timer_writes == 1);

    drink_timer_store_t store;
    drink_fsm_checkpoint_t checkpoint;
    assert(drink_timer_load(&store, 60, &checkpoint));
    assert(checkpoint.phase == DRINK_FSM_COUNTING && checkpoint.remaining_ms == 3540000);
    drink_timer_save(&store, 60, &snapshots[0].drink);
    assert(flash.timer_writes == 1);
    assert(!drink_timer_load(&store, 65, &checkpoint));
    assert(drink_timer_load(&store, 60, &checkpoint));
    uint64_t last = flash.timer_stored;
    flash.commit_error = ESP_FAIL;
    drink_fsm_snapshot_t alert = snapshots[0].drink;
    alert.phase = DRINK_FSM_REMINDING;
    drink_timer_save(&store, 60, &alert);
    assert(flash.timer_writes == 2 && store.last_saved == last && flash.timer_stored == last);
    flash.commit_error = ESP_OK;
    drink_timer_save(&store, 60, &alert);
    assert(drink_timer_load(&store, 60, &checkpoint));
    assert(checkpoint.phase == DRINK_FSM_REMINDING && checkpoint.remaining_ms == 0);

    flash.timer_stored = UINT64_C(0xD8023C0000360440);
    assert(!drink_timer_load(&store, 60, &checkpoint) && !store.writable);
    drink_timer_save(&store, 60, &alert);
    assert(flash.timer_writes == 3 && flash.timer_stored == UINT64_C(0xD8023C0000360440));
}

/** @brief Verify clock confirmation, timeout, diagnostics, and monotonic reminders through App. */
static void clock_timing(void)
{
    memset(&flash, 0, sizeof(flash));
    timeline = clock_script;
    timeline_length = sizeof(clock_script) / sizeof(clock_script[0]);
    step = published = 0;
    clock_us = 0;
    if (setjmp(stop_task) == 0) diag_app_task(NULL);
    assert(published == timeline_length + 1 && clock_fixture.writes == 1);
    assert(!snapshots[0].clock.valid);
    assert(snapshots[1].clock_sync.phase == DRINK_CLOCK_WAITING);
    assert(snapshots[2].clock_sync.phase == DRINK_CLOCK_CANDIDATE && !snapshots[2].clock.valid);
    assert(snapshots[3].clock_sync.phase == DRINK_CLOCK_IDLE && !snapshots[3].clock.valid);
    assert(snapshots[6].clock_sync.phase == DRINK_CLOCK_EXPIRED && !snapshots[6].clock.valid);
    assert(snapshots[9].clock_sync.phase == DRINK_CLOCK_CANDIDATE && !snapshots[9].clock.valid);
    assert(snapshots[10].clock_sync.phase == DRINK_CLOCK_SAVED && snapshots[10].clock.valid);
    assert(snapshots[10].clock.local.minute == 41 && snapshots[10].clock.local.second == 0);
    assert(snapshots[10].drink.next_reminder_ms == snapshots[0].drink.next_reminder_ms);
    assert(snapshots[10].drink.confirmed_count == 0 && snapshots[10].processed == 0);
    assert(snapshots[12].short_mode && clock_fixture.ble_deadline_ms == 0);
    assert(snapshots[13].drink.phase == DRINK_FSM_REMINDING && !snapshots[13].clock.valid);
    assert(snapshots[14].drink.confirmed_count == 1 && snapshots[14].drink.next_reminder_ms == 90000);
}

/** @brief Run the host persistence and App integration suites.
 * @return Zero after all assertions pass.
 */
int main(void)
{
    storage();
    app_snapshots();
    snooze_timing();
    timer_checkpoints();
    clock_timing();
    puts("drink_settings: storage and App snapshots passed");
    return 0;
}
