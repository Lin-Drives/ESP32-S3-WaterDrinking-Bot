/** @file
 * @brief Fallible PCF85063 calendar access on the board's peripheral I2C bus.
 */
#pragma once

#include "esp_err.h"

#include "drink_clock.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Initialize the existing board peripheral I2C bus for RTC access.
 * @return ESP_OK if the bus is available.
 */
esp_err_t drink_rtc_init(void);

/**
 * @brief Read a trustworthy local calendar value from the PCF85063.
 * @param[out] local Decoded calendar on success.
 * @return ESP_OK on success or an invalid-clock or I2C error code.
 */
esp_err_t drink_rtc_read(drink_datetime_t *local);

/**
 * @brief Write and verify a locally approved calendar value.
 * @param[in] local Value to put into the RTC.
 * @param[out] verified Value read back successfully from the RTC.
 * @return ESP_OK after verification or the first error.
 */
esp_err_t drink_rtc_write(drink_datetime_t local, drink_datetime_t *verified);

#ifdef __cplusplus
}
#endif
