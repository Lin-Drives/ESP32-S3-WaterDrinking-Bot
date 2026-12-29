/** @file
 * @brief Exercise the shipped UI with real LVGL input and an RGB565 virtual display.
 */
#include <assert.h>
#include <stdlib.h>

#include "host_ui.h"

/* Drive the private UI reactor without exposing test entry points in the firmware. */
#include "drink_ui.c"

static int64_t clock_ms;
static lv_indev_t *input;
static lv_indev_data_t touch;
static lv_disp_draw_buf_t draw_buffers;
static lv_disp_drv_t display_driver;
static lv_indev_drv_t input_driver;
static lv_color_t draw_pixels[DRINK_TEST_PANEL_WIDTH * 16];
static lv_color_t panel[DRINK_TEST_PANEL_HEIGHT][DRINK_TEST_PANEL_WIDTH];
static diag_event_t command;
static unsigned sends;
static bool queue_full;
static uint8_t pwm;
static bool power_key_pressed;
static diag_snapshot_t backend;
static drink_fsm_t fsm;
static int64_t input_edge_us;
static lvgl_probe_mark_t refresh_mark;
static lvgl_probe_sample_t completed_refresh;
static unsigned shown_waiting;
static unsigned shown_committed;

#ifdef CONFIG_GUDU_WIFI_LAN
static drink_wifi_status_t wifi_fixture;
static unsigned setup_requests;
static unsigned setup_cancellations;

/**
 * @brief Supply the Wi-Fi worker state for the headless display.
 * @param[out] out Receives the fixture Wi-Fi state.
 */
void drink_wifi_status(drink_wifi_status_t *out)
{
    *out = wifi_fixture;
}

/**
 * @brief Report the test station's LAN address.
 * @return Host-order station IPv4 address.
 */
uint32_t drink_wifi_ipv4(void)
{
    return wifi_fixture.ipv4;
}

/**
 * @brief Capture a local request to start the provisioning access point.
 * @return True to accept this test request.
 */
bool drink_wifi_request_setup(void)
{
    ++setup_requests;
    return true;
}

/**
 * @brief Capture a local request to cancel provisioning.
 * @return True to accept this test request.
 */
bool drink_wifi_cancel_setup(void)
{
    ++setup_cancellations;
    return true;
}

/**
 * @brief Provide a fixed fake access code for visual assertions.
 * @return The test session's access code.
 */
const char *drink_lan_access_code(void)
{
    return "012345ABCDEF";
}
#endif

QueueHandle_t diag_events;
QueueHandle_t diag_latest;
uint8_t LCD_Backlight = 70;

/**
 * @brief Record a partial LVGL flush into the virtual display.
 * @param[in] driver LVGL display driver.
 * @param[in] area Rectangle being flushed.
 * @param[in] pixels Pixel data in scan order.
 */
static void flush(lv_disp_drv_t *driver, const lv_area_t *area, lv_color_t *pixels)
{
    assert(area->x1 >= 0 && area->x2 < DRINK_TEST_PANEL_WIDTH &&
           area->y1 >= 0 && area->y2 < DRINK_TEST_PANEL_HEIGHT);
    for (int y = area->y1; y <= area->y2; ++y) {
        for (int x = area->x1; x <= area->x2; ++x) panel[y][x] = *pixels++;
    }
    if (lv_disp_flush_is_last(driver) &&
        (refresh_mark.page_us || refresh_mark.motion || refresh_mark.stress)) {
        if (refresh_mark.confirm == LVGL_CONFIRM_WAITING) ++shown_waiting;
        if (refresh_mark.confirm == LVGL_CONFIRM_COMMITTED) ++shown_committed;
        completed_refresh = (lvgl_probe_sample_t){.mark = refresh_mark, .complete_us = clock_ms * 1000};
        refresh_mark = (lvgl_probe_mark_t){0};
    }
    lv_disp_flush_ready(driver);
}

/**
 * @brief Supply the current simulated touch sample.
 * @param[in] driver LVGL pointer driver.
 * @param[out] data Touch sample.
 */
static void read_pointer(lv_indev_drv_t *driver, lv_indev_data_t *data)
{
    (void)driver;
    *data = touch;
}

/**
 * @brief Return the last injected input edge timestamp.
 * @return Simulated microseconds, or zero before the first edge.
 */
int64_t lvgl_probe_touch_edge(void) { return input_edge_us; }

/**
 * @brief Tag the virtual display's next flush.
 * @param[in] mark Timing and pose data.
 */
void lvgl_probe_mark(lvgl_probe_mark_t mark)
{
    if (mark.page_us) {
        refresh_mark = mark;
    } else {
        refresh_mark.motion = mark.motion;
        refresh_mark.motion_start_ms = mark.motion_start_ms;
    }
}

/**
 * @brief Read the virtual display's completed refresh.
 * @param[out] sample Latest refresh when available.
 * @return True if a refresh was copied.
 */
bool lvgl_probe_read(lvgl_probe_sample_t *sample)
{
    if (completed_refresh.complete_us == 0) return false;
    *sample = completed_refresh;
    completed_refresh.complete_us = 0;
    return true;
}

/** @brief Register the host display and simulated pointer. */
void LVGL_Init(void)
{
    lv_init();
    lv_disp_draw_buf_init(&draw_buffers, draw_pixels, NULL, DRINK_TEST_PANEL_WIDTH * 16);
    lv_disp_drv_init(&display_driver);
    display_driver.hor_res = DRINK_TEST_PANEL_WIDTH;
    display_driver.ver_res = DRINK_TEST_PANEL_HEIGHT;
    display_driver.draw_buf = &draw_buffers;
    display_driver.flush_cb = flush;
    lv_disp_drv_register(&display_driver);
    lv_indev_drv_init(&input_driver);
    input_driver.type = LV_INDEV_TYPE_POINTER;
    input_driver.read_cb = read_pointer;
    input = lv_indev_drv_register(&input_driver);
}

/**
 * @brief Supply the simulated hardware key level.
 * @return True if the test is pressing the power key.
 */
bool drink_power_board_key_pressed(void) { return power_key_pressed; }

/**
 * @brief Capture requested backlight output.
 * @param[in] value PWM percentage.
 */
void Set_Backlight(uint8_t value) { pwm = value; }

/** @brief Ignore the scheduler pause in this single-threaded test. */
void vTaskSuspendAll(void) {}

/**
 * @brief Ignore resuming the scheduler.
 * @return Zero, with no running scheduler.
 */
int xTaskResumeAll(void) { return 0; }

/**
 * @brief Fail if the firmware's infinite task loop is entered.
 * @param[in] ticks Unused delay.
 */
void vTaskDelay(TickType_t ticks) { (void)ticks; abort(); }

/**
 * @brief Record the latest UI operation unless the fixture queue is full.
 * @param[in] queue Unused event queue identity.
 * @param[in] item Event to capture.
 * @param[in] wait Must be zero.
 * @return True if captured.
 */
int xQueueSend(QueueHandle_t queue, const void *item, TickType_t wait)
{
    (void)queue;
    assert(wait == 0);
    if (queue_full) return 0;
    command = *(const diag_event_t *)item;
    ++sends;
    return pdPASS;
}

/**
 * @brief Supply no messages to the unused firmware task loop.
 * @param[in] queue Unused queue identity.
 * @param[out] item Unused event storage.
 * @param[in] wait Unused timeout.
 * @return Zero.
 */
int xQueueReceive(QueueHandle_t queue, void *item, TickType_t wait)
{
    (void)queue;
    (void)item;
    (void)wait;
    return 0;
}

/**
 * @brief Return the simulated time.
 * @return Monotonic microseconds.
 */
int64_t esp_timer_get_time(void) { return clock_ms * 1000; }

/**
 * @brief Discard serial output from the fixture.
 * @param[in] tag Unused log component.
 * @param[in] format Unused format.
 * @param[in] ... Unused arguments.
 */
void test_log(const char *tag, const char *format, ...) { (void)tag; (void)format; }

/**
 * @brief Return a fixed stack watermark.
 * @param[in] task Unused task handle.
 * @return Fixture watermark in bytes.
 */
unsigned uxTaskGetStackHighWaterMark(void *task) { (void)task; return 1000; }

/**
 * @brief Return a synthetic minimum free heap.
 * @param[in] caps Unused heap selector.
 * @return Fixture bytes.
 */
size_t heap_caps_get_minimum_free_size(uint32_t caps) { (void)caps; return 200000; }

/**
 * @brief Return a synthetic maximum free block.
 * @param[in] caps Unused heap selector.
 * @return Fixture bytes.
 */
size_t heap_caps_get_largest_free_block(uint32_t caps) { (void)caps; return 100000; }

/**
 * @brief Return a fixed synthetic value for current free space.
 * @param[in] caps Heap capability flags.
 * @return Fixture bytes.
 */
size_t heap_caps_get_free_size(uint32_t caps) { (void)caps; return 200000; }

/**
 * @brief Run one UI frame after moving time and publishing a fresh App snapshot.
 * @param[in] elapsed Milliseconds since the previous frame.
 */
static void frame(unsigned elapsed)
{
    clock_ms += elapsed;
    lv_tick_inc(elapsed);
    assert(drink_fsm_advance(&fsm, clock_ms) == DRINK_FSM_OK);
    drink_fsm_snapshot(&fsm, &backend.drink);
    apply_snapshot(&backend, esp_timer_get_time());
    drink_ui_tick(&flow, &latest.drink, clock_ms, save_pending || intake_pending || history_ui.saving);
    run_stress(clock_ms);
    show_page(input);
    update_backlight();
    update_text(clock_ms);
    if (animate(clock_ms)) lv_timer_ready(lv_disp_get_default()->refr_timer);
    lv_timer_handler();
    read_display_probe();
}

