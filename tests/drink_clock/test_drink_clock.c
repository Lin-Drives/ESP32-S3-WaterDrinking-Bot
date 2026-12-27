/** @file
 * @brief Host regressions for the clock window, wall calendar and PCF85063 I2C failures.
 */
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "I2C_Driver.h"
#include "drink_clock.h"
#include "drink_rtc.h"

static uint8_t registers[11];
static unsigned transfer;
static unsigned timeout_on;
static bool corrupt_readback;
static esp_err_t init_result;

/**
 * @brief Emulate a successful or failed shared bus initialization.
 * @return The injected initialization status.
 */
esp_err_t I2C_Try_Init(void)
{
    return init_result;
}

/**
 * @brief Read from fake PCF85063 registers, with an optional timeout or readback mismatch.
 * @param[in] bus Port passed by the RTC driver.
 * @param[in] address Target I2C address.
 * @param[in] request Register start address.
 * @param[in] request_size Size of the start address.
 * @param[out] response Read data.
 * @param[in] response_size Number of bytes to read.
 * @param[in] ticks Maximum I2C wait.
 * @return ESP_OK or the injected transfer error.
 */
esp_err_t i2c_master_write_read_device(int bus, uint8_t address, const uint8_t *request,
                                      size_t request_size, uint8_t *response, size_t response_size, unsigned ticks)
{
    assert(bus == 0 && address == 0x51 && request_size == 1 && ticks == 2);
    assert((size_t)*request + response_size <= sizeof(registers));
    if (++transfer == timeout_on) return ESP_ERR_TIMEOUT;
    memcpy(response, &registers[*request], response_size);
    if (corrupt_readback) response[5] = 0x18;
    return ESP_OK;
}

/**
 * @brief Write to fake PCF85063 registers with optional fault injection.
 * @param[in] bus Port passed by the RTC driver.
 * @param[in] address Target I2C address.
 * @param[in] data Register address followed by values.
 * @param[in] size Total number of bytes.
 * @param[in] ticks Maximum I2C wait.
 * @return ESP_OK or the injected transfer error.
 */
esp_err_t i2c_master_write_to_device(int bus, uint8_t address, const uint8_t *data, size_t size, unsigned ticks)
{
    assert(bus == 0 && address == 0x51 && size >= 2 && ticks == 2);
    assert((size_t)data[0] + size - 1 <= sizeof(registers));
    if (++transfer == timeout_on) return ESP_ERR_TIMEOUT;
    memcpy(&registers[data[0]], data + 1, size - 1);
    return ESP_OK;
}

/**
 * @brief Verify Gregorian rollovers and invalid local times with a valid date accessor.
 */
static void test_calendar(void)
{
    drink_datetime_t leap = { .date = {2024, 2, 28}, .hour = 23, .minute = 59, .second = 59 };
    assert(drink_datetime_add(&leap, 1));
    assert(leap.date.day == 29 && leap.date.month == 2 && leap.hour == 0 && leap.minute == 0 && leap.second == 0);
    assert(drink_date_weekday(leap.date) == 4);
    assert(drink_datetime_add(&leap, 86400));
    assert(leap.date.day == 1 && leap.date.month == 3);
    assert(!drink_datetime_valid((drink_datetime_t){ .date = {2023, 2, 29} }));
    assert(!drink_datetime_valid((drink_datetime_t){ .date = {2026, 4, 31} }));
    assert(!drink_datetime_valid((drink_datetime_t){ .date = {2026, 1, 1}, .hour = 24 }));
    assert(!drink_datetime_valid((drink_datetime_t){ .date = {2026, 1, 1}, .second = 60 }));
    drink_datetime_t next_year = { .date = {2026, 12, 31}, .hour = 23, .minute = 59, .second = 59 };
    assert(drink_datetime_add(&next_year, 1));
    assert(next_year.date.year == 2027 && next_year.date.month == 1 && next_year.date.day == 1);
    drink_datetime_t end = { .date = {2099, 12, 31}, .hour = 23, .minute = 59, .second = 59 };
    assert(!drink_datetime_add(&end, 1));
    drink_clock_reading_t reading = { .local = next_year };
    drink_local_date_t date;
    assert(!drink_clock_local_date(&reading, &date));
    reading.valid = true;
    assert(drink_clock_local_date(&reading, &date) && date.year == 2027 && date.day == 1);
}

