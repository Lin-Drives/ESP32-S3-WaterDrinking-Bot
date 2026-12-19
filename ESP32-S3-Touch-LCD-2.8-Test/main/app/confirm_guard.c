/**
 * @file confirm_guard.c
 * @brief Confirmation request lock and cooldown independent of UI and RTOS.
 */
#include "confirm_guard.h"

#include <stddef.h>

/**
 * @brief Check whether a confirmation may be queued.
 * @param[in] guard Confirmation guard initialized to zero.
 * @param[in] now_us Current monotonic time in microseconds.
 * @return True if no request is pending and the cooldown has elapsed.
 */
bool confirm_guard_can_send(const confirm_guard_t *guard, int64_t now_us)
{
    if (guard == NULL || now_us < 0 || guard->pending) {
        return false;
    }
    if (!guard->has_sent) {
        return true;
    }
    return now_us >= guard->sent_us && now_us - guard->sent_us >= CONFIRM_GUARD_COOLDOWN_US;
}

/**
 * @brief Record a confirmation only after its queue send succeeds.
 * @param[in,out] guard Confirmation guard to update.
 * @param[in] sequence Sequence number of the queued request.
 * @param[in] now_us Monotonic send time in microseconds.
 */
void confirm_guard_sent(confirm_guard_t *guard, uint32_t sequence, int64_t now_us)
{
    guard->pending = true;
    guard->has_sent = true;
    guard->pending_sequence = sequence;
    guard->sent_us = now_us;
}

/**
 * @brief Release a pending request when the matching App result arrives.
 * @param[in,out] guard Confirmation guard to update.
 * @param[in] sequence Sequence number acknowledged by the App task.
 * @return True if the sequence matched a pending request.
 */
bool confirm_guard_acknowledge(confirm_guard_t *guard, uint32_t sequence)
{
    if (guard == NULL || !guard->pending || guard->pending_sequence != sequence) {
        return false;
    }
    guard->pending = false;
    return true;
}