/**
 * @brief Inject a press or release at a screen coordinate.
 * @param[in] x Horizontal coordinate.
 * @param[in] y Vertical coordinate.
 * @param[in] state Touch state.
 */
static void contact(int x, int y, lv_indev_state_t state)
{
    if (state != touch.state) input_edge_us = (clock_ms + 35) * 1000;
    touch = (lv_indev_data_t){ .state = state, .point = {x, y} };
    frame(35);
    frame(35);
}

/**
 * @brief Inject a complete independent short tap.
 * @param[in] x Horizontal coordinate.
 * @param[in] y Vertical coordinate.
 */
static void tap(int x, int y)
{
    contact(x, y, LV_INDEV_STATE_PRESSED);
    contact(x, y, LV_INDEV_STATE_RELEASED);
}

/**
 * @brief Advance directly to a phase boundary while keeping LVGL ticks current.
 * @param[in] when Target monotonic time in milliseconds.
 */
static void at(int64_t when)
{
    assert(when > clock_ms);
    frame((unsigned)(when - clock_ms));
}

/**
 * @brief Process the last UI drink command on the real drink FSM.
 */
static void accept_drink_command(void)
{
    assert(command.kind == DIAG_EVENT_CONFIRM || command.kind == DIAG_EVENT_SNOOZE);
    drink_fsm_event_t event = {
        .type = command.kind == DIAG_EVENT_CONFIRM ? DRINK_FSM_CONFIRM : DRINK_FSM_SNOOZE,
        .round = command.round,
        .snooze_ms = backend.short_mode ? DIAG_SHORT_SNOOZE_MS : 0,
    };
    assert(drink_fsm_handle(&fsm, clock_ms, &event) == DRINK_FSM_OK);
    if (command.kind == DIAG_EVENT_CONFIRM) {
        backend.has_confirm_result = true;
        backend.confirm_sequence = command.sequence;
        backend.confirm_result = DRINK_FSM_OK;
    }
    frame(35);
}

/**
 * @brief Check visible glyphs and the width of each line in a caption.
 * @param[in] text UTF-8 caption.
 * @param[in] font Font used by the label.
 * @param[in] max_width Available pixels, or zero for coverage check only.
 */
static void check_caption(const char *text, const lv_font_t *font, int max_width)
{
    uint32_t offset = 0;
    while (text[offset]) {
        uint32_t unicode = _lv_txt_encoded_next(text, &offset);
        if (unicode == '\n') continue;
        lv_font_glyph_dsc_t glyph;
        assert(lv_font_get_glyph_dsc(font, &glyph, unicode, 0) && !glyph.is_placeholder);
    }
    if (max_width == 0) return;
    const char *line = text;
    while (true) {
        size_t length = strcspn(line, "\n");
        int width = lv_txt_get_width(line, (uint32_t)length, font, 0, LV_TEXT_FLAG_NONE);
        if (width > max_width) fprintf(stderr, "caption '%.*s' needs %d px, available %d px\n",
                                      (int)length, line, width, max_width);
        assert(width <= max_width);
        if (line[length] == '\0') break;
        line += length + 1;
    }
}

/**
 * @brief Save the virtual display for optional visual inspection.
 * @param[in] name Screen name used for the local file.
 */
static void save_screen(const char *name)
{
    const char *directory = getenv("DRINK_UI_SCREEN_DIR");
    if (directory == NULL) return;
    char path[1024];
    snprintf(path, sizeof(path), "%s/%s.ppm", directory, name);
    FILE *file = fopen(path, "wb");
    assert(file);
    fprintf(file, "P6\n%d %d\n255\n", DRINK_TEST_PANEL_WIDTH, DRINK_TEST_PANEL_HEIGHT);
    for (unsigned y = 0; y < DRINK_TEST_PANEL_HEIGHT; ++y) {
        for (unsigned x = 0; x < DRINK_TEST_PANEL_WIDTH; ++x) {
            lv_color32_t color = {.full = lv_color_to32(panel[y][x])};
            uint8_t rgb[] = { color.ch.red, color.ch.green, color.ch.blue };
            assert(fwrite(rgb, sizeof(rgb), 1, file) == 1);
        }
    }
    fclose(file);
}

/**
 * @brief Exercise all intake draft and result states with the real LVGL pointer.
 */
static void test_intake_editor(void)
{
    unsigned before = sends;
    tap(200, 28);
    assert(visible == DRINK_UI_SETTINGS);
    tap(90, 296);
    assert(visible == DRINK_UI_INTAKE && intake_draft.goal_ml == 0 && intake_draft.amount_ml == 0);
    tap(92, 125);
    tap(36, 235);
    assert(strcmp(lv_label_get_text(lv_obj_get_child(intake_preset[1][0], 0)), "100") == 0);
    assert(intake_draft.amount_ml == 100);
    tap(92, 235);
    assert(strcmp(lv_label_get_text(lv_obj_get_child(intake_preset[1][1], 0)), "150") == 0);
    assert(intake_draft.amount_ml == 150);
    tap(147, 235);
    assert(strcmp(lv_label_get_text(lv_obj_get_child(intake_preset[1][2], 0)), "250") == 0);
    assert(intake_draft.goal_ml == 3000 && intake_draft.amount_ml == 250);
    tap(201, 86);
    tap(36, 193);
    assert(intake_draft.goal_ml == 3100 && intake_draft.amount_ml == 225);
    tap(60, 297);
    assert(visible == DRINK_UI_SETTINGS && sends == before);

    tap(90, 296);
    assert(intake_draft.goal_ml == 0 && intake_draft.amount_ml == 0);
    tap(147, 125);
    tap(147, 234);
    assert(intake_draft.goal_ml == 4000 && intake_draft.amount_ml == 250);
    check_caption(lv_label_get_text(intake_value[0]), &drink_font_zh, 108);
    check_caption(lv_label_get_text(intake_value[1]), &drink_font_zh, 108);
    save_screen("intake-draft");
    queue_full = true;
    tap(175, 297);
    assert(!intake_pending && sends == before);
    assert(strcmp(lv_label_get_text(screens[visible].status), "操作繁忙，请重试") == 0);
    queue_full = false;
    tap(175, 297);
    assert(command.kind == DIAG_EVENT_SAVE_INTAKE && intake_pending == command.sequence);
    assert(command.intake.goal_ml == 4000 && command.intake.amount_ml == 250);
    assert(strcmp(lv_label_get_text(lv_obj_get_child(intake_save, 0)), "保存中") == 0);
    save_screen("intake-saving");
    backend.intake_save_sequence = command.sequence + 1;
    frame(35);
    tap(60, 297);
    assert(intake_pending && sends == before + 1 && visible == DRINK_UI_INTAKE);
    backend.intake_save_sequence = command.sequence;
    backend.intake_save_result = DRINK_INTAKE_WRITE_FAILED;
    frame(35);
    assert(!intake_pending && !latest.intake.goal_ml && intake_draft.goal_ml == 4000);
    assert(strcmp(lv_label_get_text(lv_obj_get_child(intake_save, 0)), "保存") == 0);
    assert(strcmp(lv_label_get_text(screens[visible].status), "保存失败，请重试") == 0);
    save_screen("intake-failure");
    tap(175, 297);
    backend.intake = command.intake;
    backend.intake_save_sequence = command.sequence;
    backend.intake_save_result = DRINK_INTAKE_SAVED;
    frame(35);
    assert(!intake_pending && latest.intake.goal_ml == 4000 && latest.intake.amount_ml == 250);
    assert(strcmp(lv_label_get_text(lv_obj_get_child(intake_save, 0)), "已保存") == 0);
    assert(lv_label_get_text(screens[visible].status)[0] == '\0');
    save_screen("intake-saved");

    tap(175, 297);
    backend.intake_save_sequence = command.sequence;
    backend.intake_save_result = DRINK_INTAKE_UNCHANGED;
    frame(35);
    assert(!intake_pending && strcmp(lv_label_get_text(lv_obj_get_child(intake_save, 0)), "已保存") == 0);
    const uint16_t amounts[] = {100, 150, 250};
    const char *const captions[] = {"100 mL", "150 mL", "250 mL"};
    for (unsigned i = 0; i < sizeof(amounts) / sizeof(amounts[0]); ++i) {
        tap(36 + i * 56, 235);
        assert(lv_obj_has_state(intake_preset[1][i], LV_STATE_CHECKED));
        assert(strcmp(lv_label_get_text(intake_value[1]), captions[i]) == 0);
        assert(strcmp(lv_label_get_text(lv_obj_get_child(intake_save, 0)), "保存") == 0);
        assert(latest.intake.amount_ml != amounts[i] && sends == before + 3 + i);
        tap(175, 297);
        assert(command.kind == DIAG_EVENT_SAVE_INTAKE && command.intake.amount_ml == amounts[i]);
        assert(command.intake.goal_ml == 4000 && command.sequence == intake_pending);
        assert(strcmp(lv_label_get_text(lv_obj_get_child(intake_save, 0)), "保存中") == 0);
        backend.intake = command.intake;
        backend.intake_save_sequence = command.sequence;
        backend.intake_save_result = DRINK_INTAKE_SAVED;
        frame(35);
        assert(!intake_pending && latest.intake.amount_ml == amounts[i]);
        assert(strcmp(lv_label_get_text(lv_obj_get_child(intake_save, 0)), "已保存") == 0);
        assert(lv_obj_has_state(intake_preset[1][i], LV_STATE_CHECKED));
        frame(1000);
        assert(strcmp(lv_label_get_text(lv_obj_get_child(intake_save, 0)), "已保存") == 0);
    }
    tap(92, 235);
    tap(60, 297);

    tap(90, 296);
    assert(intake_draft.goal_ml == 4000 && intake_draft.amount_ml == 250);
    tap(203, 125);
    assert(intake_draft.goal_ml == 0 && intake_draft.amount_ml == 250);
    tap(147, 125);
    tap(203, 234);
    assert(intake_draft.goal_ml == 4000 && intake_draft.amount_ml == 0);
    tap(60, 297);
    assert(visible == DRINK_UI_SETTINGS && sends == before + 6);
    tap(35, 295);
    assert(visible == DRINK_UI_CONTROLS);
}

