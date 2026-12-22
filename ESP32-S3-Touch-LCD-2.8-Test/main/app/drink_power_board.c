/** @file
 * @brief Calibrated battery-terminal ADC and battery latch for the Waveshare 2.8-inch board.
 */
#include "driver/gpio.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_log.h"
#include "sdkconfig.h"

#include "drink_power_board.h"

#define KEY_GPIO GPIO_NUM_6
#define HOLD_GPIO GPIO_NUM_7
#define BATTERY_CHANNEL ADC_CHANNEL_7
#define BATTERY_ATTENUATION ADC_ATTEN_DB_12
#define DIVIDER_GAIN 3
#define NOMINAL_PPM INT64_C(1000000)
#define ADC_MAX_MV 3100

static const char *TAG = "M4.1-power";
static bool key_ready;
static bool hold_ready;
static adc_oneshot_unit_handle_t adc;
static adc_cali_handle_t calibration;
static esp_err_t adc_error;
static drink_power_quality_t adc_unavailable = DRINK_POWER_READ_ERROR;

/** @brief Select the power GPIOs and hold the battery path before starting other peripherals. */
void drink_power_hold_init(void)
{
    const gpio_config_t hold = { .pin_bit_mask = BIT64(HOLD_GPIO), .mode = GPIO_MODE_OUTPUT };
    const gpio_config_t key = { .pin_bit_mask = BIT64(KEY_GPIO), .mode = GPIO_MODE_INPUT };
    // Preload the high level before enabling the output driver.
    esp_err_t error = gpio_set_level(HOLD_GPIO, 1);
    if (error == ESP_OK) error = gpio_config(&hold);
    hold_ready = error == ESP_OK;
    if (!hold_ready) ESP_LOGE(TAG, "hold init: %s", esp_err_to_name(error));

    error = gpio_config(&key);
    key_ready = error == ESP_OK;
    if (!key_ready) ESP_LOGW(TAG, "key init: %s", esp_err_to_name(error));
}

/**
 * @brief Read the externally pulled-up key input.
 * @return True if a configured input is active low.
 */
bool drink_power_board_key_pressed(void)
{
    return key_ready && gpio_get_level(KEY_GPIO) == 0;
}

/** @brief Create a one-shot ADC channel and its ESP32-S3 curve-fitting calibration. */
void drink_power_adc_init(void)
{
    const adc_oneshot_unit_init_cfg_t unit = { .unit_id = ADC_UNIT_1 };
    const adc_oneshot_chan_cfg_t channel = {
        .atten = BATTERY_ATTENUATION,
        .bitwidth = ADC_BITWIDTH_DEFAULT,
    };
    const adc_cali_curve_fitting_config_t config = {
        .unit_id = ADC_UNIT_1,
        .chan = BATTERY_CHANNEL,
        .atten = BATTERY_ATTENUATION,
        .bitwidth = ADC_BITWIDTH_DEFAULT,
    };

    adc_error = adc_oneshot_new_unit(&unit, &adc);
    if (adc_error == ESP_OK) adc_error = adc_oneshot_config_channel(adc, BATTERY_CHANNEL, &channel);
    if (adc_error == ESP_OK) {
        adc_error = adc_cali_create_scheme_curve_fitting(&config, &calibration);
        adc_unavailable = DRINK_POWER_NO_CALIBRATION;
    }
    if (adc_error != ESP_OK) {
        if (adc != NULL) {
            adc_oneshot_del_unit(adc);
            adc = NULL;
        }
        ESP_LOGW(TAG, "ADC unavailable: %s quality=%d", esp_err_to_name(adc_error), adc_unavailable);
    } else {
        ESP_LOGI(TAG, "ADC1_CH7 eFuse divider=3 gain_ppm=%d source=unknown shutdown=%d",
                 CONFIG_GUDU_BATTERY_GAIN_PPM, drink_power_board_shutdown_enabled());
    }
}

/**
 * @brief Convert one ADC reading to terminal millivolts without scheduling a delay.
 * @return Raw and calibrated readings, or a quality code without a usable voltage.
 */
drink_power_measurement_t drink_power_board_measure(void)
{
    drink_power_measurement_t reading = {
        .sample = { .quality = adc_unavailable, .source = DRINK_POWER_SOURCE_UNKNOWN },
        .raw = -1,
        .adc_mv = -1,
        .error = adc_error,
    };
    if (adc == NULL || calibration == NULL) return reading;

    reading.sample.quality = DRINK_POWER_READ_ERROR;
    reading.error = adc_oneshot_read(adc, BATTERY_CHANNEL, &reading.raw);
    if (reading.error != ESP_OK) return reading;

    reading.error = adc_cali_raw_to_voltage(calibration, reading.raw, &reading.adc_mv);
    if (reading.error != ESP_OK) {
        reading.sample.quality = DRINK_POWER_NO_CALIBRATION;
        return reading;
    }
    if (reading.adc_mv < 0 || reading.adc_mv > ADC_MAX_MV) {
        reading.sample.quality = DRINK_POWER_OUT_OF_RANGE;
        return reading;
    }

    int64_t scaled = reading.adc_mv * DIVIDER_GAIN * (int64_t)CONFIG_GUDU_BATTERY_GAIN_PPM;
    reading.sample.terminal_mv = (uint16_t)((scaled + NOMINAL_PPM / 2) / NOMINAL_PPM);
    reading.sample.quality = DRINK_POWER_VALID;
    return reading;
}

/**
 * @brief Allow manual latch release after the hold and key GPIOs are ready.
 * @return True if power-key shutdown is configured and GPIO initialization succeeded.
 */
bool drink_power_board_shutdown_enabled(void)
{
#ifdef CONFIG_GUDU_POWER_KEY_SHUTDOWN
    return hold_ready && key_ready;
#else
    return false;
#endif
}

/**
 * @brief Drive the battery latch low if the hardware key has remained released.
 * @return True if the latch output was driven low.
 * @note Battery-only power should collapse after this release. USB may keep the MCU running.
 */
bool drink_power_board_release(void)
{
    if (!drink_power_board_shutdown_enabled() || drink_power_board_key_pressed()) return false;
    esp_err_t error = gpio_set_level(HOLD_GPIO, 0);
    if (error != ESP_OK) ESP_LOGE(TAG, "hold release: %s", esp_err_to_name(error));
    return error == ESP_OK;
}

/**
 * @brief Drive the battery latch low after a qualified 2.8 V cutoff.
 * @return True if the latch output was driven low.
 */
bool drink_power_board_cut(void)
{
    if (!hold_ready) return false;
    esp_err_t error = gpio_set_level(HOLD_GPIO, 0);
    if (error != ESP_OK) ESP_LOGE(TAG, "hold cut: %s", esp_err_to_name(error));
    return error == ESP_OK;
}

/** @brief Drive the battery latch back high if execution survived power release. */
void drink_power_board_restore(void)
{
    esp_err_t error = gpio_set_level(HOLD_GPIO, 1);
    if (error != ESP_OK) ESP_LOGE(TAG, "hold restore: %s", esp_err_to_name(error));
}
