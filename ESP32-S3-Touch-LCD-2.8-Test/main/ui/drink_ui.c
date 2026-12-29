/** @file
 * @brief Chinese LVGL drink interface, diagnostics, and App queue adapter.
 */
#include <stdio.h>
#include <string.h>

#include "esp_heap_caps.h"

#include "LVGL_Driver.h"
#include "LVGL_Probe.h"

#include "confirm_guard.h"
#include "diag_comm.h"
#include "drink_power_board.h"
#include "drink_ui.h"
#include "drink_ui_flow.h"
#include "gudu.h"

#ifdef CONFIG_GUDU_WIFI_LAN
#include "drink_lan_app.h"
#include "drink_wifi.h"
#endif

LV_FONT_DECLARE(drink_font_zh);
LV_FONT_DECLARE(drink_font_clock);

#define COLOR_BG 0xEAF7FB
#define COLOR_INK 0x123752
#define COLOR_PRIMARY 0x146285
#define COLOR_BUTTON 0xD4EAF2
#define COLOR_LOW_VOLTAGE 0x88430C
#define COLOR_CRITICAL_VOLTAGE 0x952C2C
#define COLOR_POWER_UNKNOWN 0x7A9AAB

#define STRESS_SWITCHES 100
#define STRESS_STEP_MS 100
#define MOTION_INTERVAL_CAPACITY 48
#define MOTION_PERIOD_MS 40
#define CONTROLS_REPEAT_US 400000
#define CONTROLS_REPEAT_RADIUS_PX 24
#define SETTINGS_BACK_SETTLE_US 120000

static const char *diag_voltage_map[] = {"ADC", "4.0V", "3.2V", "3.0V", "2.8V", ""};
static const uint16_t diag_voltages[] = {0, 4000, 3200, 3000, 2800};
_Static_assert(sizeof(diag_voltage_map) / sizeof(diag_voltage_map[0]) ==
               sizeof(diag_voltages) / sizeof(diag_voltages[0]) + 1, "Voltage selector map size");

typedef enum {
    UI_OPEN_SETTINGS,
    UI_BACK_CONTROLS,
    UI_OPEN_DIAGNOSTIC,
    UI_BACK_SETTINGS,
    UI_CONFIRM,
    UI_SNOOZE,
    UI_SAVE,
    UI_MINUS,
    UI_PLUS,
    UI_STYLE_GENTLE,
    UI_STYLE_PLAYFUL,
    UI_STYLE_BRIEF,
    UI_VOLUME_NEXT,
    UI_PING,
    UI_BURST,
    UI_SHORT_MODE,
    UI_STRESS,
    UI_SHOW_CLOCK,
    UI_CLOCK_ACTION,
    UI_CLOCK_BACK,
#ifdef CONFIG_GUDU_WIFI_LAN
    UI_OPEN_WIFI,
    UI_WIFI_ACTION,
#endif
    UI_OPEN_INTAKE,
    UI_INTAKE_BACK,
    UI_INTAKE_SAVE,
    UI_GOAL_MINUS,
    UI_GOAL_PLUS,
    UI_AMOUNT_MINUS,
    UI_AMOUNT_PLUS,
    UI_GOAL_PRESET,
    UI_AMOUNT_PRESET = UI_GOAL_PRESET + 4,
    UI_OPEN_HISTORY = UI_AMOUNT_PRESET + 4,
    UI_HISTORY_BACK,
    UI_HISTORY_OLDER,
    UI_HISTORY_NEWER,
    UI_HISTORY_PREVIOUS,
    UI_HISTORY_NEXT,
    UI_HISTORY_REFRESH,
    UI_HISTORY_ROW,
    UI_HISTORY_EDIT_BACK = UI_HISTORY_ROW + DIAG_HISTORY_ROWS,
    UI_HISTORY_SAVE,
    UI_HISTORY_MINUS,
    UI_HISTORY_PLUS,
    UI_HISTORY_PRESET,
    UI_MINUTES = 100,
} ui_control_t;

typedef struct {
    lv_obj_t *root;
    lv_obj_t *actor;
    gudu_pose_t pose;
    lv_obj_t *time;
    lv_obj_t *calendar;
    lv_obj_t *message;
    lv_obj_t *status;
    lv_obj_t *mode;
    lv_obj_t *power;
} screen_t;

typedef enum {
    MOTION_NONE,
    MOTION_FILL,
    MOTION_JUMP,
    MOTION_SMALL_JUMP,
    MOTION_NOD,
} motion_stage_t;

static const char *TAG = "M2.5-ui";
static const char *PERF_TAG = "M2.6-perf";
static screen_t screens[DRINK_UI_PAGE_COUNT];
static drink_ui_flow_t flow;
static drink_ui_page_t visible = DRINK_UI_HOME;
static diag_snapshot_t latest;
static confirm_guard_t confirmation_guard;
static drink_settings_t draft;
static uint32_t sequence;
static uint32_t save_sequence;
static uint32_t mode_sequence;
static uint32_t shutdown_pending;
static bool save_pending;
static bool mode_pending;
static lv_obj_t *style_button[DRINK_STYLE_COUNT];
static lv_obj_t *volume_label;
static lv_obj_t *interval_label;
static lv_obj_t *today_count;
static lv_obj_t *today_amount;
static lv_obj_t *today_goal;
static lv_obj_t *today_bar;
static lv_obj_t *history_entry;
static drink_intake_settings_t intake_draft;
static uint32_t intake_pending;
static lv_obj_t *intake_back;
static lv_obj_t *intake_save;
static lv_obj_t *intake_value[2];
static lv_obj_t *intake_preset[2][4];
static const uint16_t intake_presets[2][4] = {
    {2000, 3000, 4000, 0},
    {100, 150, 250, 0},
};
static struct {
    diag_history_page_t page;
    diag_history_request_t draft;
    const char *list_hint;
    const char *edit_hint;
    uint32_t pending;
    bool saving;
    bool saved;
    bool stale;
    uint8_t hour;
    uint8_t minute;
} history_ui;
static struct {
    lv_obj_t *date;
    lv_obj_t *count;
    lv_obj_t *amount;
    lv_obj_t *coverage;
    lv_obj_t *pending;
    lv_obj_t *older;
    lv_obj_t *newer;
    lv_obj_t *rows[DIAG_HISTORY_ROWS];
    lv_obj_t *previous;
    lv_obj_t *next;
    lv_obj_t *page_button;
    lv_obj_t *range;
    lv_obj_t *edit_date;
    lv_obj_t *edit_value;
    lv_obj_t *edit_back;
    lv_obj_t *save;
    lv_obj_t *minus;
    lv_obj_t *plus;
    lv_obj_t *presets[4];
} history_view;
static lv_obj_t *diag_events_label;
static lv_obj_t *diag_timing;
static lv_obj_t *diag_stack;
static lv_obj_t *diag_short_label;
static lv_obj_t *diag_brightness_label;
static lv_obj_t *diag_voltage_buttons;
static lv_obj_t *snooze_label;
static lv_obj_t *clock_hint;
static lv_obj_t *clock_action;
static lv_obj_t *clock_back;
static uint32_t clock_pending;
static uint32_t clock_request;
static bool clock_confirm_pending;
#ifdef CONFIG_GUDU_WIFI_LAN
static lv_obj_t *wifi_action;
#endif
static char short_snooze_text[32];
static unsigned diagnostic_brightness = 70;
static int64_t touch_input_us;
static drink_ui_page_t touch_destination;
static struct {
    int64_t edge_us;
    lv_obj_t *target;
    lv_point_t origin;
} touch_down;
static struct {
    lv_point_t origin;
    int64_t until_us;
    int64_t confirm_after_us;
    bool awaiting_release;
} controls_repeat;
static int64_t confirm_touch_us;
static uint32_t confirm_touch_sequence;
static bool confirm_committed;
static struct {
    unsigned issued;
    unsigned drawn;
    int64_t next_ms;
    bool active;
} stress;
static struct {
    int64_t last_us;
    unsigned last_stage;
    unsigned frames;
    unsigned chunks;
    unsigned pixels;
    unsigned count;
    unsigned intervals_us[MOTION_INTERVAL_CAPACITY];
} motion_trace;

/**
 * @brief Report the current memory counters and stack watermarks.
 * @param[in] periodic True to write the resource sample to the serial log.
 */
static void report_memory(bool periodic);

/**
 * @brief Prepare one settings subpage, freeing its hidden siblings' LVGL objects.
 * @param[in] page Settings subpage to display.
 */
static void prepare_settings_subpage(drink_ui_page_t page);

/**
 * @brief Handle a history navigation or edit after a complete tap.
 * @param[in] control Identifier of the tapped control.
 * @param[in] now_us Monotonic input time in microseconds.
 */
static void click_history(uintptr_t control, int64_t now_us);

/**
 * @brief Associate a recognized navigation or operation with the input sample.
 * @param[in] destination The screen that should first display the result.
 */
static void expect_touch_page(drink_ui_page_t destination)
{
    touch_input_us = lvgl_probe_touch_edge();
    touch_destination = destination;
}

static const char *const page_name[DRINK_UI_PAGE_COUNT] = {
    [DRINK_UI_HOME] = "Home",
    [DRINK_UI_CONTROLS] = "Controls",
    [DRINK_UI_SETTINGS] = "Settings",
    [DRINK_UI_CLOCK] = "Clock",
    [DRINK_UI_DIAGNOSTIC] = "Diagnostics",
    [DRINK_UI_INTAKE] = "Intake",
    [DRINK_UI_REMINDER] = "Reminder",
    [DRINK_UI_CONFIRMED] = "Confirmed",
    [DRINK_UI_SNOOZED] = "Snoozed",
    [DRINK_UI_HISTORY] = "History",
    [DRINK_UI_HISTORY_EDIT] = "Correct amount",
    [DRINK_UI_WIFI] = "Wi-Fi",
};

static const char *const reminder_text[DRINK_STYLE_COUNT][4] = {
    [DRINK_STYLE_GENTLE] = {"歇一歇，喝口水吧", "忙完这段，喝两口吧", "放松肩膀，喝点水吧", "停一停，喝口水好吗"},
    [DRINK_STYLE_PLAYFUL] = {"叮！水杯来报到", "水杯在向你招手", "咕嘟两口，补个水？", "举杯，和我碰一个"},
    [DRINK_STYLE_BRIEF] = {"该喝水了", "请喝水，稍作休息", "喝水后请确认", "饮水提醒待确认"},
};
static const char daily_snooze_text[] = "5 分钟后提醒";
static const char *const snooze_text[] = {"好，五分钟后见", "我去眯五分钟", daily_snooze_text};
static const char *const confirm_text[] = {"嗯，记好啦", "咕嘟，干杯！", "已记录"};
static const char *const record_text[] = {
    [DIAG_RECORD_IDLE] = "",
    [DIAG_RECORD_WAITING] = "正在保存",
    [DIAG_RECORD_RECOVERING] = "记录待恢复",
    [DIAG_RECORD_FAILED] = "保存失败，请重试",
    [DIAG_RECORD_FULL] = "饮水记录已满",
    [DIAG_RECORD_EXPIRED] = "日期超出记录范围",
    [DIAG_RECORD_UNAVAILABLE] = "存储不可用",
};
static const char *const save_text[] = {
    [DRINK_SETTINGS_SAVED] = "已保存",
    [DRINK_SETTINGS_UNCHANGED] = "设置未变更",
    [DRINK_SETTINGS_INVALID] = "设置值无效",
    [DRINK_SETTINGS_WRITE_UNAVAILABLE] = "存储不可用",
    [DRINK_SETTINGS_WRITE_FAILED] = "保存失败，请重试",
    [DRINK_SETTINGS_TEST_MODE] = "测试中不可保存",
};
static const char *const intake_save_text[] = {
    [DRINK_INTAKE_INVALID] = "设置值无效",
    [DRINK_INTAKE_WRITE_UNAVAILABLE] = "存储不可用",
    [DRINK_INTAKE_WRITE_FAILED] = "保存失败，请重试",
    [DRINK_INTAKE_TEST_MODE] = "测试中不可保存",
};

/**
 * @brief Set a label to a constant string if its text changed.
 * @param[in] label Label to update.
 * @param[in] text String with static lifetime.
 */
static void set_static_text(lv_obj_t *label, const char *text)
{
    if (lv_label_get_text(label) != text) lv_label_set_text_static(label, text);
}

/**
 * @brief Update a label from a temporary string only when its content changes.
 * @param[in] view Target label.
 * @param[in] text Temporary string to copy.
 */
static void set_changed_text(lv_obj_t *view, const char *text)
{
    if (strcmp(lv_label_get_text(view), text) != 0) lv_label_set_text(view, text);
}

/**
 * @brief Show the interval, volume, style and its preview from the unsaved draft.
 */
static void show_draft(void)
{
    static const char *const volume_text[DRINK_VOLUME_COUNT] = {
        [DRINK_VOLUME_MEDIUM] = "音量  中",
        [DRINK_VOLUME_LOW] = "音量  低",
        [DRINK_VOLUME_HIGH] = "音量  高",
        [DRINK_VOLUME_MUTED] = "音量  静音",
    };
    screen_t *settings = &screens[DRINK_UI_SETTINGS];
    lv_label_set_text_fmt(interval_label, "%u 分钟", (unsigned)draft.interval_minutes);
    set_static_text(volume_label, volume_text[draft.volume]);
    for (unsigned i = 0; i < DRINK_STYLE_COUNT; ++i) {
        if ((drink_style_t)i == draft.style) lv_obj_add_state(style_button[i], LV_STATE_CHECKED);
        else lv_obj_clear_state(style_button[i], LV_STATE_CHECKED);
    }
    set_static_text(settings->message, reminder_text[draft.style][0]);
    static const gudu_face_t preview_faces[] = {GUDU_SMILE, GUDU_WINK, GUDU_TILT};
    gudu_update(settings->actor, &settings->pose, (gudu_pose_t){ .fullness = 84, .face = preview_faces[draft.style] });
}

/**
 * @brief Start a settings session with the last acknowledged values.
 * @param[in] now_ms Current monotonic milliseconds.
 */
static void enter_settings(int64_t now_ms)
{
    draft = latest.settings;
    show_draft();
    set_static_text(screens[DRINK_UI_SETTINGS].status, latest.short_mode ? save_text[DRINK_SETTINGS_TEST_MODE] : "");
    drink_ui_open(&flow, DRINK_UI_SETTINGS, now_ms);
}

/**
 * @brief Display the pending goal and serving and highlight any matching shortcut.
 */
