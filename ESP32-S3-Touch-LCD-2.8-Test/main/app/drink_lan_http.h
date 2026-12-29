/** @file
 * @brief Start the authenticated phone interface on the device's LAN address.
 */
#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Start the phone page and API on port 80.
 * @param[in] device_name Device name displayed on the phone, up to 47 bytes.
 * @param[in] access_code Device-local printable ASCII bearer value, up to 63 bytes.
 * @return ESP_OK on success, or the startup error. Arguments are copied.
 * @note Call start and stop from the same network owner task.
 */
esp_err_t drink_lan_http_start(const char *device_name, const char *access_code);

/** @brief Stop accepting requests and clear the retained device access code. */
void drink_lan_http_stop(void);

#ifdef __cplusplus
}
#endif
