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
#include "drink_confirmation.h"
#include "drink_lan_app.h"
#include "drink_power_board.h"
#include "drink_rtc.h"
#include "drink_timer_store.h"
#include "host_sdk.h"

typedef struct {
    size_t size;
    unsigned char data[DRINK_HISTORY_SNAPSHOT_BYTES];
} blob_t;

typedef enum {
    WRITE_NONE,
    WRITE_INTENT,
    WRITE_BASE,
    WRITE_DELTA,
    WRITE_WITNESS,
    WRITE_TIMER,
    ERASE_INTENT,
} write_kind_t;

typedef enum {
    STAGE_NONE,
    STAGE_SETTINGS,
    STAGE_TIMER,
    STAGE_INTAKE,
} staged_key_t;

static struct {
    esp_err_t init_error;
    esp_err_t read_error;
    esp_err_t write_error;
    esp_err_t commit_error;
    bool has_record;
    uint32_t stored;
    uint32_t staged;
    bool has_timer;
    staged_key_t staged_key;
    bool has_intake;
    uint64_t intake_stored;
    uint64_t timer_stored;
    uint64_t staged_u64;
    unsigned timer_writes;
    unsigned intake_writes;
    unsigned writes;
    unsigned commits;
    blob_t blobs[DRINK_HISTORY_WITNESS_KEY + 2];
    blob_t staged_blob;
    blob_t *target;
    write_kind_t staged_kind;
    write_kind_t fault;
    bool persist_on_error;
    unsigned available_entries_limit;
    unsigned intent_writes;
} flash;

#define HISTORY_HANDLE 3
#define INTENT_INDEX (DRINK_HISTORY_WITNESS_KEY + 1)
#define EXPECTED_PENDING_CAPACITY 100U

typedef struct {
    int64_t seconds;
    bool timeout;
    bool offer_clock;
    bool fail_clock_read;
    bool set_history_fault;
    bool persist_on_error;
    bool shutdown_enabled;
    bool key_pressed;
    write_kind_t history_fault;
    esp_err_t write_error;
    unsigned queued_ms;
    drink_power_sample_t power;
    drink_datetime_t calendar;
    diag_event_t event;
} scripted_step_t;

static struct {
    int64_t ble_deadline_ms;
    bool offer;
    bool fail_read;
    bool trusted;
    unsigned writes;
    drink_datetime_t value;
} clock_fixture;

static const scripted_step_t script[] = {
    { .seconds = 2400, .event = { .kind = DIAG_EVENT_SAVE_SETTINGS, .sequence = 1, .settings = {45, DRINK_STYLE_GENTLE, DRINK_VOLUME_MEDIUM} } },
    { .seconds = 2401, .event = { .kind = DIAG_EVENT_SAVE_SETTINGS, .sequence = 2, .settings = {45, DRINK_STYLE_PLAYFUL, DRINK_VOLUME_MEDIUM} } },
    { .seconds = 2402, .timeout = true },
    { .seconds = 2403, .write_error = ESP_FAIL,
      .event = { .kind = DIAG_EVENT_SAVE_SETTINGS, .sequence = 3, .settings = {10, DRINK_STYLE_BRIEF, DRINK_VOLUME_MEDIUM} } },
    { .seconds = 2404, .event = { .kind = DIAG_EVENT_PING, .sequence = 4 } },
    { .seconds = 2405, .event = { .kind = DIAG_EVENT_SHORT_MODE, .sequence = 5, .short_mode = true } },
    { .seconds = 2406, .event = { .kind = DIAG_EVENT_CONFIRM, .sequence = 6, .round = 1 } },
    { .seconds = 2415, .timeout = true },
    { .seconds = 2416, .event = { .kind = DIAG_EVENT_CONFIRM, .sequence = 7, .round = 1, .short_mode = true } },
    { .seconds = 2417, .event = { .kind = DIAG_EVENT_SAVE_SETTINGS, .sequence = 8,
                                .settings = {120, DRINK_STYLE_BRIEF, DRINK_VOLUME_MEDIUM}, .short_mode = true } },
    { .seconds = 2426, .timeout = true },
    { .seconds = 2427, .event = { .kind = DIAG_EVENT_CONFIRM, .sequence = 9, .round = 2, .short_mode = true } },
    { .seconds = 2428, .event = { .kind = DIAG_EVENT_SHORT_MODE, .sequence = 10, .short_mode = false } },
    { .seconds = 2429, .event = { .kind = DIAG_EVENT_SAVE_SETTINGS, .sequence = 11, .settings = {120, DRINK_STYLE_BRIEF, DRINK_VOLUME_MEDIUM} } },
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

static const scripted_step_t intake_script[] = {
    { .seconds = 1, .event = { .kind = DIAG_EVENT_SAVE_INTAKE, .sequence = 1, .intake = {3000, 250} } },
    { .seconds = 2, .write_error = ESP_FAIL,
      .event = { .kind = DIAG_EVENT_SAVE_INTAKE, .sequence = 2, .intake = {4000, 500} } },
    { .seconds = 3, .event = { .kind = DIAG_EVENT_SHORT_MODE, .sequence = 3, .short_mode = true } },
    { .seconds = 4, .event = { .kind = DIAG_EVENT_SAVE_INTAKE, .sequence = 4, .intake = {4000, 500} } },
    { .seconds = 5, .event = { .kind = DIAG_EVENT_SHORT_MODE, .sequence = 5 } },
    { .seconds = 6, .event = { .kind = DIAG_EVENT_SAVE_INTAKE, .sequence = 6, .intake = {4000, 250} } },
    { .seconds = 7, .event = { .kind = DIAG_EVENT_PING, .sequence = 7 } },
};

static int event_queue;
static int snapshot_queue;
static const scripted_step_t *timeline = script;
static size_t timeline_length = SCRIPT_LENGTH;
static size_t step;
static size_t published;
static int64_t clock_us;
#define SNAPSHOT_LIMIT 32

static diag_snapshot_t snapshots[SNAPSHOT_LIMIT];
static unsigned voice_requests;
static struct {
    uint32_t sequence;
    esp_err_t result;
    diag_history_page_t history;
} lan_replies[8];
static size_t lan_reply_count;
static drink_volume_t last_voice_volume;
static unsigned timer_writes_by_snapshot[SNAPSHOT_LIMIT];
static jmp_buf stop_task;

/** @brief Keep radio startup out of the host fixture. */
void drink_lan_app_start(void) {}

/**
 * @brief Capture App replies from the optional LAN task.
 * @param[in] sequence Request identifier.
 * @param[in] result Completed App status.
 * @param[in] history History page if the request read records.
 */
void drink_lan_app_reply(uint32_t sequence, esp_err_t result, const diag_history_page_t *history)
{
    assert(lan_reply_count < sizeof(lan_replies) / sizeof(lan_replies[0]));
    lan_replies[lan_reply_count].sequence = sequence;
    lan_replies[lan_reply_count].result = result;
    if (history) lan_replies[lan_reply_count].history = *history;
    ++lan_reply_count;
}

static struct {
    drink_power_sample_t sample;
    bool shutdown_enabled;
    bool key_pressed;
    bool released;
    unsigned release_count;
    unsigned restore_count;
    unsigned simulated_cutoff_logs;
} power_fixture;

/** @brief Keep fixture measurements independent from ADC initialization. */
void drink_power_adc_init(void) {}

/**
 * @brief Inject a calibrated or failed voltage sample.
 * @return The sample for the current script step.
 */
drink_power_measurement_t drink_power_board_measure(void)
{
    return (drink_power_measurement_t){ .sample = power_fixture.sample };
}

/**
 * @brief Inject the manual latch-release build option.
 * @return Whether the current step permits manual power-off.
 */
bool drink_power_board_shutdown_enabled(void)
{
    return power_fixture.shutdown_enabled;
}

/**
 * @brief Verify the timer and confirmation state at the moment of latch release.
 * @return False when the physical button has been pressed again.
 */
bool drink_power_board_release(void)
{
    assert(power_fixture.shutdown_enabled && flash.has_timer && !power_fixture.released);
    assert(flash.blobs[INTENT_INDEX].size == 0 && flash.staged_key == STAGE_NONE);
    if (power_fixture.key_pressed) return false;
    power_fixture.released = true;
    ++power_fixture.release_count;
    return true;
}

/**
 * @brief Verify the timer is durable before a second-undervoltage latch cut.
 * @return True after the fixture records the cut.
 */
bool drink_power_board_cut(void)
{
    assert(flash.has_timer && !power_fixture.released);
    assert(flash.blobs[INTENT_INDEX].size == 0 && flash.staged_key == STAGE_NONE);
    power_fixture.released = true;
    ++power_fixture.release_count;
    return true;
}

/** @brief Verify latch restoration when the fixture stays powered. */
void drink_power_board_restore(void)
{
    assert(power_fixture.released);
    power_fixture.released = false;
    ++power_fixture.restore_count;
}

/**
 * @brief Simulate the controlled shutdown hold trial while external power persists.
 * @param[in] ticks Delay in fixture scheduler ticks.
 */
void vTaskDelay(TickType_t ticks)
{
    assert(power_fixture.released && ticks == pdMS_TO_TICKS(350));
    clock_us += (int64_t)ticks * portTICK_PERIOD_MS * 1000;
}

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
    if (flash.init_error != ESP_OK) return flash.init_error;
    if (strcmp(name, "drink_hist") == 0) {
        *handle = mode + HISTORY_HANDLE;
        return ESP_OK;
    }
    assert(strcmp(name, "drink") == 0);
    if (mode == NVS_READONLY && !flash.has_record && !flash.has_timer && !flash.has_intake && !flash.blobs[INTENT_INDEX].size) {
        return ESP_ERR_NVS_NOT_FOUND;
    }
    *handle = mode + 1;
    return ESP_OK;
}

/** @brief Open a namespace through a partition-specific handle.
 * @param[in] partition Test partition.
 * @param[in] name Namespace.
 * @param[in] mode Read or write access.
 * @param[out] handle Open handle.
 * @return Lookup result.
 */
esp_err_t nvs_open_from_partition(const char *partition, const char *name, nvs_open_mode_t mode, nvs_handle_t *handle)
{
    (void)partition;
    return nvs_open(name, mode, handle);
}

/** @brief Supply the capacity gate with a simulated budget.
 * @param[in] partition Test partition.
 * @param[out] stats Available entries.
 * @return ESP_OK for the test partition.
 */
esp_err_t nvs_get_stats(const char *partition, nvs_stats_t *stats)
{
    (void)partition;
    stats->available_entries = flash.available_entries_limit ? flash.available_entries_limit : 300;
    return ESP_OK;
}

/** @brief Locate the persistent value used by either NVS adapter.
 * @param[in] handle Open namespace handle.
 * @param[in] key Key inside that namespace.
 * @return Backing fixture blob.
 */
static blob_t *lookup_blob(nvs_handle_t handle, const char *key)
{
    if (handle < HISTORY_HANDLE) {
        assert(strcmp(key, "confirm") == 0);
        return &flash.blobs[INTENT_INDEX];
    }
    if (strcmp(key, "base") == 0) return &flash.blobs[0];
    if (strcmp(key, "rev") == 0) return &flash.blobs[DRINK_HISTORY_WITNESS_KEY];
    assert(strlen(key) == 3 && key[0] == 'd');
    unsigned delta = (unsigned)(key[1] - '0') * 10 + (unsigned)(key[2] - '0');
    assert(delta > 0 && delta <= DRINK_HISTORY_DELTA_SLOTS);
    return &flash.blobs[delta];
}

