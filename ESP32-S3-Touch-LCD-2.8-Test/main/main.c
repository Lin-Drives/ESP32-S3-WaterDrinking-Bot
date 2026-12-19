/** @file
 * @brief Offline diagnostic UI and application task startup.
 */
#include "PWR_Key.h"
#include "LVGL_Driver.h"
#include "diag_comm.h"
#include "confirm_guard.h"
#include "esp_heap_caps.h"

static const char *TAG = "M2.2";
#define UI_STACK_BYTES 4096U
#define APP_STACK_BYTES 4096U
static lv_obj_t *status_label;
static lv_obj_t *snapshot_label;
static lv_obj_t *stack_label;
static lv_obj_t *drink_label;
static uint32_t next_sequence;
static diag_snapshot_t latest;
static confirm_guard_t confirmation_guard;

/**
 * @brief Update the stack label and optionally log memory statistics.
 * @param[in] periodic True to emit the periodic resource log.
 */
static void report_memory(bool periodic)
{
    unsigned ui_free = uxTaskGetStackHighWaterMark(NULL);
    unsigned ui_peak = UI_STACK_BYTES - ui_free;
    unsigned app_peak = latest.app_stack_free ? APP_STACK_BYTES - latest.app_stack_free : 0;
    lv_label_set_text_fmt(stack_label, "UI %u/4096  App %u/4096 B", ui_peak, app_peak);
    if (!periodic) return;
    lv_mem_monitor_t pool;
    lv_mem_monitor(&pool);
    ESP_LOGI(TAG, "bytes: internal_min=%zu dma_largest=%zu psram_min=%zu lvgl_peak=%zu "
             "ui_stack_min=%u ui_stack_peak=%u/4096 app_stack_min=%u app_stack_peak=%u/4096",
             heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
             heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA),
             heap_caps_get_minimum_free_size(MALLOC_CAP_SPIRAM), (size_t)pool.max_used,
             ui_free, ui_peak, latest.app_stack_free, app_peak);
}

/**
 * @brief Apply the slider value to the backlight and update its label.
 * @param[in] event LVGL event supplied by the registered callback.
 */
static void brightness_changed(lv_event_t *event)
{
    LCD_Backlight = lv_slider_get_value(lv_event_get_target(event));
    Set_Backlight(LCD_Backlight);
    lv_label_set_text_fmt(lv_event_get_user_data(event), "Brightness %u%%", (unsigned)LCD_Backlight);
}

/**
 * @brief Show and log the current background touch position.
 * @param[in] event LVGL event supplied by the registered callback.
 */
static void show_touch(lv_event_t *event)
{
    lv_point_t point;
    lv_indev_get_point(lv_indev_get_act(), &point);
    lv_label_set_text_fmt(lv_event_get_user_data(event), "X %d  Y %d", point.x, point.y);
    ESP_LOGI(TAG, "pressed x=%d y=%d", point.x, point.y);
}

/**
 * @brief Send diagnostic pings without waiting for queue space.
 * @param[in] event LVGL event supplied by the registered callback.
 * @note A burst temporarily suspends scheduling and reports rejected sends.
 */
static void send_event(lv_event_t *event)
{
    bool burst = (bool)(uintptr_t)lv_event_get_user_data(event);
    unsigned accepted = 0, rejected = 0;
    // Diagnostic burst makes a full queue reproducible without blocking the UI.
    // Scheduling is suspended only for nine nonblocking queue operations.
    if (burst) vTaskSuspendAll();
    for (unsigned i = 0; i < (burst ? 9U : 1U); ++i) {
        diag_event_t message = { .kind = DIAG_EVENT_PING, .sequence = ++next_sequence, .sent_us = esp_timer_get_time() };
        if (xQueueSend(diag_events, &message, 0) == pdPASS) accepted++;
        else rejected++;
    }
    if (burst) xTaskResumeAll();
    lv_label_set_text_fmt(status_label, "Queued %u  Full %u%s", accepted, rejected,
                          rejected ? " - retry" : "");
    ESP_LOGI(TAG, "ui queued=%u full=%u last_seq=%lu", accepted, rejected, (unsigned long)next_sequence);
}

/**
 * @brief Queue a confirmation or snooze for the round in the latest snapshot.
 * @param[in] event LVGL event supplied by the registered callback.
 * @note On a full queue, the UI reports failure and the operation is not queued.
 */
