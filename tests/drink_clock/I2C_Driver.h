/** @file
 * @brief Fake ESP-IDF I2C entry points for the register-level RTC tests.
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define I2C_MASTER_NUM 0
#define pdMS_TO_TICKS(ms) ((ms) / 10)

/**
 * @brief Return the configured bus initialization result.
 * @return The injected initialization status.
 */
esp_err_t I2C_Try_Init(void);

/**
 * @brief Read registers from the fake I2C0 clock.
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
                                      size_t request_size, uint8_t *response, size_t response_size, unsigned ticks);

/**
 * @brief Write into the fake I2C0 clock.
 * @param[in] bus Port passed by the RTC driver.
 * @param[in] address Target I2C address.
 * @param[in] data Register start address followed by new register contents.
 * @param[in] size Number of bytes.
 * @param[in] ticks Maximum I2C wait.
 * @return ESP_OK or the injected transfer error.
 */
esp_err_t i2c_master_write_to_device(int bus, uint8_t address, const uint8_t *data, size_t size, unsigned ticks);

#ifdef __cplusplus
}
#endif