/** @brief Read the last committed blob.
 * @param[in] handle Open handle.
 * @param[in] key Blob key.
 * @param[out] value Destination buffer.
 * @param[in,out] size Capacity and resulting byte count.
 * @return Lookup or size result.
 */
esp_err_t nvs_get_blob(nvs_handle_t handle, const char *key, void *value, size_t *size)
{
    const blob_t *blob = lookup_blob(handle, key);
    if (!blob->size) return ESP_ERR_NVS_NOT_FOUND;
    if (*size < blob->size) return ESP_ERR_NVS_INVALID_LENGTH;
    *size = blob->size;
    memcpy(value, blob->data, blob->size);
    return ESP_OK;
}

/** @brief Stage a blob replacement and identify its confirmation phase.
 * @param[in] handle Open write handle.
 * @param[in] key Blob key.
 * @param[in] value Blob bytes.
 * @param[in] size Byte count.
 * @return ESP_OK after staging.
 */
esp_err_t nvs_set_blob(nvs_handle_t handle, const char *key, const void *value, size_t size)
{
    assert(size <= sizeof(flash.staged_blob.data));
    flash.target = lookup_blob(handle, key);
    flash.staged_blob.size = size;
    memcpy(flash.staged_blob.data, value, size);
    flash.staged_kind = handle < HISTORY_HANDLE ? WRITE_INTENT :
                        key[0] == 'b' ? WRITE_BASE : key[0] == 'r' ? WRITE_WITNESS : WRITE_DELTA;
    if (flash.staged_kind == WRITE_INTENT) ++flash.intent_writes;
    return ESP_OK;
}

/** @brief Stage removal of the completed intent.
 * @param[in] handle Open write handle.
 * @param[in] key Intent key.
 * @return Success or absent intent.
 */
