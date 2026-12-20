/** @file
 * @brief ESP-IDF NVS backend for drink history.
 */
#pragma once

#include "drink_history.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    const char *partition;
} drink_history_nvs_t;

/**
 * @brief Bind history storage to an initialized NVS partition.
 * @param[in] config Partition label, using NULL in the field for the default shared partition.
 * @return Backend callbacks. The config and label must outlive the open history.
 * @note This backend never initializes, erases, or repartitions flash.
 */
drink_history_backend_t drink_history_nvs_backend(drink_history_nvs_t *config);

/**
 * @brief Check the shared budget before creating a confirmation intent.
 * @param[in] config Backend configuration for the active NVS partition.
 * @param[in] intent_bytes Encoded intent size.
 * @param[in] rotate True if this confirmation will rotate history before appending.
 * @return Success or a capacity or storage error. Physical writes can still fail.
 */
drink_history_result_t drink_history_nvs_reserve_confirmation(const drink_history_nvs_t *config,
                                                             size_t intent_bytes, bool rotate);

#ifdef __cplusplus
}
#endif