static void show_intake_draft(void)
{
    uint16_t values[] = {intake_draft.goal_ml, intake_draft.amount_ml};
    for (unsigned row = 0; row < 2; ++row) {
        if (values[row]) lv_label_set_text_fmt(intake_value[row], "%u mL", (unsigned)values[row]);
        else set_static_text(intake_value[row], "关闭");
        for (unsigned i = 0; i < 4; ++i) {
            if (intake_presets[row][i] == values[row]) lv_obj_add_state(intake_preset[row][i], LV_STATE_CHECKED);
            else lv_obj_clear_state(intake_preset[row][i], LV_STATE_CHECKED);
        }
    }
    bool dirty = intake_draft.goal_ml != latest.intake.goal_ml || intake_draft.amount_ml != latest.intake.amount_ml;
    set_static_text(lv_obj_get_child(intake_back, 0), dirty ? "取消" : "返回");
}

/**
 * @brief Block navigation and repeat saves while App is acknowledging a draft.
 * @param[in] pending True when a save has been queued.
 */
static void intake_wait(bool pending)
{
    if (pending) {
        lv_obj_add_state(intake_back, LV_STATE_DISABLED);
        lv_obj_add_state(intake_save, LV_STATE_DISABLED);
    } else {
        lv_obj_clear_state(intake_back, LV_STATE_DISABLED);
        lv_obj_clear_state(intake_save, LV_STATE_DISABLED);
    }
}

/**
 * @brief Start an intake edit from the last acknowledged App settings.
 * @param[in] now_ms Current monotonic milliseconds.
 */
static void enter_intake(int64_t now_ms)
{
    intake_draft = latest.intake;
    show_intake_draft();
    set_static_text(lv_obj_get_child(intake_save, 0), "保存");
    const char *status = "";
    if (latest.intake_load_result == DRINK_INTAKE_READ_FAILED ||
        latest.intake_load_result == DRINK_INTAKE_NEWER_VERSION) {
        status = "存储不可用";
    } else if (latest.intake_load_result == DRINK_INTAKE_INVALID_RECORD) {
        status = "设置值无效";
    }
    set_static_text(screens[DRINK_UI_INTAKE].status, status);
    drink_ui_open(&flow, DRINK_UI_INTAKE, now_ms);
}

/**
 * @brief Apply an intake tap to the draft or submit it for asynchronous saving.
 * @param[in] control Intake editor button identifier.
 * @param[in] now_us Current monotonic microseconds for request tracking.
 */
static void click_intake(uintptr_t control, int64_t now_us)
{
    if (intake_pending || latest.short_mode) return;
    lv_obj_t *status = screens[DRINK_UI_INTAKE].status;
    if (control == UI_INTAKE_BACK) {
        expect_touch_page(DRINK_UI_SETTINGS);
        drink_ui_open(&flow, DRINK_UI_SETTINGS, now_us / 1000);
        return;
    }
    if (control == UI_INTAKE_SAVE) {
        if (++sequence == 0) ++sequence;
        diag_event_t request = {
            .kind = DIAG_EVENT_SAVE_INTAKE,
            .sequence = sequence,
            .sent_us = now_us,
            .intake = intake_draft,
        };
        if (xQueueSend(diag_events, &request, 0) != pdTRUE) {
            set_static_text(status, "操作繁忙，请重试");
            return;
        }
        intake_pending = sequence;
        intake_wait(true);
        set_static_text(lv_obj_get_child(intake_save, 0), "保存中");
        set_static_text(status, "");
        return;
    }

    switch (control) {
    case UI_GOAL_MINUS:
        if (intake_draft.goal_ml) intake_draft.goal_ml -= DRINK_GOAL_STEP_ML;
        break;
    case UI_GOAL_PLUS:
        if (intake_draft.goal_ml < DRINK_GOAL_MAX_ML) intake_draft.goal_ml += DRINK_GOAL_STEP_ML;
        break;
    case UI_AMOUNT_MINUS:
        if (intake_draft.amount_ml) intake_draft.amount_ml -= DRINK_AMOUNT_STEP_ML;
        break;
    case UI_AMOUNT_PLUS:
        if (intake_draft.amount_ml < DRINK_AMOUNT_MAX_ML) intake_draft.amount_ml += DRINK_AMOUNT_STEP_ML;
        break;
    default:
        if (control >= UI_GOAL_PRESET && control < UI_AMOUNT_PRESET) {
            intake_draft.goal_ml = intake_presets[0][control - UI_GOAL_PRESET];
        } else if (control >= UI_AMOUNT_PRESET && control < UI_AMOUNT_PRESET + 4) {
            intake_draft.amount_ml = intake_presets[1][control - UI_AMOUNT_PRESET];
        }
        break;
    }
    show_intake_draft();
    set_static_text(lv_obj_get_child(intake_save, 0), "保存");
    set_static_text(status, "");
}

/**
 * @brief Send pings to test FIFO behavior and report any rejected enqueue.
 * @param[in] burst True to enqueue nine messages without yielding to App.
 */
static void send_pings(bool burst)
{
    unsigned accepted = 0;
    unsigned count = burst ? 9 : 1;
    if (burst) vTaskSuspendAll();
    for (unsigned i = 0; i < count; ++i) {
        diag_event_t message = { .kind = DIAG_EVENT_PING, .sequence = ++sequence, .sent_us = esp_timer_get_time() };
        if (xQueueSend(diag_events, &message, 0) == pdPASS) ++accepted;
    }
    if (burst) xTaskResumeAll();
    lv_label_set_text_fmt(screens[DRINK_UI_DIAGNOSTIC].status, "Queued %u  Full %u", accepted, count - accepted);
    ESP_LOGI(TAG, "diag queued=%u full=%u", accepted, count - accepted);
}

/**
 * @brief Queue an App operation and wait for its acknowledgement where applicable.
 * @param[in] kind Event kind to send.
 * @param[in] now_us Monotonic time in microseconds.
 */
static void send_operation(diag_event_kind_t kind, int64_t now_us)
{
    lv_obj_t *status = screens[flow.page].status;
    if (kind == DIAG_EVENT_CONFIRM && !confirm_guard_can_send(&confirmation_guard, now_us)) {
        ESP_LOGI(TAG, "confirm blocked: pending or cooldown");
        return;
    }
    if (!latest.short_mode && latest.record_status == DIAG_RECORD_RECOVERING &&
        (kind == DIAG_EVENT_CONFIRM || kind == DIAG_EVENT_SNOOZE)) {
        set_static_text(status, record_text[DIAG_RECORD_RECOVERING]);
        return;
    }
    if (kind == DIAG_EVENT_SAVE_SETTINGS && latest.short_mode) {
        set_static_text(status, save_text[DRINK_SETTINGS_TEST_MODE]);
        return;
    }

    diag_event_t message = {
        .kind = kind,
        .sequence = ++sequence,
        .round = latest.drink.round,
        .settings = draft,
        .short_mode = kind == DIAG_EVENT_SHORT_MODE ? !latest.short_mode : latest.short_mode,
        .sent_us = now_us,
    };
    if (xQueueSend(diag_events, &message, 0) != pdPASS) {
        set_static_text(status, flow.page == DRINK_UI_DIAGNOSTIC ? "Queue full - retry" : "操作繁忙，请重试");
        return;
    }
    switch (kind) {
    case DIAG_EVENT_CONFIRM:
        confirm_guard_sent(&confirmation_guard, message.sequence, now_us);
        if (latest.short_mode) {
            expect_touch_page(DRINK_UI_CONFIRMED);
        } else {
            confirm_touch_us = lvgl_probe_touch_edge();
            confirm_touch_sequence = message.sequence;
            set_static_text(status, record_text[DIAG_RECORD_WAITING]);
            lvgl_probe_mark((lvgl_probe_mark_t){
                .input_us = confirm_touch_us, .page_us = now_us, .page = (unsigned)visible,
                .confirm = LVGL_CONFIRM_WAITING, .sequence = message.sequence,
            });
            lv_timer_ready(lv_disp_get_default()->refr_timer);
        }
        break;
    case DIAG_EVENT_SNOOZE:
        expect_touch_page(DRINK_UI_SNOOZED);
        break;
    case DIAG_EVENT_SAVE_SETTINGS:
        save_pending = true;
        save_sequence = message.sequence;
        set_static_text(status, "正在保存");
        break;
    case DIAG_EVENT_SHORT_MODE:
        mode_pending = true;
        mode_sequence = message.sequence;
        set_static_text(status, "Switching interval...");
        break;
    default:
        break;
    }
}

/**
 * @brief Queue a clock action tagged with the window the UI is showing.
 * @param[in] kind Local clock action.
 * @param[in] now_us Monotonic time in microseconds.
 * @return True if the App queue accepted the command.
 */
static bool send_clock(diag_event_kind_t kind, int64_t now_us)
{
    uint32_t request = clock_request;
#ifdef CONFIG_GUDU_WIFI_LAN
    if (kind != DIAG_EVENT_CLOCK_OPEN && latest.clock_from_lan)
        request = latest.clock_sync.request;
#endif
    diag_event_t message = {
        .kind = kind,
        .sequence = ++sequence,
        .clock_request = request,
        .short_mode = latest.short_mode,
        .sent_us = now_us,
    };
    lv_obj_t *status = screens[DRINK_UI_CLOCK].status;
    if (xQueueSend(diag_events, &message, 0) != pdPASS) {
        set_static_text(status, "操作繁忙，请重试");
        return false;
    }
    set_static_text(status, "");
    clock_pending = message.sequence;
    clock_confirm_pending = kind == DIAG_EVENT_CLOCK_CONFIRM;
    if (kind == DIAG_EVENT_CLOCK_OPEN) clock_request = message.sequence;
    return true;
}

/**
 * @brief Identify controls that require a stationary touch throughout a tap.
 * @param[in] control Button identifier.
 * @return True for confirmation, settings return and save, or a history action.
 */
static bool requires_stationary_touch(uintptr_t control)
{
#ifdef CONFIG_GUDU_WIFI_LAN
    if (control == UI_OPEN_WIFI || control == UI_WIFI_ACTION) return true;
#endif
    return control == UI_CONFIRM || control == UI_BACK_CONTROLS || control == UI_SAVE ||
           (control >= UI_OPEN_HISTORY && control < UI_MINUTES);
}

#ifdef CONFIG_GUDU_WIFI_LAN
/**
 * @brief Check whether the temporary access point is accepting or testing settings.
 * @param[in] state Wi-Fi worker state.
 * @return True if the setup flow may be cancelled.
 */
static bool wifi_setup_active(drink_wifi_state_t state)
{
    return state == DRINK_WIFI_SETUP || state == DRINK_WIFI_TESTING;
}
#endif

/**
 * @brief Check that the pointer started on the control and stayed within tap limits.
 * @param[in] event LVGL pressing or short-click event on the control.
 * @return True if the sampled touch is still a valid tap.
 */
static bool is_stationary_touch(lv_event_t *event)
{
    lv_obj_t *target = lv_event_get_current_target(event);
    lv_indev_t *pointer = lv_indev_get_act();
    if (!pointer || touch_down.target != target) return false;

    lv_point_t point;
    lv_indev_get_point(pointer, &point);
    int limit = pointer->driver->scroll_limit;
    return lv_obj_hit_test(target, &point) &&
           LV_ABS(point.x - touch_down.origin.x) < limit &&
           LV_ABS(point.y - touch_down.origin.y) < limit;
}

/**
 * @brief Handle an independent short tap on a visible control.
 * @param[in] event LVGL short-click event with the control identifier as user data.
 */