/**
 * @brief Verify snooze and durable confirmation preserve the draft until inactivity discards it.
 */
static void test_intake_preemption(void)
{
    tap(200, 28);
    tap(90, 296);
    assert(visible == DRINK_UI_INTAKE && intake_draft.goal_ml == 4000);
    tap(92, 125);
    tap(36, 235);
    assert(intake_draft.goal_ml == 3000 && intake_draft.amount_ml == 100);
    while (latest.drink.next_reminder_ms - clock_ms > 45000) {
        frame(44000);
        tap(92, 125);
    }
    unsigned before_snooze = sends;
    at(latest.drink.next_reminder_ms - 150);
    contact(175, 297, LV_INDEV_STATE_PRESSED);
    at(latest.drink.next_reminder_ms);
    assert(visible == DRINK_UI_REMINDER && flow.return_page == DRINK_UI_INTAKE);
    contact(175, 297, LV_INDEV_STATE_RELEASED); /* Save and Snooze overlap here. */
    frame(61000);
    assert(visible == DRINK_UI_REMINDER && !intake_pending && sends == before_snooze);
    tap(120, 282);
    assert(sends == before_snooze + 1 && command.kind == DIAG_EVENT_SNOOZE);
    accept_drink_command();
    at(latest.drink.last_snooze_ms + DRINK_UI_NOD_MS);
    assert(visible == DRINK_UI_INTAKE && intake_draft.goal_ml == 3000 && intake_draft.amount_ml == 100);
    assert(latest.intake.goal_ml == 4000 && latest.intake.amount_ml == 250);

    while (latest.drink.next_reminder_ms - clock_ms > 45000) {
        frame(44000);
        tap(92, 125);
    }
    at(latest.drink.next_reminder_ms);
    assert(visible == DRINK_UI_REMINDER && flow.return_page == DRINK_UI_INTAKE);
    unsigned before = sends;
    tap(120, 230);
    assert(sends == before + 1 && command.kind == DIAG_EVENT_CONFIRM);
    backend.record_status = DIAG_RECORD_RECOVERING;
    frame(DRINK_UI_CONFIRM_MS);
    assert(visible == DRINK_UI_REMINDER && confirmation_guard.pending);
    assert(strcmp(lv_label_get_text(screens[visible].status), "记录待恢复") == 0);
    tap(120, 230);
    assert(sends == before + 1);
    backend.record_status = DIAG_RECORD_IDLE;
    accept_drink_command();
    assert(visible == DRINK_UI_CONFIRMED);
    at(flow.feedback_start_ms + DRINK_UI_CONFIRM_MS);
    assert(visible == DRINK_UI_INTAKE && intake_draft.goal_ml == 3000 && intake_draft.amount_ml == 100);
    assert(latest.intake.goal_ml == 4000 && latest.intake.amount_ml == 250);

    frame(60000);
    assert(visible == DRINK_UI_HOME);
    tap(120, 220);
    tap(200, 28);
    tap(90, 296);
    assert(visible == DRINK_UI_INTAKE && intake_draft.goal_ml == 4000 && intake_draft.amount_ml == 250);
    tap(60, 297);
    tap(35, 295);
    assert(visible == DRINK_UI_CONTROLS);
}

/**
 * @brief Check the mounted daily display for zero, unknown, mixed and over-goal totals.
 */
static void test_today_display(void)
{
    assert(visible == DRINK_UI_CONTROLS && backend.clock.valid);
    assert(strcmp(lv_label_get_text(today_count), "今日记录不可用") == 0);
    backend.record_status = DIAG_RECORD_WAITING;
    frame(35);
    assert(lv_label_get_text(today_count)[0] == 0);
    assert(strcmp(lv_label_get_text(screens[visible].status), "正在保存") == 0);
    backend.record_status = DIAG_RECORD_RECOVERING;
    frame(35);
    assert(lv_label_get_text(today_count)[0] == 0);
    assert(strcmp(lv_label_get_text(screens[visible].status), "记录待恢复") == 0);
    backend.record_status = DIAG_RECORD_IDLE;
    backend.today = (drink_intake_today_t){ .status = DRINK_INTAKE_TODAY_READY, .goal_ml = 4000 };
    frame(35);
    assert(strcmp(lv_label_get_text(today_count), "今日 0 次") == 0);
    assert(strcmp(lv_label_get_text(today_amount), "0 mL") == 0);
    backend.today.count = 2;
    frame(35);
    assert(strcmp(lv_label_get_text(today_amount), "水量未知") == 0);
    assert(lv_obj_has_flag(today_bar, LV_OBJ_FLAG_HIDDEN));
    save_screen("controls-unknown");
    backend.today = (drink_intake_today_t){
        .status = DRINK_INTAKE_TODAY_READY, .count = 4, .measured_count = 3,
        .total_ml = 4250, .goal_ml = 4000, .bar_percent = 100,
    };
    frame(35);
    assert(strcmp(lv_label_get_text(today_count), "今日 4 次") == 0);
    assert(strcmp(lv_label_get_text(today_amount), "已知约 4250 mL") == 0);
    assert(strcmp(lv_label_get_text(today_goal), "目标 4000 mL · 已达标") == 0);
    assert(!lv_obj_has_flag(today_bar, LV_OBJ_FLAG_HIDDEN) && lv_bar_get_value(today_bar) == 100);
    save_screen("controls-over-goal");

    backend.today.count = UINT32_MAX;
    backend.today.measured_count = UINT32_MAX - 1;
    backend.today.total_ml = (uint64_t)UINT16_MAX * (UINT32_MAX - 1);
    backend.today.goal_ml = 10000;
    frame(35);
    check_caption(lv_label_get_text(today_count), &drink_font_zh, lv_obj_get_width(today_count));
    check_caption(lv_label_get_text(today_amount), &drink_font_zh, lv_obj_get_width(today_amount));
    check_caption(lv_label_get_text(today_goal), &drink_font_zh, lv_obj_get_width(today_goal));
    backend.today.goal_ml = 0;
    frame(35);
    assert(lv_label_get_text(today_goal)[0] == 0 && lv_obj_has_flag(today_bar, LV_OBJ_FLAG_HIDDEN));
    backend.today = (drink_intake_today_t){0};
    frame(35);
}

/**
 * @brief Feed the response for the most recent history request through the snapshot handoff.
 * @param[in] page App-projected history data.
 */
static void reply_history(diag_history_page_t page)
{
    assert(command.kind == DIAG_EVENT_HISTORY_READ || command.kind == DIAG_EVENT_HISTORY_CORRECT);
    page.sequence = command.sequence;
    backend.history = page;
    frame(35);
}

