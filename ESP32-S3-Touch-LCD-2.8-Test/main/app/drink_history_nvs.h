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

#ifdef __cplusplus
}
#endif
