/** @file
 * @brief Local Wi-Fi station and physical-entry network setup.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define DRINK_WIFI_SETUP_SSID_SIZE 12
#define DRINK_WIFI_SETUP_PASSWORD_SIZE 9

typedef enum {
    DRINK_WIFI_OFFLINE,
    DRINK_WIFI_NEEDS_SETUP,
    DRINK_WIFI_CONNECTING,
    DRINK_WIFI_BACKOFF,
    DRINK_WIFI_ONLINE,
    DRINK_WIFI_SETUP,
    DRINK_WIFI_TESTING,
    DRINK_WIFI_ERROR,
} drink_wifi_state_t;

typedef struct {
    drink_wifi_state_t state;
    uint32_t ipv4;
    char setup_ssid[DRINK_WIFI_SETUP_SSID_SIZE];
    char setup_password[DRINK_WIFI_SETUP_PASSWORD_SIZE];
    bool setup_failed;
} drink_wifi_status_t;

/**
 * @brief Start the Wi-Fi worker without blocking the device UI.
 * @return ESP_OK if the worker started or is already running, otherwise an allocation error.
 */
esp_err_t drink_wifi_init(void);

/**
 * @brief Read Wi-Fi status for presentation on the device.
 * @param[out] out Receives a copy of the state and active setup credentials, if any.
 */
void drink_wifi_status(drink_wifi_status_t *out);

/**
 * @brief Read the current local station IPv4 address.
 * @return Host-order IPv4 address or zero without a station lease.
 */
uint32_t drink_wifi_ipv4(void);

/**
 * @brief Ask the worker to open a temporary provisioning access point.
 * @return True if accepted for processing, false if Wi-Fi is unavailable.
 * @note Only a physical device interaction should start setup.
 */
bool drink_wifi_request_setup(void);

/**
 * @brief Ask the worker to leave setup and reconnect with the last saved network.
 * @return True if accepted for processing, false if Wi-Fi is unavailable.
 */
bool drink_wifi_cancel_setup(void);

#ifdef __cplusplus
}
#endif
