/** @file
 * @brief App-facing transport for a time-limited BLE calendar proposal.
 */
#pragma once

#include "drink_clock.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    DRINK_BLE_WAITING,
    DRINK_BLE_PROPOSAL,
    DRINK_BLE_FAILED,
} drink_clock_ble_result_t;

/**
 * @brief Start the BLE host on first use and request finite advertising.
 * @param[in] deadline_ms Absolute monotonic deadline.
 * @return True when NimBLE accepted the request.
 */
bool drink_clock_ble_open(int64_t deadline_ms);

/**
 * @brief Disallow writes and request advertising and connection shutdown.
 */
void drink_clock_ble_close(void);

/**
 * @brief Get the current status of the open transport.
 * @param[out] local First received calendar proposal, if any.
 * @param[out] received_ms Monotonic receipt timestamp, if any.
 * @return Waiting, proposal available, or transport error.
 */
drink_clock_ble_result_t drink_clock_ble_poll(drink_datetime_t *local, int64_t *received_ms);

#ifdef __cplusplus
}
#endif
