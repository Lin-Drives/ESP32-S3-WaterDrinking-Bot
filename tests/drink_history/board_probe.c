/** @file
 * @brief Standalone hardware probe for an externally verified blank scratch region.
 */
#include <assert.h>
#include <inttypes.h>
#include <stdio.h>

#include "esp_partition.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"
#include "nvs_flash.h"

#include "drink_history_nvs.h"

#define SCRATCH_ADDRESS 0x400000U
#define SCRATCH_SIZE 0x6000U
#define SCRATCH_LABEL "m33_scratch"
#define FIXTURE_SETTINGS UINT32_C(0xd701020f)
#define FIXTURE_TIMER UINT64_C(0xd8010f0001000000)
#define MINUTES_PER_DAY 1440U

static drink_history_nvs_t config = { .partition = SCRATCH_LABEL };
static size_t peak_used;
static size_t min_available = SIZE_MAX;
static int64_t peak_append_us;

/**
 * @brief Reproduce the preexisting NVS occupancy using only synthetic values.
 */
static void seed_background(void)
{
    static const uint8_t fixture[600] = { 0x33 };
    nvs_handle_t background;
    ESP_ERROR_CHECK(nvs_open_from_partition(SCRATCH_LABEL, "probe_prior", NVS_READWRITE, &background));
    for (unsigned i = 0; i < 22; ++i) {
        char key[8];
        snprintf(key, sizeof(key), "v%02u", i);
        if (i < 11) {
            size_t length = i < 6 ? sizeof(fixture) : 160;
            ESP_ERROR_CHECK(nvs_set_blob(background, key, fixture, length));
        } else {
            ESP_ERROR_CHECK(nvs_set_u8(background, key, i));
        }
    }
    ESP_ERROR_CHECK(nvs_commit(background));
    nvs_close(background);
}

/**
 * @brief Create a deterministic local reading for the probe.
 * @param[in] day December 2026 calendar day.
 * @return Fixed local wall time on that day.
 */
static drink_clock_reading_t reading_at(unsigned day)
{
    return (drink_clock_reading_t){ true, { { 2026, 12, day }, 13, 0, 0 } };
}

/**
 * @brief Capture and append a synthetic confirmation.
 * @param[in,out] history Recovered storage with an active boot.
 * @param[in] day Test date, or zero to leave the date pending.
 * @param[in] minute Synthetic elapsed minute.
 * @return History append result.
 */
static drink_history_result_t confirm(drink_history_t *history, unsigned day, unsigned minute)
{
    drink_history_event_t event = { .source = DRINK_HISTORY_EARLY, .amount_ml = minute % 20 ? 0 : 200 };
    drink_clock_reading_t reading = reading_at(day);
    assert(drink_history_next_id(history, &event.id) == DRINK_HISTORY_OK);
    assert(drink_record_date_capture(&event.when, event.id.boot, minute * INT64_C(60000), day ? &reading : NULL));
    int64_t start = esp_timer_get_time();
    drink_history_result_t result = drink_history_append(history, &event);
    int64_t elapsed = esp_timer_get_time() - start;
    if (elapsed > peak_append_us) peak_append_us = elapsed;
    return result;
}

/**
 * @brief Sample the actual ESP-IDF partition utilization.
 */
static void sample_usage(void)
{
    nvs_stats_t stats;
    ESP_ERROR_CHECK(nvs_get_stats(SCRATCH_LABEL, &stats));
    assert(stats.total_entries == 756);
    if (stats.used_entries > peak_used) peak_used = stats.used_entries;
    if (stats.available_entries < min_available) min_available = stats.available_entries;
}

/**
 * @brief Run eight days of accelerated confirms and timer checkpoint replacements, then reboot.
 * @param[in,out] history Open isolated history.
 */
