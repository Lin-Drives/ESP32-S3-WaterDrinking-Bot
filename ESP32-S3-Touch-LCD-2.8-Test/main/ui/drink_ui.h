/** @file
 * @brief Entry point and stack budgets for the two application tasks.
 */
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

#define DRINK_UI_STACK_BYTES 5120U
#define DRINK_APP_STACK_BYTES 4096U

/**
 * @brief Initialize LVGL and run the sole UI task for display, touch, and backlight.
 * @param[in] arg Unused task argument.
 */
void drink_ui_task(void *arg);

#ifdef __cplusplus
}
#endif