/**
 * @brief Verify packet validation, immutable candidates and local-only approval.
 */
static void test_window(void)
{
    uint8_t packet[] = {1, 0xE8, 0x07, 2, 29, 23, 59, 59};
    drink_datetime_t proposal;
    assert(drink_clock_decode(packet, sizeof(packet), &proposal));
    assert(!drink_clock_decode(packet, sizeof(packet) - 1, &proposal));
    packet[0] = 2;
    assert(!drink_clock_decode(packet, sizeof(packet), &proposal));
    packet[0] = 1;
    packet[4] = 30;
    assert(!drink_clock_decode(packet, sizeof(packet), &proposal));

    drink_clock_sync_t sync = {0};
    drink_datetime_t applied;
    assert(!drink_clock_propose(&sync, proposal, 1000));
    drink_clock_open(&sync, 42, 1000);
    assert(!drink_clock_confirm(&sync, 42, 1000, &applied));
    assert(!drink_clock_propose(&sync, proposal, 999));
    assert(!drink_clock_propose(&sync, proposal, sync.deadline_ms));
    assert(drink_clock_propose(&sync, proposal, 2000));
    assert(!drink_clock_propose(&sync, (drink_datetime_t){ .date = {2026, 12, 20} }, 2100));
    assert(!drink_clock_confirm(&sync, 41, 2200, &applied));
    assert(!drink_clock_confirm(&sync, 42, sync.deadline_ms, &applied));
    assert(drink_clock_confirm(&sync, 42, 3000, &applied));
    assert(applied.date.day == 1 && applied.date.month == 3 && applied.second == 0);
    assert(!drink_clock_confirm(&sync, 42, 3001, &applied));

    drink_clock_open(&sync, 43, 5000);
    assert(drink_clock_propose(&sync, proposal, 5100));
    drink_clock_close(&sync, DRINK_CLOCK_IDLE);
    assert(!drink_clock_confirm(&sync, 43, 5200, &applied));
    drink_clock_open(&sync, 44, 5300);
    assert(drink_clock_propose(&sync, proposal, 5400));
    assert(!drink_clock_confirm(&sync, 43, 5500, &applied));
}

/**
 * @brief Verify validated register reads and failure-safe RTC writes.
 */
static void test_rtc(void)
{
    drink_datetime_t value = { .date = {2024, 2, 29}, .hour = 23, .minute = 59, .second = 45 };
    drink_datetime_t actual;
    init_result = ESP_ERR_TIMEOUT;
    assert(drink_rtc_init() == ESP_ERR_TIMEOUT);
    init_result = ESP_OK;
    assert(drink_rtc_init() == ESP_OK);
    assert(drink_rtc_read(&actual) == ESP_ERR_INVALID_STATE);
    assert(drink_rtc_write(value, &actual) == ESP_OK);
    assert(registers[0] == 1 && registers[4] == 0x45 && registers[6] == 0x23);
    assert(registers[7] == 0x29 && registers[8] == 4 && registers[9] == 0x02 && registers[10] == 0x24);
    assert(actual.date.year == 2024 && actual.second == 45);

    registers[4] |= 0x80;
    assert(drink_rtc_read(&actual) == ESP_ERR_INVALID_STATE);
    registers[4] = 0x4A;
    assert(drink_rtc_read(&actual) == ESP_ERR_INVALID_STATE);
    registers[4] = 0x45;
    registers[9] = 0x13;
    assert(drink_rtc_read(&actual) == ESP_ERR_INVALID_STATE);
    registers[9] = 0x02;
    registers[0] |= 0x20;
    assert(drink_rtc_read(&actual) == ESP_ERR_INVALID_STATE);
    registers[0] = 1;
    assert(drink_rtc_read(&actual) == ESP_OK);

    timeout_on = transfer + 3;
    assert(drink_rtc_write(value, &actual) == ESP_ERR_TIMEOUT);
    assert(registers[0] == 1 && drink_rtc_read(&actual) == ESP_ERR_INVALID_STATE);
    assert(drink_rtc_write(value, &actual) == ESP_OK);
    corrupt_readback = true;
    assert(drink_rtc_write(value, &actual) == ESP_ERR_INVALID_RESPONSE);
    corrupt_readback = false;
    assert(drink_rtc_read(&actual) == ESP_ERR_INVALID_STATE);
    timeout_on = transfer + 1;
    assert(drink_rtc_read(&actual) == ESP_ERR_TIMEOUT);
    assert(drink_rtc_write(value, &actual) == ESP_OK);
}