/** @brief Exercise the seven-day flow with actual LVGL input, including a reminder mid-edit. */
static void test_history_ui(void)
{
    assert(visible == DRINK_UI_HOME);
    backend.clock.valid = false;
    backend.pending_count = 100;
    unsigned before = sends;
    tap(120, 192);
    tap(120, 192);
    assert(visible == DRINK_UI_CONTROLS && sends == before);
    tap(83, 192);
    assert(visible == DRINK_UI_HISTORY && sends == before + 1 && command.kind == DIAG_EVENT_HISTORY_READ);
    backend.history = (diag_history_page_t){ .sequence = command.sequence + 1, .status = DIAG_HISTORY_READY };
    frame(35);
    assert(history_ui.pending == command.sequence);
    reply_history((diag_history_page_t){ .status = DIAG_HISTORY_UNDATED });
    assert(strcmp(lv_label_get_text(history_view.date), "待校时") == 0);
    assert(strcmp(lv_label_get_text(history_view.pending), "100 待核对") == 0);
    check_caption(lv_label_get_text(history_view.pending), &drink_font_zh, 91);
    save_screen("history-undated");

    backend.clock = (drink_clock_reading_t){ true, { {2024, 3, 1}, 1, 0, 0 } };
    frame(35);
    assert(history_ui.pending == command.sequence && sends == before + 2);
    diag_history_page_t empty = {
        .today = {2024, 3, 1}, .date = {2024, 3, 1}, .days = 7, .status = DIAG_HISTORY_READY,
    };
    reply_history(empty);
    assert(strcmp(lv_label_get_text(history_view.amount), "当天无记录") == 0);
    save_screen("history-empty");
    contact(35, 72, LV_INDEV_STATE_PRESSED);
    contact(8, 72, LV_INDEV_STATE_PRESSED);
    contact(8, 72, LV_INDEV_STATE_RELEASED);
    assert(sends == before + 2);
    tap(35, 72);
    assert(command.history.day_step == 1);
    diag_history_page_t mixed = {
        .today = {2024, 3, 1}, .date = {2024, 2, 29}, .days = 7, .day_index = 1,
        .day = { .total_ml = 350, .count = 14, .measured_count = 2, .detail_count = 12 },
        .rows = {
            { .id = {1, 14}, .amount_ml = 250, .hour = 23, .minute = 59 },
            { .id = {1, 13}, .amount_ml = 100, .hour = 21, .minute = 45, .inferred = true },
            { .id = {1, 12}, .hour = 18, .minute = 32 },
        },
        .row_count = 3, .status = DIAG_HISTORY_READY,
    };
    reply_history(mixed);
    assert(strcmp(lv_label_get_text(history_view.count), "全日 14 次") == 0);
    assert(strcmp(lv_label_get_text(history_view.amount), "已知约 350 mL") == 0);
    assert(strcmp(lv_label_get_text(history_view.coverage), "仅最近 12 条明细") == 0);
    for (unsigned i = 0; i < DIAG_HISTORY_ROWS; ++i) {
        check_caption(lv_label_get_text(lv_obj_get_child(history_view.rows[i], 0)), &drink_font_zh, 216);
    }
    save_screen("history-mixed");
    tap(194, 298);
    assert(command.history.first == 3 && command.history.date.day == 29);
    diag_history_page_t next = mixed;
    next.first = 3;
    next.rows[0] = (diag_history_row_t){ .id = {1, 11}, .hour = 17, .minute = 12 };
    reply_history(next);
    assert(strcmp(lv_label_get_text(history_view.range), "4-6 / 12") == 0);
    tap(46, 298);
    assert(command.history.first == 0);
    reply_history(mixed);

    tap(115, 216);
    assert(visible == DRINK_UI_HISTORY_EDIT && history_ui.draft.id.sequence == 13);
    tap(93, 187);
    assert(history_ui.draft.amount_ml == 150);
    save_screen("history-edit");
    before = sends;
    contact(120, 284, LV_INDEV_STATE_PRESSED);
    at(latest.drink.next_reminder_ms);
    assert(visible == DRINK_UI_REMINDER && sends == before);
    contact(120, 284, LV_INDEV_STATE_RELEASED);
    assert(sends == before);
    frame(61000);
    tap(120, 282);
    accept_drink_command();
    at(latest.drink.last_snooze_ms + DRINK_UI_NOD_MS);
    assert(visible == DRINK_UI_HISTORY_EDIT && history_ui.draft.amount_ml == 150 && sends == before + 1);

    queue_full = true;
    tap(115, 285);
    assert(!history_ui.pending && strcmp(lv_label_get_text(screens[visible].status), "操作繁忙，请重试") == 0);
    queue_full = false;
    tap(115, 285);
    assert(history_ui.saving && command.kind == DIAG_EVENT_HISTORY_CORRECT);
    assert(command.history.date.day == 29 && command.history.amount_ml == 150 &&
           command.history.original_ml == 100 && command.history.id.sequence == 13);
    tap(115, 285);
    tap(33, 26);
    assert(sends == before + 2 && visible == DRINK_UI_HISTORY_EDIT);
    save_screen("history-saving");
    mixed.edit = DIAG_HISTORY_EDIT_FAILED;
    reply_history(mixed);
    assert(history_ui.draft.amount_ml == 150 && !history_ui.pending);
    assert(strcmp(lv_label_get_text(screens[visible].status), "保存失败，请重试") == 0);
    tap(115, 285);
    mixed.edit = DIAG_HISTORY_EDIT_SAVED;
    mixed.rows[1].amount_ml = 150;
    mixed.day.total_ml = 400;
    reply_history(mixed);
    assert(strcmp(lv_label_get_text(lv_obj_get_child(history_view.save, 0)), "已保存") == 0);
    save_screen("history-saved");
    tap(115, 285);
    assert(sends == before + 3 && history_ui.draft.original_ml == 150);
    tap(33, 26);
    assert(visible == DRINK_UI_HISTORY && command.kind == DIAG_EVENT_HISTORY_READ);
    mixed.edit = DIAG_HISTORY_EDIT_NONE;
    reply_history(mixed);
    tap(33, 26);
    assert(visible == DRINK_UI_CONTROLS);

    lv_mem_monitor_t before_pool;
    lv_mem_monitor(&before_pool);
    size_t smallest = before_pool.free_biggest_size;
    for (unsigned i = 0; i < 20; ++i) {
        tap(120, 192);
        assert(visible == DRINK_UI_HISTORY);
        reply_history(mixed);
        tap(120, 179);
        assert(visible == DRINK_UI_HISTORY_EDIT);
        lv_mem_monitor_t editing_pool;
        lv_mem_monitor(&editing_pool);
        if (editing_pool.free_biggest_size < smallest) smallest = editing_pool.free_biggest_size;
        tap(35, 26);
        reply_history(mixed);
        tap(35, 26);
        assert(visible == DRINK_UI_CONTROLS);
    }
    lv_mem_monitor_t after_pool;
    lv_mem_monitor(&after_pool);
    assert(smallest >= 2048 && after_pool.free_size + 512 >= before_pool.free_size);
    printf("drink_ui history: 20 traversals, smallest editor block %zu B, free %zu -> %zu B\n",
           smallest, (size_t)before_pool.free_size, (size_t)after_pool.free_size);

    tap(120, 192);
    diag_history_page_t maximum = mixed;
    maximum.day.count = UINT32_MAX;
    maximum.day.measured_count = UINT32_MAX - 1;
    maximum.day.total_ml = (uint64_t)UINT16_MAX * (UINT32_MAX - 1);
    reply_history(maximum);
    check_caption(lv_label_get_text(history_view.count), &drink_font_zh, lv_obj_get_width(history_view.count));
    check_caption(lv_label_get_text(history_view.amount), &drink_font_zh, lv_obj_get_width(history_view.amount));
    at(latest.drink.next_reminder_ms);
    assert(visible == DRINK_UI_REMINDER);
    tap(120, 226);
    accept_drink_command();
    at(flow.feedback_start_ms + DRINK_UI_CONFIRM_MS);
    assert(visible == DRINK_UI_HISTORY && history_ui.pending == command.sequence);
    assert(command.kind == DIAG_EVENT_HISTORY_READ && command.history.date.day == 29);
    reply_history(mixed);
    tap(33, 26);
    assert(visible == DRINK_UI_CONTROLS);
}

/** @brief Verify battery labels, PWM priority, and the power-key request through the UI. */
static void test_power_ui(void)
{
    assert(visible == DRINK_UI_CONTROLS);
    lv_obj_t *power = screens[DRINK_UI_CONTROLS].power;
    backend.power = (drink_power_view_t){ .quality = DRINK_POWER_NO_CALIBRATION };
    frame(40);
    assert(strcmp(lv_label_get_text(power), "电压未知") == 0 && pwm == 70);
    check_caption("电压未知", &drink_font_zh, lv_obj_get_width(power));
    save_screen("power-unknown");

    backend.power = (drink_power_view_t){ .terminal_mv = 3720, .quality = DRINK_POWER_VALID };
    frame(40);
    assert(strcmp(lv_label_get_text(power), "3.72 V") == 0 && pwm == 70);
    save_screen("power-normal");

    backend.power.terminal_mv = 2950;
    backend.power.level = DRINK_POWER_CRITICAL;
    frame(40);
    assert(strcmp(lv_label_get_text(power), "请充电\n2.95 V") == 0 && pwm == 70);
    check_caption("请充电", &drink_font_zh, lv_obj_get_width(power));
    check_caption("2.95 V", &drink_font_zh, lv_obj_get_width(power));
    save_screen("power-critical");

    at(latest.drink.next_reminder_ms);
    assert(visible == DRINK_UI_REMINDER && pwm == 100);
    assert(strcmp(lv_label_get_text(screens[DRINK_UI_REMINDER].power), "请充电\n2.95 V") == 0);
    save_screen("power-reminder");
    tap(120, 228);
    assert(command.kind == DIAG_EVENT_CONFIRM);
    accept_drink_command();
    at(flow.feedback_start_ms + DRINK_UI_CONFIRM_MS);
    assert(visible == DRINK_UI_HOME && pwm == 15);
    assert(strcmp(lv_label_get_text(screens[DRINK_UI_HOME].message), "请充电") == 0);
    backend.power.level = DRINK_POWER_LOW;
    backend.power.terminal_mv = 3100;
    frame(40);
    assert(pwm == 25);
    assert(strcmp(lv_label_get_text(screens[DRINK_UI_HOME].power), LV_SYMBOL_BATTERY_1) == 0);
    assert(strcmp(lv_label_get_text(screens[DRINK_UI_HOME].message), "轻触展开") == 0);
    save_screen("power-low-home");
    backend.power = (drink_power_view_t){ .terminal_mv = 3720, .quality = DRINK_POWER_VALID };
    frame(40);
    assert(strcmp(lv_label_get_text(screens[DRINK_UI_HOME].power), LV_SYMBOL_BATTERY_FULL) == 0);
    save_screen("power-normal-home");
    backend.power = (drink_power_view_t){ .quality = DRINK_POWER_NO_CALIBRATION };
    frame(40);
    assert(strcmp(lv_label_get_text(screens[DRINK_UI_HOME].power), LV_SYMBOL_BATTERY_EMPTY) == 0);
    save_screen("power-unknown-home");
    backend.power.level = DRINK_POWER_LOW;
    backend.power.terminal_mv = 3100;
    backend.power.quality = DRINK_POWER_VALID;
    at(latest.drink.next_reminder_ms);
    assert(visible == DRINK_UI_REMINDER && pwm == 100);
    frame(30000);
    assert(visible == DRINK_UI_REMINDER && pwm == 25);
    backend.power = (drink_power_view_t){ .quality = DRINK_POWER_OUT_OF_RANGE };
    frame(40);
    assert(pwm == 35 && lv_label_get_text(screens[DRINK_UI_REMINDER].power)[0] == '\0');

    drink_power_key_t key = {0};
    unsigned before = sends;
    for (int64_t ms = 0; ms <= 80; ms += 20) poll_power_key(&key, ms * 1000);
    power_key_pressed = true;
    for (int64_t ms = 100; ms < 2100; ms += 20) poll_power_key(&key, ms * 1000);
    assert(sends == before);
    power_key_pressed = false;
    for (int64_t ms = 2100; ms <= 2200; ms += 20) poll_power_key(&key, ms * 1000);
    assert(sends == before + 1 && command.kind == DIAG_EVENT_SHUTDOWN && shutdown_pending == command.sequence);
    backend.shutdown_sequence = command.sequence;
    backend.shutdown_result = DIAG_SHUTDOWN_DISABLED;
    frame(40);
    assert(shutdown_pending == 0);
}