esp_err_t nvs_erase_key(nvs_handle_t handle, const char *key)
{
    blob_t *target = lookup_blob(handle, key);
    if (!target->size) return ESP_ERR_NVS_NOT_FOUND;
    flash.target = target;
    flash.staged_blob.size = 0;
    flash.staged_kind = ERASE_INTENT;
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

/** @brief Return a timer or intake record, with injected read failures.
 * @param[in] handle Read-only test handle.
 * @param[in] key Requested 64-bit record key.
 * @param[out] value Receives the raw timer record.
 * @return Injected status or record availability.
 */
esp_err_t nvs_get_u64(nvs_handle_t handle, const char *key, uint64_t *value)
{
    if (handle == HISTORY_HANDLE + NVS_READONLY) {
        size_t size = sizeof(*value);
        return nvs_get_blob(handle, key, value, &size);
    }
    assert(handle == NVS_READONLY + 1);
    if (flash.read_error != ESP_OK) return flash.read_error;
    if (strcmp(key, "intake") == 0) {
        if (!flash.has_intake) return ESP_ERR_NVS_NOT_FOUND;
        *value = flash.intake_stored;
        return ESP_OK;
    }
    assert(strcmp(key, "timer") == 0);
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
    flash.staged_key = STAGE_SETTINGS;
    flash.staged = value;
    return flash.write_error;
}

/** @brief Stage a timer or intake record and count the attempt.
 * @param[in] handle Read/write test handle.
 * @param[in] key Requested 64-bit record key.
 * @param[in] value Raw timer record to stage.
 * @return Injected status.
 */
esp_err_t nvs_set_u64(nvs_handle_t handle, const char *key, uint64_t value)
{
    if (handle == HISTORY_HANDLE + NVS_READWRITE) return nvs_set_blob(handle, key, &value, sizeof(value));
    assert(handle == NVS_READWRITE + 1);
    if (strcmp(key, "intake") == 0) {
        ++flash.intake_writes;
        flash.staged_key = STAGE_INTAKE;
    } else {
        assert(strcmp(key, "timer") == 0);
        ++flash.timer_writes;
        flash.staged_key = STAGE_TIMER;
        flash.staged_kind = WRITE_TIMER;
    }
    flash.staged_u64 = value;
    return flash.write_error;
}

/** @brief Promote the staged record to persistent fixture state on success.
 * @param[in] handle Read/write test handle.
 * @return Injected status.
 */
esp_err_t nvs_commit(nvs_handle_t handle)
{
    assert(handle == NVS_READWRITE + 1 || handle == HISTORY_HANDLE + NVS_READWRITE);
    bool fault = flash.staged_kind != WRITE_NONE && flash.fault == flash.staged_kind;
    bool persists = !fault || flash.persist_on_error;
    if (flash.target != NULL) {
        if (persists) *flash.target = flash.staged_blob;
        return fault ? ESP_FAIL : ESP_OK;
    }
    if (handle == HISTORY_HANDLE + NVS_READWRITE) return ESP_OK;
    if (flash.staged_key == STAGE_SETTINGS) ++flash.commits;
    if (!persists || flash.commit_error != ESP_OK) return fault ? ESP_FAIL : flash.commit_error;
    switch (flash.staged_key) {
    case STAGE_NONE:
        break;
    case STAGE_SETTINGS:
        flash.stored = flash.staged;
        flash.has_record = true;
        break;
    case STAGE_TIMER:
        flash.timer_stored = flash.staged_u64;
        flash.has_timer = true;
        break;
    case STAGE_INTAKE:
        flash.intake_stored = flash.staged_u64;
        flash.has_intake = true;
        break;
    }
    return fault ? ESP_FAIL : ESP_OK;
}

/** @brief Check that the closed handle was issued by the fixture.
 * @param[in] handle Handle under test.
 */
void nvs_close(nvs_handle_t handle)
{
    assert(handle >= NVS_READONLY + 1 && handle <= NVS_READWRITE + HISTORY_HANDLE);
    if (handle == NVS_READWRITE + 1 || handle == NVS_READWRITE + HISTORY_HANDLE) {
        flash.target = NULL;
        flash.staged_kind = WRITE_NONE;
        flash.staged_key = STAGE_NONE;
    }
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

/** @brief Count successful simulated cutoffs and verify that their timer is durable.
 * @param[in] tag Unused tag.
 * @param[in] format Log message format.
 * @param[in] ... Unused values.
 */
void test_log(const char *tag, const char *format, ...)
{
    (void)tag;
    if (strstr(format, "would release GPIO7") != NULL) {
        assert(flash.has_timer && !power_fixture.released && flash.staged_key == STAGE_NONE);
        ++power_fixture.simulated_cutoff_logs;
    }
}

/**
 * @brief Capture a playback request without creating an audio task.
 * @param[in] volume Requested playback level.
 */
void drink_voice_announce(drink_volume_t volume)
{
    last_voice_volume = volume;
    ++voice_requests;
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
    if (timeline[step].set_history_fault) {
        flash.fault = timeline[step].history_fault;
        flash.persist_on_error = timeline[step].persist_on_error;
    }
    clock_fixture.offer = timeline[step].offer_clock;
    clock_fixture.fail_read = timeline[step].fail_clock_read;
    power_fixture.sample = timeline[step].power;
    power_fixture.shutdown_enabled = timeline[step].shutdown_enabled;
    power_fixture.key_pressed = timeline[step].key_pressed;
    if (drink_datetime_valid(timeline[step].calendar)) {
        clock_fixture.trusted = true;
        clock_fixture.value = timeline[step].calendar;
    }
    *(diag_event_t *)item = timeline[step].event;
    ((diag_event_t *)item)->sent_us = clock_us - timeline[step].queued_ms * INT64_C(1000);
    return timeline[step++].timeout ? 0 : pdTRUE;
}

/** @brief Record what the App publishes at the current step.
 * @param[in] queue Snapshot queue handle.
 * @param[in] item Complete App view.
 * @return True if captured.
 */
int xQueueOverwrite(QueueHandle_t queue, const void *item)
{
    assert(queue == &snapshot_queue && published < SNAPSHOT_LIMIT);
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
    if ((!clock_fixture.trusted && clock_fixture.writes == 0) || clock_fixture.fail_read) return ESP_FAIL;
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

    const drink_settings_t invalid[] = {
        {0, DRINK_STYLE_GENTLE, DRINK_VOLUME_MEDIUM}, {9, DRINK_STYLE_GENTLE, DRINK_VOLUME_MEDIUM},
        {11, DRINK_STYLE_GENTLE, DRINK_VOLUME_MEDIUM}, {121, DRINK_STYLE_GENTLE, DRINK_VOLUME_MEDIUM},
        {60, DRINK_STYLE_COUNT, DRINK_VOLUME_MEDIUM}, {60, DRINK_STYLE_GENTLE, DRINK_VOLUME_COUNT},
    };
    for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); ++i)
        assert(drink_settings_save(&store, invalid[i]) == DRINK_SETTINGS_INVALID);
    assert(flash.writes == 0);

    assert(drink_settings_save(&store, (drink_settings_t){10, DRINK_STYLE_PLAYFUL, DRINK_VOLUME_MEDIUM}) == DRINK_SETTINGS_SAVED);
    assert(flash.stored == UINT32_C(0xD701010A));
    drink_settings_load(&store);
    assert(store.load_result == DRINK_SETTINGS_LOADED && store.active.interval_minutes == 10);
    assert(store.active.volume == DRINK_VOLUME_MEDIUM);
    flash.commit_error = ESP_FAIL;
    assert(drink_settings_save(&store, (drink_settings_t){120, DRINK_STYLE_BRIEF, DRINK_VOLUME_MEDIUM}) == DRINK_SETTINGS_WRITE_FAILED);
    assert(store.active.interval_minutes == 10 && store.active.style == DRINK_STYLE_PLAYFUL);
    assert(flash.stored == UINT32_C(0xD701010A));
    flash.commit_error = ESP_OK;
    assert(drink_settings_save(&store, store.active) == DRINK_SETTINGS_SAVED && flash.writes == 3);

    const uint32_t corrupt[] = { UINT32_C(0x0701013C), UINT32_C(0xD7010110), UINT32_C(0xD701033C), UINT32_C(0xD702403C) };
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
    flash.stored = UINT32_C(0xD703013C);
    drink_settings_load(&store);
    assert(store.load_result == DRINK_SETTINGS_DEFAULT_VERSION);
    assert(drink_settings_save(&store, (drink_settings_t){90, DRINK_STYLE_PLAYFUL, DRINK_VOLUME_MEDIUM}) == DRINK_SETTINGS_WRITE_UNAVAILABLE);
    assert(flash.stored == UINT32_C(0xD703013C));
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
    assert(drink_settings_save(&settings, (drink_settings_t){60, DRINK_STYLE_BRIEF, DRINK_VOLUME_MEDIUM}) == DRINK_SETTINGS_SAVED);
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
    assert(flash.timer_writes == 2 && store.last_saved == 0 && flash.timer_stored == last);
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

/** @brief Advance a healthy or recovering transaction to an idle, opened epoch.
 * @param[in,out] confirmation Transaction state.
 * @param[in,out] timer Timer store initialized from persistent fixture data.
 */
static void settle_confirmation(drink_confirmation_t *confirmation, drink_timer_store_t *timer)
{
    for (unsigned step_number = 0; step_number < 12; ++step_number) {
        if (confirmation->stage == DRINK_CONFIRM_IDLE && confirmation->boot != 0 &&
            confirmation->history != NULL) return;
        assert(drink_confirmation_step(confirmation, timer, 60) == DRINK_HISTORY_OK);
    }
    assert(false);
}

/** @brief Restart with only the durable bytes left by the preceding run.
 * @param[in,out] confirmation Transaction to discard and recreate.
 * @param[out] timer Timer store to reload from NVS.
 */
static void restart_confirmation(drink_confirmation_t *confirmation, drink_timer_store_t *timer)
{
    drink_confirmation_reopen(confirmation);
    *confirmation = (drink_confirmation_t){0};
    drink_fsm_checkpoint_t checkpoint;
    assert(drink_timer_load(timer, 60, &checkpoint));
}

/** @brief Begin a transaction fixture with a legacy timer and ready history.
 * @param[out] confirmation New history transaction.
 * @param[out] timer Loaded timer store.
 */
static void start_confirmation(drink_confirmation_t *confirmation, drink_timer_store_t *timer)
{
    memset(&flash, 0, sizeof(flash));
    flash.has_timer = true;
    flash.timer_stored = UINT64_C(0xD8013C00000003E8);
    *confirmation = (drink_confirmation_t){0};
    restart_confirmation(confirmation, timer);
    settle_confirmation(confirmation, timer);
}

/** @brief Exercise the real confirmation, history and timer adapters at one write boundary.
 * @param[in] fault Commit to interrupt.
 * @param[in] persist Whether the interrupted commit reached storage before failing.
 */
static void fault_at_confirmation_write(write_kind_t fault, bool persist)
{
    drink_confirmation_t confirmation;
    drink_timer_store_t timer;
    start_confirmation(&confirmation, &timer);
    drink_clock_reading_t at_acceptance = { true, { { 2026, 12, 20 }, 23, 59, 59 } };
    /* Filling 16 revisions forces a snapshot replacement during the next append. */
    for (unsigned i = 0; i < 15; ++i) {
        assert(drink_confirmation_prepare(&confirmation, &timer, 60, i, &at_acceptance,
                                          DRINK_HISTORY_EARLY, 0) == DRINK_HISTORY_OK);
        settle_confirmation(&confirmation, &timer);
    }
    flash.timer_stored = UINT64_C(0xD8013C00000003E8);
    assert(drink_timer_load(&timer, 60, &(drink_fsm_checkpoint_t){0}));
    flash.fault = fault;
    flash.persist_on_error = persist;
    assert(drink_confirmation_prepare(&confirmation, &timer, 60, 991, &at_acceptance,
                                      DRINK_HISTORY_REMINDER, 500) == DRINK_HISTORY_OK);
    const drink_history_id_t original_id = confirmation.event.id;
    drink_history_result_t result = DRINK_HISTORY_OK;
    for (unsigned i = 0; i < 6 && result == DRINK_HISTORY_OK; ++i) {
        result = drink_confirmation_step(&confirmation, &timer, 60);
    }
    assert(result == DRINK_HISTORY_IO && confirmation.stage != DRINK_CONFIRM_IDLE);
    bool accepted = fault != WRITE_INTENT || persist;

    flash.fault = WRITE_NONE;
    for (unsigned i = 0; i < 3; ++i) {
        restart_confirmation(&confirmation, &timer);
        assert(drink_confirmation_step(&confirmation, &timer, 60) == DRINK_HISTORY_OK);
        if (accepted && (fault != ERASE_INTENT || !persist)) {
            assert(confirmation.stage == DRINK_CONFIRM_APPEND && confirmation.boot == 0);
            assert(confirmation.event.id.boot == original_id.boot &&
                   confirmation.event.id.sequence == original_id.sequence);
            assert(confirmation.event.amount_ml == 500);
            assert(confirmation.event.when.monotonic_ms == 991 && confirmation.event.when.local.second == 59);
        } else {
            assert(confirmation.stage == DRINK_CONFIRM_IDLE);
        }
    }
    settle_confirmation(&confirmation, &timer);
    assert(flash.blobs[INTENT_INDEX].size == 0 && flash.intent_writes == 16);
    assert(confirmation.boot == original_id.boot + 1);
    drink_history_day_t day;
    assert(drink_history_day(confirmation.history, at_acceptance.local.date, &day) == DRINK_HISTORY_OK);
    assert(day.count == (accepted ? 16U : 15U) && day.measured_count == (accepted ? 1U : 0U) &&
           day.total_ml == (accepted ? 500U : 0U));
    drink_history_event_t detail;
    assert(drink_history_detail(confirmation.history, at_acceptance.local.date, 0, &detail) == DRINK_HISTORY_OK);
    assert(detail.id.sequence == (accepted ? original_id.sequence : original_id.sequence - 1));
    assert(detail.source == (accepted ? DRINK_HISTORY_REMINDER : DRINK_HISTORY_EARLY));
    assert(detail.amount_ml == (accepted ? 500U : 0U));
    drink_fsm_checkpoint_t saved;
    assert(drink_timer_load(&timer, 60, &saved) && saved.phase == DRINK_FSM_COUNTING);
    assert(saved.remaining_ms == (accepted ? 3600000 : 1000));
    restart_confirmation(&confirmation, &timer);
    settle_confirmation(&confirmation, &timer);
    assert(drink_history_day(confirmation.history, at_acceptance.local.date, &day) == DRINK_HISTORY_OK);
    assert(day.count == (accepted ? 16U : 15U));
    drink_confirmation_reopen(&confirmation);
}

/** @brief Verify in-process retries, conservative reclamation and unknown-date capacity.
 */
static void confirmation_capacity_and_retry(void)
{
    drink_confirmation_t confirmation;
    drink_timer_store_t timer;
    start_confirmation(&confirmation, &timer);
    drink_clock_reading_t clock = { true, { { 2026, 12, 1 }, 12, 0, 0 } };
    /* 154 for the snapshot, 4 for the intent, 5 for append and 48 reserved. */
    flash.available_entries_limit = 210;
    assert(drink_confirmation_prepare(&confirmation, &timer, 60, 0, &clock, DRINK_HISTORY_EARLY, 0) ==
           DRINK_HISTORY_FULL);
    assert(flash.intent_writes == 0 && confirmation.stage == DRINK_CONFIRM_IDLE);
    flash.available_entries_limit = 211;

    /* A failed intent known to be absent leaves the ID available to a later tap. */
    flash.fault = WRITE_INTENT;
    assert(drink_confirmation_prepare(&confirmation, &timer, 60, 0, &clock, DRINK_HISTORY_EARLY, 0) == DRINK_HISTORY_OK);
    assert(drink_confirmation_step(&confirmation, &timer, 60) == DRINK_HISTORY_IO);
    assert(drink_confirmation_step(&confirmation, &timer, 60) == DRINK_HISTORY_NOT_FOUND);
    assert(confirmation.stage == DRINK_CONFIRM_IDLE);
    flash.fault = WRITE_NONE;
    flash.available_entries_limit = 0;

    for (uint8_t date = 1; date <= 7; ++date) {
        clock.local.date.day = date;
        assert(drink_confirmation_prepare(&confirmation, &timer, 60, date, &clock,
                                          DRINK_HISTORY_EARLY, 0) == DRINK_HISTORY_OK);
        settle_confirmation(&confirmation, &timer);
    }
    clock.local.date.day = 8;
    /* Reclaiming the oldest day requires another delta and witness. */
    flash.available_entries_limit = 215;
    assert(drink_confirmation_prepare(&confirmation, &timer, 60, 8, &clock, DRINK_HISTORY_EARLY, 0) ==
           DRINK_HISTORY_FULL);
    assert(confirmation.stage == DRINK_CONFIRM_IDLE && flash.blobs[INTENT_INDEX].size == 0);
    flash.available_entries_limit = 216;
    assert(drink_confirmation_prepare(&confirmation, &timer, 60, 8, &clock, DRINK_HISTORY_EARLY, 0) == DRINK_HISTORY_OK);
    assert(drink_confirmation_step(&confirmation, &timer, 60) == DRINK_HISTORY_OK);
    uint64_t same_boot = confirmation.boot;
    flash.fault = WRITE_WITNESS;
    flash.persist_on_error = true;
    assert(drink_confirmation_step(&confirmation, &timer, 60) == DRINK_HISTORY_IO);
    flash.fault = WRITE_NONE;
    settle_confirmation(&confirmation, &timer);
    flash.available_entries_limit = 0;
    assert(confirmation.boot == same_boot);
    drink_history_day_t day;
    assert(drink_history_day(confirmation.history, (drink_local_date_t){ 2026, 12, 1 }, &day) ==
           DRINK_HISTORY_EXPIRED);
    assert(drink_history_day(confirmation.history, clock.local.date, &day) == DRINK_HISTORY_OK && day.count == 1);
    clock.local.date.day = 1;
    assert(drink_confirmation_prepare(&confirmation, &timer, 60, 9, &clock, DRINK_HISTORY_EARLY, 0) ==
           DRINK_HISTORY_EXPIRED);

    drink_history_id_t first_pending;
    assert(drink_history_next_id(confirmation.history, &first_pending) == DRINK_HISTORY_OK);
    clock.valid = false;
    for (unsigned i = 1; i <= EXPECTED_PENDING_CAPACITY; ++i) {
        drink_history_result_t prepared = drink_confirmation_prepare(&confirmation, &timer, 60, 1000 * i,
                                                                      &clock, DRINK_HISTORY_EARLY, 250);
        if (prepared != DRINK_HISTORY_OK) {
            fprintf(stderr, "Preparing pending confirmation %u failed with history result %d\n", i, prepared);
        }
        assert(prepared == DRINK_HISTORY_OK);
        settle_confirmation(&confirmation, &timer);
    }
    restart_confirmation(&confirmation, &timer);
    settle_confirmation(&confirmation, &timer);
    assert(confirmation.boot == first_pending.boot + 1);
    drink_history_event_t pending;
    for (unsigned i = 0; i < EXPECTED_PENDING_CAPACITY; ++i) {
        unsigned original = EXPECTED_PENDING_CAPACITY - i;
        assert(drink_history_pending(confirmation.history, i, &pending) == DRINK_HISTORY_OK);
        assert(pending.id.boot == first_pending.boot && pending.id.sequence == first_pending.sequence + original - 1);
        assert(pending.when.boot_id == first_pending.boot && pending.when.monotonic_ms == 1000 * original &&
               pending.when.status == DRINK_RECORD_DATE_PENDING && pending.source == DRINK_HISTORY_EARLY &&
               pending.amount_ml == 250);
    }
    assert(drink_history_pending(confirmation.history, EXPECTED_PENDING_CAPACITY, &pending) == DRINK_HISTORY_NOT_FOUND);

    unsigned intent_writes = flash.intent_writes;
    unsigned timer_writes = flash.timer_writes;
    uint64_t timer_stored = flash.timer_stored;
    assert(drink_confirmation_prepare(&confirmation, &timer, 60, 1000, &clock, DRINK_HISTORY_EARLY, 0) ==
           DRINK_HISTORY_FULL);
    assert(confirmation.stage == DRINK_CONFIRM_IDLE && flash.blobs[INTENT_INDEX].size == 0 &&
           flash.intent_writes == intent_writes && flash.timer_writes == timer_writes && flash.timer_stored == timer_stored);
    drink_history_id_t next;
    assert(drink_history_next_id(confirmation.history, &next) == DRINK_HISTORY_OK &&
           next.boot == confirmation.boot && next.sequence == 1);

    clock.valid = true;
    clock.local.date.day = 8;
    assert(drink_confirmation_prepare(&confirmation, &timer, 60, 2000, &clock, DRINK_HISTORY_EARLY, 250) ==
           DRINK_HISTORY_OK);
    settle_confirmation(&confirmation, &timer);
    assert(drink_history_day(confirmation.history, clock.local.date, &day) == DRINK_HISTORY_OK);
    assert(day.count == 2 && day.measured_count == 1 && day.total_ml == 250);
    assert(drink_history_pending(confirmation.history, EXPECTED_PENDING_CAPACITY - 1, &pending) == DRINK_HISTORY_OK);
    assert(pending.id.boot == first_pending.boot && pending.id.sequence == first_pending.sequence);
    drink_confirmation_reopen(&confirmation);

    static const scripted_step_t full_queue_script[] = {
        { .seconds = 1, .timeout = true },
        { .seconds = 2, .timeout = true },
        { .seconds = 3, .event = { .kind = DIAG_EVENT_CONFIRM, .sequence = 1, .round = 1 } },
    };
    memset(&clock_fixture, 0, sizeof(clock_fixture));
    timeline = full_queue_script;
    timeline_length = sizeof(full_queue_script) / sizeof(full_queue_script[0]);
    step = published = 0;
    clock_us = 0;
    if (setjmp(stop_task) == 0) diag_app_task(NULL);
    assert(published == timeline_length + 1 && snapshots[2].pending_count == EXPECTED_PENDING_CAPACITY);
    assert(snapshots[3].record_status == DIAG_RECORD_FULL && snapshots[3].has_confirm_result &&
           snapshots[3].confirm_result == DRINK_FSM_INVALID && snapshots[3].confirm_sequence == 1 &&
           snapshots[3].pending_count == EXPECTED_PENDING_CAPACITY);
    assert(snapshots[3].drink.round == 1 && snapshots[3].drink.confirmed_count == 0 &&
           snapshots[3].drink.next_reminder_ms == snapshots[2].drink.next_reminder_ms);
}

/** @brief Send daily commands through the App and check midnight, rollback and short-mode isolation. */
static void app_daily_confirmation(void)
{
    static const scripted_step_t daily_script[] = {
        { .seconds = 1, .timeout = true, .calendar = { { 2026, 12, 20 }, 23, 59, 59 } },
        { .seconds = 2, .calendar = { { 2026, 12, 21 }, 0, 0, 0 },
          .event = { .kind = DIAG_EVENT_CONFIRM, .round = 1, .sequence = 1 } },
        { .seconds = 3, .event = { .kind = DIAG_EVENT_CONFIRM, .round = 1, .sequence = 1 } },
        { .seconds = 4, .event = { .kind = DIAG_EVENT_SNOOZE, .round = 1, .sequence = 2 } },
        { .seconds = 5, .timeout = true },
        { .seconds = 6, .timeout = true },
        { .seconds = 7, .timeout = true, .calendar = { { 2026, 12, 20 }, 23, 0, 0 } },
        { .seconds = 8, .timeout = true, .calendar = { { 2026, 12, 21 }, 0, 0, 6 } },
        { .seconds = 9, .event = { .kind = DIAG_EVENT_SHORT_MODE, .sequence = 3, .short_mode = true } },
        { .seconds = 10, .event = { .kind = DIAG_EVENT_CONFIRM, .round = 1, .sequence = 4, .short_mode = true } },
        { .seconds = 11, .event = { .kind = DIAG_EVENT_SHORT_MODE, .sequence = 5 } },
    };
    memset(&flash, 0, sizeof(flash));
    flash.has_timer = true;
    flash.timer_stored = UINT64_C(0xD8013C00000003E8);
    clock_fixture.trusted = true;
    clock_fixture.value = (drink_datetime_t){ { 2026, 12, 20 }, 23, 59, 58 };
    timeline = daily_script;
    timeline_length = sizeof(daily_script) / sizeof(daily_script[0]);
    step = published = 0;
    clock_us = 0;
    if (setjmp(stop_task) == 0) diag_app_task(NULL);
    assert(snapshots[1].drink.phase == DRINK_FSM_REMINDING);
    for (unsigned i = 2; i <= 5; ++i) {
        assert(snapshots[i].record_status == DIAG_RECORD_WAITING && !snapshots[i].has_confirm_result);
        assert(snapshots[i].drink.round == 1 && snapshots[i].drink.confirmed_count == 0);
    }
    assert(snapshots[6].confirm_result == DRINK_FSM_OK && snapshots[6].confirm_sequence == 1);
    assert(snapshots[6].today_available && snapshots[6].today_count == 1 && snapshots[6].pending_count == 0);
    assert(snapshots[6].drink.round == 2 && snapshots[6].drink.next_reminder_ms == 3602000);
    assert(snapshots[7].today_available && snapshots[7].today_count == 0);
    assert(snapshots[8].today_available && snapshots[8].today_count == 1);
    assert(!snapshots[10].today_available && snapshots[10].drink.confirmed_count == 1);
    assert(snapshots[11].today_available && snapshots[11].today_count == 1 &&
           snapshots[11].drink.next_reminder_ms == 3602000 && flash.intent_writes == 1);
    assert(snapshots[11].today.count == 1 && snapshots[11].today.measured_count == 0);
}

/** @brief Verify same-boot first calibration backfills a pending event without changing its timer. */
static void app_first_clock_backfill(void)
{
    static const scripted_step_t backfill_script[] = {
        { .seconds = 1, .timeout = true },
        { .seconds = 2, .event = { .kind = DIAG_EVENT_CONFIRM, .round = 1, .sequence = 1 } },
        { .seconds = 3, .timeout = true },
        { .seconds = 4, .timeout = true },
        { .seconds = 5, .timeout = true },
        { .seconds = 6, .timeout = true },
        { .seconds = 7, .timeout = true, .calendar = { { 2026, 12, 21 }, 0, 0, 3 } },
        { .seconds = 8, .timeout = true, .calendar = { { 2026, 12, 20 }, 23, 0, 0 } },
    };
    memset(&flash, 0, sizeof(flash));
    memset(&clock_fixture, 0, sizeof(clock_fixture));
    timeline = backfill_script;
    timeline_length = sizeof(backfill_script) / sizeof(backfill_script[0]);
    step = published = 0;
    clock_us = 0;
    if (setjmp(stop_task) == 0) diag_app_task(NULL);
    assert(!snapshots[6].today_available && snapshots[6].pending_count == 1);
    assert(snapshots[7].today_available && snapshots[7].today_count == 0 && snapshots[7].pending_count == 0);
    assert(snapshots[8].today_available && snapshots[8].today_count == 1);
    assert(snapshots[8].drink.next_reminder_ms == snapshots[6].drink.next_reminder_ms);
}

/** @brief Recover an unacknowledged old-boot confirmation through the App startup path. */
static void app_replays_old_intent(void)
{
    static const scripted_step_t recovery_script[] = {
        { .seconds = 1, .timeout = true },
        { .seconds = 2, .timeout = true },
        { .seconds = 3, .timeout = true },
        { .seconds = 4, .timeout = true, .calendar = { { 2026, 12, 21 }, 0, 0, 3 } },
        { .seconds = 5, .timeout = true },
    };
    drink_confirmation_t confirmation;
    drink_timer_store_t timer;
    start_confirmation(&confirmation, &timer);
    assert(drink_confirmation_prepare(&confirmation, &timer, 60, 987, NULL, DRINK_HISTORY_EARLY, 250) == DRINK_HISTORY_OK);
    assert(drink_confirmation_step(&confirmation, &timer, 60) == DRINK_HISTORY_OK);
    drink_confirmation_reopen(&confirmation);
    /* V1 has the same size, but the serving bytes were reserved. */
    flash.blobs[INTENT_INDEX].data[20] = 1;
    memset(&clock_fixture, 0, sizeof(clock_fixture));
    timeline = recovery_script;
    timeline_length = sizeof(recovery_script) / sizeof(recovery_script[0]);
    step = published = 0;
    clock_us = 0;
    if (setjmp(stop_task) == 0) diag_app_task(NULL);
    assert(snapshots[0].record_status == DIAG_RECORD_RECOVERING && snapshots[0].drink.next_reminder_ms == 1000);
    assert(snapshots[3].drink.next_reminder_ms == 3603000 && snapshots[3].record_status == DIAG_RECORD_IDLE);
    assert(snapshots[5].today_available && snapshots[5].today_count == 0 && snapshots[5].pending_count == 1);
    assert(!snapshots[5].has_confirm_result && snapshots[5].drink.round == 1 && flash.intent_writes == 1);
    restart_confirmation(&confirmation, &timer);
    settle_confirmation(&confirmation, &timer);
    drink_history_event_t pending;
    assert(drink_history_pending(confirmation.history, 0, &pending) == DRINK_HISTORY_OK);
    assert(pending.amount_ml == 0);
    drink_confirmation_reopen(&confirmation);
}

/** @brief Keep the old countdown and report an unsuccessful intent write to the requesting UI. */
static void app_rejects_unwritten_confirmation(void)
{
    static const scripted_step_t failed_script[] = {
        { .seconds = 1, .timeout = true },
        { .seconds = 2, .event = { .kind = DIAG_EVENT_CONFIRM, .round = 1, .sequence = 1 } },
        { .seconds = 3, .timeout = true },
        { .seconds = 8, .timeout = true },
    };
    memset(&flash, 0, sizeof(flash));
    flash.fault = WRITE_INTENT;
    timeline = failed_script;
    timeline_length = sizeof(failed_script) / sizeof(failed_script[0]);
    step = published = 0;
    clock_us = 0;
    if (setjmp(stop_task) == 0) diag_app_task(NULL);
    assert(snapshots[3].record_status == DIAG_RECORD_RECOVERING && !snapshots[3].has_confirm_result);
    assert(snapshots[4].record_status == DIAG_RECORD_FAILED && snapshots[4].has_confirm_result &&
           snapshots[4].confirm_sequence == 1 && snapshots[4].confirm_result == DRINK_FSM_INVALID);
    assert(snapshots[4].drink.next_reminder_ms == 3600000 && snapshots[4].drink.confirmed_count == 0);
    assert(flash.blobs[INTENT_INDEX].size == 0);
}

/** @brief Drive intake save requests through the production App queue and restart the task. */
static void intake_events(void)
{
    memset(&flash, 0, sizeof(flash));
    memset(&clock_fixture, 0, sizeof(clock_fixture));
    timeline = intake_script;
    timeline_length = sizeof(intake_script) / sizeof(intake_script[0]);
    step = published = 0;
    clock_us = 0;
    if (setjmp(stop_task) == 0) diag_app_task(NULL);
    assert(published == timeline_length + 1 && flash.intake_writes == 3 && flash.writes == 0);
    assert(snapshots[0].intake_load_result == DRINK_INTAKE_MISSING);
    assert(snapshots[1].intake_save_result == DRINK_INTAKE_SAVED && snapshots[1].intake.goal_ml == 3000);
    assert(snapshots[2].intake_save_result == DRINK_INTAKE_WRITE_FAILED && snapshots[2].intake.amount_ml == 250);
    assert(snapshots[3].today.status == DRINK_INTAKE_TODAY_DIAGNOSTIC);
    assert(snapshots[4].intake_save_result == DRINK_INTAKE_TEST_MODE && snapshots[4].intake.goal_ml == 3000);
    assert(snapshots[6].intake_save_result == DRINK_INTAKE_SAVED && snapshots[6].intake.goal_ml == 4000);
    assert(snapshots[7].intake_save_sequence == 6 && snapshots[7].drink.next_reminder_ms ==
           snapshots[0].drink.next_reminder_ms);
    assert(snapshots[7].settings.interval_minutes == DRINK_SETTINGS_DEFAULT_MINUTES);

    timeline_length = step = published = 0;
    clock_us = 0;
    if (setjmp(stop_task) == 0) diag_app_task(NULL);
    assert(published == 1 && flash.intake_writes == 3);
    assert(snapshots[0].intake_load_result == DRINK_INTAKE_LOADED);
    assert(snapshots[0].intake.goal_ml == 4000 && snapshots[0].intake.amount_ml == 250);
    assert(snapshots[0].today.status == DRINK_INTAKE_TODAY_UNDATED);
}

/**
 * @brief Run the real App queue until the scripted steps have each produced a snapshot.
 * @param[in] steps Simulated arrivals and calendar changes.
 * @param[in] length Number of scripted steps.
 */
static void run_app_timeline(const scripted_step_t *steps, size_t length)
{
    timeline = steps;
    timeline_length = length;
    step = published = 0;
    clock_us = 0;
    if (setjmp(stop_task) == 0) diag_app_task(NULL);
    assert(published == length + 1);
}

/** @brief Verify serving capture, reboot replay, day projection and diagnostic isolation together. */
static void app_combined_intake_and_recovery(void)
{
    static const scripted_step_t first_drink[] = {
        { .seconds = 1, .event = { .kind = DIAG_EVENT_SAVE_INTAKE, .sequence = 1, .intake = {4000, 250} } },
        { .seconds = 2, .event = { .kind = DIAG_EVENT_CONFIRM, .sequence = 2, .round = 1 } },
        { .seconds = 3, .event = { .kind = DIAG_EVENT_CONFIRM, .sequence = 2, .round = 1 } },
        { .seconds = 4, .timeout = true },
        { .seconds = 5, .timeout = true },
        { .seconds = 6, .timeout = true },
        { .seconds = 7, .event = { .kind = DIAG_EVENT_SAVE_INTAKE, .sequence = 3, .intake = {4000, 500} } },
    };
    static const scripted_step_t interrupted_drink[] = {
        { .seconds = 1, .timeout = true },
        { .seconds = 2, .event = { .kind = DIAG_EVENT_CONFIRM, .sequence = 1, .round = 1 } },
        { .seconds = 3, .event = { .kind = DIAG_EVENT_SAVE_INTAKE, .sequence = 2, .intake = {4000, 2000} } },
        { .seconds = 4, .event = { .kind = DIAG_EVENT_CONFIRM, .sequence = 1, .round = 1 } },
        { .seconds = 5, .timeout = true },
        { .seconds = 6, .timeout = true },
    };
    static const scripted_step_t replay_and_progress[] = {
        { .seconds = 1, .timeout = true },
        { .seconds = 2, .timeout = true },
        { .seconds = 3, .timeout = true },
        { .seconds = 4, .timeout = true },
        { .seconds = 5, .event = { .kind = DIAG_EVENT_CONFIRM, .sequence = 1, .round = 1 } },
        { .seconds = 6, .timeout = true },
        { .seconds = 7, .timeout = true },
        { .seconds = 8, .timeout = true },
        { .seconds = 9, .timeout = true },
        { .seconds = 10, .event = { .kind = DIAG_EVENT_CONFIRM, .sequence = 2, .round = 2 } },
        { .seconds = 11, .timeout = true },
        { .seconds = 12, .timeout = true },
        { .seconds = 13, .timeout = true },
        { .seconds = 14, .timeout = true },
        { .seconds = 15, .event = { .kind = DIAG_EVENT_CONFIRM, .sequence = 3, .round = 2 } },
        { .seconds = 16, .event = { .kind = DIAG_EVENT_SHORT_MODE, .sequence = 4, .short_mode = true } },
        { .seconds = 17, .event = { .kind = DIAG_EVENT_CONFIRM, .sequence = 5, .round = 1, .short_mode = true } },
        { .seconds = 18, .event = { .kind = DIAG_EVENT_SAVE_INTAKE, .sequence = 6, .intake = {0, 0} } },
        { .seconds = 19, .event = { .kind = DIAG_EVENT_SHORT_MODE, .sequence = 7 } },
        { .seconds = 20, .timeout = true, .calendar = { { 2026, 12, 22 }, 0, 0, 0 } },
        { .seconds = 21, .timeout = true, .calendar = { { 2026, 12, 20 }, 23, 0, 0 } },
        { .seconds = 22, .timeout = true, .calendar = { { 2026, 12, 21 }, 12, 0, 0 } },
        { .seconds = 23, .timeout = true, .fail_clock_read = true },
    };
    memset(&flash, 0, sizeof(flash));
    memset(&clock_fixture, 0, sizeof(clock_fixture));
    clock_fixture.trusted = true;
    clock_fixture.value = (drink_datetime_t){ { 2026, 12, 21 }, 11, 0, 0 };

    run_app_timeline(first_drink, sizeof(first_drink) / sizeof(first_drink[0]));
    assert(snapshots[1].today.goal_ml == 4000 && snapshots[1].today.count == 0);
    assert(snapshots[3].record_status == DIAG_RECORD_WAITING && !snapshots[3].has_confirm_result);
    assert(snapshots[6].confirm_result == DRINK_FSM_OK && snapshots[6].confirm_sequence == 2);
    assert(snapshots[6].today.status == DRINK_INTAKE_TODAY_READY && snapshots[6].today.count == 1);
    assert(snapshots[6].today.total_ml == 250 && snapshots[6].today.bar_percent == 6);
    assert(snapshots[7].intake.amount_ml == 500 && snapshots[7].today.total_ml == 250);
    assert(snapshots[7].drink.next_reminder_ms == snapshots[6].drink.next_reminder_ms);

    flash.fault = ERASE_INTENT;
    run_app_timeline(interrupted_drink, sizeof(interrupted_drink) / sizeof(interrupted_drink[0]));
    assert(snapshots[2].intake_load_result == DRINK_INTAKE_LOADED && snapshots[2].intake.amount_ml == 500);
    assert(snapshots[3].intake_save_result == DRINK_INTAKE_WRITE_UNAVAILABLE && flash.intake_writes == 2);
    assert(snapshots[4].record_status == DIAG_RECORD_WAITING && !snapshots[4].has_confirm_result);
    assert(snapshots[6].record_status == DIAG_RECORD_RECOVERING && !snapshots[6].has_confirm_result);
    assert(snapshots[6].today.status == DRINK_INTAKE_TODAY_UNAVAILABLE &&
           flash.blobs[INTENT_INDEX].size == 40 && flash.intent_writes == 2);

    /* Change the persisted setting independently while the simulated App is down.
     * The real history append already reached NVS and replay must use its original amount.
     */
    flash.fault = WRITE_NONE;
    drink_intake_store_t intake;
    drink_intake_load(&intake);
    drink_clock_reading_t reading = { true, clock_fixture.value };
    assert(drink_intake_save(&intake, (drink_intake_settings_t){4000, 2000}, &reading, false) == DRINK_INTAKE_SAVED);

    run_app_timeline(replay_and_progress, sizeof(replay_and_progress) / sizeof(replay_and_progress[0]));
    assert(snapshots[0].intake.amount_ml == 2000 && snapshots[0].record_status == DIAG_RECORD_RECOVERING);
    assert(!snapshots[3].has_confirm_result && snapshots[3].drink.confirmed_count == 0);
    assert(snapshots[3].today.count == 2 && snapshots[3].today.measured_count == 2);
    assert(snapshots[3].today.total_ml == 750 && snapshots[3].today.bar_percent == 18);
    assert(snapshots[9].today.count == 3 && snapshots[9].today.total_ml == 2750);
    assert(snapshots[14].today.count == 4 && snapshots[14].today.total_ml == 4750);
    assert(snapshots[14].today.goal_ml == 4000 && snapshots[14].today.bar_percent == 100);
    assert(snapshots[15].confirm_result == DRINK_FSM_IGNORED && snapshots[15].today.total_ml == 4750);
    assert(snapshots[17].today.status == DRINK_INTAKE_TODAY_DIAGNOSTIC && snapshots[17].drink.confirmed_count == 1);
    assert(snapshots[18].intake_save_result == DRINK_INTAKE_TEST_MODE && flash.intake_writes == 3);
    assert(snapshots[19].today.total_ml == 4750 && flash.intent_writes == 4);
    assert(snapshots[20].today.count == 0 && snapshots[20].today.goal_ml == 4000);
    assert(snapshots[21].today.count == 0 && snapshots[21].today.goal_ml == 0);
    assert(snapshots[22].today.count == 4 && snapshots[22].today.total_ml == 4750);
    assert(snapshots[23].today.status == DRINK_INTAKE_TODAY_UNDATED);
    assert(snapshots[23].drink.next_reminder_ms == snapshots[14].drink.next_reminder_ms);

    clock_fixture.fail_read = false;
    run_app_timeline(NULL, 0);
    assert(snapshots[0].intake_load_result == DRINK_INTAKE_LOADED);
    assert(snapshots[0].intake.goal_ml == 4000 && snapshots[0].intake.amount_ml == 2000);
    assert(snapshots[0].drink.confirmed_count == 0 && snapshots[0].drink.next_reminder_ms == 3591000);
    assert(flash.blobs[INTENT_INDEX].size == 0 && flash.intent_writes == 4);

    drink_confirmation_t confirmation = {0};
    drink_timer_store_t timer;
    restart_confirmation(&confirmation, &timer);
    settle_confirmation(&confirmation, &timer);
    const uint16_t expected[] = {2000, 2000, 500, 250};
    for (size_t i = 0; i < sizeof(expected) / sizeof(expected[0]); ++i) {
        drink_history_event_t detail;
        assert(drink_history_detail(confirmation.history, reading.local.date, i, &detail) == DRINK_HISTORY_OK);
        assert(detail.amount_ml == expected[i]);
    }
    drink_confirmation_reopen(&confirmation);
}

/** @brief Keep a drink on its acceptance date when the confirmation commits after New Year. */
static void app_confirmation_commit_after_midnight(void)
{
    static const scripted_step_t actions[] = {
        { .seconds = 1, .event = { .kind = DIAG_EVENT_SAVE_INTAKE, .sequence = 1, .intake = {2000, 250} } },
        { .seconds = 3600, .timeout = true, .calendar = { {2026, 12, 31}, 23, 59, 58 } },
        { .seconds = 3601, .calendar = { {2026, 12, 31}, 23, 59, 59 },
          .event = { .kind = DIAG_EVENT_CONFIRM, .sequence = 2, .round = 1 } },
        { .seconds = 3602, .timeout = true, .calendar = { {2027, 1, 1}, 0, 0, 0 } },
        { .seconds = 3603, .timeout = true },
        { .seconds = 3604, .timeout = true },
        { .seconds = 3605, .timeout = true },
        { .seconds = 3606, .event = { .kind = DIAG_EVENT_HISTORY_READ, .sequence = 3 } },
        { .seconds = 3607, .event = { .kind = DIAG_EVENT_HISTORY_READ, .sequence = 4,
                                      .history = { .day_step = 1 } } },
    };
    memset(&flash, 0, sizeof(flash));
    memset(&clock_fixture, 0, sizeof(clock_fixture));
    clock_fixture.trusted = true;
    clock_fixture.value = (drink_datetime_t){ {2026, 12, 31}, 22, 59, 58 };

    run_app_timeline(actions, sizeof(actions) / sizeof(actions[0]));
    assert(snapshots[2].drink.phase == DRINK_FSM_REMINDING);
    assert(snapshots[3].record_status == DIAG_RECORD_WAITING && !snapshots[3].has_confirm_result);
    assert(snapshots[4].clock.local.date.year == 2027 && !snapshots[4].has_confirm_result);
    assert(snapshots[7].has_confirm_result && snapshots[7].confirm_sequence == 2 &&
           snapshots[7].confirm_result == DRINK_FSM_OK);
    assert(snapshots[7].drink.round == 2 && snapshots[7].drink.confirmed_count == 1 && flash.intent_writes == 1);
    assert(snapshots[7].drink.next_reminder_ms == 7201000 && snapshots[7].pending_count == 0);
    assert(snapshots[8].history.status == DIAG_HISTORY_READY && snapshots[8].history.day.count == 0);
    assert(snapshots[8].today_available && snapshots[8].today.count == 0 && snapshots[8].today.total_ml == 0);
    const diag_history_page_t *yesterday = &snapshots[9].history;
    assert(yesterday->status == DIAG_HISTORY_READY && yesterday->day_index == 1);
    assert(yesterday->date.year == 2026 && yesterday->date.month == 12 && yesterday->date.day == 31);
    assert(yesterday->day.count == 1 && yesterday->day.total_ml == 250 && yesterday->row_count == 1);
    assert(yesterday->rows[0].hour == 23 && yesterday->rows[0].minute == 59 && yesterday->rows[0].amount_ml == 250);
}

/** @brief Recover a durable daily snooze with an invalid RTC and preserve dated and pending history. */
static void app_snooze_resume_without_rtc(void)
{
    static const scripted_step_t powered[] = {
        { .seconds = 1, .event = { .kind = DIAG_EVENT_SAVE_INTAKE, .sequence = 1, .intake = {2000, 150} } },
        { .seconds = 2, .event = { .kind = DIAG_EVENT_CONFIRM, .sequence = 2, .round = 1 } },
        { .seconds = 3, .timeout = true },
        { .seconds = 4, .timeout = true },
        { .seconds = 5, .timeout = true },
        { .seconds = 6, .timeout = true },
        { .seconds = 3602, .timeout = true, .calendar = { {2027, 1, 1}, 0, 1, 2 } },
        { .seconds = 3603, .event = { .kind = DIAG_EVENT_SNOOZE, .sequence = 3, .round = 2 } },
        { .seconds = 3663, .timeout = true },
        { .seconds = 3693, .timeout = true },
    };
    static const scripted_step_t rtc_unavailable[] = {
        { .seconds = 1, .event = { .kind = DIAG_EVENT_HISTORY_READ, .sequence = 1 } },
        { .seconds = 239, .timeout = true },
        { .seconds = 240, .timeout = true },
        { .seconds = 241, .event = { .kind = DIAG_EVENT_CONFIRM, .sequence = 2, .round = 1 } },
        { .seconds = 242, .timeout = true },
        { .seconds = 243, .timeout = true },
        { .seconds = 244, .timeout = true },
        { .seconds = 245, .timeout = true },
    };
    static const scripted_step_t rtc_restored[] = {
        { .seconds = 1, .timeout = true, .calendar = { {2027, 1, 1}, 0, 10, 0 } },
        { .seconds = 2, .event = { .kind = DIAG_EVENT_HISTORY_READ, .sequence = 1 } },
        { .seconds = 3, .event = { .kind = DIAG_EVENT_HISTORY_READ, .sequence = 2,
                                   .history = { .day_step = 1 } } },
    };
    memset(&flash, 0, sizeof(flash));
    memset(&clock_fixture, 0, sizeof(clock_fixture));
    clock_fixture.trusted = true;
    clock_fixture.value = (drink_datetime_t){ {2026, 12, 31}, 23, 1, 0 };
    run_app_timeline(powered, sizeof(powered) / sizeof(powered[0]));
    assert(snapshots[6].has_confirm_result && snapshots[6].confirm_result == DRINK_FSM_OK);
    assert(snapshots[6].today_available && snapshots[6].today.total_ml == 150);
    assert(snapshots[7].drink.phase == DRINK_FSM_REMINDING);
    assert(snapshots[8].drink.phase == DRINK_FSM_SNOOZED && snapshots[8].drink.next_reminder_ms == 3903000);
    assert(timer_writes_by_snapshot[9] == timer_writes_by_snapshot[8] + 1);
    assert(timer_writes_by_snapshot[10] == timer_writes_by_snapshot[9]);
    assert(snapshots[10].drink.next_reminder_ms - snapshots[10].drink.now_ms == 210000);

    memset(&clock_fixture, 0, sizeof(clock_fixture));
    run_app_timeline(rtc_unavailable, sizeof(rtc_unavailable) / sizeof(rtc_unavailable[0]));
    assert(!snapshots[0].clock.valid && snapshots[0].drink.phase == DRINK_FSM_SNOOZED);
    assert(snapshots[0].drink.next_reminder_ms == 240000 && snapshots[0].drink.confirmed_count == 0);
    assert(snapshots[1].history.status == DIAG_HISTORY_UNDATED && !snapshots[1].today_available);
    assert(snapshots[2].drink.phase == DRINK_FSM_SNOOZED && snapshots[3].drink.phase == DRINK_FSM_REMINDING);
    assert(!snapshots[8].clock.valid && snapshots[8].has_confirm_result && snapshots[8].confirm_result == DRINK_FSM_OK);
    assert(snapshots[8].pending_count == 1 && snapshots[8].drink.next_reminder_ms == 3841000);
    assert(flash.intent_writes == 2);

    run_app_timeline(rtc_restored, sizeof(rtc_restored) / sizeof(rtc_restored[0]));
    assert(!snapshots[0].clock.valid && snapshots[0].drink.next_reminder_ms == 3600000);
    assert(snapshots[2].clock.valid && snapshots[2].history.status == DIAG_HISTORY_READY);
    assert(snapshots[2].today_available && snapshots[2].today.count == 0 && snapshots[2].history.day.count == 0);
    assert(snapshots[3].history.status == DIAG_HISTORY_READY && snapshots[3].history.day_index == 1);
    assert(snapshots[3].history.day.count == 1 && snapshots[3].history.day.total_ml == 150);
    assert(snapshots[3].pending_count == 1 && snapshots[3].drink.next_reminder_ms == 3600000);
    assert(flash.intent_writes == 2);
}

/** @brief Verify paged history, stable correction identity, and storage recovery through the App. */
static void app_history_pages_and_corrections(void)
{
    drink_confirmation_t confirmation;
    drink_timer_store_t timer;
    start_confirmation(&confirmation, &timer);
    drink_clock_reading_t reading = { .valid = true, .local = { {2024, 2, 29}, 10, 0, 0 } };
    drink_history_id_t newest;
    for (unsigned i = 0; i < 15; ++i) {
        reading.local.minute = (uint8_t)i;
        uint16_t amount = i == 12 ? 100 : i == 13 ? 250 : 0;
        assert(drink_confirmation_prepare(&confirmation, &timer, 60, i * 1000,
                                          i == 14 ? NULL : &reading, DRINK_HISTORY_EARLY, amount) == DRINK_HISTORY_OK);
        if (i == 13) newest = confirmation.event.id;
        settle_confirmation(&confirmation, &timer);
    }
    drink_confirmation_reopen(&confirmation);
    clock_fixture.trusted = true;
    clock_fixture.fail_read = false;
    clock_fixture.value = (drink_datetime_t){ {2024, 3, 1}, 0, 0, 0 };

    diag_event_t edit = { .kind = DIAG_EVENT_HISTORY_CORRECT, .sequence = 6,
        .history = { .id = newest, .date = {2024, 2, 29}, .amount_ml = 150, .original_ml = 250 } };
    scripted_step_t actions[] = {
        { .seconds = 1, .timeout = true },
        { .seconds = 2, .event = { .kind = DIAG_EVENT_HISTORY_READ, .sequence = 1 } },
        { .seconds = 3, .event = { .kind = DIAG_EVENT_HISTORY_READ, .sequence = 2, .history = { .day_step = 1 } } },
        { .seconds = 4, .event = { .kind = DIAG_EVENT_HISTORY_READ, .sequence = 3,
                                  .history = { .date = {2024, 2, 29}, .first = 9 } } },
        { .seconds = 5, .fail_clock_read = true, .event = { .kind = DIAG_EVENT_HISTORY_READ, .sequence = 4 } },
        { .seconds = 6, .event = { .kind = DIAG_EVENT_HISTORY_READ, .sequence = 5,
                                  .history = { .date = {2024, 2, 23} } } },
        { .seconds = 7, .set_history_fault = true, .history_fault = WRITE_DELTA, .event = edit },
        { .seconds = 8, .set_history_fault = true, .event = edit },
        { .seconds = 9, .set_history_fault = true, .history_fault = WRITE_DELTA, .persist_on_error = true, .event = edit },
        { .seconds = 10, .set_history_fault = true, .event = edit },
        { .seconds = 11, .event = edit },
        { .seconds = 12, .event = edit },
        { .seconds = 13, .event = { .kind = DIAG_EVENT_SHORT_MODE, .sequence = 12, .short_mode = true } },
        { .seconds = 14, .event = edit },
        { .seconds = 15, .event = { .kind = DIAG_EVENT_SHORT_MODE, .sequence = 14 } },
        { .seconds = 16, .calendar = { {2024, 2, 28}, 22, 0, 0 }, .event = edit },
        { .seconds = 17, .calendar = { {2024, 2, 29}, 22, 0, 0 },
          .event = { .kind = DIAG_EVENT_HISTORY_READ, .sequence = 16 } },
    };
    actions[7].event.sequence = 7;
    actions[7].event.history.original_ml = 300;
    actions[8].event.sequence = 8;
    actions[9].event.sequence = 9;
    actions[9].event.history.original_ml = 150;
    actions[9].event.history.amount_ml = 0;
    actions[13].event.sequence = 13;
    actions[15].event.sequence = 15;
    actions[15].event.history.original_ml = 0;
    run_app_timeline(actions, sizeof(actions) / sizeof(actions[0]));
    assert(snapshots[2].history.status == DIAG_HISTORY_READY && snapshots[2].history.day.count == 0);
    assert(snapshots[2].history.days == 7 && snapshots[2].pending_count == 1);
    assert(snapshots[3].history.date.day == 29 && snapshots[3].history.day_index == 1);
    assert(snapshots[3].history.day.count == 14 && snapshots[3].history.day.detail_count == 12);
    assert(snapshots[3].history.day.measured_count == 2 && snapshots[3].history.day.total_ml == 350);
    assert(snapshots[3].history.rows[0].minute == 13 && snapshots[3].history.rows[0].amount_ml == 250);
    assert(snapshots[4].history.first == 9 && snapshots[4].history.rows[2].minute == 2);
    assert(snapshots[5].history.status == DIAG_HISTORY_UNDATED && snapshots[5].pending_count == 1);
    assert(snapshots[6].history.status == DIAG_HISTORY_OUTSIDE_WINDOW);
    assert(snapshots[7].history.edit == DIAG_HISTORY_EDIT_FAILED && snapshots[7].history.day.total_ml == 350);
    assert(snapshots[8].history.edit == DIAG_HISTORY_EDIT_STALE && snapshots[8].history.day.total_ml == 350);
    assert(snapshots[9].history.edit == DIAG_HISTORY_EDIT_SAVED && snapshots[9].history.day.total_ml == 250);
    assert(snapshots[10].history.edit == DIAG_HISTORY_EDIT_SAVED && snapshots[10].history.day.total_ml == 100);
    assert(snapshots[10].history.day.count == 14 && snapshots[10].history.day.measured_count == 1);
    assert(snapshots[11].history.edit == DIAG_HISTORY_EDIT_STALE && snapshots[11].history.day.total_ml == 100);
    assert(snapshots[12].history.edit == DIAG_HISTORY_EDIT_STALE && snapshots[12].history.day.total_ml == 100);
    assert(snapshots[14].history.status == DIAG_HISTORY_DIAGNOSTIC && snapshots[14].history.row_count == 0);
    assert(snapshots[16].history.status == DIAG_HISTORY_OUTSIDE_WINDOW && snapshots[16].history.edit == DIAG_HISTORY_EDIT_STALE);
    assert(snapshots[17].history.day_index == 0 && snapshots[17].today.total_ml == 100);
    assert(snapshots[17].drink.next_reminder_ms == snapshots[2].drink.next_reminder_ms);
    assert(snapshots[17].drink.confirmed_count == 0);
    assert(timer_writes_by_snapshot[12] == timer_writes_by_snapshot[2]);
    assert(timer_writes_by_snapshot[17] == timer_writes_by_snapshot[15]);

    scripted_step_t reboot[] = {
        { .seconds = 1, .timeout = true },
        { .seconds = 2, .event = { .kind = DIAG_EVENT_HISTORY_READ, .sequence = 1 } },
    };
    run_app_timeline(reboot, sizeof(reboot) / sizeof(reboot[0]));
    assert(snapshots[2].history.day.count == 14 && snapshots[2].history.day.total_ml == 100);
    assert(snapshots[2].history.rows[0].amount_ml == 0 && snapshots[2].history.rows[0].minute == 13);
    assert(snapshots[2].pending_count == 1);
}

/** @brief Keep App writes live through low voltage and faults, and validate long-press shutdown gates. */
static void app_power_and_shutdown(void)
{
    static const drink_power_sample_t critical = { DRINK_POWER_VALID, DRINK_POWER_SOURCE_UNKNOWN, 2900 };
    const scripted_step_t actions[] = {
        { .seconds = 1, .timeout = true, .power = critical },
        { .seconds = 2, .timeout = true, .power = critical },
        { .seconds = 3, .timeout = true, .power = critical },
        { .seconds = 4, .timeout = true, .power = critical },
        { .seconds = 5, .timeout = true, .power = critical },
        { .seconds = 6, .timeout = true, .power = critical },
        { .seconds = 7, .timeout = true, .power = critical },
        { .seconds = 8, .power = critical,
          .event = { .kind = DIAG_EVENT_SHUTDOWN, .sequence = 1 } },
        { .seconds = 9, .power = critical,
          .event = { .kind = DIAG_EVENT_SAVE_INTAKE, .sequence = 2, .intake = {3000, 250} } },
        { .seconds = 10, .power = critical,
          .event = { .kind = DIAG_EVENT_CONFIRM, .sequence = 3, .round = 1 } },
        { .seconds = 11, .power = critical, .shutdown_enabled = true,
          .event = { .kind = DIAG_EVENT_SHUTDOWN, .sequence = 4 } },
        { .seconds = 12, .timeout = true, .power = { .quality = DRINK_POWER_NO_CALIBRATION } },
        { .seconds = 13, .timeout = true, .power = { DRINK_POWER_VALID, DRINK_POWER_SOURCE_NO_BATTERY, 4100 } },
        { .seconds = 14, .timeout = true, .power = { DRINK_POWER_VALID, DRINK_POWER_SOURCE_EXTERNAL, 4100 } },
        { .seconds = 15, .shutdown_enabled = true, .write_error = ESP_FAIL,
          .event = { .kind = DIAG_EVENT_SHUTDOWN, .sequence = 5 } },
        { .seconds = 16, .shutdown_enabled = true, .queued_ms = 1501,
          .event = { .kind = DIAG_EVENT_SHUTDOWN, .sequence = 6 } },
        { .seconds = 17, .shutdown_enabled = true, .key_pressed = true,
          .event = { .kind = DIAG_EVENT_SHUTDOWN, .sequence = 7 } },
        { .seconds = 18, .shutdown_enabled = true,
          .event = { .kind = DIAG_EVENT_SHUTDOWN, .sequence = 8 } },
        { .seconds = 19, .power = { .quality = DRINK_POWER_READ_ERROR },
          .event = { .kind = DIAG_EVENT_SAVE_SETTINGS, .sequence = 9, .settings = {60, DRINK_STYLE_BRIEF, DRINK_VOLUME_MEDIUM} } },
    };
    memset(&flash, 0, sizeof(flash));
    memset(&clock_fixture, 0, sizeof(clock_fixture));
    power_fixture.sample = critical;
    run_app_timeline(actions, sizeof(actions) / sizeof(actions[0]));
    assert(snapshots[7].power.level == DRINK_POWER_CRITICAL);
    assert(snapshots[8].shutdown_result == DIAG_SHUTDOWN_DISABLED);
    assert(snapshots[9].intake_save_result == DRINK_INTAKE_SAVED && flash.intake_writes == 1);
    assert(snapshots[11].shutdown_result == DIAG_SHUTDOWN_BUSY && snapshots[11].shutdown_sequence == 4);
    assert(snapshots[12].power.quality == DRINK_POWER_NO_CALIBRATION);
    assert(snapshots[13].power.quality == DRINK_POWER_NO_BATTERY);
    assert(snapshots[14].has_confirm_result && snapshots[14].confirm_sequence == 3);
    assert(snapshots[14].drink.confirmed_count == 1);
    assert(snapshots[15].shutdown_result == DIAG_SHUTDOWN_STORAGE_ERROR);
    assert(snapshots[16].shutdown_result == DIAG_SHUTDOWN_STALE);
    assert(snapshots[17].shutdown_result == DIAG_SHUTDOWN_RELEASE_ERROR);
    assert(snapshots[18].shutdown_result == DIAG_SHUTDOWN_STILL_POWERED);
    assert(power_fixture.release_count == 1 && power_fixture.restore_count == 1);
    assert(snapshots[19].save_result == DRINK_SETTINGS_SAVED && snapshots[19].power.quality == DRINK_POWER_READ_ERROR);

    memset(&power_fixture, 0, sizeof(power_fixture));
    const scripted_step_t reboot[] = {{ .seconds = 1, .timeout = true }};
    run_app_timeline(reboot, sizeof(reboot) / sizeof(reboot[0]));
    assert(snapshots[1].pending_count == 1 && snapshots[0].intake.amount_ml == 250);
    assert(snapshots[0].settings.style == DRINK_STYLE_BRIEF && snapshots[0].drink.next_reminder_ms == 3592000);
}

/** @brief Cut the battery latch after a sustained 2.8 V reading, then hold while USB remains. */
static void app_low_voltage_cutoff(void)
{
    static const drink_power_sample_t cutoff = { DRINK_POWER_VALID, DRINK_POWER_SOURCE_UNKNOWN, 2700 };
    scripted_step_t actions[12];
    memset(actions, 0, sizeof(actions));
    for (int i = 0; i < 12; ++i) {
        actions[i].seconds = i + 1;
        actions[i].timeout = true;
        actions[i].power = cutoff;
    }
    memset(&flash, 0, sizeof(flash));
    memset(&clock_fixture, 0, sizeof(clock_fixture));
    memset(&power_fixture, 0, sizeof(power_fixture));
    power_fixture.sample = cutoff;
    run_app_timeline(actions, 12);
    assert(snapshots[12].power.level == DRINK_POWER_CUTOFF);
    assert(snapshots[12].shutdown_result == DIAG_SHUTDOWN_STILL_POWERED);
    assert(power_fixture.release_count == 1 && power_fixture.restore_count == 1);

    memset(&power_fixture, 0, sizeof(power_fixture));
    const scripted_step_t reboot[] = {{ .seconds = 1, .timeout = true }};
    run_app_timeline(reboot, 1);
    assert(snapshots[0].drink.next_reminder_ms > 0);

    actions[0].timeout = false;
    actions[0].event = (diag_event_t){ .kind = DIAG_EVENT_POWER_SIMULATION, .sequence = 1,
                                       .power_simulation_mv = 4000 };
    memset(&flash, 0, sizeof(flash));
    memset(&power_fixture, 0, sizeof(power_fixture));
    power_fixture.sample = cutoff;
    run_app_timeline(actions, 12);
    assert(snapshots[0].power_simulation_mv == 0);
    assert(snapshots[12].power_simulation_mv == 4000 && snapshots[12].power.terminal_mv == 4000);
    assert(snapshots[12].power.quality == DRINK_POWER_VALID && snapshots[12].power.level == DRINK_POWER_NORMAL);
    assert(snapshots[12].shutdown_result == DIAG_SHUTDOWN_STILL_POWERED);
    assert(power_fixture.release_count == 1 && power_fixture.restore_count == 1);
    assert(power_fixture.simulated_cutoff_logs == 0);
}

/**
 * @brief Script healthy real ADC readings during simulated voltage changes.
 * @param[out] steps One action per second, starting one second after boot.
 * @param[in] length Number of scripted seconds.
 */
static void prepare_power_simulation(scripted_step_t *steps, size_t length)
{
    const drink_power_sample_t healthy = { DRINK_POWER_VALID, DRINK_POWER_SOURCE_EXTERNAL, 4100 };
    memset(&flash, 0, sizeof(flash));
    memset(&clock_fixture, 0, sizeof(clock_fixture));
    memset(&power_fixture, 0, sizeof(power_fixture));
    power_fixture.sample = healthy;
    for (size_t i = 0; i < length; ++i) {
        steps[i] = (scripted_step_t){ .seconds = (int64_t)i + 1, .timeout = true, .power = healthy };
    }
}

/**
 * @brief Select a simulated voltage at an existing script step.
 * @param[in,out] step Script step that receives the event.
 * @param[in] mv Simulated terminal voltage in millivolts, or zero for ADC.
 */
static void select_power_simulation(scripted_step_t *step, uint16_t mv)
{
    step->timeout = false;
    step->event = (diag_event_t){ .kind = DIAG_EVENT_POWER_SIMULATION, .sequence = (uint32_t)step->seconds,
                                  .power_simulation_mv = mv };
}

/** @brief Verify both warning levels, preset validation, and immediate return to a current real ADC view. */
static void app_power_simulation_levels(void)
{
    scripted_step_t actions[20];
    prepare_power_simulation(actions, 20);
    select_power_simulation(&actions[0], 3200);
    select_power_simulation(&actions[10], 3000);
    select_power_simulation(&actions[18], 2801);
    select_power_simulation(&actions[19], 0);

    run_app_timeline(actions, 20);
    assert(snapshots[0].power_simulation_mv == 0);
    assert(snapshots[1].power_simulation_mv == 3200);
    assert(snapshots[10].power.level == DRINK_POWER_LOW && snapshots[10].power.terminal_mv == 3200);
    assert(drink_power_economy(snapshots[10].power));
    assert(snapshots[11].power_simulation_mv == 3000);
    assert(snapshots[18].power.level == DRINK_POWER_CRITICAL && snapshots[18].power.terminal_mv == 3000);
    assert(drink_power_economy(snapshots[18].power));
    assert(snapshots[19].power_simulation_mv == 3000 && snapshots[19].power.level == DRINK_POWER_CRITICAL);
    assert(snapshots[20].power_simulation_mv == 0 && snapshots[20].power.level == DRINK_POWER_NORMAL);
    assert(snapshots[20].power.quality == DRINK_POWER_VALID && snapshots[20].power.terminal_mv == 4100);
    assert(snapshots[20].power.source == DRINK_POWER_SOURCE_EXTERNAL);
    assert(flash.timer_writes == 0 && flash.writes == 0 && flash.intake_writes == 0);
    assert(power_fixture.release_count == 0 && power_fixture.restore_count == 0);
}

/** @brief Exercise simulated cutoff gates, one successful checkpoint per episode, and reboot defaults. */
static void app_power_simulation_cutoff(void)
{
    scripted_step_t actions[26];
    prepare_power_simulation(actions, 26);
    select_power_simulation(&actions[0], 2800);
    actions[1].timeout = false;
    actions[1].event = (diag_event_t){ .kind = DIAG_EVENT_CLOCK_OPEN, .sequence = 2 };
    actions[10].timeout = false;
    actions[10].event = (diag_event_t){ .kind = DIAG_EVENT_CLOCK_CANCEL, .sequence = 11, .clock_request = 2 };
    actions[10].write_error = ESP_FAIL;
    select_power_simulation(&actions[13], 0);
    select_power_simulation(&actions[14], 2800);
    select_power_simulation(&actions[25], 4000);

    run_app_timeline(actions, 26);
    assert(snapshots[10].power_simulation_mv == 2800 && drink_power_cutoff(snapshots[10].power));
    assert(drink_clock_active(&snapshots[10].clock_sync) && timer_writes_by_snapshot[10] == 0);
    assert(!drink_clock_active(&snapshots[11].clock_sync) && timer_writes_by_snapshot[11] == 1);
    assert(timer_writes_by_snapshot[13] == 1);
    assert(snapshots[14].power_simulation_mv == 0 && snapshots[14].power.terminal_mv == 4100);
    assert(snapshots[25].power.terminal_mv == 2800 && drink_power_cutoff(snapshots[25].power));
    assert(snapshots[25].shutdown_result == DIAG_SHUTDOWN_NONE);
    assert(flash.timer_writes == 2 && flash.has_timer && power_fixture.simulated_cutoff_logs == 1);
    assert(power_fixture.release_count == 0 && power_fixture.restore_count == 0);

    drink_timer_store_t store;
    drink_fsm_checkpoint_t checkpoint;
    assert(drink_timer_load(&store, snapshots[26].settings.interval_minutes, &checkpoint));
    assert(snapshots[26].power_simulation_mv == 4000);
    const scripted_step_t reboot[] = {{ .seconds = 1, .timeout = true }};
    run_app_timeline(reboot, 1);
    assert(snapshots[0].power_simulation_mv == 0);
    assert(snapshots[0].drink.next_reminder_ms == checkpoint.remaining_ms);
}

/** @brief Request one announcement per reminder segment, including after a snooze. */
static void app_voice_reminder(void)
{
    static const scripted_step_t actions[] = {
        { .seconds = 1, .event = { .kind = DIAG_EVENT_SHORT_MODE, .sequence = 1, .short_mode = true } },
        { .seconds = 11, .timeout = true },
        { .seconds = 12, .timeout = true },
        { .seconds = 311, .timeout = true },
        { .seconds = 312, .event = { .kind = DIAG_EVENT_SNOOZE, .sequence = 2, .round = 1, .short_mode = true } },
        { .seconds = 327, .timeout = true },
        { .seconds = 328, .event = { .kind = DIAG_EVENT_CONFIRM, .sequence = 3, .round = 1, .short_mode = true } },
    };
    memset(&flash, 0, sizeof(flash));
    memset(&power_fixture, 0, sizeof(power_fixture));
    memset(&clock_fixture, 0, sizeof(clock_fixture));
    voice_requests = 0;
    run_app_timeline(actions, sizeof(actions) / sizeof(actions[0]));
    assert(snapshots[2].drink.phase == DRINK_FSM_REMINDING && snapshots[4].drink.bright);
    assert(snapshots[6].drink.phase == DRINK_FSM_REMINDING);
    assert(snapshots[7].drink.confirmed_count == 1 && flash.timer_writes == 0);
    assert(voice_requests == 2 && last_voice_volume == DRINK_VOLUME_MEDIUM);

    for (drink_volume_t level = DRINK_VOLUME_LOW; level < DRINK_VOLUME_COUNT; ++level) {
        const scripted_step_t change[] = {
            { .seconds = 1, .event = { .kind = DIAG_EVENT_SAVE_SETTINGS, .sequence = 1,
                                      .settings = {60, DRINK_STYLE_GENTLE, level} } },
        };
        run_app_timeline(change, 1);
        assert(snapshots[1].save_result == DRINK_SETTINGS_SAVED);
        assert(snapshots[1].settings.volume == level);
        assert(snapshots[1].drink.next_reminder_ms == snapshots[0].drink.next_reminder_ms);
        assert(flash.timer_writes == 0);

        voice_requests = 0;
        run_app_timeline(actions, sizeof(actions) / sizeof(actions[0]));
        assert(snapshots[0].settings_load_result == DRINK_SETTINGS_LOADED);
        assert(snapshots[0].settings.volume == level);
        assert(snapshots[2].drink.phase == DRINK_FSM_REMINDING);
        if (level == DRINK_VOLUME_MUTED) {
            assert(voice_requests == 0);
        } else {
            assert(voice_requests == 2 && last_voice_volume == level);
        }
    }
}

/** @brief Verify phone approval, timeout, BLE arbitration and independent read-only replies. */
static void app_lan_requests(void)
{
    const drink_datetime_t phone = { {2026, 12, 27}, 9, 15, 30 };
    const uint32_t approval = UINT32_C(0x80000004);
    const scripted_step_t actions[] = {
        { .seconds = 1, .event = { .kind = DIAG_EVENT_HISTORY_READ, .sequence = 1 } },
        { .seconds = 2, .event = { .kind = DIAG_EVENT_LAN_HISTORY, .sequence = 1 } },
        { .seconds = 3, .event = { .kind = DIAG_EVENT_CLOCK_OPEN, .sequence = 2 } },
        { .seconds = 4, .event = { .kind = DIAG_EVENT_LAN_CLOCK, .sequence = 2, .lan_clock = phone } },
        { .seconds = 5, .event = { .kind = DIAG_EVENT_CLOCK_CANCEL, .sequence = 3, .clock_request = 2 } },
        { .seconds = 6, .queued_ms = 1100, .event = { .kind = DIAG_EVENT_LAN_CLOCK, .sequence = 3, .lan_clock = phone } },
        { .seconds = 7, .event = { .kind = DIAG_EVENT_LAN_CLOCK, .sequence = 4, .lan_clock = phone } },
        { .seconds = 8, .event = { .kind = DIAG_EVENT_CLOCK_CONFIRM, .sequence = 5, .clock_request = 4 } },
        { .seconds = 9, .event = { .kind = DIAG_EVENT_CLOCK_CONFIRM, .sequence = 6, .clock_request = approval } },
        { .seconds = 10, .event = { .kind = DIAG_EVENT_LAN_HISTORY, .sequence = 5, .history.day_step = 1 } },
    };
    memset(&flash, 0, sizeof(flash));
    memset(&clock_fixture, 0, sizeof(clock_fixture));
    memset(&power_fixture, 0, sizeof(power_fixture));
    lan_reply_count = 0;
    run_app_timeline(actions, sizeof(actions) / sizeof(actions[0]));
    assert(lan_reply_count == 5);
    assert(lan_replies[0].result == ESP_OK && lan_replies[0].history.status == DIAG_HISTORY_UNDATED);
    assert(lan_replies[1].result == ESP_ERR_INVALID_STATE);
    assert(lan_replies[2].result == ESP_ERR_TIMEOUT);
    assert(lan_replies[3].result == ESP_OK && lan_replies[3].sequence == 4);
    assert(snapshots[7].clock_from_lan && snapshots[7].clock_sync.request == approval);
    assert(snapshots[8].clock_sync.phase == DRINK_CLOCK_CANDIDATE);
    assert(snapshots[9].clock_sync.phase == DRINK_CLOCK_SAVED && clock_fixture.writes == 1);
    assert(snapshots[9].clock.local.second == 32 && snapshots[9].drink.next_reminder_ms == snapshots[0].drink.next_reminder_ms);
    assert(lan_replies[4].result == ESP_OK && lan_replies[4].history.status == DIAG_HISTORY_READY);
    assert(lan_replies[4].history.date.day == 26 && lan_replies[4].history.day_index == 1);
    assert(snapshots[10].history.sequence == 1 && snapshots[10].history.status == DIAG_HISTORY_UNDATED);
    assert(flash.timer_writes == 0 && snapshots[10].drink.confirmed_count == 0);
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
    for (write_kind_t fault = WRITE_INTENT; fault <= ERASE_INTENT; ++fault) {
        fault_at_confirmation_write(fault, false);
        fault_at_confirmation_write(fault, true);
    }
    confirmation_capacity_and_retry();
    app_daily_confirmation();
    app_first_clock_backfill();
    app_replays_old_intent();
    app_rejects_unwritten_confirmation();
    intake_events();
    app_combined_intake_and_recovery();
    app_confirmation_commit_after_midnight();
    app_snooze_resume_without_rtc();
    app_history_pages_and_corrections();
    app_power_and_shutdown();
    app_low_voltage_cutoff();
    app_power_simulation_levels();
    app_power_simulation_cutoff();
    app_voice_reminder();
    app_lan_requests();
    puts("drink_settings: storage, intake, confirmation faults and App snapshots passed");
    return 0;
}