/**
 * @brief Verify repeat approvals and recovery after loss of the RTC validity marker.
 */
static void test_repeat_sync(void)
{
    drink_datetime_t first = { .date = {2026, 12, 26}, .hour = 9, .second = 5 };
    drink_datetime_t second = { .date = {2026, 12, 26}, .hour = 8, .second = 59 };
    drink_datetime_t approved;
    drink_datetime_t actual;
    drink_clock_sync_t sync;
    drink_clock_open(&sync, 1, 1000);
    assert(drink_clock_propose(&sync, first, 1100));
    assert(drink_clock_confirm(&sync, 1, 2100, &approved));
    assert(drink_rtc_write(approved, &actual) == ESP_OK);
    assert(actual.hour == 9 && actual.minute == 0 && actual.second == 6);

    uint8_t first_registers[sizeof(registers)];
    memcpy(first_registers, registers, sizeof(registers));
    drink_clock_open(&sync, 2, 3000);
    assert(drink_clock_propose(&sync, second, 3100));
    drink_clock_close(&sync, DRINK_CLOCK_IDLE);
    assert(!drink_clock_propose(&sync, second, 3200));
    assert(!drink_clock_confirm(&sync, 2, 3300, &approved));

    drink_clock_open(&sync, 3, 4000);
    assert(drink_clock_propose(&sync, second, 4100));
    const int64_t deadline_ms = sync.deadline_ms;
    assert(!drink_clock_confirm(&sync, 3, deadline_ms, &approved));
    drink_clock_close(&sync, DRINK_CLOCK_EXPIRED);
    assert(memcmp(first_registers, registers, sizeof(registers)) == 0);
    assert(drink_rtc_read(&actual) == ESP_OK && actual.second == 6);

    drink_clock_open(&sync, 4, deadline_ms + 100);
    assert(!drink_clock_propose(&sync, second, deadline_ms));
    assert(drink_clock_propose(&sync, second, deadline_ms + 100));
    assert(!drink_clock_confirm(&sync, 3, deadline_ms + 1100, &approved));
    assert(drink_clock_confirm(&sync, 4, deadline_ms + 1100, &approved));
    assert(drink_rtc_write(approved, &actual) == ESP_OK);
    assert(actual.hour == 8 && actual.minute == 1 && actual.second == 0);

    /* Model lost RTC RAM with otherwise plausible calendar registers. */
    registers[3] = 0;
    assert(drink_rtc_init() == ESP_OK);
    assert(drink_rtc_read(&actual) == ESP_ERR_INVALID_STATE);
    assert(drink_rtc_write(approved, &actual) == ESP_OK);
    assert(drink_rtc_read(&actual) == ESP_OK && actual.hour == 8 && actual.minute == 1);
}

/**
 * @brief Run clock and RTC regressions with sanitizer checks.
 * @return Zero after all assertions pass.
 */
int main(void)
{
    test_calendar();
    test_window();
    test_rtc();
    test_repeat_sync();
    puts("drink_clock: calendar, approval and RTC fault cases passed");
    return 0;
}
