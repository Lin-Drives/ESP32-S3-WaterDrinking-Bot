/** @file
 * @brief ESP32-S3-Touch-LCD-2.8 battery ADC and power-hold hardware interface.
 */
#pragma once

#include <stdbool.h>

#include "drink_power.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    drink_power_sample_t sample;
    int raw;
    int adc_mv;
    int error;
} drink_power_measurement_t;

/** @brief Assert battery power hold before initializing other peripherals. */
void drink_power_hold_init(void);

/**
 * @brief Read the active-low power key.
 * @return True when a configured key is pressed.
 */
bool drink_power_board_key_pressed(void);

/** @brief Configure ADC1 channel 7 and its eFuse-based calibration once at App startup. */
void drink_power_adc_init(void);

/**
 * @brief Acquire one ADC conversion, scaled to the battery terminal by the board divider.
 * @return Quality and diagnostic values for this conversion.
 */
drink_power_measurement_t drink_power_board_measure(void);

/**
 * @brief Check whether power-key shutdown may release the battery latch.
 * @return True when the option is enabled and GPIO initialization succeeded.
 */
bool drink_power_board_shutdown_enabled(void);

/**
 * @brief Release battery power after App storage has quiesced.
 * @return True if the latch was driven low. False leaves the latch asserted.
 * @note The caller must reassert the latch if the MCU remains powered.
 */
bool drink_power_board_release(void);

/**
 * @brief Drop the battery latch for a qualified second-undervoltage cutoff.
 * @return True if the latch was driven low. False leaves the latch asserted.
 * @note Independent of the power-key shutdown option.
 */
bool drink_power_board_cut(void);

/** @brief Reassert battery hold when another supply kept the MCU running. */
void drink_power_board_restore(void);

#ifdef __cplusplus
}
#endif
