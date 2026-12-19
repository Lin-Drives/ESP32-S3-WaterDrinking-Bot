/** @file
 * @brief Lightweight water-drop illustration using flat LVGL primitives.
 */
#include "gudu.h"

#define GUDU_UNITS 144

typedef struct {
    lv_draw_ctx_t *draw;
    lv_area_t area;
    int side;
} canvas_t;

/**
 * @brief Draw a rounded color block inside the actor's scaled coordinate system.
 * @param[in] canvas Current draw context and bounds.
 * @param[in] x Left edge in actor units.
 * @param[in] y Top edge in actor units.
 * @param[in] width Width in actor units.
 * @param[in] height Height in actor units.
 * @param[in] color RGB888 fill color.
 */
static void oval(const canvas_t *canvas, int x, int y, int width, int height, uint32_t color)
{
    lv_area_t area = {
        .x1 = canvas->area.x1 + x * canvas->side / GUDU_UNITS,
        .y1 = canvas->area.y1 + y * canvas->side / GUDU_UNITS,
        .x2 = canvas->area.x1 + (x + width) * canvas->side / GUDU_UNITS - 1,
        .y2 = canvas->area.y1 + (y + height) * canvas->side / GUDU_UNITS - 1,
    };
    if (area.x2 < area.x1) area.x2 = area.x1;
    if (area.y2 < area.y1) area.y2 = area.y1;
    lv_draw_rect_dsc_t style;
    lv_draw_rect_dsc_init(&style);
    style.bg_color = lv_color_hex(color);
    style.radius = LV_RADIUS_CIRCLE;
    lv_draw_rect(canvas->draw, &style, &area);
}

/**
 * @brief Draw the upper tip of the drop.
 * @param[in] canvas Current draw context and bounds.
 * @param[in] top Vertical anchor for the body.
 * @param[in] height Height of the body in actor units.
 * @param[in] lean Rightward tip offset in actor units.
 */
static void tip(const canvas_t *canvas, int top, int height, int lean)
{
    lv_point_t points[] = {
        {45, top + height / 2},
        {88 + lean, top},
        {102, top + height / 2},
    };
    for (unsigned i = 0; i < sizeof(points) / sizeof(points[0]); ++i) {
        points[i].x = canvas->area.x1 + points[i].x * canvas->side / GUDU_UNITS;
        points[i].y = canvas->area.y1 + points[i].y * canvas->side / GUDU_UNITS;
    }
    lv_draw_rect_dsc_t style;
    lv_draw_rect_dsc_init(&style);
    style.bg_color = lv_color_hex(0x4CC8EF);
    lv_draw_triangle(canvas->draw, &style, points);
}

/**
 * @brief Draw the character with a fixed ground shadow and independently posed features.
 * @param[in] event LVGL draw event with the caller-owned pose as user data.
 */
static void draw_actor(lv_event_t *event)
{
    const gudu_pose_t *pose = lv_event_get_user_data(event);
    canvas_t canvas = { .draw = lv_event_get_draw_ctx(event) };
    lv_obj_get_coords(lv_event_get_target(event), &canvas.area);
    canvas.side = lv_area_get_width(&canvas.area);

    int bottom = 124 - pose->lift;
    int height = 52 + pose->fullness * 43 / 100 + pose->breath - pose->nod;
    int top = bottom - height;
    int face = top + height / 2 - 4;
    int tilt = pose->face == GUDU_TILT ? 5 : 0;
    int arm_raise = pose->face == GUDU_HAPPY ? 11 : 0;

    oval(&canvas, 29 + pose->lift / 4, 132, 86 - pose->lift / 2, 9, 0xBEDCE7);
    oval(&canvas, 44, bottom - 4, 22, 13, 0x28A8D0);
    oval(&canvas, 78, bottom - 4, 22, 13, 0x28A8D0);
    oval(&canvas, 13, face + 13 - arm_raise, 23, 13, 0x38B8E0);
    oval(&canvas, 108, face + 13 - arm_raise, 23, 13, 0x38B8E0);
    tip(&canvas, top, height, tilt);
    oval(&canvas, 27, top + height / 4, 90, height - height / 4, 0x4CC8EF);
    oval(&canvas, 89 + tilt, top - 1, 8, 8, 0x4CC8EF);
    oval(&canvas, 46, face - height / 5, 13, 5, 0xCFF6FF);
    oval(&canvas, 36, face + 15, 17, 8, 0xFF9AAC);
    oval(&canvas, 91, face + 15 + tilt, 17, 8, 0xFF9AAC);

    bool closed = pose->blink || pose->face == GUDU_NOD || pose->face == GUDU_HAPPY;
    for (int i = 0; i < 2; ++i) {
        int x = i == 0 ? 50 : 82;
        int y = face + i * tilt;
        if (closed || (i == 1 && pose->face == GUDU_WINK)) {
            oval(&canvas, x, y + 7, 12, 4, 0x112946);
        } else {
            oval(&canvas, x, y, 12, 15, 0x112946);
            oval(&canvas, x + 3, y + 2, 4, 4, 0xFFFFFF);
        }
    }
    int mouth_height = pose->face == GUDU_HAPPY ? 15 : 8;
    oval(&canvas, 64, face + 17, 16, mouth_height, 0x112946);
    if (pose->face != GUDU_HAPPY && pose->face != GUDU_CONCERNED) {
        oval(&canvas, 66, face + 15, 12, 6, 0x4CC8EF);
    }
}

/**
 * @brief Create a square character drawing area with no input behavior.
 * @param[in] parent Screen holding the drawing area.
 * @param[in] x Left edge in pixels.
 * @param[in] y Top edge in pixels.
 * @param[in] size Square side in pixels.
 * @param[in,out] pose Caller-owned pose storage.
 * @return The LVGL drawing object.
 */
lv_obj_t *gudu_create(lv_obj_t *parent, int x, int y, int size, gudu_pose_t *pose)
{
    lv_obj_t *actor = lv_obj_create(parent);
    lv_obj_remove_style_all(actor);
    lv_obj_clear_flag(actor, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_pos(actor, x, y);
    lv_obj_set_size(actor, size, size);
    lv_obj_add_event_cb(actor, draw_actor, LV_EVENT_DRAW_MAIN, pose);
    return actor;
}

/**
 * @brief Redraw the character if a pose changed.
 * @param[in] actor Character drawing object.
 * @param[in,out] previous Stored pose used by the callback.
 * @param[in] pose New pose in actor units.
 * @return True if the appearance changed and a redraw was requested.
 */
bool gudu_update(lv_obj_t *actor, gudu_pose_t *previous, gudu_pose_t pose)
{
    int old_height = previous->fullness * 43 / 100 + previous->breath - previous->nod;
    int new_height = pose.fullness * 43 / 100 + pose.breath - pose.nod;
    bool blink_visible = pose.face != GUDU_NOD && pose.face != GUDU_HAPPY;
    bool changed = old_height != new_height || previous->lift != pose.lift ||
                   previous->face != pose.face || (blink_visible && previous->blink != pose.blink);
    *previous = pose;
    if (changed) lv_obj_invalidate(actor);
    return changed;
}