static void first_boot(drink_history_t *history)
{
    nvs_handle_t legacy;
    ESP_ERROR_CHECK(nvs_open_from_partition(SCRATCH_LABEL, "drink", NVS_READWRITE, &legacy));
    ESP_ERROR_CHECK(nvs_set_u32(legacy, "settings", FIXTURE_SETTINGS));
    ESP_ERROR_CHECK(nvs_set_u64(legacy, "timer", FIXTURE_TIMER + 1));
    ESP_ERROR_CHECK(nvs_commit(legacy));
    seed_background();
    sample_usage();
    assert(peak_used >= 176);
    printf("M33 baseline_used=%zu baseline_available=%zu\n", peak_used, min_available);

    uint64_t boot;
    assert(drink_history_begin_boot(history, &boot) == DRINK_HISTORY_OK && boot == 1);
    for (unsigned minute = 0; minute < DRINK_HISTORY_MAX_PENDING; ++minute) {
        assert(confirm(history, 0, minute) == DRINK_HISTORY_OK);
    }
    assert(confirm(history, 0, DRINK_HISTORY_MAX_PENDING) == DRINK_HISTORY_FULL);

    for (unsigned day = 1; day <= 8; ++day) {
        drink_clock_reading_t today = reading_at(day);
        if (day == 8) {
            assert(confirm(history, day, 7 * MINUTES_PER_DAY) == DRINK_HISTORY_FULL);
            assert(drink_history_rotate(history, &today) == DRINK_HISTORY_OK);
        }
        for (unsigned minute = 0; minute < MINUTES_PER_DAY; ++minute) {
            unsigned elapsed = (day - 1) * MINUTES_PER_DAY + minute;
            ESP_ERROR_CHECK(nvs_set_u64(legacy, "timer", FIXTURE_TIMER - elapsed));
            ESP_ERROR_CHECK(nvs_commit(legacy));
            if (minute % 10 == 0) {
                drink_history_result_t result = confirm(history, day, elapsed);
                if (result != DRINK_HISTORY_OK) printf("M33 append result=%d day=%u minute=%u\n", result, day, minute);
                assert(result == DRINK_HISTORY_OK);
                sample_usage();
            }
            if (minute % 60 == 59) vTaskDelay(1);
        }
        drink_history_day_t summary;
        assert(drink_history_day(history, today.local.date, &summary) == DRINK_HISTORY_OK);
        assert(summary.count == 144 && summary.measured_count == 72 && summary.total_ml == 14400 &&
               summary.detail_count == DRINK_HISTORY_DETAILS_PER_DAY);
        printf("M33 day=%u count=%" PRIu32 " detail=%u peak_used=%zu min_available=%zu\n",
               day, summary.count, summary.detail_count, peak_used, min_available);
    }
    nvs_close(legacy);
    drink_history_close(history);
    printf("M33 phase1 peak_append_us=%" PRId64 " stack_free_bytes=%u\n", peak_append_us,
           (unsigned)uxTaskGetStackHighWaterMark(NULL));
    fflush(stdout);
    vTaskDelay(pdMS_TO_TICKS(500));
    esp_restart();
}

/**
 * @brief Verify history and legacy keys after a real restart, then allocate another boot.
 * @param[in,out] history Open isolated history.
 * @param[in] last Recovered last identity.
 */