static void click_control(lv_event_t *event)
{
    if (flow.page != visible || latest.drink.round == 0 || mode_pending || stress.active) return;
    if (save_pending && flow.page == DRINK_UI_SETTINGS) return;
    int64_t now_us = esp_timer_get_time();
    int64_t now_ms = now_us / 1000;
    flow.activity_ms = now_ms;
    uintptr_t control = (uintptr_t)lv_event_get_user_data(event);
    if (requires_stationary_touch(control) && !is_stationary_touch(event)) return;
    if (control >= UI_OPEN_HISTORY && control < UI_MINUTES) {
        lv_obj_t *target = lv_event_get_current_target(event);
        lv_indev_t *pointer = lv_indev_get_act();
        lv_point_t point;
        lv_area_t area;
        if (!pointer) return;
        lv_indev_get_point(pointer, &point);
        lv_obj_get_coords(target, &area);
        if (point.x >= area.x1 && point.x <= area.x2 && point.y >= area.y1 && point.y <= area.y2) {
            click_history(control, now_us);
        }
        return;
    }
    if (flow.page == DRINK_UI_INTAKE) {
        click_intake(control, now_us);
        return;
    }
    switch (control) {
    case UI_OPEN_SETTINGS:
        expect_touch_page(DRINK_UI_SETTINGS);
        enter_settings(now_ms);
        return;
    case UI_BACK_CONTROLS:
        controls_repeat.origin = touch_down.origin;
        controls_repeat.until_us = now_us + CONTROLS_REPEAT_US;
        controls_repeat.confirm_after_us = now_us + SETTINGS_BACK_SETTLE_US;
        expect_touch_page(DRINK_UI_CONTROLS);
        drink_ui_open(&flow, DRINK_UI_CONTROLS, now_ms);
        return;
    case UI_OPEN_DIAGNOSTIC:
        prepare_settings_subpage(DRINK_UI_DIAGNOSTIC);
        expect_touch_page(DRINK_UI_DIAGNOSTIC);
        drink_ui_open(&flow, DRINK_UI_DIAGNOSTIC, now_ms);
        return;
    case UI_BACK_SETTINGS:
        expect_touch_page(DRINK_UI_SETTINGS);
        drink_ui_open(&flow, DRINK_UI_SETTINGS, now_ms);
        return;
#ifdef CONFIG_GUDU_WIFI_LAN
    case UI_OPEN_WIFI:
        expect_touch_page(DRINK_UI_WIFI);
        drink_ui_open(&flow, DRINK_UI_WIFI, now_ms);
        return;
    case UI_WIFI_ACTION: {
        drink_wifi_status_t status;
        drink_wifi_status(&status);
        bool accepted = wifi_setup_active(status.state) ? drink_wifi_cancel_setup() : drink_wifi_request_setup();
        set_static_text(screens[DRINK_UI_WIFI].status, accepted ? "" : "请重试");
        return;
    }
#endif
    case UI_OPEN_INTAKE:
        if (latest.short_mode) {
            set_static_text(screens[DRINK_UI_SETTINGS].status, intake_save_text[DRINK_INTAKE_TEST_MODE]);
            return;
        }
        prepare_settings_subpage(DRINK_UI_INTAKE);
        expect_touch_page(DRINK_UI_INTAKE);
        enter_intake(now_ms);
        return;
    case UI_SHOW_CLOCK:
        if (latest.short_mode) {
            set_static_text(screens[DRINK_UI_SETTINGS].status, "测试中不可校时");
            return;
        }
        prepare_settings_subpage(DRINK_UI_CLOCK);
        set_static_text(screens[DRINK_UI_CLOCK].status, "");
        expect_touch_page(DRINK_UI_CLOCK);
        drink_ui_open(&flow, DRINK_UI_CLOCK, now_ms);
        return;
    case UI_CLOCK_ACTION:
        if (clock_pending != 0) return;
        if (latest.clock_sync.phase == DRINK_CLOCK_CANDIDATE && now_ms < latest.clock_sync.deadline_ms) {
            send_clock(DIAG_EVENT_CLOCK_CONFIRM, now_us);
        } else if (!drink_clock_active(&latest.clock_sync)) {
            send_clock(DIAG_EVENT_CLOCK_OPEN, now_us);
        }
        return;
    case UI_CLOCK_BACK:
        if (clock_confirm_pending) return;
        if ((clock_pending != 0 || drink_clock_active(&latest.clock_sync)) &&
            !send_clock(DIAG_EVENT_CLOCK_CANCEL, now_us)) return;
        expect_touch_page(DRINK_UI_SETTINGS);
        drink_ui_open(&flow, DRINK_UI_SETTINGS, now_ms);
        return;
    case UI_CONFIRM:
        if (visible == DRINK_UI_CONTROLS && touch_down.edge_us < controls_repeat.confirm_after_us) return;
        send_operation(DIAG_EVENT_CONFIRM, now_us);
        return;
    case UI_SNOOZE:
        send_operation(DIAG_EVENT_SNOOZE, now_us);
        return;
    case UI_SAVE:
        send_operation(DIAG_EVENT_SAVE_SETTINGS, now_us);
        return;
    case UI_STRESS:
        if (latest.drink.phase != DRINK_FSM_COUNTING ||
            latest.drink.next_reminder_ms - now_ms < STRESS_SWITCHES * STRESS_STEP_MS + 2000) {
            set_static_text(screens[DRINK_UI_DIAGNOSTIC].status, "Need 12s before alert");
            return;
        }
        stress.issued = 0;
        stress.drawn = 0;
        stress.next_ms = now_ms + STRESS_STEP_MS;
        stress.active = true;
        set_static_text(screens[DRINK_UI_DIAGNOSTIC].status, "Running 100 switches");
        ESP_LOGI(PERF_TAG, "stress begin");
        report_memory(true);
        return;
    case UI_SHORT_MODE:
        send_operation(DIAG_EVENT_SHORT_MODE, now_us);
        return;
    case UI_PING:
    case UI_BURST:
        send_pings(control == UI_BURST);
        return;
    case UI_MINUS:
        if (draft.interval_minutes > DRINK_SETTINGS_MIN_MINUTES)
            draft.interval_minutes -= DRINK_SETTINGS_STEP_MINUTES;
        break;
    case UI_PLUS:
        if (draft.interval_minutes < DRINK_SETTINGS_MAX_MINUTES)
            draft.interval_minutes += DRINK_SETTINGS_STEP_MINUTES;
        break;
    case UI_STYLE_GENTLE:
    case UI_STYLE_PLAYFUL:
    case UI_STYLE_BRIEF:
        draft.style = (drink_style_t)(control - UI_STYLE_GENTLE);
        break;
    case UI_VOLUME_NEXT: {
        static const drink_volume_t next[DRINK_VOLUME_COUNT] = {
            [DRINK_VOLUME_MEDIUM] = DRINK_VOLUME_HIGH,
            [DRINK_VOLUME_HIGH] = DRINK_VOLUME_MUTED,
            [DRINK_VOLUME_MUTED] = DRINK_VOLUME_LOW,
            [DRINK_VOLUME_LOW] = DRINK_VOLUME_MEDIUM,
        };
        draft.volume = next[draft.volume];
        break;
    }
    default:
        draft.interval_minutes = (uint8_t)(control - UI_MINUTES);
        break;
    }
    show_draft();
    set_static_text(screens[DRINK_UI_SETTINGS].status, latest.short_mode ? save_text[DRINK_SETTINGS_TEST_MODE] : "");
}

/**
 * @brief Count a touch as activity and consume the press that opens the controls.
 * @param[in] event LVGL pressed event.
 */
static void press(lv_event_t *event)
{
    if (flow.page != visible) return;

    lv_indev_t *pointer = lv_indev_get_act();
    int64_t edge_us = lvgl_probe_touch_edge();
    if (touch_down.target == NULL || touch_down.edge_us != edge_us) {
        touch_down.edge_us = edge_us;
        touch_down.target = lv_event_get_current_target(event);
        lv_indev_get_point(pointer, &touch_down.origin);
    }

    int64_t now_ms = esp_timer_get_time() / 1000;
    flow.activity_ms = now_ms;
    if (flow.page == DRINK_UI_HOME && latest.drink.round != 0) {
        controls_repeat.origin = touch_down.origin;
        controls_repeat.awaiting_release = true;
        lv_indev_wait_release(pointer);
        expect_touch_page(DRINK_UI_CONTROLS);
        drink_ui_open(&flow, DRINK_UI_CONTROLS, now_ms);
    }
}

/**
 * @brief Start the repeat window when a consumed touch is lifted.
 * @param[in] event LVGL press-lost event emitted by the wait-for-release path.
 */
static void controls_repeat_release(lv_event_t *event)
{
    (void)event;
    if (!controls_repeat.awaiting_release) return;
    controls_repeat.awaiting_release = false;
    controls_repeat.until_us = esp_timer_get_time() + CONTROLS_REPEAT_US;
}

/**
 * @brief Consume a repeat press near the touch that opened the controls.
 * @param[in] event LVGL pressed event on the background, confirm button, or history tile.
 */
static void guard_controls_repeat(lv_event_t *event)
{
    if (flow.page != DRINK_UI_CONTROLS || visible != DRINK_UI_CONTROLS ||
        touch_down.target != lv_event_get_current_target(event) ||
        esp_timer_get_time() >= controls_repeat.until_us) return;

    int32_t dx = (int32_t)touch_down.origin.x - controls_repeat.origin.x;
    int32_t dy = (int32_t)touch_down.origin.y - controls_repeat.origin.y;
    if (dx * dx + dy * dy > CONTROLS_REPEAT_RADIUS_PX * CONTROLS_REPEAT_RADIUS_PX) return;

    controls_repeat.awaiting_release = true;
    lv_indev_wait_release(lv_indev_get_act());
}

/**
 * @brief Discard a held touch as soon as it moves outside tap limits.
 * @param[in] event LVGL pressing event on a guarded control.
 */
static void reject_touch_drag(lv_event_t *event)
{
    if (!is_stationary_touch(event)) lv_indev_wait_release(lv_indev_get_act());
}

/**
 * @brief Make a one-line label centered in a fixed horizontal region.
 * @param[in] parent Screen or control holding the label.
 * @param[in] text Static initial text.
 * @param[in] x Horizontal origin.
 * @param[in] y Vertical origin.
 * @param[in] width Region width in pixels.
 * @param[in] font Font to use, or null to inherit it from the screen.
 * @return The label.
 */
static lv_obj_t *label(lv_obj_t *parent, const char *text, int x, int y, int width, const lv_font_t *font)
{
    lv_obj_t *obj = lv_label_create(parent);
    lv_obj_set_pos(obj, x, y);
    lv_obj_set_width(obj, width);
    lv_obj_set_style_text_align(obj, LV_TEXT_ALIGN_CENTER, 0);
    if (font != NULL) lv_obj_set_style_text_font(obj, font, 0);
    lv_label_set_long_mode(obj, LV_LABEL_LONG_CLIP);
    lv_label_set_text_static(obj, text);
    return obj;
}

/**
 * @brief Share immutable button styles across screens to reduce the LVGL pool cost.
 * @param[in,out] obj Newly created button.
 * @param[in] primary True for the emphasized action.
 */
static void apply_button_style(lv_obj_t *obj, bool primary)
{
    static lv_style_t base;
    static lv_style_t accent;
    static lv_style_t pressed;
    static lv_style_t checked;
    static bool initialized;
    if (!initialized) {
        initialized = true;
        lv_style_init(&base);
        lv_style_set_radius(&base, 11);
        lv_style_set_bg_opa(&base, LV_OPA_COVER);
        lv_style_set_bg_color(&base, lv_color_hex(COLOR_BUTTON));
        lv_style_init(&accent);
        lv_style_set_bg_color(&accent, lv_color_hex(COLOR_PRIMARY));
        lv_style_set_text_color(&accent, lv_color_white());
        lv_style_init(&pressed);
        lv_style_set_bg_color(&pressed, lv_color_hex(0xA6D8E9));
        lv_style_set_text_color(&pressed, lv_color_hex(COLOR_INK));
        lv_style_init(&checked);
        lv_style_set_bg_color(&checked, lv_color_hex(0x98D2E4));
    }
    lv_obj_add_style(obj, &base, LV_PART_MAIN);
    if (primary) lv_obj_add_style(obj, &accent, LV_PART_MAIN);
    lv_obj_add_style(obj, &checked, LV_STATE_CHECKED);
    lv_obj_add_style(obj, &pressed, LV_STATE_PRESSED);
}

/**
 * @brief Build a touch button with an optional primary style.
 * @param[in] parent Screen holding the button.
 * @param[in] text Static caption.
 * @param[in] x Horizontal origin.
 * @param[in] y Vertical origin.
 * @param[in] width Width in pixels.
 * @param[in] height Height in pixels.
 * @param[in] control Callback identifier.
 * @param[in] primary True for the emphasized action.
 * @return The LVGL button.
 */
static lv_obj_t *button(lv_obj_t *parent, const char *text, int x, int y, int width, int height,
                        uintptr_t control, bool primary)
{
    lv_obj_t *obj = lv_btn_create(parent);
    lv_obj_remove_style_all(obj);
    lv_obj_set_pos(obj, x, y);
    lv_obj_set_size(obj, width, height);
    apply_button_style(obj, primary);
    lv_obj_add_event_cb(obj, press, LV_EVENT_PRESSED, NULL);
    if (requires_stationary_touch(control)) {
        lv_obj_add_event_cb(obj, reject_touch_drag, LV_EVENT_PRESSING, NULL);
    }
    lv_obj_add_event_cb(obj, click_control, LV_EVENT_SHORT_CLICKED, (void *)control);
    lv_obj_center(label(obj, text, 0, 0, width, NULL));
    return obj;
}

/**
 * @brief Start a non-scrollable page and set its context font.
 * @param[in] page Page to initialize.
 * @return The new or reused screen object.
 */
