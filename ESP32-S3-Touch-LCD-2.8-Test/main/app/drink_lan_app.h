/** @file
 * @brief Bounded requests between the LAN server and the App-owned state.
 */
#pragma once

#include "esp_err.h"

#include "diag_comm.h"

#ifdef __cplusplus
extern "C" {
#endif

#define DRINK_LAN_REQUEST_TIMEOUT_MS 1000

/** @brief Start optional station and LAN workers after the App initializes NVS. */
void drink_lan_app_start(void);

/**
 * @brief Get the boot-local code used by the device web page.
 * @return Stable null-terminated code, or an empty string until the server is ready.
 */
const char *drink_lan_access_code(void);

/**
 * @brief Ask the App for up to three committed history details and the daily total.
 * @param[in] day_index Day offset from today, from zero through six.
 * @param[in] first Zero-based first detail row.
 * @param[out] out App result, written on success.
 * @return ESP_OK on a completed query, ESP_ERR_INVALID_ARG for invalid input,
 *         ESP_ERR_INVALID_STATE when unavailable, or ESP_ERR_TIMEOUT if busy.
 */
esp_err_t drink_lan_read_history(uint8_t day_index, uint8_t first, diag_history_page_t *out);

/**
 * @brief Send phone wall time to the existing touch approval flow.
 * @param[in] local Candidate local calendar time.
 * @return ESP_OK when the App accepts the candidate, ESP_ERR_INVALID_ARG for invalid dates,
 *         ESP_ERR_INVALID_STATE if approval cannot start, or ESP_ERR_TIMEOUT if busy.
 */
esp_err_t drink_lan_propose_time(drink_datetime_t local);

/**
 * @brief Publish a result from the App to its independent LAN reply mailbox.
 * @param[in] sequence Request identifier.
 * @param[in] result App operation result.
 * @param[in] history History result, or NULL for a clock operation.
 */
void drink_lan_app_reply(uint32_t sequence, esp_err_t result, const diag_history_page_t *history);

#ifdef __cplusplus
}
#endif