/** @brief Verify diagnostic selection, App acknowledgement, and simulated PWM caps. */
static void test_power_simulation_ui(void)
{
    assert(visible == DRINK_UI_DIAGNOSTIC && diagnostic_brightness > 25);
    unsigned baseline = diagnostic_brightness;
    drink_power_view_t original_power = backend.power;
    lv_obj_t *power = screens[visible].power;
    assert(lv_btnmatrix_has_btn_ctrl(diag_voltage_buttons, 0, LV_BTNMATRIX_CTRL_CHECKED));

    queue_full = true;
    unsigned before = sends;
    tap(119, 47);
    queue_full = false;
    assert(sends == before && latest.power_simulation_mv == 0);
    assert(strcmp(lv_label_get_text(screens[visible].status), "Queue full, try again") == 0);

    static const struct {
        uint16_t millivolts;
        drink_power_level_t level;
        unsigned limit;
        const char *status;
    } cases[] = {
        {4000, DRINK_POWER_NORMAL, 100, "SIM 4000 mV / OK"},
        {3200, DRINK_POWER_LOW, 25, "SIM 3200 mV / LOW"},
        {3000, DRINK_POWER_CRITICAL, 15, "SIM 3000 mV / CRIT"},
        {2800, DRINK_POWER_CUTOFF, 15, "SIM 2800 mV / CUT (dry run)"},
    };
    for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        tap(74 + i * 45, 47);
        assert(command.kind == DIAG_EVENT_POWER_SIMULATION && command.power_simulation_mv == cases[i].millivolts);
        assert(!lv_btnmatrix_has_btn_ctrl(diag_voltage_buttons, i + 1, LV_BTNMATRIX_CTRL_CHECKED));
        backend.power_simulation_mv = command.power_simulation_mv;
        if (i == 0) {
            backend.power = (drink_power_view_t){ .quality = DRINK_POWER_WAITING };
            frame(40);
            assert(strcmp(lv_label_get_text(power), "SIM 4000 mV / WAIT") == 0 && pwm == baseline);
        }
        backend.power = (drink_power_view_t){
            .terminal_mv = cases[i].millivolts, .quality = DRINK_POWER_VALID, .level = cases[i].level,
        };
        frame(40);
        assert(lv_btnmatrix_has_btn_ctrl(diag_voltage_buttons, i + 1, LV_BTNMATRIX_CTRL_CHECKED));
        assert(pwm == (cases[i].limit < baseline ? cases[i].limit : baseline));
        assert(strcmp(lv_label_get_text(power), cases[i].status) == 0);
        check_caption(cases[i].status, LV_FONT_DEFAULT, lv_obj_get_width(power));
        check_caption(lv_btnmatrix_get_btn_text(diag_voltage_buttons, i + 1), LV_FONT_DEFAULT, 43);
    }
    assert(strstr(lv_label_get_text(diag_brightness_label), "Backlight 15% (slider ") != NULL);
    check_caption(lv_label_get_text(diag_brightness_label), LV_FONT_DEFAULT, lv_obj_get_width(diag_brightness_label));
    save_screen("power-simulated-cutoff");

    tap(29, 47);
    assert(command.kind == DIAG_EVENT_POWER_SIMULATION && command.power_simulation_mv == 0);
    backend.power_simulation_mv = 0;
    frame(40);
    assert(lv_btnmatrix_has_btn_ctrl(diag_voltage_buttons, 0, LV_BTNMATRIX_CTRL_CHECKED));
    assert(!lv_btnmatrix_has_btn_ctrl(diag_voltage_buttons, 4, LV_BTNMATRIX_CTRL_CHECKED));
    assert(strcmp(lv_label_get_text(power), "ADC 2800 mV / CUT / SRC ?") == 0);
    assert(pwm == baseline); /* The real ADC continues to use the diagnostic slider. */
    backend.power = original_power;
    frame(40);
}

/**
 * @brief Test gesture gating, feedback, settings, reminder preemption, and repeat timing.
 * @return Zero when all assertions pass.
 */