static lv_obj_t *make_screen(drink_ui_page_t page)
{
    lv_obj_t *root = page == DRINK_UI_HOME ? lv_scr_act() : lv_obj_create(NULL);
    screens[page].root = root;
    lv_obj_remove_style_all(root);
    lv_obj_clear_flag(root, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(root, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_bg_color(root, lv_color_hex(COLOR_BG), 0);
    lv_obj_set_style_bg_opa(root, LV_OPA_COVER, 0);
    lv_obj_set_style_text_color(root, lv_color_hex(COLOR_INK), 0);
    lv_obj_set_style_text_font(root, page == DRINK_UI_DIAGNOSTIC ? LV_FONT_DEFAULT : &drink_font_zh, 0);
    lv_obj_add_event_cb(root, press, LV_EVENT_PRESSED, NULL);
    return root;
}

/**
 * @brief Create the companionship and expanded control pages.
 */
static void create_home(void)
{
    screen_t *home = &screens[DRINK_UI_HOME];
    make_screen(DRINK_UI_HOME);
    label(home->root, "咕嘟", 0, 41, 240, NULL);
    home->message = label(home->root, "轻触展开", 0, 68, 240, NULL);
    lv_obj_set_style_text_color(home->message, lv_color_hex(COLOR_PRIMARY), 0);
    home->actor = gudu_create(home->root, 48, 98, 144, &home->pose);
    home->time = label(home->root, "--:--", 0, 252, 240, NULL);
    home->power = label(home->root, LV_SYMBOL_BATTERY_EMPTY, 204, 8, 28, LV_FONT_DEFAULT);
    lv_obj_set_style_text_color(home->power, lv_color_hex(COLOR_POWER_UNKNOWN), 0);
    lv_obj_add_event_cb(home->root, controls_repeat_release, LV_EVENT_PRESS_LOST, NULL);

    screen_t *controls = &screens[DRINK_UI_CONTROLS];
    make_screen(DRINK_UI_CONTROLS);
    controls->calendar = label(controls->root, "待校时", 8, 17, 152, NULL);
    controls->actor = gudu_create(controls->root, 64, 20, 112, &controls->pose);
    button(controls->root, "设置", 170, 11, 58, 42, UI_OPEN_SETTINGS, false);
    controls->power = label(controls->root, "电压未知", 165, 56, 75, NULL);
    controls->time = label(controls->root, "--:--", 0, 112, 240, &drink_font_clock);
    history_entry = button(controls->root, "近七日 >", 8, 153, 224, 103, UI_OPEN_HISTORY, false);
    lv_obj_t *caption = lv_obj_get_child(history_entry, 0);
    lv_obj_align(caption, LV_ALIGN_TOP_MID, 0, 0);
    lv_obj_set_style_text_color(caption, lv_color_hex(COLOR_PRIMARY), 0);
    today_count = label(history_entry, "", 0, 22, 224, NULL);
    today_amount = label(history_entry, "", 0, 42, 224, NULL);
    today_goal = label(history_entry, "", 0, 62, 224, NULL);
    today_bar = lv_bar_create(history_entry);
    lv_obj_remove_style_all(today_bar);
    lv_obj_set_pos(today_bar, 24, 92);
    lv_obj_set_size(today_bar, 176, 5);
    lv_obj_set_style_bg_opa(today_bar, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_bg_color(today_bar, lv_color_hex(0xB6D9E6), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(today_bar, LV_OPA_COVER, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(today_bar, lv_color_hex(COLOR_PRIMARY), LV_PART_INDICATOR);
    lv_obj_add_flag(today_bar, LV_OBJ_FLAG_HIDDEN);
    controls->status = label(history_entry, "", 0, 81, 224, NULL);
    lv_obj_t *confirm = button(controls->root, "已喝水", 16, 264, 208, 43, UI_CONFIRM, true);
    lv_obj_add_event_cb(controls->root, guard_controls_repeat, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(controls->root, controls_repeat_release, LV_EVENT_PRESS_LOST, NULL);
    lv_obj_add_event_cb(confirm, guard_controls_repeat, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(confirm, controls_repeat_release, LV_EVENT_PRESS_LOST, NULL);
    lv_obj_add_event_cb(history_entry, guard_controls_repeat, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(history_entry, controls_repeat_release, LV_EVENT_PRESS_LOST, NULL);
    home->mode = label(home->root, "", 0, 9, 240, NULL);
}

/** @brief Create the daily history view and its fixed-size touch targets. */
static void create_history(void)
{
    lv_obj_t *root = make_screen(DRINK_UI_HISTORY);
    button(root, "返回", 12, 8, 54, 40, UI_HISTORY_BACK, false);
    label(root, "七日饮水", 66, 16, 80, NULL);
    history_view.pending = label(root, "", 145, 16, 91, NULL);
    history_view.older = button(root, "<", 12, 51, 48, 41, UI_HISTORY_OLDER, false);
    history_view.newer = button(root, ">", 180, 51, 48, 41, UI_HISTORY_NEWER, false);
    history_view.date = label(root, "", 61, 59, 118, NULL);
    history_view.count = label(root, "", 8, 92, 224, NULL);
    history_view.amount = label(root, "", 8, 114, 224, NULL);
    history_view.coverage = label(root, "", 6, 136, 228, NULL);
    lv_obj_set_style_text_color(history_view.coverage, lv_color_hex(COLOR_PRIMARY), 0);
    for (unsigned i = 0; i < DIAG_HISTORY_ROWS; ++i) {
        history_view.rows[i] = button(root, "", 12, 163 + i * 38, 216, 34, UI_HISTORY_ROW + i, false);
    }
    history_view.previous = button(root, "上一页", 12, 280, 62, 34, UI_HISTORY_PREVIOUS, false);
    history_view.page_button = button(root, "刷新", 79, 280, 82, 34, UI_HISTORY_REFRESH, false);
    history_view.range = label(root, "", 79, 286, 82, NULL);
    history_view.next = button(root, "下一页", 166, 280, 62, 34, UI_HISTORY_NEXT, false);
}

/** @brief Create the single-record amount editor using the serving shortcuts. */
static void create_history_editor(void)
{
    lv_obj_t *root = make_screen(DRINK_UI_HISTORY_EDIT);
    history_view.edit_back = button(root, "返回", 12, 8, 54, 40, UI_HISTORY_EDIT_BACK, false);
    label(root, "修正单次量", 67, 16, 160, NULL);
    history_view.edit_date = label(root, "", 12, 65, 216, NULL);
    history_view.minus = button(root, "-25", 12, 104, 52, 48, UI_HISTORY_MINUS, false);
    history_view.plus = button(root, "+25", 176, 104, 52, 48, UI_HISTORY_PLUS, false);
    history_view.edit_value = label(root, "", 65, 116, 110, NULL);
    static const char *const captions[] = {"100", "150", "250", "未知"};
    for (unsigned i = 0; i < 4; ++i) {
        history_view.presets[i] = button(root, captions[i], 12 + i * 55, 168, 51, 44,
                                         UI_HISTORY_PRESET + i, false);
    }
    screens[DRINK_UI_HISTORY_EDIT].status = label(root, "", 8, 232, 224, NULL);
    history_view.save = button(root, "保存", 16, 264, 208, 43, UI_HISTORY_SAVE, true);
}

/**
 * @brief Compare local natural dates without comparing structure padding.
 * @param[in] a First date.
 * @param[in] b Second date.
 * @return True when the calendar fields match.
 */
static bool same_date(drink_local_date_t a, drink_local_date_t b)
{
    return a.year == b.year && a.month == b.month && a.day == b.day;
}

/**
 * @brief Queue one history request, keeping its identity until the matching response.
 * @param[in] request Date, page index and optional original event details.
 * @param[in] saving True to replace one amount.
 * @param[in] now_us Current monotonic microseconds.
 */
static void send_history(diag_history_request_t request, bool saving, int64_t now_us)
{
    if (++sequence == 0) ++sequence;
    diag_event_t event = {
        .kind = saving ? DIAG_EVENT_HISTORY_CORRECT : DIAG_EVENT_HISTORY_READ,
        .sequence = sequence,
        .sent_us = now_us,
        .history = request,
    };
    const char **hint = saving ? &history_ui.edit_hint : &history_ui.list_hint;
    if (xQueueSend(diag_events, &event, 0) != pdTRUE) {
        *hint = "操作繁忙，请重试";
        return;
    }
    *hint = "";
    history_ui.pending = sequence;
    history_ui.saving = saving;
}

/**
 * @brief Handle history operations using the currently acknowledged page and edit draft.
 * @param[in] control Identifier of the tapped control.
 * @param[in] now_us Monotonic input time in microseconds.
 */
static void click_history(uintptr_t control, int64_t now_us)
{
    if (latest.short_mode) return;
    int64_t now_ms = now_us / 1000;
    if (control == UI_OPEN_HISTORY) {
        if (controls_repeat.awaiting_release || confirmation_guard.pending) return;
        memset(&history_ui, 0, sizeof(history_ui));
        history_ui.page.status = DIAG_HISTORY_UNAVAILABLE;
        history_ui.list_hint = "";
        history_ui.edit_hint = "";
        expect_touch_page(DRINK_UI_HISTORY);
        drink_ui_open(&flow, DRINK_UI_HISTORY, now_ms);
        send_history((diag_history_request_t){0}, false, now_us);
        return;
    }
    if (control == UI_HISTORY_BACK) {
        history_ui.pending = 0;
        expect_touch_page(DRINK_UI_CONTROLS);
        drink_ui_open(&flow, DRINK_UI_CONTROLS, now_ms);
        return;
    }
    if (history_ui.pending) return;
    diag_history_page_t *page = &history_ui.page;
    if (control == UI_HISTORY_EDIT_BACK) {
        expect_touch_page(DRINK_UI_HISTORY);
        drink_ui_open(&flow, DRINK_UI_HISTORY, now_ms);
        send_history((diag_history_request_t){ .date = page->date, .first = page->first }, false, now_us);
        return;
    }
    if (control >= UI_HISTORY_ROW && control < UI_HISTORY_ROW + page->row_count &&
        page->status == DIAG_HISTORY_READY) {
        const diag_history_row_t *row = &page->rows[control - UI_HISTORY_ROW];
        history_ui.draft = (diag_history_request_t){
            .date = page->date, .id = row->id, .first = page->first,
            .original_ml = row->amount_ml, .amount_ml = row->amount_ml,
        };
        history_ui.hour = row->hour;
        history_ui.minute = row->minute;
        history_ui.saved = history_ui.stale = false;
        history_ui.edit_hint = "";
        expect_touch_page(DRINK_UI_HISTORY_EDIT);
        drink_ui_open(&flow, DRINK_UI_HISTORY_EDIT, now_ms);
        return;
    }
    if (flow.page == DRINK_UI_HISTORY) {
        diag_history_request_t query = { .date = page->date, .first = page->first };
        if (control == UI_HISTORY_OLDER && page->day_index + 1 < page->days) {
            query.day_step = 1;
            query.first = 0;
        } else if (control == UI_HISTORY_NEWER && page->day_index != 0) {
            query.day_step = -1;
            query.first = 0;
        } else if (control == UI_HISTORY_PREVIOUS && page->first >= DIAG_HISTORY_ROWS) {
            query.first -= DIAG_HISTORY_ROWS;
        } else if (control == UI_HISTORY_NEXT && page->first + page->row_count < page->day.detail_count) {
            query.first += DIAG_HISTORY_ROWS;
        } else if (control != UI_HISTORY_REFRESH) {
            return;
        }
        send_history(query, false, now_us);
        return;
    }
    if (history_ui.stale) return;
    diag_history_request_t *draft_amount = &history_ui.draft;
    uint16_t amount = draft_amount->amount_ml;
    if (control == UI_HISTORY_SAVE) {
        if (amount != draft_amount->original_ml) send_history(*draft_amount, true, now_us);
        return;
    }
    if (control == UI_HISTORY_MINUS && amount) {
        amount = (uint16_t)((amount - 1) / DRINK_AMOUNT_STEP_ML * DRINK_AMOUNT_STEP_ML);
        if (amount > DRINK_AMOUNT_MAX_ML) amount = DRINK_AMOUNT_MAX_ML;
    } else if (control == UI_HISTORY_PLUS && amount < DRINK_AMOUNT_MAX_ML) {
        amount = (uint16_t)((amount / DRINK_AMOUNT_STEP_ML + 1) * DRINK_AMOUNT_STEP_ML);
    } else if (control >= UI_HISTORY_PRESET && control < UI_HISTORY_PRESET + 4) {
        amount = intake_presets[1][control - UI_HISTORY_PRESET];
    }
    if (amount != draft_amount->amount_ml) {
        draft_amount->amount_ml = amount;
        history_ui.saved = false;
        history_ui.edit_hint = "";
    }
}

/**
 * @brief Create the settings editor and its compact expression preview.
 */
static void create_settings(void)
{
    screen_t *view = &screens[DRINK_UI_SETTINGS];
    lv_obj_t *root = make_screen(DRINK_UI_SETTINGS);
    view->calendar = label(root, "待校时", 4, 9, 153, NULL);
    button(root, "校时", 160, 3, 70, 32, UI_SHOW_CLOCK, false);
    label(root, "饮水间隔", 0, 32, 240, NULL);
    button(root, "-5", 10, 53, 50, 35, UI_MINUS, false);
    interval_label = label(root, "", 63, 59, 114, NULL);
    button(root, "+5", 180, 53, 50, 35, UI_PLUS, false);

    static const unsigned presets[] = {30, 45, 60, 75, 90, 120};
    static const char *const minutes[] = {"30", "45", "60", "75", "90", "120"};
    for (unsigned i = 0; i < sizeof(presets) / sizeof(presets[0]); ++i)
        button(root, minutes[i], 10 + i * 37, 93, 35, 29, UI_MINUTES + presets[i], false);
#ifdef CONFIG_GUDU_WIFI_LAN
    volume_label = lv_obj_get_child(button(root, "", 10, 124, 124, 29, UI_VOLUME_NEXT, false), 0);
    button(root, "Wi-Fi", 140, 124, 90, 29, UI_OPEN_WIFI, false);
#else
    volume_label = lv_obj_get_child(button(root, "", 55, 124, 130, 29, UI_VOLUME_NEXT, false), 0);
#endif
    label(root, "提醒风格", 0, 155, 240, NULL);
    style_button[DRINK_STYLE_GENTLE] = button(root, "温柔", 10, 177, 70, 34, UI_STYLE_GENTLE, false);
    style_button[DRINK_STYLE_PLAYFUL] = button(root, "俏皮", 85, 177, 70, 34, UI_STYLE_PLAYFUL, false);
    style_button[DRINK_STYLE_BRIEF] = button(root, "简洁", 160, 177, 70, 34, UI_STYLE_BRIEF, false);
    view->actor = gudu_create(root, 15, 213, 43, &view->pose);
    view->message = label(root, "", 64, 225, 166, NULL);
    view->status = label(root, "", 0, 254, 240, NULL);
    button(root, "返回", 9, 278, 51, 36, UI_BACK_CONTROLS, false);
    button(root, "水量", 66, 278, 51, 36, UI_OPEN_INTAKE, false);
    button(root, "保存", 119, 278, 54, 36, UI_SAVE, true);
    button(root, "诊断", 179, 278, 52, 36, UI_OPEN_DIAGNOSTIC, false);
}

/**
 * @brief Create an intake editor with independent controls and live milliliter previews.
 */
static void create_intake(void)
{
    static const char *const titles[] = {"每日目标", "每次默认量"};
    static const char *const presets[2][4] = {
        {"2000", "3000", "4000", "关闭"},
        {"100", "150", "250", "关闭"},
    };
    static const uintptr_t minus[] = {UI_GOAL_MINUS, UI_AMOUNT_MINUS};
    static const uintptr_t plus[] = {UI_GOAL_PLUS, UI_AMOUNT_PLUS};
    static const uintptr_t preset_base[] = {UI_GOAL_PRESET, UI_AMOUNT_PRESET};
    lv_obj_t *root = make_screen(DRINK_UI_INTAKE);
    label(root, "饮水量设置", 0, 12, 240, NULL);
    for (unsigned row = 0; row < 2; ++row) {
        int y = 43 + 108 * row;
        label(root, titles[row], 0, y, 240, NULL);
        button(root, row == 0 ? "-100" : "-25", 10, y + 24, 54, 38, minus[row], false);
        intake_value[row] = label(root, "关闭", 66, y + 31, 108, NULL);
        button(root, row == 0 ? "+100" : "+25", 176, y + 24, 54, 38, plus[row], false);
        for (unsigned i = 0; i < 4; ++i) {
            intake_preset[row][i] = button(root, presets[row][i], 10 + i * 56, y + 66, 52, 36,
                                           preset_base[row] + i, false);
        }
    }
    screens[DRINK_UI_INTAKE].status = label(root, "", 0, 255, 240, NULL);
    intake_back = button(root, "返回", 10, 281, 105, 34, UI_INTAKE_BACK, false);
    intake_save = button(root, "保存", 125, 281, 105, 34, UI_INTAKE_SAVE, true);
}

/**
 * @brief Create the local approval screen for clock setting.
 */
static void create_clock(void)
{
    screen_t *view = &screens[DRINK_UI_CLOCK];
    lv_obj_t *root = make_screen(DRINK_UI_CLOCK);
#ifdef CONFIG_GUDU_WIFI_LAN
    label(root, "校时", 0, 19, 240, NULL);
#else
    label(root, "蓝牙校时", 0, 19, 240, NULL);
#endif
    label(root, "当前时间", 0, 65, 240, NULL);
    view->calendar = label(root, "待校时", 0, 90, 240, NULL);
    label(root, "接收时间", 0, 131, 240, NULL);
    view->message = label(root, "", 0, 157, 240, NULL);
    clock_hint = label(root, "", 5, 197, 230, NULL);
    view->status = label(root, "", 0, 233, 240, NULL);
    clock_back = button(root, "返回", 10, 270, 105, 44, UI_CLOCK_BACK, false);
    clock_action = button(root, "开启蓝牙", 125, 270, 105, 44, UI_CLOCK_ACTION, true);
}

#ifdef CONFIG_GUDU_WIFI_LAN
/** @brief Build the on-demand Wi-Fi status and setup screen. */
static void create_wifi(void)
{
    screen_t *view = &screens[DRINK_UI_WIFI];
    lv_obj_t *root = make_screen(DRINK_UI_WIFI);
    label(root, "Wi-Fi 设置", 0, 19, 240, NULL);
    view->message = label(root, "", 8, 62, 224, NULL);
    lv_obj_set_style_text_line_space(view->message, 4, 0);
    view->status = label(root, "", 8, 232, 224, NULL);
    button(root, "返回", 10, 270, 88, 44, UI_BACK_SETTINGS, false);
    wifi_action = button(root, "Setup Wi-Fi", 104, 270, 126, 44, UI_WIFI_ACTION, true);
}
#endif

/**
 * @brief Create reminder, confirmation, and snooze pages.
 */
static void create_alerts(void)
{
    screen_t *reminder = &screens[DRINK_UI_REMINDER];
    lv_obj_t *root = make_screen(DRINK_UI_REMINDER);
    reminder->actor = gudu_create(root, 48, 13, 144, &reminder->pose);
    reminder->mode = label(root, "", 7, 6, 81, NULL);
    reminder->power = label(root, "", 165, 4, 75, NULL);
    reminder->status = label(root, "", 0, 148, 240, NULL);
    reminder->message = label(root, "", 8, 173, 224, NULL);
    button(root, "已喝水", 16, 205, 208, 50, UI_CONFIRM, true);
    lv_obj_t *snooze = button(root, daily_snooze_text, 16, 263, 208, 49, UI_SNOOZE, false);
    snooze_label = lv_obj_get_child(snooze, 0);
    snprintf(short_snooze_text, sizeof(short_snooze_text), "%d 秒后提醒", DIAG_SHORT_SNOOZE_SECONDS);

    for (drink_ui_page_t page = DRINK_UI_CONFIRMED; page <= DRINK_UI_SNOOZED; ++page) {
        screen_t *view = &screens[page];
        root = make_screen(page);
        view->actor = gudu_create(root, 48, 81, 144, &view->pose);
        view->message = label(root, "", 0, 246, 240, NULL);
        view->status = label(root, "", 0, 278, 240, NULL);
        view->mode = label(root, "", 0, 9, 240, NULL);
    }
}

/**
 * @brief Show and log the touched background coordinate on the diagnostic page.
 * @param[in] event LVGL pressed event with the coordinate label as user data.
 */
static void show_touch(lv_event_t *event)
{
    lv_point_t point;
    lv_indev_get_point(lv_indev_get_act(), &point);
    lv_label_set_text_fmt(lv_event_get_user_data(event), "X %d   Y %d", point.x, point.y);
    ESP_LOGI(TAG, "diag touch x=%d y=%d", point.x, point.y);
}

/**
 * @brief Compute the diagnostic PWM target from its slider and simulated power state.
 * @return Active brightness in percent.
 */
static unsigned diagnostic_backlight(void)
{
    if (latest.power_simulation_mv && drink_power_economy(latest.power)) {
        unsigned limit = latest.power.level == DRINK_POWER_LOW ? 25 : 15;
        return diagnostic_brightness < limit ? diagnostic_brightness : limit;
    }
    return diagnostic_brightness;
}

/** @brief Show the active diagnostic PWM target and the slider setting when capped. */
static void update_diagnostic_brightness(void)
{
    unsigned active = diagnostic_backlight();
    char text[44];
    if (active < diagnostic_brightness) {
        snprintf(text, sizeof(text), "Backlight %u%% (slider %u%%)", active, diagnostic_brightness);
    } else {
        snprintf(text, sizeof(text), "Backlight %u%%", active);
    }
    set_changed_text(diag_brightness_label, text);
}

/**
 * @brief Apply a diagnostic slider change on the UI task.
 * @param[in] event LVGL value change on the brightness slider.
 */
static void brightness_changed(lv_event_t *event)
{
    diagnostic_brightness = lv_slider_get_value(lv_event_get_target(event));
    update_diagnostic_brightness();
}

/**
 * @brief Queue the voltage selected by a complete, stationary diagnostic tap.
 * @param[in] event Short click on the voltage selector.
 */
static void select_diagnostic_voltage(lv_event_t *event)
{
    if (flow.page != DRINK_UI_DIAGNOSTIC || visible != DRINK_UI_DIAGNOSTIC ||
        latest.drink.round == 0 || mode_pending || stress.active || !is_stationary_touch(event)) return;
    uint16_t selected = lv_btnmatrix_get_selected_btn(lv_event_get_target(event));
    if (selected >= sizeof(diag_voltages) / sizeof(diag_voltages[0])) return;
    int64_t now_us = esp_timer_get_time();
    flow.activity_ms = now_us / 1000;
    diag_event_t request = {
        .kind = DIAG_EVENT_POWER_SIMULATION,
        .sequence = ++sequence,
        .sent_us = now_us,
        .power_simulation_mv = diag_voltages[selected],
    };
    bool sent = xQueueSend(diag_events, &request, 0) == pdPASS;
    set_static_text(screens[DRINK_UI_DIAGNOSTIC].status, sent ? "" : "Queue full, try again");
}

/**
 * @brief Create the resource, touch, display, and FIFO diagnostic page.
 */
static void create_diagnostics(void)
{
    screen_t *diag = &screens[DRINK_UI_DIAGNOSTIC];
    lv_obj_t *root = make_screen(DRINK_UI_DIAGNOSTIC);
    diag->power = label(root, "BAT -- / source unknown", 0, 4, 240, NULL);
    const uint32_t colors[] = {0xFF0000, 0x00FF00, 0x0000FF};
    for (unsigned i = 0; i < sizeof(colors) / sizeof(colors[0]); ++i) {
        lv_obj_t *strip = lv_obj_create(root);
        lv_obj_remove_style_all(strip);
        lv_obj_clear_flag(strip, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_pos(strip, 24 + i * 66, 23);
        lv_obj_set_size(strip, 60, 6);
        lv_obj_set_style_bg_opa(strip, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(strip, lv_color_hex(colors[i]), 0);
    }
    diag_voltage_buttons = lv_btnmatrix_create(root);
    lv_obj_remove_style_all(diag_voltage_buttons);
    lv_obj_set_pos(diag_voltage_buttons, 8, 33);
    lv_obj_set_size(diag_voltage_buttons, 223, 29);
    lv_obj_set_style_pad_column(diag_voltage_buttons, 2, LV_PART_MAIN);
    lv_obj_set_style_radius(diag_voltage_buttons, 11, LV_PART_ITEMS);
    lv_obj_set_style_bg_opa(diag_voltage_buttons, LV_OPA_COVER, LV_PART_ITEMS);
    lv_obj_set_style_bg_color(diag_voltage_buttons, lv_color_hex(COLOR_BUTTON), LV_PART_ITEMS);
    lv_obj_set_style_bg_color(diag_voltage_buttons, lv_color_hex(0x98D2E4), LV_PART_ITEMS | LV_STATE_CHECKED);
    lv_obj_set_style_bg_color(diag_voltage_buttons, lv_color_hex(0xA6D8E9), LV_PART_ITEMS | LV_STATE_PRESSED);
    lv_btnmatrix_set_map(diag_voltage_buttons, diag_voltage_map);
    lv_btnmatrix_set_btn_ctrl_all(diag_voltage_buttons, LV_BTNMATRIX_CTRL_CLICK_TRIG | LV_BTNMATRIX_CTRL_NO_REPEAT);
    lv_btnmatrix_set_one_checked(diag_voltage_buttons, true);
    lv_obj_add_event_cb(diag_voltage_buttons, press, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(diag_voltage_buttons, reject_touch_drag, LV_EVENT_PRESSING, NULL);
    lv_obj_add_event_cb(diag_voltage_buttons, select_diagnostic_voltage, LV_EVENT_SHORT_CLICKED, NULL);
    button(root, "SEND", 12, 67, 104, 30, UI_PING, false);
    button(root, "FILL", 124, 67, 104, 30, UI_BURST, false);
    diag->status = label(root, "", 0, 100, 240, NULL);
    diag_events_label = label(root, "", 0, 119, 240, NULL);
    diag_timing = label(root, "", 0, 138, 240, NULL);
    diag_stack = label(root, "UI ... App ...", 0, 159, 240, NULL);
    lv_obj_t *coords = label(root, "Tap background", 0, 181, 158, NULL);
    button(root, "PERF", 163, 175, 65, 25, UI_STRESS, false);
    lv_obj_add_event_cb(root, show_touch, LV_EVENT_PRESSED, coords);

    diag_brightness_label = label(root, "", 0, 205, 240, NULL);
    lv_obj_t *slider = lv_slider_create(root);
    lv_slider_set_range(slider, 10, 100);
    lv_slider_set_value(slider, diagnostic_brightness, LV_ANIM_OFF);
    lv_obj_set_pos(slider, 26, 235);
    lv_obj_set_size(slider, 188, 13);
    update_diagnostic_brightness();
    lv_obj_add_event_cb(slider, brightness_changed, LV_EVENT_VALUE_CHANGED, NULL);
    lv_obj_t *test = button(root, latest.short_mode ? "END 10s" : "START 10s", 12, 270, 112, 38, UI_SHORT_MODE, true);
    diag_short_label = lv_obj_get_child(test, 0);
    button(root, "BACK", 134, 270, 94, 38, UI_BACK_SETTINGS, false);
}

/**
 * @brief Reuse the pool space for whichever settings subpage is being opened.
 * @param[in] page Subpage being entered from its settings parent.
 */
static void prepare_settings_subpage(drink_ui_page_t page)
{
    static const drink_ui_page_t subpages[] = {
        DRINK_UI_CLOCK, DRINK_UI_DIAGNOSTIC, DRINK_UI_INTAKE, DRINK_UI_WIFI,
    };
    if (screens[page].root) return;
    for (unsigned i = 0; i < sizeof(subpages) / sizeof(subpages[0]); ++i) {
        screen_t *sibling = &screens[subpages[i]];
        if (sibling->root) {
            lv_obj_del(sibling->root);
            *sibling = (screen_t){0};
        }
    }
    switch (page) {
    case DRINK_UI_CLOCK:
        create_clock();
        break;
    case DRINK_UI_DIAGNOSTIC:
        create_diagnostics();
        break;
    case DRINK_UI_INTAKE:
        create_intake();
        break;
#ifdef CONFIG_GUDU_WIFI_LAN
    case DRINK_UI_WIFI:
        create_wifi();
        break;
#endif
    default:
        break;
    }
}

/**
 * @brief Apply only the App response belonging to the current history request.
 * @param[in] page Most recent App history response.
 */
static void apply_history_response(const diag_history_page_t *page)
{
    if (!history_ui.pending || page->sequence != history_ui.pending) return;
    history_ui.pending = 0;
    history_ui.page = *page;
    if (visible == DRINK_UI_HISTORY || visible == DRINK_UI_HISTORY_EDIT) {
        lv_indev_t *pointer = lv_indev_get_next(NULL);
        if (pointer && pointer->proc.state == LV_INDEV_STATE_PRESSED) lv_indev_wait_release(pointer);
    }
    if (!history_ui.saving) return;
    history_ui.saving = false;
    switch (page->edit) {
    case DIAG_HISTORY_EDIT_SAVED:
        history_ui.saved = true;
        history_ui.draft.original_ml = history_ui.draft.amount_ml;
        history_ui.edit_hint = "";
        break;
    case DIAG_HISTORY_EDIT_STALE:
        history_ui.stale = true;
        history_ui.edit_hint = "记录已变动，请返回";
        break;
    case DIAG_HISTORY_EDIT_UNVERIFIED:
        history_ui.edit_hint = "保存未确认，请重试";
        break;
    default:
        history_ui.edit_hint = "保存失败，请重试";
        break;
    }
}

/**
 * @brief Refresh clocks and apply retained App acknowledgements.
 * @param[in] received Latest full snapshot from the App queue.
 * @param[in] now_us Monotonic time in microseconds.
 */
static void apply_snapshot(const diag_snapshot_t *received, int64_t now_us)
{
    static const drink_fsm_snapshot_t empty;
    bool mode_changed = latest.short_mode != received->short_mode;
    bool processed = latest.processed != received->processed;
    bool record_changed = latest.record_status != received->record_status;
    bool pending_changed = latest.pending_count != received->pending_count ||
                           latest.today_available != received->today_available;
    int64_t now_ms = now_us / 1000;
    if (shutdown_pending == received->shutdown_sequence) shutdown_pending = 0;
    if (mode_changed) {
        if (screens[DRINK_UI_DIAGNOSTIC].root) {
            set_static_text(diag_short_label, received->short_mode ? "END 10s" : "START 10s");
            set_static_text(screens[DRINK_UI_DIAGNOSTIC].status, "");
        }
        drink_ui_open(&flow, received->short_mode ? DRINK_UI_HOME : DRINK_UI_DIAGNOSTIC, now_ms);
        set_static_text(screens[DRINK_UI_SETTINGS].status, "");
        draft = received->settings;
        show_draft();
    }
    if (mode_pending && received->last_sequence == mode_sequence) mode_pending = false;

    drink_ui_sync(&flow, mode_changed ? &empty : &latest.drink, &received->drink, now_ms);
    latest = *received;
    apply_history_response(&latest.history);
    if (clock_pending == latest.clock_sequence) {
        clock_pending = 0;
        clock_confirm_pending = false;
    }
    if (save_pending && latest.has_save_result && latest.save_sequence == save_sequence) {
        save_pending = false;
        set_static_text(screens[DRINK_UI_SETTINGS].status, save_text[latest.save_result]);
        if (flow.page == DRINK_UI_SETTINGS) flow.activity_ms = now_ms;
    }
    if (intake_pending && latest.intake_save_sequence == intake_pending) {
        intake_pending = 0;
        intake_wait(false);
        show_intake_draft();
        bool saved = latest.intake_save_result == DRINK_INTAKE_SAVED ||
                     latest.intake_save_result == DRINK_INTAKE_UNCHANGED;
        set_static_text(lv_obj_get_child(intake_save, 0), saved ? "已保存" : "保存");
        set_static_text(screens[DRINK_UI_INTAKE].status, saved ? "" : intake_save_text[latest.intake_save_result]);
        if (flow.page == DRINK_UI_INTAKE) flow.activity_ms = now_ms;
    }
    bool confirm_ack = latest.has_confirm_result && confirm_guard_acknowledge(&confirmation_guard, latest.confirm_sequence);
    if (confirm_ack) {
        confirm_committed = latest.confirm_sequence == confirm_touch_sequence && !latest.short_mode &&
                            latest.confirm_result == DRINK_FSM_OK && flow.page == DRINK_UI_CONFIRMED;
        if (!confirm_committed) confirm_touch_us = 0;
    }

    if (record_changed || pending_changed || mode_changed || confirm_ack) {
        diag_record_status_t status = latest.record_status;
        if (confirmation_guard.pending && status != DIAG_RECORD_RECOVERING) status = DIAG_RECORD_WAITING;
        const char *text = latest.short_mode ? "" : record_text[status];
        if (confirm_ack && latest.confirm_result != DRINK_FSM_OK && status == DIAG_RECORD_IDLE) text = "请再点一次";
        if (text[0] == '\0' && !latest.short_mode && latest.pending_count != 0) {
            lv_label_set_text_fmt(screens[DRINK_UI_CONTROLS].status, "待核对 %u 次", latest.pending_count);
        } else {
            set_static_text(screens[DRINK_UI_CONTROLS].status, text);
        }
        set_static_text(screens[DRINK_UI_REMINDER].status, text);
    }
    if (processed) ESP_LOGI(TAG, "applied seq=%lu total_us=%lld", (unsigned long)latest.last_sequence,
                            (long long)(now_us - latest.sent_us));
}

/**
 * @brief Report effective frame intervals at the end of a feedback clip.
 * @param[in] page Feedback screen that just ended.
 */
static void report_motion(drink_ui_page_t page)
{
    if (motion_trace.frames == 0) return;
    static char csv[MOTION_INTERVAL_CAPACITY * 8 + 1];
    size_t used = 0;
    csv[0] = '\0';
    for (unsigned i = 0; i < motion_trace.count; ++i) {
        int written = snprintf(csv + used, sizeof(csv) - used, "%s%u",
                               i == 0 ? "" : ",", motion_trace.intervals_us[i]);
        if (written < 0 || (size_t)written >= sizeof(csv) - used) break;
        used += (size_t)written;
    }
    ESP_LOGI(PERF_TAG, "motion page=%u frames=%u chunks=%u pixels=%u n=%u gaps_us=%s name=%s",
             (unsigned)page, motion_trace.frames, motion_trace.chunks, motion_trace.pixels,
             motion_trace.count, csv, page_name[page]);
    motion_trace.frames = 0;
    motion_trace.chunks = 0;
    motion_trace.pixels = 0;
    motion_trace.count = 0;
    motion_trace.last_us = 0;
    motion_trace.last_stage = MOTION_NONE;
}

/**
 * @brief Identify the active feedback clip by its App start time.
 * @return Monotonic milliseconds, or -1 when no feedback page is visible.
 */
static int64_t feedback_start_ms(void)
{
    if (visible == DRINK_UI_CONFIRMED) return flow.feedback_start_ms;
    if (visible == DRINK_UI_SNOOZED) return latest.drink.last_snooze_ms;
    return -1;
}

/**
 * @brief Collect one completed transfer group and report touch-to-page timing.
 */
static void read_display_probe(void)
{
    lvgl_probe_sample_t sample;
    if (!lvgl_probe_read(&sample)) return;
    if (sample.mark.input_us != 0 && sample.mark.confirm != LVGL_CONFIRM_NONE) {
        ESP_LOGI(PERF_TAG, "confirm=%s seq=%lu input_to_ui_us=%lld input_to_spi_us=%lld chunks=%u",
                 sample.mark.confirm == LVGL_CONFIRM_WAITING ? "waiting" : "committed",
                 (unsigned long)sample.mark.sequence, (long long)(sample.mark.page_us - sample.mark.input_us),
                 (long long)(sample.complete_us - sample.mark.input_us), sample.chunks);
    } else if (sample.mark.input_us != 0) {
        ESP_LOGI(PERF_TAG, "touch page=%u input_to_ui_us=%lld input_to_spi_us=%lld chunks=%u name=%s",
                 sample.mark.page, (long long)(sample.mark.page_us - sample.mark.input_us),
                 (long long)(sample.complete_us - sample.mark.input_us), sample.chunks, page_name[sample.mark.page]);
    }
    if (sample.mark.stress) ++stress.drawn;
    if (sample.mark.motion == MOTION_NONE || sample.mark.motion_start_ms != feedback_start_ms()) return;
    ++motion_trace.frames;
    motion_trace.chunks += sample.chunks;
    motion_trace.pixels += sample.pixels;
    if (motion_trace.last_stage == sample.mark.motion && motion_trace.count < MOTION_INTERVAL_CAPACITY) {
        motion_trace.intervals_us[motion_trace.count++] = (unsigned)(sample.complete_us - motion_trace.last_us);
    }
    motion_trace.last_us = sample.complete_us;
    motion_trace.last_stage = sample.mark.motion;
}

/**
 * @brief Advance a diagnostic-only screen cycle or finish after the last SPI completion.
 * @param[in] now_ms Current monotonic milliseconds.
 */
static void run_stress(int64_t now_ms)
{
    static const drink_ui_page_t route[] = {
        DRINK_UI_SETTINGS, DRINK_UI_CONTROLS, DRINK_UI_SETTINGS, DRINK_UI_DIAGNOSTIC,
    };
    if (!stress.active || now_ms < stress.next_ms) return;
    if (stress.issued == STRESS_SWITCHES || flow.page == DRINK_UI_REMINDER) {
        bool passed = stress.drawn == STRESS_SWITCHES && flow.page == DRINK_UI_DIAGNOSTIC;
        stress.active = false;
        set_static_text(screens[DRINK_UI_DIAGNOSTIC].status, passed ? "100 / 100 drawn" : "PERF interrupted");
        ESP_LOGI(PERF_TAG, "stress end issued=%u drawn=%u", stress.issued, stress.drawn);
        report_memory(true);
        return;
    }
    if (stress.issued == STRESS_SWITCHES / 2) {
        ESP_LOGI(PERF_TAG, "stress halfway drawn=%u", stress.drawn);
        report_memory(true);
    }
    drink_ui_open(&flow, route[stress.issued % (sizeof(route) / sizeof(route[0]))], now_ms);
    ++stress.issued;
    stress.next_ms = now_ms + STRESS_STEP_MS;
}

/**
 * @brief Load the selected page and isolate a touch that started on the old page.
 * @param[in] pointer The board's registered LVGL pointer input.
 */
static void show_page(lv_indev_t *pointer)
{
    if (visible == flow.page) return;
    if (pointer->proc.state == LV_INDEV_STATE_PRESSED) lv_indev_wait_release(pointer);
    drink_ui_page_t previous = visible;
    if (flow.page != DRINK_UI_CONTROLS) {
        controls_repeat.awaiting_release = false;
        controls_repeat.until_us = 0;
        controls_repeat.confirm_after_us = 0;
    }
    bool stress_switch = stress.active && flow.page != DRINK_UI_REMINDER;
    if (previous == DRINK_UI_HISTORY || previous == DRINK_UI_HISTORY_EDIT) {
        /* Switch off the old root before allocating its replacement in the LVGL pool. */
        lv_obj_t *fallback = screens[flow.page].root;
        lv_scr_load(fallback ? fallback : screens[DRINK_UI_CONTROLS].root);
        lv_obj_del(screens[previous].root);
        screens[previous] = (screen_t){0};
        if (flow.page == DRINK_UI_HOME) history_ui.pending = 0;
    }
    if (flow.page == DRINK_UI_HISTORY || flow.page == DRINK_UI_HISTORY_EDIT) {
        prepare_settings_subpage(flow.page);
        if (flow.page == DRINK_UI_HISTORY) {
            create_history();
            if ((previous == DRINK_UI_CONFIRMED || previous == DRINK_UI_SNOOZED) && !history_ui.pending) {
                send_history((diag_history_request_t){ .date = history_ui.page.date, .first = history_ui.page.first },
                             false, esp_timer_get_time());
            }
        } else {
            create_history_editor();
        }
    } else if (flow.page == DRINK_UI_DIAGNOSTIC || flow.page == DRINK_UI_WIFI) {
        prepare_settings_subpage(flow.page);
    }
    visible = flow.page;
    lv_scr_load(screens[visible].root);
    if ((previous == DRINK_UI_DIAGNOSTIC && !stress_switch) || previous == DRINK_UI_WIFI) {
        /* Return temporary widgets to the pool before drawing another page. */
        lv_obj_del(screens[previous].root);
        screens[previous] = (screen_t){0};
    }
    int64_t page_us = esp_timer_get_time();
    if (previous == DRINK_UI_CONFIRMED || previous == DRINK_UI_SNOOZED) report_motion(previous);
    bool touch_switch = !stress_switch && touch_destination == visible && touch_input_us > 0 &&
                        page_us - touch_input_us < 1000000;
    bool committed = confirm_committed && visible == DRINK_UI_CONFIRMED;
    lvgl_probe_mark((lvgl_probe_mark_t){
        .input_us = committed ? confirm_touch_us : touch_switch ? touch_input_us : 0, .page_us = page_us,
        .page = (unsigned)visible, .stress = stress_switch,
        .confirm = committed ? LVGL_CONFIRM_COMMITTED : LVGL_CONFIRM_NONE,
        .sequence = committed ? confirm_touch_sequence : 0,
    });
    if (committed) {
        confirm_committed = false;
        confirm_touch_us = 0;
    }
    touch_input_us = 0;
    if (!stress_switch) {
        ESP_LOGI(TAG, "page=%d round=%llu test=%d", visible, (unsigned long long)latest.drink.round, latest.short_mode);
    }
}

/**
 * @brief Format the wall clock in the space available on the current page.
 * @param[in] view Target LVGL label.
 * @param[in] local Calendar value validated by App.
 * @param[in] compact True for the operation-page month and day format.
 * @param[in] seconds True to include seconds on the approval screen.
 */
static void update_calendar(lv_obj_t *view, drink_datetime_t local, bool compact, bool seconds)
{
    char text[32];
    if (compact) {
        snprintf(text, sizeof(text), "%02u/%02u %02u:%02u",
                 (unsigned)local.date.month, (unsigned)local.date.day,
                 (unsigned)local.hour, (unsigned)local.minute);
    } else if (seconds) {
        snprintf(text, sizeof(text), "%04u-%02u-%02u %02u:%02u:%02u",
                 (unsigned)local.date.year, (unsigned)local.date.month, (unsigned)local.date.day,
                 (unsigned)local.hour, (unsigned)local.minute, (unsigned)local.second);
    } else {
        snprintf(text, sizeof(text), "%04u-%02u-%02u %02u:%02u",
                 (unsigned)local.date.year, (unsigned)local.date.month, (unsigned)local.date.day,
                 (unsigned)local.hour, (unsigned)local.minute);
    }
    if (strcmp(lv_label_get_text(view), text) != 0) lv_label_set_text(view, text);
}

/**
 * @brief Display the proposal and enable only the actions allowed by the current phase.
 * @param[in] now_ms Current monotonic milliseconds.
 */
static void update_clock_page(int64_t now_ms)
{
    static const char *const hints[] = {
        [DRINK_CLOCK_IDLE] = "开启后，在 Mac 发送时间",
        [DRINK_CLOCK_EXPIRED] = "校时已超时",
        [DRINK_CLOCK_SAVED] = "校时已完成",
        [DRINK_CLOCK_RADIO_ERROR] = "蓝牙不可用，请重试",
        [DRINK_CLOCK_RTC_ERROR] = "校时失败，请重试",
    };
    const drink_clock_sync_t *sync = &latest.clock_sync;
    bool active = drink_clock_active(sync) && now_ms < sync->deadline_ms;
    bool has_candidate = active && sync->phase == DRINK_CLOCK_CANDIDATE;
    lv_obj_t *candidate = screens[DRINK_UI_CLOCK].message;
    if (has_candidate) update_calendar(candidate, sync->candidate, false, true);
    else set_static_text(candidate, "--");
    if (active) {
        const char *format = has_candidate ? "请核对并确认 · %u 秒" : "等待 Mac · %u 秒";
#ifdef CONFIG_GUDU_WIFI_LAN
        if (has_candidate && latest.clock_from_lan) format = "Wi-Fi · 请确认 · %u 秒";
#endif
        unsigned seconds = (unsigned)((sync->deadline_ms - now_ms + 999) / 1000);
        char text[64];
        snprintf(text, sizeof(text), format, seconds);
        if (strcmp(lv_label_get_text(clock_hint), text) != 0) lv_label_set_text(clock_hint, text);
    } else {
        const char *hint = drink_clock_active(sync) ? hints[DRINK_CLOCK_EXPIRED] : hints[sync->phase];
#ifdef CONFIG_GUDU_WIFI_LAN
        if (sync->phase == DRINK_CLOCK_IDLE && drink_wifi_ipv4()) hint = "Wi-Fi / Mac 发送时间";
#endif
        set_static_text(clock_hint, hint);
    }
    if (clock_pending != 0 || (active && !has_candidate)) lv_obj_add_state(clock_action, LV_STATE_DISABLED);
    else lv_obj_clear_state(clock_action, LV_STATE_DISABLED);
    if (clock_confirm_pending) lv_obj_add_state(clock_back, LV_STATE_DISABLED);
    else lv_obj_clear_state(clock_back, LV_STATE_DISABLED);
    set_static_text(lv_obj_get_child(clock_back, 0), active ? "取消" : "返回");
    set_static_text(lv_obj_get_child(clock_action, 0), has_candidate ? "确认校时" : "开启蓝牙");
}

#ifdef CONFIG_GUDU_WIFI_LAN
/** @brief Show current station details or temporary setup details on the Wi-Fi screen. */
static void update_wifi_page(void)
{
    drink_wifi_status_t status;
    drink_wifi_status(&status);
    screen_t *view = &screens[DRINK_UI_WIFI];
    char text[128];
    const char *message;
    switch (status.state) {
    case DRINK_WIFI_ONLINE: {
        const char *code = drink_lan_access_code();
        snprintf(text, sizeof(text),
                 "Open on the same Wi-Fi\nhttp://%u.%u.%u.%u/\n\nAccess code\n%s%s",
                 (unsigned)(status.ipv4 >> 24), (unsigned)((status.ipv4 >> 16) & 255),
                 (unsigned)((status.ipv4 >> 8) & 255), (unsigned)(status.ipv4 & 255),
                 code && code[0] ? code : "--", status.setup_failed ? "\nSetup not saved" : "");
        message = text;
        break;
    }
    case DRINK_WIFI_SETUP:
        snprintf(text, sizeof(text), "Join this Wi-Fi\n%s\nKey: %s\n\nOpen in browser\nhttp://192.168.4.1:8080/",
                 status.setup_ssid, status.setup_password);
        message = text;
        break;
    case DRINK_WIFI_TESTING:
        message = "Checking Wi-Fi...";
        break;
    case DRINK_WIFI_CONNECTING:
        message = "Connecting...";
        break;
    case DRINK_WIFI_BACKOFF:
        message = "Wi-Fi disconnected\nRetrying...";
        break;
    case DRINK_WIFI_NEEDS_SETUP:
        message = status.setup_failed ? "Setup not saved\nPlease try again" : "Wi-Fi is not set up";
        break;
    default:
        message = "Wi-Fi unavailable";
        break;
    }
    set_changed_text(view->message, message);
    set_static_text(lv_obj_get_child(wifi_action, 0), wifi_setup_active(status.state) ? "取消" : "Setup Wi-Fi");
}
#endif

/**
 * @brief Reflect whether a history control is currently usable.
 * @param[in,out] obj History button.
 * @param[in] enabled True when the current response allows the operation.
 */
static void enable_history_button(lv_obj_t *obj, bool enabled)
{
    if (enabled) lv_obj_clear_state(obj, LV_STATE_DISABLED);
    else lv_obj_add_state(obj, LV_STATE_DISABLED);
    bool showing_save_feedback = visible == DRINK_UI_HISTORY_EDIT && obj == history_view.save &&
                                (history_ui.saving || history_ui.saved);
    lv_opa_t opacity = enabled || showing_save_feedback ? LV_OPA_COVER : LV_OPA_50;
    if (lv_obj_get_style_opa(obj, LV_PART_MAIN) != opacity) lv_obj_set_style_opa(obj, opacity, LV_PART_MAIN);
}

/**
 * @brief Render the selected date, aggregates, and at most three editable details.
 * @param[in] now_ms Monotonic time of this UI update.
 */
static void update_history_page(int64_t now_ms)
{
    const diag_history_page_t *page = &history_ui.page;
    drink_local_date_t today = {0};
    drink_clock_local_date(&latest.clock, &today);
    bool date_changed = page->sequence && !same_date(today, page->today);
    if (date_changed && !history_ui.pending && history_ui.list_hint[0] == '\0') {
        send_history((diag_history_request_t){ .date = page->date, .first = page->first }, false, now_ms * 1000);
    }
    bool loading = history_ui.pending != 0;
    bool ready = !loading && !date_changed && page->status == DIAG_HISTORY_READY;
    bool navigable = !loading && !date_changed && page->days != 0;
    char text[64];
    if (latest.pending_count) {
        snprintf(text, sizeof(text), "%u 待核对", latest.pending_count);
        set_changed_text(history_view.pending, text);
    } else {
        set_static_text(history_view.pending, "");
    }
    if (page->days && !date_changed) {
        snprintf(text, sizeof(text), "%04u/%02u/%02u", (unsigned)page->date.year,
                 (unsigned)page->date.month, (unsigned)page->date.day);
        set_changed_text(history_view.date, text);
    } else {
        set_static_text(history_view.date, latest.clock.valid ? "" : "待校时");
    }

    const char *coverage = "";
    if (!ready) {
        static const char *const status[] = {
            [DIAG_HISTORY_READY] = "",
            [DIAG_HISTORY_UNDATED] = "校时后可按日期查看",
            [DIAG_HISTORY_UNAVAILABLE] = "记录暂不可用",
            [DIAG_HISTORY_OUTSIDE_WINDOW] = "日期超出七日范围",
            [DIAG_HISTORY_EXPIRED] = "这天的记录已清理",
            [DIAG_HISTORY_DIAGNOSTIC] = "10 秒测试",
        };
        set_static_text(history_view.count, loading ? "读取中" : status[page->status]);
        set_static_text(history_view.amount, "");
    } else {
        snprintf(text, sizeof(text), "全日 %lu 次", (unsigned long)page->day.count);
        set_changed_text(history_view.count, text);
        if (page->day.count == 0) {
            set_static_text(history_view.amount, "当天无记录");
        } else if (page->day.measured_count == 0) {
            set_static_text(history_view.amount, "水量未知");
        } else {
            bool mixed = page->day.measured_count < page->day.count;
            snprintf(text, sizeof(text), mixed ? "已知约 %llu mL" : "约 %llu mL",
                     (unsigned long long)page->day.total_ml);
            set_changed_text(history_view.amount, text);
        }
        if (page->day.detail_count) {
            coverage = page->day.count > page->day.detail_count ? "仅最近 12 条明细" : "点明细可修正水量";
        }
    }
    set_static_text(history_view.coverage, history_ui.list_hint[0] ? history_ui.list_hint : coverage);
    for (unsigned i = 0; i < DIAG_HISTORY_ROWS; ++i) {
        lv_obj_t *button_obj = history_view.rows[i];
        if (!ready || i >= page->row_count) {
            lv_obj_add_flag(button_obj, LV_OBJ_FLAG_HIDDEN);
            continue;
        }
        lv_obj_clear_flag(button_obj, LV_OBJ_FLAG_HIDDEN);
        const diag_history_row_t *row = &page->rows[i];
        const char *approx = row->inferred ? "约 " : "";
        if (row->amount_ml) {
            snprintf(text, sizeof(text), "%s%02u:%02u     %u mL  >", approx,
                     (unsigned)row->hour, (unsigned)row->minute, (unsigned)row->amount_ml);
        } else {
            snprintf(text, sizeof(text), "%s%02u:%02u     水量未知  >", approx,
                     (unsigned)row->hour, (unsigned)row->minute);
        }
        set_changed_text(lv_obj_get_child(button_obj, 0), text);
    }
    enable_history_button(history_view.older, navigable && page->day_index + 1 < page->days);
    enable_history_button(history_view.newer, navigable && page->day_index > 0);
    enable_history_button(history_view.previous, ready && page->first > 0);
    enable_history_button(history_view.next, ready && page->first + page->row_count < page->day.detail_count);
    if (ready && page->row_count && history_ui.list_hint[0] == '\0') {
        snprintf(text, sizeof(text), "%u-%u / %u", page->first + 1U, page->first + (unsigned)page->row_count,
                 (unsigned)page->day.detail_count);
        set_changed_text(history_view.range, text);
        lv_obj_clear_flag(history_view.range, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(history_view.page_button, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(history_view.range, LV_OBJ_FLAG_HIDDEN);
        lv_obj_clear_flag(history_view.page_button, LV_OBJ_FLAG_HIDDEN);
    }
    enable_history_button(history_view.page_button, !loading);
}

/** @brief Render the current amount draft and acknowledge only a matching save result. */
static void update_history_editor(void)
{
    const diag_history_request_t *edit = &history_ui.draft;
    bool pending = history_ui.pending != 0;
    bool dirty = edit->original_ml != edit->amount_ml;
    bool editable = !pending && !history_ui.stale;
    char text[48];
    snprintf(text, sizeof(text), "%04u/%02u/%02u  %02u:%02u", (unsigned)edit->date.year, (unsigned)edit->date.month,
             (unsigned)edit->date.day, (unsigned)history_ui.hour, (unsigned)history_ui.minute);
    set_changed_text(history_view.edit_date, text);
    if (edit->amount_ml) {
        snprintf(text, sizeof(text), "%u mL", (unsigned)edit->amount_ml);
        set_changed_text(history_view.edit_value, text);
    } else {
        set_static_text(history_view.edit_value, "水量未知");
    }
    for (unsigned i = 0; i < 4; ++i) {
        lv_obj_t *preset = history_view.presets[i];
        if (intake_presets[1][i] == edit->amount_ml) lv_obj_add_state(preset, LV_STATE_CHECKED);
        else lv_obj_clear_state(preset, LV_STATE_CHECKED);
        enable_history_button(preset, editable);
    }
    enable_history_button(history_view.minus, editable && edit->amount_ml > 0);
    enable_history_button(history_view.plus, editable && edit->amount_ml < DRINK_AMOUNT_MAX_ML);
    enable_history_button(history_view.edit_back, !pending);
    enable_history_button(history_view.save, editable && dirty);
    set_static_text(lv_obj_get_child(history_view.edit_back, 0), dirty ? "取消" : "返回");
    set_static_text(lv_obj_get_child(history_view.save, 0), pending ? "保存中" : history_ui.saved ? "已保存" : "保存");
    set_static_text(screens[DRINK_UI_HISTORY_EDIT].status, history_ui.edit_hint);
}

/**
 * @brief Render dated aggregates without substituting diagnostic or uptime counters.
 */
static void update_today(void)
{
    set_static_text(lv_obj_get_child(history_entry, 0), latest.short_mode ? "" : "近七日 >");
    const drink_intake_today_t *today = &latest.today;
    bool ready = !latest.short_mode && latest.clock.valid && today->status == DRINK_INTAKE_TODAY_READY;
    if (!ready) {
        const char *status = "今日记录不可用";
        if (latest.short_mode) status = "10 秒测试";
        else if (!latest.clock.valid || today->status == DRINK_INTAKE_TODAY_UNDATED) status = "今日待校时";
        else if (latest.record_status == DIAG_RECORD_WAITING || latest.record_status == DIAG_RECORD_RECOVERING) status = "";
        set_static_text(today_count, status);
        set_static_text(today_amount, "");
        set_static_text(today_goal, "");
        lv_obj_add_flag(today_bar, LV_OBJ_FLAG_HIDDEN);
        return;
    }

    char text[64];
    bool all_unknown = today->count && !today->measured_count;
    bool mixed = today->measured_count && today->measured_count < today->count;
    snprintf(text, sizeof(text), "今日 %lu 次", (unsigned long)today->count);
    set_changed_text(today_count, text);
    if (all_unknown) {
        set_static_text(today_amount, "水量未知");
    } else {
        const char *format = mixed ? "已知约 %llu mL" : today->count ? "约 %llu mL" : "%llu mL";
        snprintf(text, sizeof(text), format, (unsigned long long)today->total_ml);
        set_changed_text(today_amount, text);
    }
    if (today->goal_ml) {
        snprintf(text, sizeof(text), today->bar_percent == 100 ? "目标 %u mL · 已达标" : "目标 %u mL",
                 (unsigned)today->goal_ml);
        set_changed_text(today_goal, text);
    } else {
        set_static_text(today_goal, "");
    }

    if (!today->goal_ml || all_unknown || lv_label_get_text(screens[DRINK_UI_CONTROLS].status)[0]) {
        lv_obj_add_flag(today_bar, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_bar_set_value(today_bar, today->bar_percent, LV_ANIM_OFF);
        lv_obj_clear_flag(today_bar, LV_OBJ_FLAG_HIDDEN);
    }
}

/**
 * @brief Refresh telemetry only when the diagnostics page exists and is displayed.
 * @param[in] now_ms Current monotonic milliseconds.
 */
static void update_diagnostic_metrics(int64_t now_ms)
{
    int64_t left_ms = latest.drink.next_reminder_ms - now_ms;
    unsigned left = left_ms > 0 ? (unsigned)((left_ms + 999) / 1000) : 0;
    const char *phase = latest.drink.phase == DRINK_FSM_COUNTING ? "COUNT" :
                        latest.drink.phase == DRINK_FSM_REMINDING ? "ALERT" : "SNOOZE";
    lv_label_set_text_fmt(diag_timing, "%s R%llu  N%llu  %us", phase, (unsigned long long)latest.drink.round,
                         (unsigned long long)latest.drink.confirmed_count, left);
    lv_label_set_text_fmt(diag_events_label, "T %lus  Done %lu  Seq %lu", (unsigned long)latest.seconds,
                         (unsigned long)latest.processed, (unsigned long)latest.last_sequence);
    for (unsigned i = 0; i < sizeof(diag_voltages) / sizeof(diag_voltages[0]); ++i) {
        if (diag_voltages[i] == latest.power_simulation_mv &&
            !lv_btnmatrix_has_btn_ctrl(diag_voltage_buttons, i, LV_BTNMATRIX_CTRL_CHECKED)) {
            lv_btnmatrix_set_btn_ctrl(diag_voltage_buttons, i, LV_BTNMATRIX_CTRL_CHECKED);
            break;
        }
    }
    update_diagnostic_brightness();
}

/**
 * @brief Tint a power label only when its color actually changed.
 * @param[in] view Label or icon to recolor.
 * @param[in] color Target RGB color.
 */
static void set_power_color(lv_obj_t *view, uint32_t color)
{
    lv_color_t tint = lv_color_hex(color);
    if (lv_obj_get_style_text_color(view, 0).full != tint.full) lv_obj_set_style_text_color(view, tint, 0);
}

/**
 * @brief Show companionship battery state as an icon instead of a voltage reading.
 * @param[in] view Home-page battery icon.
 * @param[in] battery Latest published terminal view.
 */
static void update_home_power_icon(lv_obj_t *view, drink_power_view_t battery)
{
    const char *symbol = LV_SYMBOL_BATTERY_EMPTY;
    uint32_t color = COLOR_POWER_UNKNOWN;
    if (battery.quality == DRINK_POWER_VALID) {
        bool warning = drink_power_economy(battery);
        if (!warning) {
            symbol = LV_SYMBOL_BATTERY_FULL;
            color = COLOR_INK;
        } else if (battery.level == DRINK_POWER_CRITICAL || battery.level == DRINK_POWER_CUTOFF) {
            symbol = LV_SYMBOL_BATTERY_EMPTY;
            color = COLOR_CRITICAL_VOLTAGE;
        } else {
            symbol = LV_SYMBOL_BATTERY_1;
            color = COLOR_LOW_VOLTAGE;
        }
    }
    set_static_text(view, symbol);
    set_power_color(view, color);
}

/**
 * @brief Show the measured terminal voltage and any sustained low-voltage warning.
 * @param[in] view Battery label on the visible screen.
 */
static void update_power_text(lv_obj_t *view)
{
    drink_power_view_t battery = latest.power;
    if (visible == DRINK_UI_HOME) {
        update_home_power_icon(view, battery);
        return;
    }
    if (visible == DRINK_UI_DIAGNOSTIC) {
        char text[40];
        const char *level = battery.quality != DRINK_POWER_VALID ? "WAIT" :
                            battery.level == DRINK_POWER_CUTOFF ? "CUT" :
                            battery.level == DRINK_POWER_CRITICAL ? "CRIT" :
                            battery.level == DRINK_POWER_LOW ? "LOW" : "OK";
        const char *source = battery.source == DRINK_POWER_SOURCE_EXTERNAL ? "EXT" :
                             battery.source == DRINK_POWER_SOURCE_BATTERY ? "BAT" :
                             battery.source == DRINK_POWER_SOURCE_NO_BATTERY ? "EMPTY" : "?";
        if (latest.power_simulation_mv) {
            bool dry_run = latest.power_simulation_mv == 2800 || battery.level == DRINK_POWER_CUTOFF;
            snprintf(text, sizeof(text), "SIM %u mV / %s%s", (unsigned)latest.power_simulation_mv, level,
                     dry_run ? " (dry run)" : "");
        } else if (battery.quality == DRINK_POWER_VALID) {
            snprintf(text, sizeof(text), "ADC %u mV / %s / SRC %s", (unsigned)battery.terminal_mv, level, source);
        } else {
            snprintf(text, sizeof(text), "BAT -- / ADC %d / SRC %s", battery.quality, source);
        }
        set_changed_text(view, text);
        return;
    }
    bool warning = drink_power_economy(battery);
    if (visible == DRINK_UI_REMINDER && !warning) {
        set_static_text(view, "");
        return;
    }
    if (battery.quality != DRINK_POWER_VALID) {
        set_static_text(view, "电压未知");
    } else {
        unsigned centivolts = ((unsigned)battery.terminal_mv + 5) / 10;
        const char *caption = warning && (battery.level == DRINK_POWER_CRITICAL ||
                                          battery.level == DRINK_POWER_CUTOFF) ? "请充电" :
                              warning ? "电压低" : "";
        char text[40];
        snprintf(text, sizeof(text), "%s%s%u.%02u V", caption, *caption ? "\n" : "",
                 centivolts / 100, centivolts % 100);
        set_changed_text(view, text);
    }
    uint32_t color = !warning ? COLOR_INK :
                     (battery.level == DRINK_POWER_CRITICAL || battery.level == DRINK_POWER_CUTOFF) ?
                     COLOR_CRITICAL_VOLTAGE : COLOR_LOW_VOLTAGE;
    set_power_color(view, color);
}

/**
 * @brief Update labels for the visible screen from current App state.
 * @param[in] now_ms Current monotonic milliseconds.
 */
static void update_text(int64_t now_ms)
{
    screen_t *view = &screens[visible];
    if (view->power != NULL) update_power_text(view->power);
    if (view->mode != NULL) {
        const char *mode = latest.power_simulation_mv ? (latest.short_mode ? "SIM / 10s" : "SIM") :
                           latest.short_mode ? "10 秒测试" : "";
        set_static_text(view->mode, mode);
    }
    if (view->calendar != NULL) {
        if (latest.power_simulation_mv && (visible == DRINK_UI_CONTROLS || visible == DRINK_UI_SETTINGS)) {
            set_static_text(view->calendar, "SIM");
        } else if (latest.clock.valid) {
            update_calendar(view->calendar, latest.clock.local, visible == DRINK_UI_CONTROLS,
                            visible == DRINK_UI_CLOCK);
        } else {
            set_static_text(view->calendar, "待校时");
        }
    }
    if (view->time != NULL && latest.drink.round != 0) {
        int64_t remaining = latest.drink.next_reminder_ms - now_ms;
        unsigned seconds = remaining > 0 ? (unsigned)((remaining + 999) / 1000) : 0;
        char time[24];
        const char *format = (visible == DRINK_UI_HOME && latest.drink.phase == DRINK_FSM_SNOOZED) ?
                             "推迟 %02u:%02u" : "%02u:%02u";
        snprintf(time, sizeof(time), format, seconds / 60, seconds % 60);
        if (strcmp(lv_label_get_text(view->time), time) != 0) lv_label_set_text(view->time, time);
    }
    switch (visible) {
    case DRINK_UI_HOME:
        if (drink_power_economy(latest.power) &&
            (latest.power.level == DRINK_POWER_CRITICAL || latest.power.level == DRINK_POWER_CUTOFF)) {
            set_static_text(view->message, "请充电");
            set_power_color(view->message, COLOR_CRITICAL_VOLTAGE);
        } else {
            set_static_text(view->message, "轻触展开");
            set_power_color(view->message, COLOR_PRIMARY);
        }
        break;
    case DRINK_UI_CONTROLS:
        update_today();
        break;
    case DRINK_UI_CLOCK:
        update_clock_page(now_ms);
        break;
#ifdef CONFIG_GUDU_WIFI_LAN
    case DRINK_UI_WIFI:
        update_wifi_page();
        break;
#endif
    case DRINK_UI_HISTORY:
        update_history_page(now_ms);
        break;
    case DRINK_UI_HISTORY_EDIT:
        update_history_editor();
        break;
    case DRINK_UI_DIAGNOSTIC:
        update_diagnostic_metrics(now_ms);
        break;
    case DRINK_UI_REMINDER:
        set_static_text(snooze_label, latest.short_mode ? short_snooze_text : daily_snooze_text);
        set_static_text(view->message, reminder_text[latest.settings.style][drink_ui_reminder_tier(&latest.drink)]);
        break;
    case DRINK_UI_SNOOZED:
        set_static_text(view->message, latest.short_mode ? short_snooze_text : snooze_text[latest.settings.style]);
        break;
    case DRINK_UI_CONFIRMED:
        set_static_text(view->message, confirm_text[latest.settings.style]);
        break;
    default:
        break;
    }
}

/**
 * @brief Compute a triangular motion segment from elapsed time.
 * @param[in] elapsed Elapsed milliseconds since animation start.
 * @param[in] start Millisecond at which motion begins.
 * @param[in] peak Millisecond at which the maximum is reached.
 * @param[in] end Millisecond at which the offset returns to zero.
 * @param[in] height Maximum displacement in actor units.
 * @return Current displacement in actor units.
 */
static int motion(int elapsed, int start, int peak, int end, int height)
{
    if (elapsed <= start || elapsed >= end) return 0;
    int duration = elapsed <= peak ? peak - start : end - peak;
    int position = elapsed <= peak ? elapsed - start : end - elapsed;
    return (height * position + duration / 2) / duration;
}

/**
 * @brief Advance the active character by one frame on the UI task.
 * @param[in] now_ms Current monotonic milliseconds.
 * @return True if a feedback pose changed and needs immediate refresh.
 */
static bool animate(int64_t now_ms)
{
    screen_t *view = &screens[visible];
    if (view->actor == NULL || visible == DRINK_UI_SETTINGS) return false;
    motion_stage_t stage = MOTION_NONE;
    gudu_pose_t pose = {.fullness = (int)drink_ui_fill(&flow, &latest.drink)};
    pose.breath = motion(now_ms % 3000, 0, 1500, 3000, 2);
    int64_t blink_cycle = now_ms / 5400;
    int64_t blink_start = 1600 + ((blink_cycle * 719) % 3500);
    pose.blink = now_ms % 5400 >= blink_start && now_ms % 5400 < blink_start + 230;
    if (visible == DRINK_UI_REMINDER) {
        static const gudu_face_t faces[] = {GUDU_SMILE, GUDU_TILT, GUDU_WINK, GUDU_CONCERNED};
        pose.face = faces[drink_ui_reminder_tier(&latest.drink)];
    } else if (visible == DRINK_UI_CONFIRMED) {
        int elapsed = (int)(now_ms - flow.feedback_start_ms);
        int rise = elapsed < 350 ? elapsed : 350;
        if (elapsed <= 350) stage = MOTION_FILL;
        else if (elapsed <= 950) stage = MOTION_JUMP;
        else if (elapsed >= 970 && elapsed <= 1450) stage = MOTION_SMALL_JUMP;
        pose = (gudu_pose_t){
            .fullness = (int)flow.feedback_fill + (100 - (int)flow.feedback_fill) * rise / 350,
            .face = elapsed >= 350 && elapsed < 1450 ? GUDU_HAPPY : GUDU_SMILE,
            .lift = motion(elapsed, 350, 650, 950, 19) + motion(elapsed, 970, 1200, 1450, 9),
        };
    } else if (visible == DRINK_UI_SNOOZED) {
        int elapsed = (int)(now_ms - latest.drink.last_snooze_ms);
        stage = MOTION_NOD;
        pose = (gudu_pose_t){
            .fullness = (int)flow.feedback_fill,
            .face = elapsed >= 115 && elapsed < 545 ? GUDU_NOD : GUDU_SMILE,
            .nod = motion(elapsed, 0, 320, DRINK_UI_NOD_MS, 12),
        };
    }
    bool changed = gudu_update(view->actor, &view->pose, pose);
    if (changed && stage != MOTION_NONE) {
        lvgl_probe_mark((lvgl_probe_mark_t){.motion = stage, .motion_start_ms = feedback_start_ms()});
    }
    return changed && (visible == DRINK_UI_CONFIRMED || visible == DRINK_UI_SNOOZED);
}

/**
 * @brief Apply brightness for the displayed page and the current App reminder window.
 */
static void update_backlight(void)
{
    unsigned target = 35;
    switch (visible) {
    case DRINK_UI_REMINDER:
        target = latest.drink.bright ? 100 : 35;
        break;
    case DRINK_UI_DIAGNOSTIC:
        target = diagnostic_backlight();
        break;
    case DRINK_UI_HOME:
        break;
    default:
        target = 70;
        break;
    }
    if (drink_power_economy(latest.power) &&
        (visible == DRINK_UI_HOME || (visible == DRINK_UI_REMINDER && !latest.drink.bright))) {
        target = latest.power.level == DRINK_POWER_LOW ? 25 : 15;
    }
    if (target == LCD_Backlight) return;
    LCD_Backlight = (uint8_t)target;
    Set_Backlight(LCD_Backlight);
    ESP_LOGI(TAG, "backlight=%u", target);
}

/**
 * @brief Post a debounced physical shutdown gesture to the App FIFO.
 * @param[in,out] key UI-owned power-key gesture state.
 * @param[in] now_us Monotonic key sample time in microseconds.
 */
static void poll_power_key(drink_power_key_t *key, int64_t now_us)
{
    if (!drink_power_key_update(key, drink_power_board_key_pressed(), now_us / 1000) || shutdown_pending) return;
    diag_event_t request = { .kind = DIAG_EVENT_SHUTDOWN, .sequence = ++sequence, .sent_us = now_us };
    if (xQueueSend(diag_events, &request, 0) == pdPASS) {
        shutdown_pending = request.sequence;
    } else {
        ESP_LOGW(TAG, "shutdown gesture dropped: App queue full");
    }
}

/**
 * @brief Update the stack display and log periodic low-water marks.
 * @param[in] periodic True when a serial memory sample is due.
 */
static void report_memory(bool periodic)
{
    unsigned ui_free = uxTaskGetStackHighWaterMark(NULL);
    unsigned ui_peak = DRINK_UI_STACK_BYTES - ui_free;
    unsigned app_peak = latest.app_stack_free ? DRINK_APP_STACK_BYTES - latest.app_stack_free : 0;
    if (screens[DRINK_UI_DIAGNOSTIC].root) {
        lv_label_set_text_fmt(diag_stack, "UI %u/%u  App %u/%u B", ui_peak, DRINK_UI_STACK_BYTES,
                              app_peak, DRINK_APP_STACK_BYTES);
    }
    if (!periodic) return;
    lv_mem_monitor_t pool;
    lv_mem_monitor(&pool);
    ESP_LOGI(TAG, "bytes: internal_min=%zu internal_free=%zu dma_largest=%zu psram_min=%zu psram_free=%zu "
             "lvgl_peak=%zu lvgl_used=%u lvgl_largest=%zu "
             "ui_stack_min=%u ui_stack_peak=%u/%u app_stack_min=%u app_stack_peak=%u/%u",
             heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
             heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
             heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA),
             heap_caps_get_minimum_free_size(MALLOC_CAP_SPIRAM), heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
             (size_t)pool.max_used, (unsigned)(pool.total_size - pool.free_size), (size_t)pool.free_biggest_size,
             ui_free, ui_peak, DRINK_UI_STACK_BYTES, latest.app_stack_free, app_peak, DRINK_APP_STACK_BYTES);
}

/**
 * @brief Initialize LVGL and run the UI, consuming App snapshots before input.
 * @param[in] arg Unused task argument.
 */
void drink_ui_task(void *arg)
{
    (void)arg;
    LVGL_Init();
    lv_indev_t *pointer = lv_indev_get_next(NULL);
    create_home();
    create_settings();
    create_alerts();
    drink_power_key_t key = {0};
    int64_t next_power = 0;
    int64_t next_sample = 0;
    int64_t next_report = 0;
    int64_t next_frame = 0;
    int64_t next_text = 0;
    for (;;) {
        read_display_probe();
        diag_snapshot_t received;
        bool has_snapshot = xQueueReceive(diag_latest, &received, 0) == pdTRUE;
        int64_t now_us = esp_timer_get_time();
        int64_t now_ms = now_us / 1000;
        if (has_snapshot) apply_snapshot(&received, now_us);
        drink_ui_tick(&flow, &latest.drink, now_ms, save_pending || intake_pending || history_ui.saving);
        run_stress(now_ms);
        bool page_changed = visible != flow.page;
        show_page(pointer);
        update_backlight();
        if (page_changed || has_snapshot || now_ms >= next_text) {
            update_text(now_ms);
            next_text = now_ms + DRINK_POWER_SAMPLE_MS;
        }
        if (page_changed || now_ms >= next_frame) {
            bool needs_feedback_refresh = animate(now_ms);
            if (needs_feedback_refresh) lv_timer_ready(lv_disp_get_default()->refr_timer);
            if (visible == DRINK_UI_CONFIRMED || visible == DRINK_UI_SNOOZED) {
                // Align to the App action so the sampled pose reaches the motion apex.
                next_frame = now_ms + MOTION_PERIOD_MS - (now_ms - feedback_start_ms()) % MOTION_PERIOD_MS;
            } else {
                next_frame = now_ms + 100;
            }
        }
        lv_timer_handler();
        read_display_probe();
        int64_t key_us = esp_timer_get_time();
        if (key_us / 1000 >= next_power) {
            poll_power_key(&key, key_us);
            next_power = key_us / 1000 + DRINK_POWER_KEY_POLL_MS;
        }
        if (now_ms >= next_sample) {
            report_memory(now_ms >= next_report);
            next_sample = now_ms + 1000;
            if (now_ms >= next_report) next_report = now_ms + 10000;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}
