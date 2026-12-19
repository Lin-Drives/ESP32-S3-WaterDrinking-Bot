/**
 * @file confirm_guard.h
 * @brief Prevent repeated confirmation requests while allowing retry after queue failure.
 */
#ifndef CONFIRM_GUARD_H
#define CONFIRM_GUARD_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define CONFIRM_GUARD_COOLDOWN_US INT64_C(1000000)

typedef struct {
    bool pending;
    bool has_sent;
    uint32_t pending_sequence;
    int64_t sent_us;
} confirm_guard_t;

/**
 * @brief Check whether a confirmation may be queued.
 * @param[in] guard Confirmation guard initialized to zero.
 * @param[in] now_us Current monotonic time in microseconds.
 * @return True if no request is pending and the cooldown has elapsed.
 */
bool confirm_guard_can_send(const confirm_guard_t *guard, int64_t now_us);

/**
 * @brief Record a confirmation only after its queue send succeeds.
 * @param[in,out] guard Confirmation guard to update.
 * @param[in] sequence Sequence number of the queued request.
 * @param[in] now_us Monotonic send time in microseconds.
 */
void confirm_guard_sent(confirm_guard_t *guard, uint32_t sequence, int64_t now_us);

/**
 * @brief Release a pending request when the matching App result arrives.
 * @param[in,out] guard Confirmation guard to update.
 * @param[in] sequence Sequence number acknowledged by the App task.
 * @return True if the sequence matched a pending request.
 */
bool confirm_guard_acknowledge(confirm_guard_t *guard, uint32_t sequence);

#ifdef __cplusplus
}
#endif

#endif /* CONFIRM_GUARD_H */
