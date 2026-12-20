/** @file
 * @brief Draw Gudu from Flash sprites with a geometric fallback.
 */
#ifdef ESP_PLATFORM
#include "sdkconfig.h"
#endif

#include "gudu.h"

#if CONFIG_GUDU_SPRITES
#include "gudu_assets.h"
#endif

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
static void draw_geometry(lv_event_t *event)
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

#if CONFIG_GUDU_SPRITES
typedef struct {
    const gudu_art_tier_t *tier;
    int lift;
    int body_y;
    int face_y;
    bool tucked;
} sprite_pose_t;

/**
 * @brief Select an offline-rendered asset pack based on the actor width.
 * @param[in] side Square actor side in pixels.
 * @return Matching pack, or NULL when this size uses the geometric renderer.
 */
static const gudu_art_t *art_for_size(int side)
{
    switch (side) {
    case 144: return &gudu_art_144;
    case 112: return &gudu_art_112;
    case 47: return &gudu_art_47;
    default: return NULL;
    }
}

/**
 * @brief Resolve the sprite tier and visible pixel offsets for a logical pose.
 * @param[in] art Asset pack sorted by ascending fullness threshold.
 * @param[in] pose Logical motion and expression in reference units.
 * @param[in] side Square actor side in pixels.
 * @return Pixel offsets and the artwork tier for the current pose.
 */
static sprite_pose_t resolve_sprite_pose(const gudu_art_t *art, const gudu_pose_t *pose, int side)
{
    const gudu_art_tier_t *tier = &art->tiers[art->tier_count - 1];
    while (tier > art->tiers && pose->fullness < tier->minimum_fill) --tier;
    return (sprite_pose_t){
        .tier = tier,
        .lift = pose->lift * side / GUDU_UNITS,
        .body_y = (-pose->lift - pose->breath + pose->nod / 2) * side / GUDU_UNITS,
        .face_y = (-pose->lift - pose->breath + pose->nod) * side / GUDU_UNITS,
        .tucked = pose->nod >= 6 && tier->hand_tucked[0] != NULL,
    };
}

/**
 * @brief Blend one trimmed sprite into the current LVGL refresh area.
 * @param[in] canvas Current draw context and actor coordinates.
 * @param[in] style Default image draw descriptor for this refresh.
 * @param[in] sprite Flash image and offset relative to its attachment point.
 * @param[in] anchor Attachment point in actor-local pixels.
 * @param[in] dx Horizontal motion offset in pixels.
 * @param[in] dy Vertical motion offset in pixels.
 */
static void draw_sprite(const canvas_t *canvas, const lv_draw_img_dsc_t *style,
                        const gudu_sprite_t *sprite, gudu_point_t anchor, int dx, int dy)
{
    if (sprite == NULL) return;
    int x = canvas->area.x1 + anchor.x + sprite->x + dx;
    int y = canvas->area.y1 + anchor.y + sprite->y + dy;
    lv_area_t area = {x, y, x + sprite->image.header.w - 1, y + sprite->image.header.h - 1};
    lv_area_t clipped;
    if (_lv_area_intersect(&clipped, canvas->draw->clip_area, &area)) {
        lv_draw_img(canvas->draw, style, &area, &sprite->image);
    }
}

/**
 * @brief Draw the fixed shadow and separately posed character layers.
 * @param[in] canvas Current draw context and actor coordinates.
 * @param[in] art Offline-sampled artwork for this actor size.
 * @param[in] pose Caller-owned logical pose.
 */