static void drink_action(lv_event_t *event)
{
    diag_event_kind_t kind = (diag_event_kind_t)(uintptr_t)lv_event_get_user_data(event);
    int64_t now = esp_timer_get_time();
    if (kind == DIAG_EVENT_CONFIRM && !confirm_guard_can_send(&confirmation_guard, now)) {
        lv_label_set_text(status_label, "Please wait");
        ESP_LOGI(TAG, "confirmation blocked: pending or cooldown");
        return;
    }

    diag_event_t message = {
        .kind = kind,
        .round = latest.drink.round,
        .sequence = ++next_sequence,
        .sent_us = now,
    };
    bool ok = xQueueSend(diag_events, &message, 0) == pdTRUE;
    if (ok && kind == DIAG_EVENT_CONFIRM) {
        confirm_guard_sent(&confirmation_guard, message.sequence, now);
    }
    lv_label_set_text(status_label, ok ? "Queued - awaiting App" : "Queue full - retry");
    ESP_LOGI(TAG, "ui operation=%d queued=%d seq=%lu", message.kind, ok, (unsigned long)message.sequence);
}

/**
 * @brief Create a business action button.
 * @param[in] screen Parent screen object.
 * @param[in] text Button label text.
 * @param[in] x Horizontal position in pixels.
 * @param[in] kind Action to attach to the button.
 */
static void drink_button(lv_obj_t *screen, const char *text, int x, diag_event_kind_t kind)
{
    lv_obj_t *button = lv_btn_create(screen);
    lv_obj_set_size(button, 95, 32);
    lv_obj_set_pos(button, x, 175);
    lv_obj_add_event_cb(button, drink_action, LV_EVENT_CLICKED, (void *)(uintptr_t)kind);
    lv_obj_t *label = lv_label_create(button);
    lv_label_set_text(label, text);
    lv_obj_center(label);
}

/**
 * @brief Create a diagnostic ping button.
 * @param[in] screen Parent screen object.
 * @param[in] text Button label text.
 * @param[in] x Horizontal position in pixels.
 * @param[in] burst True to send nine pings; false to send one.
 */
static void make_button(lv_obj_t *screen, const char *text, int x, bool burst)
{
    lv_obj_t *button = lv_btn_create(screen);
    lv_obj_set_size(button, 95, 37);
    lv_obj_set_pos(button, x, 75);
    lv_obj_add_event_cb(button, send_event, LV_EVENT_CLICKED, (void *)(uintptr_t)burst);
    lv_obj_t *label = lv_label_create(button);
    lv_label_set_text(label, text);
    lv_obj_center(label);
}

/**
 * @brief Create diagnostic controls on the active LVGL screen.
 */
