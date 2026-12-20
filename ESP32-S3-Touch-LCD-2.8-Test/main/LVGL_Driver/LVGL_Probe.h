/** @file
 * @brief One-shot display refresh measurements for the UI task.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    LVGL_CONFIRM_NONE,
    LVGL_CONFIRM_WAITING,
    LVGL_CONFIRM_COMMITTED,
} lvgl_confirm_mark_t;

typedef struct {
    int64_t input_us;
    int64_t page_us;
    int64_t motion_start_ms;
    unsigned page;
    unsigned motion;
    lvgl_confirm_mark_t confirm;
    uint32_t sequence;
    bool stress;
} lvgl_probe_mark_t;

typedef struct {
    lvgl_probe_mark_t mark;
    int64_t complete_us;
    unsigned chunks;
    unsigned pixels;
} lvgl_probe_sample_t;

/**
 * @brief Get the last successful controller sample that changed touch state.
 * @return Timestamp in microseconds, or zero before the first edge.
 * @note Call from the UI task.
 */
int64_t lvgl_probe_touch_edge(void);

/**
 * @brief Tag the next refresh when a page is loaded or an actor pose changes.
 * @param[in] mark Page, touch timing, and motion information to attach.
 * @note Call from the UI task. Page and pose marks may be combined before a flush.
 */
void lvgl_probe_mark(lvgl_probe_mark_t mark);

/**
 * @brief Read an unread tagged refresh completed by the LCD SPI callback.
 * @param[out] sample Latest tagged refresh.
 * @return True if a sample was available.
 * @note The UI task polls before and after its LVGL timer handler.
 */
bool lvgl_probe_read(lvgl_probe_sample_t *sample);

#ifdef __cplusplus
}
#endif
