/**
 * @file test_confirm_guard.c
 * @brief Exercise confirmation request locking, acknowledgments, and cooldown.
 */
#include "confirm_guard.h"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>

/**
 * @brief Check queue rejection, delayed acknowledgment, and cooldown boundaries.
 * @return Zero when all assertions pass.
 */
int main(void)
{
    confirm_guard_t guard = {0};
    assert(confirm_guard_can_send(&guard, 0));
    /* A rejected queue send must not call confirm_guard_sent and must allow retry. */
    assert(confirm_guard_can_send(&guard, 10));
    confirm_guard_sent(&guard, 42, 100);
    assert(!confirm_guard_can_send(&guard, 200));
    assert(!confirm_guard_can_send(&guard, 2000000));
    assert(!confirm_guard_acknowledge(&guard, 41));
    assert(!confirm_guard_can_send(&guard, 2000000));
    assert(confirm_guard_acknowledge(&guard, 42));
    assert(!confirm_guard_can_send(&guard, 1000099));
    assert(confirm_guard_can_send(&guard, 1000100));
    assert(!confirm_guard_can_send(&guard, 99));
    confirm_guard_sent(&guard, 43, 1000100);
    assert(!confirm_guard_acknowledge(&guard, 42));
    assert(confirm_guard_acknowledge(&guard, 43));
    assert(confirm_guard_can_send(&guard, 2000100));
    assert(!confirm_guard_can_send(NULL, 0));
    assert(!confirm_guard_acknowledge(NULL, 0));
    puts("confirm_guard: all tests passed");
    return 0;
}