static void create_test_screen(void)
{
    lv_obj_t *screen = lv_scr_act();
    lv_obj_clear_flag(screen, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(screen, lv_color_hex(0x0D2033), 0);
    lv_obj_set_style_text_color(screen, lv_color_white(), 0);
    lv_obj_t *title = lv_label_create(screen);
    lv_label_set_text(title, "M2.2 / TASK DIAGNOSTIC");
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 12);
    const uint32_t colors[] = {0xff0000, 0x00ff00, 0x0000ff};
    for (int i = 0; i < 3; ++i) {
        lv_obj_t *strip = lv_obj_create(screen);
        lv_obj_remove_style_all(strip);
        lv_obj_clear_flag(strip, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_size(strip, 60, 18);
        lv_obj_set_pos(strip, 24 + i * 66, 42);
        lv_obj_set_style_bg_color(strip, lv_color_hex(colors[i]), 0);
        lv_obj_set_style_bg_opa(strip, LV_OPA_COVER, 0);
    }
    make_button(screen, "SEND", 20, false);
    make_button(screen, "FILL", 125, true);
    status_label = lv_label_create(screen);
    lv_label_set_text(status_label, "Queued 0  Full 0");
    lv_obj_align(status_label, LV_ALIGN_TOP_MID, 0, 110);
    snapshot_label = lv_label_create(screen);
    lv_label_set_text(snapshot_label, "Waiting for App...");
    lv_obj_align(snapshot_label, LV_ALIGN_TOP_MID, 0, 128);
    drink_label = lv_label_create(screen);
    lv_label_set_text(drink_label, "FSM starting...");
    lv_obj_align(drink_label, LV_ALIGN_TOP_MID, 0, 148);
    drink_button(screen, "DRINK", 20, DIAG_EVENT_CONFIRM);
    drink_button(screen, "SNOOZE", 125, DIAG_EVENT_SNOOZE);
    lv_obj_t *coords = lv_label_create(screen);
    lv_label_set_text(coords, "Tap background");
    lv_obj_align(coords, LV_ALIGN_TOP_MID, 0, 211);
    lv_obj_add_event_cb(screen, show_touch, LV_EVENT_PRESSED, coords);
    stack_label = lv_label_create(screen);
    lv_label_set_text(stack_label, "UI ... App ...");
    lv_obj_set_style_text_color(stack_label, lv_color_hex(0x6EE7CF), 0);
    lv_obj_align(stack_label, LV_ALIGN_TOP_MID, 0, 230);
    lv_obj_t *value = lv_label_create(screen);
    lv_obj_align(value, LV_ALIGN_TOP_MID, 0, 250);
    lv_obj_t *slider = lv_slider_create(screen);
    lv_slider_set_range(slider, 10, 100);
    lv_slider_set_value(slider, LCD_Backlight, LV_ANIM_OFF);
    lv_obj_set_size(slider, 180, 14);
    lv_obj_align(slider, LV_ALIGN_TOP_MID, 0, 288);
    lv_obj_add_event_cb(slider, brightness_changed, LV_EVENT_VALUE_CHANGED, value);
    lv_event_send(slider, LV_EVENT_VALUE_CHANGED, NULL);
}

/**
 * @brief Run the LVGL loop, receive snapshots, and sample resources.
 * @param[in] arg Unused task argument.
 * @note Runs continuously; this task owns runtime LVGL updates.
 */
static void ui_task(void *arg)
{
    (void)arg;
    create_test_screen();
    int64_t next_power = 0, next_sample = 0, next_report = 0;
    for (;;) {
        diag_snapshot_t received;
        if (xQueueReceive(diag_latest, &received, 0) == pdTRUE) {
            bool changed = received.processed != latest.processed;
            latest = received;
            if (latest.has_confirm_result &&
                confirm_guard_acknowledge(&confirmation_guard, latest.confirm_sequence)) {
                lv_label_set_text(status_label, latest.confirm_result == DRINK_FSM_OK ?
                                  "App: accepted" : "App: ignored or invalid");
                ESP_LOGI(TAG, "confirmation acknowledged seq=%lu result=%d",
                         (unsigned long)latest.confirm_sequence, latest.confirm_result);
            }
            lv_label_set_text_fmt(snapshot_label, "T %lus  done %lu  seq %lu",
                                  (unsigned long)latest.seconds, (unsigned long)latest.processed,
                                  (unsigned long)latest.last_sequence);
            if (changed && latest.last_kind != DIAG_EVENT_PING)
                lv_label_set_text(status_label, latest.result == DRINK_FSM_OK ? "App: accepted" : "App: ignored or invalid");
            const char *phase = latest.drink.phase == DRINK_FSM_COUNTING ? "COUNT" :
                                latest.drink.phase == DRINK_FSM_REMINDING ? "ALERT" : "SNOOZE";
            lv_label_set_text_fmt(drink_label, "%s  R%lu  drinks %lu", phase,
                                  (unsigned long)latest.drink.round,
                                  (unsigned long)latest.drink.confirmed_count);
            if (changed) ESP_LOGI(TAG, "ui applied seq=%lu total_us=%lld", (unsigned long)latest.last_sequence,
                                  (long long)(esp_timer_get_time() - latest.sent_us));
        }
        lv_timer_handler();
        int64_t now = esp_timer_get_time();
        if (now >= next_power) { PWR_Loop(); next_power = now + 100000; }
        if (now >= next_sample) {
            bool periodic = now >= next_report;
            report_memory(periodic);
            next_sample = now + 1000000;
            if (periodic) next_report = now + 10000000;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}

/**
 * @brief Initialize board peripherals and queues, then start App and UI tasks.
 */
void app_main(void)
{
    PWR_Init();
    LCD_Init();
    LVGL_Init();
    ESP_ERROR_CHECK(diag_comm_init() ? ESP_OK : ESP_ERR_NO_MEM);
    BaseType_t created = xTaskCreatePinnedToCore(diag_app_task, "app", APP_STACK_BYTES, NULL, 3, NULL, 0);
    ESP_ERROR_CHECK(created == pdPASS ? ESP_OK : ESP_ERR_NO_MEM);
    created = xTaskCreatePinnedToCore(ui_task, "ui", UI_STACK_BYTES, NULL, 2, NULL, 0);
    ESP_ERROR_CHECK(created == pdPASS ? ESP_OK : ESP_ERR_NO_MEM);
}