static void draw_art(const canvas_t *canvas, const gudu_art_t *art, const gudu_pose_t *pose)
{
    sprite_pose_t frame = resolve_sprite_pose(art, pose, canvas->side);
    const gudu_art_tier_t *tier = frame.tier;
    lv_draw_img_dsc_t image;
    lv_draw_img_dsc_init(&image);
    bool happy = pose->face == GUDU_HAPPY && tier->mouth_happy != NULL;
    bool concerned = pose->face == GUDU_CONCERNED && tier->mouth_concern != NULL;

    if (art != &gudu_art_47) {
        lv_draw_rect_dsc_t shadow;
        lv_draw_rect_dsc_init(&shadow);
        shadow.bg_color = lv_color_hex(0xBEDCE7);
        shadow.radius = LV_RADIUS_CIRCLE;
        lv_area_t area = art->shadow;
        area.x1 += frame.lift / 4;
        area.x2 -= frame.lift / 4;
        lv_area_move(&area, canvas->area.x1, canvas->area.y1);
        lv_draw_rect(canvas->draw, &shadow, &area);
    }

    int raise = happy ? 6 * canvas->side / GUDU_UNITS : 0;
    for (int i = 0; i < 2; ++i) {
        draw_sprite(canvas, &image, tier->foot[i], tier->foot_at[i], 0, -frame.lift);
        if (!frame.tucked)
            draw_sprite(canvas, &image, tier->hand[i], tier->hand_at[i], 0, frame.body_y - raise);
    }
    draw_sprite(canvas, &image, tier->body, art->ground, 0, frame.body_y);

    for (int i = 0; i < 2; ++i) {
        bool closed = pose->blink || pose->face == GUDU_NOD || (i == 1 && pose->face == GUDU_WINK);
        int tilt = i == 1 && pose->face == GUDU_TILT ? (3 * canvas->side + 72) / GUDU_UNITS : 0;
        const gudu_sprite_t *eye = happy ? tier->eye_happy[i] :
                                   closed ? tier->eye_closed[i] : tier->eye_open[i];
        draw_sprite(canvas, &image, eye, tier->eye_at[i], 0, frame.face_y + tilt + (closed && !happy));
        draw_sprite(canvas, &image, tier->cheek, tier->cheek_at[i], 0, frame.face_y + tilt);
        if (concerned) draw_sprite(canvas, &image, tier->brow[i], tier->brow_at[i], 0, frame.face_y);
    }
    const gudu_sprite_t *mouth = happy ? tier->mouth_happy : concerned ? tier->mouth_concern : tier->mouth_smile;
    draw_sprite(canvas, &image, mouth, tier->mouth_at, 0, frame.face_y);

    if (frame.tucked) {
        for (int i = 0; i < 2; ++i) {
            int inward = (i == 0 ? 18 : -18) * canvas->side / GUDU_UNITS;
            int dy = LV_MIN(frame.body_y + 7 * canvas->side / GUDU_UNITS,
                            tier->foot_at[i].y - tier->hand_at[i].y - 11 * canvas->side / GUDU_UNITS);
            draw_sprite(canvas, &image, tier->hand_tucked[i], tier->hand_at[i], inward, dy);
        }
    }
}
#endif

/**
 * @brief Draw the actor with built-in artwork or the geometric fallback.
 * @param[in] event LVGL draw event with the caller-owned pose as user data.
 */
static void draw_actor(lv_event_t *event)
{
#if CONFIG_GUDU_SPRITES
    canvas_t canvas = { .draw = lv_event_get_draw_ctx(event) };
    lv_obj_get_coords(lv_event_get_target(event), &canvas.area);
    canvas.side = lv_area_get_width(&canvas.area);
    const gudu_art_t *art = art_for_size(canvas.side);
    if (art != NULL) {
        draw_art(&canvas, art, lv_event_get_user_data(event));
        return;
    }
#endif
    draw_geometry(event);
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
#if CONFIG_GUDU_SPRITES
    int side = lv_obj_get_width(actor);
    const gudu_art_t *art = art_for_size(side);
    if (art != NULL) {
        sprite_pose_t before = resolve_sprite_pose(art, previous, side);
        sprite_pose_t after = resolve_sprite_pose(art, &pose, side);
        changed = before.tier != after.tier || before.lift != after.lift ||
                  before.body_y != after.body_y || before.face_y != after.face_y ||
                  before.tucked != after.tucked || previous->face != pose.face ||
                  (blink_visible && previous->blink != pose.blink);
    }
#endif
    *previous = pose;
    if (changed) lv_obj_invalidate(actor);
    return changed;
}
