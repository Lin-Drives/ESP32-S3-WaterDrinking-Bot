/** @file
 * @brief LVGL geometry placeholder for Gudu, receiving pose data from the UI.
 */
#pragma once

#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    GUDU_SMILE,
    GUDU_TILT,
    GUDU_WINK,
    GUDU_CONCERNED,
    GUDU_NOD,
    GUDU_HAPPY,
} gudu_face_t;

typedef struct {
    int fullness;
    int lift;
    int breath;
    int nod;
    gudu_face_t face;
    bool blink;
} gudu_pose_t;

/**
 * @brief Create a square character drawing area with no input behavior.
 * @param[in] parent Screen holding the drawing area.
 * @param[in] x Left edge in pixels.
 * @param[in] y Top edge in pixels.
 * @param[in] size Square side in pixels.
 * @param[in,out] pose Caller-owned pose storage, valid for the object's lifetime.
 * @return The LVGL drawing object.
 */
lv_obj_t *gudu_create(lv_obj_t *parent, int x, int y, int size, gudu_pose_t *pose);

/**
 * @brief Redraw the character if a pose changed.
 * @param[in] actor Drawing object created by gudu_create().
 * @param[in,out] previous Stored pose used by the drawing callback.
 * @param[in] pose New pose in the 144 by 144 character coordinate system.
 * @return True if the appearance changed and a redraw was requested.
 */
bool gudu_update(lv_obj_t *actor, gudu_pose_t *previous, gudu_pose_t pose);

#ifdef __cplusplus
}
#endif