int main(void)
{
    /* A 10 ms UI tick can land just past the nominal apex. Keep it a distinct pose. */
    for (int jitter = 0; jitter < 10; ++jitter) {
        int before = motion(280 + jitter, 0, 320, DRINK_UI_NOD_MS, 12);
        int apex = motion(320 + jitter, 0, 320, DRINK_UI_NOD_MS, 12);
        int after = motion(360 + jitter, 0, 320, DRINK_UI_NOD_MS, 12);
        assert(before < apex && after < apex);
    }
    LVGL_Init();
    create_home();
    create_settings();
    create_alerts();
    backend.settings = (drink_settings_t){60, DRINK_STYLE_GENTLE, DRINK_VOLUME_MEDIUM};
    backend.app_stack_free = 1000;
    assert(drink_fsm_init(&fsm, 0, 600000) == DRINK_FSM_OK);
    frame(40);
    assert(visible == DRINK_UI_HOME);
#if CONFIG_GUDU_SPRITES
    assert(panel[188][120].full != lv_color_hex(COLOR_BG).full);
    lv_color32_t body_pixel = {.full = lv_color_to32(panel[188][120])};
    assert(body_pixel.ch.red < body_pixel.ch.green && body_pixel.ch.green < body_pixel.ch.blue);
    assert(panel[135][65].full == lv_color_hex(COLOR_BG).full);
#endif
    save_screen("home");
    lv_area_t hint_area;
    lv_obj_get_coords(screens[DRINK_UI_HOME].message, &hint_area);
    assert(hint_area.y1 == 68 && hint_area.y2 < lv_obj_get_y(screens[DRINK_UI_HOME].actor));

    /* Opening over the future confirm button and repeating there must never record a drink. */
    contact(120, 290, LV_INDEV_STATE_PRESSED);
    assert(visible == DRINK_UI_CONTROLS && sends == 0);
    frame(800);
    contact(239, 319, LV_INDEV_STATE_PRESSED);
    contact(239, 319, LV_INDEV_STATE_RELEASED);
    assert(sends == 0);
    tap(120, 290);
    assert(sends == 0);
    /* This repeat starts inside the window and releases beyond it while still a short click. */
    frame(210);
    contact(126, 285, LV_INDEV_STATE_PRESSED);
    frame(110);
    contact(126, 285, LV_INDEV_STATE_RELEASED);
    assert(sends == 0);
    tap(120, 290);
    assert(sends == 0);
    assert(strcmp(lv_label_get_text(screens[visible].calendar), "待校时") == 0);
    assert(strcmp(lv_label_get_text(today_count), "今日待校时") == 0);
    lv_obj_t *confirm = lv_obj_get_child(screens[visible].root, -1);
    assert(lv_obj_get_y(confirm) - (hint_area.y1 + hint_area.y2) / 2 >= 55);
    assert(lv_obj_get_width(screens[visible].actor) == 112);
    save_screen("controls");

    /* contact() leaves 35 ms after the up sample and takes 35 ms to sample down. */
    frame(329);
    tap(144, 290); /* 24 px at 399 ms is still a repeat. */
    assert(sends == 0 && lv_label_get_text(screens[visible].status)[0] == '\0');
    frame(330);
    queue_full = true;
    tap(120, 290); /* 400 ms after the repeat's release allows a fresh attempt. */
    assert(sends == 0);
    assert(strcmp(lv_label_get_text(screens[visible].status), "操作繁忙，请重试") == 0);
    queue_full = false;

    /* A drag within the button or onto it from the background cannot confirm. */
    frame(400);
    contact(120, 280, LV_INDEV_STATE_PRESSED);
    contact(170, 280, LV_INDEV_STATE_PRESSED);
    contact(170, 280, LV_INDEV_STATE_RELEASED);
    assert(sends == 0);
    contact(120, 260, LV_INDEV_STATE_PRESSED);
    frame(800);
    contact(120, 280, LV_INDEV_STATE_PRESSED);
    contact(120, 280, LV_INDEV_STATE_RELEASED);
    assert(sends == 0);

    contact(223, 290, LV_INDEV_STATE_PRESSED);
    contact(224, 290, LV_INDEV_STATE_PRESSED);
    contact(223, 290, LV_INDEV_STATE_PRESSED);
    contact(223, 290, LV_INDEV_STATE_RELEASED);
    assert(sends == 0);

    contact(120, 280, LV_INDEV_STATE_PRESSED);
    contact(140, 280, LV_INDEV_STATE_RELEASED);
    assert(sends == 0);

    /* A long press on an active button must never record. */
    contact(120, 280, LV_INDEV_STATE_PRESSED);
    frame(800);
    contact(120, 280, LV_INDEV_STATE_RELEASED);
    assert(sends == 0);
    tap(120, 280);
    assert(sends == 1 && command.round == 1);
    assert(shown_waiting == 1 && shown_committed == 0);
    backend.record_status = DIAG_RECORD_RECOVERING;
    frame(35);
    assert(strcmp(lv_label_get_text(screens[visible].status), "记录待恢复") == 0);
    frame(DRINK_UI_CONFIRM_MS);
    assert(latest.drink.confirmed_count == 0 && visible == DRINK_UI_CONTROLS && confirmation_guard.pending);
    tap(120, 280);
    assert(sends == 1);
    backend.record_status = DIAG_RECORD_IDLE;
    accept_drink_command();
    assert(visible == DRINK_UI_CONFIRMED && latest.drink.confirmed_count == 1);
    assert(shown_committed == 1);
    assert(flow.feedback_fill < 100 || screens[visible].pose.fullness == 100);
    at(flow.feedback_start_ms + DRINK_UI_CONFIRM_MS);
    assert(visible == DRINK_UI_HOME);

    tap(200, 28);
    assert(visible == DRINK_UI_CONTROLS);
    contact(120, 290, LV_INDEV_STATE_PRESSED);
    at(flow.activity_ms + 14999);
    assert(visible == DRINK_UI_CONTROLS);
    at(flow.activity_ms + 15000);
    assert(visible == DRINK_UI_HOME);
    contact(120, 290, LV_INDEV_STATE_RELEASED);
    assert(visible == DRINK_UI_HOME && sends == 1);
    tap(200, 28);
    tap(200, 28);
    assert(visible == DRINK_UI_SETTINGS);
    tap(64, 105);
    tap(205, 70);
    tap(120, 190);
    assert(draft.interval_minutes == 50 && draft.style == DRINK_STYLE_PLAYFUL);
    save_screen("settings");

#ifdef CONFIG_GUDU_WIFI_LAN
    wifi_fixture.state = DRINK_WIFI_NEEDS_SETUP;
    tap(184, 138);
    assert(visible == DRINK_UI_WIFI);
    lv_obj_t *net_message = screens[visible].message;
    assert(strcmp(lv_label_get_text(net_message), "Wi-Fi is not set up") == 0);
    tap(166, 290);
    assert(setup_requests == 1 && setup_cancellations == 0);
    wifi_fixture = (drink_wifi_status_t){
        .state = DRINK_WIFI_SETUP, .setup_ssid = "Gudu-123456", .setup_password = "01234567",
    };
    frame(35);
    assert(strstr(lv_label_get_text(net_message), "Gudu-123456\nKey: 01234567"));
    assert(strstr(lv_label_get_text(net_message), "http://192.168.4.1:8080/"));
    check_caption(lv_label_get_text(net_message), &drink_font_zh, 224);
    save_screen("wifi-setup");
    wifi_fixture.state = DRINK_WIFI_TESTING;
    frame(35);
    assert(strcmp(lv_label_get_text(net_message), "Checking Wi-Fi...") == 0);
    tap(166, 290);
    assert(setup_requests == 1 && setup_cancellations == 1);
    wifi_fixture = (drink_wifi_status_t){.state = DRINK_WIFI_ONLINE, .ipv4 = UINT32_C(0xc0a80164)};
    frame(35);
    assert(strstr(lv_label_get_text(net_message), "http://192.168.1.100/"));
    assert(strstr(lv_label_get_text(net_message), "Access code\n012345ABCDEF"));
    check_caption(lv_label_get_text(net_message), &drink_font_zh, 224);
    save_screen("wifi-online");
    wifi_fixture.setup_failed = true;
    frame(35);
    assert(strstr(lv_label_get_text(net_message), "Setup not saved"));
    lv_area_t net_area;
    lv_obj_get_coords(net_message, &net_area);
    assert(net_area.y2 < 232);
    tap(54, 292);
    assert(visible == DRINK_UI_SETTINGS && !screens[DRINK_UI_WIFI].root);
    assert(draft.interval_minutes == 50 && draft.style == DRINK_STYLE_PLAYFUL);
#endif

    int64_t deadline = latest.drink.next_reminder_ms;
    tap(195, 17);
    assert(visible == DRINK_UI_CLOCK);
    tap(175, 294);
    assert(command.kind == DIAG_EVENT_CLOCK_OPEN && clock_pending == command.sequence);
    backend.clock_sequence = command.sequence;
    drink_clock_open(&backend.clock_sync, command.sequence, clock_ms);
    frame(35);
    unsigned before_clock = sends;
    tap(175, 294);
    assert(sends == before_clock && lv_obj_has_state(clock_action, LV_STATE_DISABLED));
    drink_datetime_t candidate = { .date = {2026, 12, 20}, .hour = 9, .minute = 35, .second = 49 };
    assert(drink_clock_propose(&backend.clock_sync, candidate, clock_ms));
    frame(35);
    assert(strcmp(lv_label_get_text(screens[visible].message), "2026-12-20 09:35:49") == 0);
    assert(strcmp(lv_label_get_text(screens[visible].calendar), "待校时") == 0);
    save_screen("clock-candidate");
    tap(60, 294);
    assert(command.kind == DIAG_EVENT_CLOCK_CANCEL && command.clock_request == backend.clock_sync.request);
    backend.clock_sequence = command.sequence;
    drink_clock_close(&backend.clock_sync, DRINK_CLOCK_IDLE);
    frame(35);
    assert(visible == DRINK_UI_SETTINGS && !latest.clock.valid && draft.interval_minutes == 50);

    tap(195, 17);
    tap(175, 294);
    backend.clock_sequence = command.sequence;
    drink_clock_open(&backend.clock_sync, command.sequence, clock_ms);
    assert(drink_clock_propose(&backend.clock_sync, candidate, clock_ms));
    frame(35);
    tap(175, 294);
    assert(command.kind == DIAG_EVENT_CLOCK_CONFIRM && command.clock_request == backend.clock_sync.request);
    before_clock = sends;
    tap(60, 294);
    assert(sends == before_clock && visible == DRINK_UI_CLOCK);
    backend.clock_sequence = command.sequence;
    assert(drink_clock_confirm(&backend.clock_sync, command.clock_request, clock_ms, &backend.clock.local));
    backend.clock.valid = true;
    backend.clock_sync.phase = DRINK_CLOCK_SAVED;
    frame(35);
    assert(strcmp(lv_label_get_text(clock_hint), "校时已完成") == 0);
    tap(60, 294);
    assert(visible == DRINK_UI_SETTINGS && latest.drink.next_reminder_ms == deadline);
    assert(strcmp(lv_label_get_text(screens[visible].calendar), "2026-12-20 09:35") == 0);
#ifdef CONFIG_GUDU_WIFI_LAN
    backend.clock_from_lan = true;
    drink_clock_open(&backend.clock_sync, UINT32_C(0x80000420), clock_ms);
    assert(drink_clock_propose(&backend.clock_sync, candidate, clock_ms));
    frame(35);
    assert(visible == DRINK_UI_SETTINGS && draft.interval_minutes == 50);
    tap(195, 17);
    assert(visible == DRINK_UI_CLOCK && strstr(lv_label_get_text(clock_hint), "Wi-Fi"));
    tap(175, 294);
    assert(command.kind == DIAG_EVENT_CLOCK_CONFIRM && command.clock_request == UINT32_C(0x80000420));
    backend.clock_sequence = command.sequence;
    drink_clock_close(&backend.clock_sync, DRINK_CLOCK_SAVED);
    frame(35);
    tap(60, 294);
    assert(visible == DRINK_UI_SETTINGS && latest.drink.next_reminder_ms == deadline);

    drink_clock_open(&backend.clock_sync, UINT32_C(0x80000421), clock_ms);
    assert(drink_clock_propose(&backend.clock_sync, candidate, clock_ms));
    frame(35);
    tap(195, 17);
    assert(visible == DRINK_UI_CLOCK);
    tap(60, 294);
    assert(command.kind == DIAG_EVENT_CLOCK_CANCEL && command.clock_request == UINT32_C(0x80000421));
    backend.clock_sequence = command.sequence;
    backend.clock_from_lan = false;
    drink_clock_close(&backend.clock_sync, DRINK_CLOCK_IDLE);
    frame(35);
    assert(visible == DRINK_UI_SETTINGS && draft.interval_minutes == 50);
#endif
    unsigned before_back_repeat = sends;
    contact(40, 294, LV_INDEV_STATE_PRESSED);
    contact(120, 294, LV_INDEV_STATE_PRESSED);
    contact(120, 294, LV_INDEV_STATE_RELEASED);
    assert(visible == DRINK_UI_SETTINGS && sends == before_back_repeat);
    contact(120, 294, LV_INDEV_STATE_PRESSED);
    contact(40, 294, LV_INDEV_STATE_RELEASED);
    assert(visible == DRINK_UI_SETTINGS && sends == before_back_repeat);

    tap(40, 294);
    assert(visible == DRINK_UI_CONTROLS);
    assert(strcmp(lv_label_get_text(screens[visible].calendar), "12/20 09:35") == 0);
    tap(40, 294); /* A second contact on the settings Back position must not confirm. */
    tap(55, 290);
    assert(sends == before_back_repeat && visible == DRINK_UI_CONTROLS);

    tap(200, 28);
    assert(visible == DRINK_UI_SETTINGS);
    tap(40, 294);
    assert(visible == DRINK_UI_CONTROLS);
    contact(120, 294, LV_INDEV_STATE_PRESSED); /* A displaced contact starts 70 ms after Back. */
    frame(125);
    contact(120, 294, LV_INDEV_STATE_RELEASED);
    assert(sends == before_back_repeat);
    tap(64, 294); /* The 24 px boundary still applies after the initial settling period. */
    assert(sends == before_back_repeat);
    queue_full = true;
    tap(65, 294); /* 25 px from Back reaches the confirmation queue. */
    assert(strcmp(lv_label_get_text(screens[visible].status), "操作繁忙，请重试") == 0);
    queue_full = false;
    save_screen("controls-with-date");
    test_intake_editor();
    test_today_display();
    tap(200, 28);
    assert(visible == DRINK_UI_SETTINGS);
    tap(64, 105);
    tap(205, 70);
    tap(120, 190);

    assert(strcmp(lv_label_get_text(volume_label), "音量  中") == 0);
    tap(120, 138);
    assert(draft.volume == DRINK_VOLUME_HIGH);
    tap(120, 138);
    assert(draft.volume == DRINK_VOLUME_MUTED);
    tap(120, 138);
    assert(draft.volume == DRINK_VOLUME_LOW);
    tap(120, 138);
    assert(draft.volume == DRINK_VOLUME_MEDIUM);
    tap(120, 138);
    assert(draft.volume == DRINK_VOLUME_HIGH);
    assert(strcmp(lv_label_get_text(volume_label), "音量  高") == 0);
    tap(120, 294);
    assert(command.kind == DIAG_EVENT_SAVE_SETTINGS && save_pending);
    assert(command.settings.volume == DRINK_VOLUME_HIGH);
    backend.has_save_result = true;
    backend.save_sequence = command.sequence + 1;
    frame(35);
    assert(save_pending);
    backend.save_sequence = command.sequence;
    backend.save_result = DRINK_SETTINGS_WRITE_FAILED;
    frame(35);
    assert(!save_pending && latest.settings.interval_minutes == 60 && draft.interval_minutes == 50);
    assert(strcmp(lv_label_get_text(screens[visible].status), "保存失败，请重试") == 0);
    tap(120, 294);
    backend.save_sequence = command.sequence;
    backend.save_result = DRINK_SETTINGS_SAVED;
    backend.settings = draft;
    frame(35);
    assert(!save_pending && latest.settings.interval_minutes == 50);
    assert(strcmp(lv_label_get_text(screens[visible].status), "已保存") == 0);
    tap(37, 70);
    at(flow.activity_ms + 59999);
    assert(visible == DRINK_UI_SETTINGS);
    at(flow.activity_ms + 60000);
    assert(visible == DRINK_UI_HOME);
    tap(120, 220);
    tap(200, 28);
    assert(visible == DRINK_UI_SETTINGS && draft.interval_minutes == 50 && draft.volume == DRINK_VOLUME_HIGH);
    tap(206, 70);
    assert(draft.interval_minutes == 55);

    /* Hold over the new reminder's snooze button, using the old save button. */
    while (latest.drink.next_reminder_ms - clock_ms > 45000) {
        frame(44000);
        tap(120, 190);
    }
    at(latest.drink.next_reminder_ms - 150);
    unsigned prior = sends;
    contact(120, 294, LV_INDEV_STATE_PRESSED);
    at(latest.drink.next_reminder_ms);
    assert(visible == DRINK_UI_REMINDER && pwm == 100);
    assert(screens[visible].pose.fullness == 65);
    assert(strcmp(lv_label_get_text(snooze_label), "5 分钟后提醒") == 0);
    contact(120, 294, LV_INDEV_STATE_RELEASED);
    assert(sends == prior);
#if CONFIG_GUDU_SPRITES
    assert(panel[147][120].full != lv_color_hex(COLOR_BG).full);
    assert(panel[148][120].full == lv_color_hex(COLOR_BG).full);
#endif
    save_screen("reminder");

    int64_t first = latest.drink.reminder_start_ms;
    at(first + DRINK_FSM_BRIGHT_MS);
    assert(pwm == 35 && visible == DRINK_UI_REMINDER);
    at(first + DRINK_FSM_REPEAT_MS);
    assert(pwm == 100 && drink_ui_reminder_tier(&latest.drink) == 1);
    assert(screens[visible].pose.fullness == 65);
    at(first + 3 * DRINK_FSM_REPEAT_MS);
    assert(pwm == 100 && drink_ui_reminder_tier(&latest.drink) == 2);
    assert(screens[visible].pose.fullness == 45);
    drink_fsm_snapshot_t long_wait = latest.drink;
    long_wait.now_ms = first + 6 * DRINK_FSM_REPEAT_MS;
    assert(drink_ui_fill(&flow, &long_wait) == 20);
    assert(latest.drink.confirmed_count == 1 && draft.interval_minutes == 55);
    tap(120, 282);
    assert(command.kind == DIAG_EVENT_SNOOZE);
    accept_drink_command();
    assert(visible == DRINK_UI_SNOOZED && flow.feedback_fill == 45 && latest.drink.confirmed_count == 1);
    at(latest.drink.last_snooze_ms + 320);
    assert(screens[visible].pose.nod == 12 && screens[visible].pose.face == GUDU_NOD);
    assert(screens[visible].pose.fullness == 45 && screens[visible].pose.lift == 0);
    assert(motion_trace.last_stage == MOTION_NOD && motion_trace.frames >= 2);
    save_screen("snoozed");
    at(latest.drink.last_snooze_ms + DRINK_UI_NOD_MS);
    assert(visible == DRINK_UI_SETTINGS && draft.interval_minutes == 55);
    tap(206, 70);
    assert(draft.interval_minutes == 60);
    while (latest.drink.next_reminder_ms - clock_ms > 45000) {
        frame(44000);
        tap(120, 190);
    }
    at(latest.drink.next_reminder_ms - 100);
    at(latest.drink.next_reminder_ms);
    assert(visible == DRINK_UI_REMINDER && drink_ui_reminder_tier(&latest.drink) == 0);
    assert(screens[visible].pose.fullness == 45);
    tap(120, 222);
    accept_drink_command();
    assert(visible == DRINK_UI_CONFIRMED && flow.feedback_fill == 45);
    assert(screens[visible].pose.fullness >= 45 && screens[visible].pose.fullness < 61);
    assert(screens[visible].pose.face == GUDU_SMILE && screens[visible].pose.lift == 0);
    at(flow.feedback_start_ms + 650);
    assert(screens[visible].pose.fullness == 100 && screens[visible].pose.lift == 19);
    assert(screens[visible].pose.face == GUDU_HAPPY);
    assert(motion_trace.last_stage == MOTION_JUMP);
    save_screen("confirmed");
    at(flow.feedback_start_ms + 1200);
    assert(screens[visible].pose.fullness == 100 && screens[visible].pose.lift == 9);
    assert(motion_trace.last_stage == MOTION_SMALL_JUMP);
    at(flow.feedback_start_ms + DRINK_UI_CONFIRM_MS);
    assert(visible == DRINK_UI_SETTINGS && draft.interval_minutes == 60 && latest.settings.interval_minutes == 50);

    tap(196, 294);
    assert(visible == DRINK_UI_DIAGNOSTIC && pwm == 70);
    report_memory(true);
    tap(193, 241);
    assert(pwm > 70);
    test_power_simulation_ui();
    tap(60, 75);
    assert(command.kind == DIAG_EVENT_PING);
    unsigned before_stress = sends;
    lv_mem_monitor_t before_pool;
    lv_mem_monitor(&before_pool);
    tap(192, 185);
    assert(stress.active);
    while (stress.active) frame(STRESS_STEP_MS);
    assert(stress.issued == STRESS_SWITCHES && stress.drawn == STRESS_SWITCHES);
    assert(visible == DRINK_UI_DIAGNOSTIC && sends == before_stress);
    lv_mem_monitor_t after_pool;
    lv_mem_monitor(&after_pool);
    /* Dynamic diagnostic captions can occupy a different allocation size at the end. */
    assert(after_pool.free_size + 128 >= before_pool.free_size);
    assert(after_pool.free_biggest_size + 128 >= before_pool.free_biggest_size);
    assert(lv_mem_test() == LV_RES_OK);
    printf("drink_ui stress: %u transitions, LVGL used %zu -> %zu B, largest %zu -> %zu B\n",
           stress.drawn, (size_t)(before_pool.total_size - before_pool.free_size),
           (size_t)(after_pool.total_size - after_pool.free_size),
           (size_t)before_pool.free_biggest_size, (size_t)after_pool.free_biggest_size);
    drink_power_view_t original_power = backend.power;
    tap(164, 47);
    assert(command.kind == DIAG_EVENT_POWER_SIMULATION && command.power_simulation_mv == 3000);
    backend.power_simulation_mv = command.power_simulation_mv;
    backend.power = (drink_power_view_t){
        .terminal_mv = 3000, .quality = DRINK_POWER_VALID, .level = DRINK_POWER_CRITICAL,
    };
    frame(40);
    tap(64, 288);
    assert(command.kind == DIAG_EVENT_SHORT_MODE && command.short_mode && mode_pending);
    drink_fsm_t daily = fsm;
    assert(drink_fsm_init(&fsm, clock_ms, 10000) == DRINK_FSM_OK);
    backend.short_mode = true;
    backend.last_sequence = command.sequence;
    frame(35);
    assert(visible == DRINK_UI_HOME && !mode_pending);
    assert(strcmp(lv_label_get_text(screens[visible].mode), "SIM / 10s") == 0);
    assert(strcmp(lv_label_get_text(screens[visible].message), "请充电") == 0 && pwm == 15);
    save_screen("home-short");
    unsigned short_sends = sends;
    tap(120, 319);
    tap(120, 295);
    assert(visible == DRINK_UI_CONTROLS && sends == short_sends);
    assert(strcmp(lv_label_get_text(screens[visible].calendar), "SIM") == 0);
    save_screen("controls-short");
    tap(200, 28);
    assert(strcmp(lv_label_get_text(screens[visible].calendar), "SIM") == 0);
    tap(205, 70);
    tap(120, 190);
    assert(draft.interval_minutes == 55 && draft.style == DRINK_STYLE_PLAYFUL);
    at(latest.drink.next_reminder_ms);
    assert(visible == DRINK_UI_REMINDER && pwm == 100);
    assert(strcmp(lv_label_get_text(screens[visible].mode), "SIM / 10s") == 0);
    check_caption(lv_label_get_text(screens[visible].mode), &drink_font_zh, lv_obj_get_width(screens[visible].mode));
    assert(strcmp(lv_label_get_text(screens[visible].power), "请充电\n3.00 V") == 0);
    save_screen("power-simulated-reminder");
    assert(screens[visible].pose.fullness == 65);
    assert(strcmp(lv_label_get_text(snooze_label), "15 秒后提醒") == 0);
    tap(120, 282);
    assert(command.kind == DIAG_EVENT_SNOOZE && command.short_mode);
    accept_drink_command();
    assert(visible == DRINK_UI_SNOOZED && latest.drink.confirmed_count == 0);
    assert(strcmp(lv_label_get_text(screens[visible].message), "15 秒后提醒") == 0);
    assert(latest.drink.next_reminder_ms - latest.drink.last_snooze_ms == 15000);
    at(latest.drink.last_snooze_ms + DRINK_UI_NOD_MS);
    assert(visible == DRINK_UI_SETTINGS && draft.interval_minutes == 55 && draft.style == DRINK_STYLE_PLAYFUL);
    at(latest.drink.next_reminder_ms - 1);
    assert(visible == DRINK_UI_SETTINGS && latest.drink.phase == DRINK_FSM_SNOOZED);
    for (unsigned round = 1; round <= 2; ++round) {
        at(latest.drink.next_reminder_ms);
        assert(visible == DRINK_UI_REMINDER && pwm == 100 && latest.drink.confirmed_count == round - 1);
        unsigned before_confirm = sends;
        contact(120, 228, LV_INDEV_STATE_PRESSED);
        frame(550);
        contact(120, 228, LV_INDEV_STATE_RELEASED);
        assert(sends == before_confirm && visible == DRINK_UI_REMINDER);
        contact(5, 230, LV_INDEV_STATE_PRESSED);
        contact(120, 230, LV_INDEV_STATE_PRESSED);
        contact(120, 230, LV_INDEV_STATE_RELEASED);
        assert(sends == before_confirm);
        tap(120, 228);
        assert(command.kind == DIAG_EVENT_CONFIRM && command.short_mode);
        accept_drink_command();
        assert(visible == DRINK_UI_CONFIRMED && latest.drink.confirmed_count == round);
        tap(120, 228);
        tap(120, 228);
        assert(sends == before_confirm + 1);
        at(flow.feedback_start_ms + DRINK_UI_CONFIRM_MS);
        assert(visible == DRINK_UI_SETTINGS && draft.interval_minutes == 55);
    }
    unsigned before = sends;
    tap(90, 296);
    assert(visible == DRINK_UI_SETTINGS && sends == before);
    assert(strcmp(lv_label_get_text(screens[visible].status), "测试中不可保存") == 0);
    tap(195, 17);
    assert(visible == DRINK_UI_SETTINGS && sends == before);
    assert(strcmp(lv_label_get_text(screens[visible].status), "测试中不可校时") == 0);
    tap(120, 294);
    assert(sends == before && strcmp(lv_label_get_text(screens[visible].status), "测试中不可保存") == 0);
    tap(196, 294);
    tap(64, 288);
    assert(command.kind == DIAG_EVENT_SHORT_MODE && !command.short_mode);
    fsm = daily;
    backend.short_mode = false;
    backend.last_sequence = command.sequence;
    frame(35);
    assert(visible == DRINK_UI_DIAGNOSTIC && !mode_pending);
    assert(latest.settings.interval_minutes == 50 && latest.drink.interval_ms == 600000);
    tap(29, 47);
    assert(command.kind == DIAG_EVENT_POWER_SIMULATION && command.power_simulation_mv == 0);
    backend.power_simulation_mv = 0;
    backend.power = original_power;
    frame(40);

    tap(180, 290);
    tap(35, 295);
    assert(visible == DRINK_UI_CONTROLS);
    test_intake_preemption();

    /* A deliberate tap after settings Back still records once, even with a second tap pending. */
    unsigned before_settings_confirm = sends;
    uint64_t count_after_settings = latest.drink.confirmed_count;
    frame(120);
    tap(120, 294);
    assert(sends == before_settings_confirm + 1 && command.kind == DIAG_EVENT_CONFIRM);
    tap(120, 294);
    assert(sends == before_settings_confirm + 1);
    accept_drink_command();
    assert(visible == DRINK_UI_CONFIRMED && latest.drink.confirmed_count == count_after_settings + 1);
    at(flow.feedback_start_ms + DRINK_UI_CONFIRM_MS);

    /* A distinct touch on the same button can confirm immediately after expansion. */
    assert(visible == DRINK_UI_HOME);
    before = sends;
    uint64_t count = latest.drink.confirmed_count;
    tap(120, 290);
    assert(visible == DRINK_UI_CONTROLS && sends == before);
    tap(145, 290); /* 25 px from the opening coordinate allows immediate confirmation. */
    assert(sends == before + 1 && command.kind == DIAG_EVENT_CONFIRM);
    accept_drink_command();
    assert(visible == DRINK_UI_CONFIRMED && latest.drink.confirmed_count == count + 1);

    at(flow.feedback_start_ms + DRINK_UI_CONFIRM_MS);
    at(latest.drink.next_reminder_ms - 160);
    tap(120, 228);
    assert(visible == DRINK_UI_CONTROLS);
    at(latest.drink.next_reminder_ms);
    assert(visible == DRINK_UI_REMINDER);
    tap(120, 228);
    assert(sends == before + 2 && command.kind == DIAG_EVENT_CONFIRM);
    accept_drink_command();
    assert(visible == DRINK_UI_CONFIRMED && latest.drink.confirmed_count == count + 2);

    at(flow.feedback_start_ms + DRINK_UI_CONFIRM_MS);
    at(latest.drink.next_reminder_ms - 440);
    tap(200, 28);
    tap(200, 28);
    assert(visible == DRINK_UI_SETTINGS);
    tap(40, 278);
    assert(visible == DRINK_UI_CONTROLS);
    at(latest.drink.next_reminder_ms);
    assert(visible == DRINK_UI_REMINDER);
    tap(40, 254); /* The new reminder accepts a fresh tap within the old Back window. */
    assert(sends == before + 3 && command.kind == DIAG_EVENT_CONFIRM);
    accept_drink_command();
    assert(visible == DRINK_UI_CONFIRMED && latest.drink.confirmed_count == count + 3);

    at(flow.feedback_start_ms + DRINK_UI_CONFIRM_MS);
    test_history_ui();
    test_power_ui();

    for (unsigned style = 0; style < DRINK_STYLE_COUNT; ++style) {
        for (unsigned tier = 0; tier < 4; ++tier) check_caption(reminder_text[style][tier], &drink_font_zh, 224);
        check_caption(reminder_text[style][0], &drink_font_zh, 166);
        check_caption(confirm_text[style], &drink_font_zh, 240);
        check_caption(snooze_text[style], &drink_font_zh, 240);
    }
    check_caption(short_snooze_text, &drink_font_zh, 208);
    check_caption("120:00", &drink_font_clock, 240);
    check_caption("2026-12-20 09:35", &drink_font_zh, 153);
    check_caption("2026-12-20 09:35:49", &drink_font_zh, 240);
    check_caption("开启后，在 Mac 发送时间", &drink_font_zh, 230);
    check_caption("请核对并确认 · 60 秒", &drink_font_zh, 230);
    check_caption("测试中不可校时", &drink_font_zh, 240);
    check_caption("待核对 100 次", &drink_font_zh, 240);
    for (unsigned status = DIAG_RECORD_WAITING; status <= DIAG_RECORD_UNAVAILABLE; ++status) {
        check_caption(record_text[status], &drink_font_zh, 240);
    }
    lv_mem_monitor_t pool;
    lv_mem_monitor(&pool);
    assert(pool.max_used <= 36 * 1024);
    printf("drink_ui: input, settings, rendering and reminders passed (LVGL pool peak %zu B)\n", (size_t)pool.max_used);
    return 0;
}