static void second_boot(drink_history_t *history, drink_history_id_t last)
{
    assert(last.boot == 1 && last.sequence == 8 * 144 + DRINK_HISTORY_MAX_PENDING);
    drink_history_day_t summary;
    assert(drink_history_day(history, reading_at(1).local.date, &summary) == DRINK_HISTORY_EXPIRED);
    for (unsigned day = 2; day <= 8; ++day) {
        assert(drink_history_day(history, reading_at(day).local.date, &summary) == DRINK_HISTORY_OK);
        assert(summary.count == 144 && summary.measured_count == 72 && summary.total_ml == 14400 &&
               summary.detail_count == DRINK_HISTORY_DETAILS_PER_DAY);
    }

    drink_history_event_t pending;
    assert(drink_history_pending(history, 0, &pending) == DRINK_HISTORY_OK);
    assert(pending.id.boot == 1 && pending.when.status == DRINK_RECORD_DATE_PENDING);
    drink_history_event_t latest;
    assert(drink_history_detail(history, reading_at(8).local.date, 0, &latest) == DRINK_HISTORY_OK);
    assert(latest.id.boot == last.boot && latest.id.sequence == last.sequence);
    assert(drink_history_replay(history, &latest) == DRINK_HISTORY_DUPLICATE);
    assert(drink_history_correct(history, latest.id, 250) == DRINK_HISTORY_OK);
    assert(drink_history_day(history, reading_at(8).local.date, &summary) == DRINK_HISTORY_OK);
    assert(summary.count == 144 && summary.measured_count == 73 && summary.total_ml == 14650);

    uint64_t boot;
    assert(drink_history_begin_boot(history, &boot) == DRINK_HISTORY_OK && boot == 2);
    assert(drink_history_resolve(history, pending.id, NULL) == DRINK_HISTORY_INVALID);
    assert(confirm(history, 8, 0) == DRINK_HISTORY_OK);
    assert(drink_history_day(history, reading_at(8).local.date, &summary) == DRINK_HISTORY_OK);
    assert(summary.count == 145 && summary.measured_count == 74 && summary.total_ml == 14850);
    drink_history_close(history);

    nvs_handle_t legacy;
    uint32_t settings;
    uint64_t timer;
    ESP_ERROR_CHECK(nvs_open_from_partition(SCRATCH_LABEL, "drink", NVS_READONLY, &legacy));
    ESP_ERROR_CHECK(nvs_get_u32(legacy, "settings", &settings));
    ESP_ERROR_CHECK(nvs_get_u64(legacy, "timer", &timer));
    assert(settings == FIXTURE_SETTINGS && timer == FIXTURE_TIMER - 8 * MINUTES_PER_DAY + 1);
    nvs_close(legacy);
    nvs_handle_t background;
    ESP_ERROR_CHECK(nvs_open_from_partition(SCRATCH_LABEL, "probe_prior", NVS_READONLY, &background));
    uint8_t scalar;
    ESP_ERROR_CHECK(nvs_get_u8(background, "v21", &scalar));
    assert(scalar == 21);
    nvs_close(background);
    sample_usage();
    printf("M33 PASS restart boot=%" PRIu64 " final_used=%zu final_available=%zu stack_free_bytes=%u\n",
           boot, peak_used, min_available, (unsigned)uxTaskGetStackHighWaterMark(NULL));
    fflush(stdout);
}

/**
 * @brief Run the probe on a 4096-byte task, matching the production App allocation.
 * @param[in] argument Unused task argument.
 */
static void probe_task(void *argument)
{
    (void)argument;
    drink_history_t *history;
    assert(drink_history_open(drink_history_nvs_backend(&config), &history) == DRINK_HISTORY_OK);
    drink_history_id_t last;
    assert(drink_history_watermark(history, &last) == DRINK_HISTORY_OK);
    if (last.boot == 0) first_boot(history);
    second_boot(history, last);
    vTaskDelete(NULL);
}

/**
 * @brief Bind the independently checked, unallocated region without changing the partition table.
 * @note Flash this diagnostic image only with an external backup and blank-region check.
 */
void app_main(void)
{
    vTaskDelay(pdMS_TO_TICKS(1500));
    const esp_partition_t *scratch;
    ESP_ERROR_CHECK(esp_partition_register_external(NULL, SCRATCH_ADDRESS, SCRATCH_SIZE, SCRATCH_LABEL,
                                                    ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_NVS,
                                                    &scratch));
    ESP_ERROR_CHECK(nvs_flash_init_partition_ptr(scratch));
    assert(xTaskCreatePinnedToCore(probe_task, "history_probe", 4096, NULL, 3, NULL, 0) == pdPASS);
}
