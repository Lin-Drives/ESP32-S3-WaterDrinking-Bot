/** @file
 * @brief PCF85063 register encoding, validity checks, and verified calendar writes.
 */
#include "drink_rtc.h"

#include "I2C_Driver.h"

#define RTC_ADDRESS 0x51
#define RTC_CONTROL 0x00
#define RTC_RAM_BYTE 0x03
#define RTC_SECONDS 0x04
#define RTC_OS 0x80
#define RTC_CONTROL_UNSUPPORTED 0xA2 /* External test, STOP, or 12-hour mode. */
#define RTC_STOP 0x20
#define RTC_CAP_12P5 0x01
#define RTC_VALID_MARK 0xA7
#define RTC_FIELD_COUNT 7
#define RTC_IO_TIMEOUT pdMS_TO_TICKS(20)

/**
 * @brief Read consecutively addressed registers in one I2C transaction.
 * @param[in] reg First register address.
 * @param[out] bytes Destination buffer.
 * @param[in] length Number of registers.
 * @return I2C status.
 */
static esp_err_t read_regs(uint8_t reg, uint8_t *bytes, size_t length)
{
    return i2c_master_write_read_device(I2C_MASTER_NUM, RTC_ADDRESS, &reg, 1, bytes, length, RTC_IO_TIMEOUT);
}

/**
 * @brief Write a register address followed by its data.
 * @param[in] bytes Register address and one or more values.
 * @param[in] length Number of bytes including the register address.
 * @return I2C status.
 */
static esp_err_t write_regs(const uint8_t *bytes, size_t length)
{
    return i2c_master_write_to_device(I2C_MASTER_NUM, RTC_ADDRESS, bytes, length, RTC_IO_TIMEOUT);
}

/**
 * @brief Decode a BCD field, rejecting malformed nibbles.
 * @param[in] value Masked register bits.
 * @return Decimal value, or UINT8_MAX if malformed.
 */
static uint8_t from_bcd(uint8_t value)
{
    return (value & 0x0F) <= 9 && (value >> 4) <= 9 ? (value >> 4) * 10 + (value & 0x0F) : UINT8_MAX;
}

/**
 * @brief Encode a decimal value up to 99.
 * @param[in] value Decimal value.
 * @return Packed BCD register contents.
 */
static uint8_t to_bcd(unsigned value)
{
    return (value / 10U << 4) | (value % 10U);
}

/**
 * @brief Decode a burst of seven calendar registers.
 * @param[in] regs RTC seconds through year, in register order.
 * @param[out] local Decoded calendar on success.
 * @return ESP_OK only for a valid running calendar.
 */
static esp_err_t decode_calendar(const uint8_t regs[RTC_FIELD_COUNT], drink_datetime_t *local)
{
    if ((regs[0] & RTC_OS) != 0) return ESP_ERR_INVALID_STATE;
    drink_datetime_t decoded = {
        .date = { .year = 2000U + from_bcd(regs[6]), .month = from_bcd(regs[5] & 0x1F),
                  .day = from_bcd(regs[3] & 0x3F) },
        .hour = from_bcd(regs[2] & 0x3F),
        .minute = from_bcd(regs[1] & 0x7F),
        .second = from_bcd(regs[0] & 0x7F),
    };
    if (!drink_datetime_valid(decoded) || (regs[4] & 0x07) != drink_date_weekday(decoded.date)) {
        return ESP_ERR_INVALID_STATE;
    }
    *local = decoded;
    return ESP_OK;
}

/**
 * @brief Initialize the existing I2C0 bus used by the RTC and IMU.
 * @return ESP_OK if bus initialization succeeded.
 */
esp_err_t drink_rtc_init(void)
{
    return I2C_Try_Init();
}

/**
 * @brief Read and validate the committed RTC calendar in one burst.
 * @param[out] local Decoded calendar on success.
 * @return ESP_OK on success or an invalid-clock or I2C error code.
 */
esp_err_t drink_rtc_read(drink_datetime_t *local)
{
    uint8_t regs[RTC_SECONDS + RTC_FIELD_COUNT];
    esp_err_t result = read_regs(RTC_CONTROL, regs, sizeof(regs));
    if (result != ESP_OK) return result;
    if ((regs[RTC_CONTROL] & RTC_CONTROL_UNSUPPORTED) != 0 || regs[RTC_RAM_BYTE] != RTC_VALID_MARK) {
        return ESP_ERR_INVALID_STATE;
    }
    return decode_calendar(&regs[RTC_SECONDS], local);
}

/**
 * @brief Compare individual RTC calendar fields without inspecting struct padding.
 * @param[in] a First calendar.
 * @param[in] b Second calendar.
 * @return True when every field matches.
 */
static bool same_time(drink_datetime_t a, drink_datetime_t b)
{
    return a.date.year == b.date.year && a.date.month == b.date.month && a.date.day == b.date.day &&
           a.hour == b.hour && a.minute == b.minute && a.second == b.second;
}

/**
 * @brief Invalidate, set, restart and verify the RTC before restoring its RAM marker.
 * @param[in] local Calendar value approved by the user.
 * @param[out] verified Value read back successfully.
 * @return ESP_OK after verification or the first error.
 */
esp_err_t drink_rtc_write(drink_datetime_t local, drink_datetime_t *verified)
{
    if (!drink_datetime_valid(local)) return ESP_ERR_INVALID_ARG;

    const uint8_t invalidate[] = {RTC_RAM_BYTE, 0};
    const uint8_t stop[] = {RTC_CONTROL, RTC_STOP | RTC_CAP_12P5};
    const uint8_t calendar[] = {
        RTC_SECONDS, to_bcd(local.second), to_bcd(local.minute), to_bcd(local.hour),
        to_bcd(local.date.day), drink_date_weekday(local.date), to_bcd(local.date.month),
        to_bcd(local.date.year - 2000U),
    };
    const uint8_t start[] = {RTC_CONTROL, RTC_CAP_12P5};
    const uint8_t commit[] = {RTC_RAM_BYTE, RTC_VALID_MARK};

    esp_err_t result = write_regs(invalidate, sizeof(invalidate));
    if (result != ESP_OK) return result;
    esp_err_t stopped = write_regs(stop, sizeof(stop));
    if (stopped == ESP_OK) result = write_regs(calendar, sizeof(calendar));
    esp_err_t started = write_regs(start, sizeof(start));
    if (stopped != ESP_OK) return stopped;
    if (result != ESP_OK) return result;
    if (started != ESP_OK) return started;

    uint8_t regs[RTC_SECONDS + RTC_FIELD_COUNT];
    result = read_regs(RTC_CONTROL, regs, sizeof(regs));
    if (result != ESP_OK) return result;
    if ((regs[RTC_CONTROL] & RTC_CONTROL_UNSUPPORTED) != 0) return ESP_ERR_INVALID_STATE;
    drink_datetime_t readback;
    result = decode_calendar(&regs[RTC_SECONDS], &readback);
    if (result != ESP_OK) return result;
    if (!same_time(local, readback) &&
        (!drink_datetime_add(&local, 1) || !same_time(local, readback))) {
        return ESP_ERR_INVALID_RESPONSE;
    }
    result = write_regs(commit, sizeof(commit));
    if (result != ESP_OK) return result;
    return drink_rtc_read(verified);
}
