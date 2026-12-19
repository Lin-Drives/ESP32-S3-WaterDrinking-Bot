#include "LVGL_Driver.h"
#include "esp_heap_caps.h"

#include "LVGL_Probe.h"

static const char *TAG_LVGL = "LVGL";

lv_disp_draw_buf_t disp_buf;                                                 // contains internal graphic buffer(s) called draw buffer(s)
lv_disp_drv_t disp_drv;                                                      // contains callback functions
lv_indev_drv_t indev_drv;

static portMUX_TYPE probe_lock = portMUX_INITIALIZER_UNLOCKED;
static lvgl_probe_mark_t next_mark;
static lvgl_probe_sample_t in_flight = {.complete_us = -1};
static lvgl_probe_sample_t completed;
static bool sample_ready;
static int64_t touch_edge_us;
static unsigned refresh_chunks;
static unsigned refresh_pixels;

/** @brief Return the timestamp of the last successful input state change.
 * @return Monotonic microseconds, or zero before the first edge.
 */
int64_t lvgl_probe_touch_edge(void)
{
    return touch_edge_us;
}

/**
 * @brief Attach page or motion information to the next refresh submission.
 * @param[in] mark Fields to merge with a pending mark.
 */
void lvgl_probe_mark(lvgl_probe_mark_t mark)
{
    if (mark.page_us != 0) {
        // A new screen replaces any pose waiting to be flushed on the previous screen.
        next_mark = mark;
    } else if (mark.motion != 0) {
        next_mark.motion = mark.motion;
        next_mark.motion_start_ms = mark.motion_start_ms;
    }
}

/**
 * @brief Copy the completed tagged refresh to the UI task.
 * @param[out] sample Destination for the sample.
 * @return True if a new sample was copied.
 */
bool lvgl_probe_read(lvgl_probe_sample_t *sample)
{
    portENTER_CRITICAL(&probe_lock);
    bool ready = sample_ready;
    if (ready) {
        *sample = completed;
        sample_ready = false;
    }
    portEXIT_CRITICAL(&probe_lock);
    return ready;
}

void example_increase_lvgl_tick(void *arg)
{
    /* Tell LVGL how many milliseconds has elapsed */
    lv_tick_inc(EXAMPLE_LVGL_TICK_PERIOD_MS);
}

bool example_notify_lvgl_flush_ready(esp_lcd_panel_io_handle_t panel_io, esp_lcd_panel_io_event_data_t *edata, void *user_ctx)
{
    lv_disp_drv_t *disp_driver = (lv_disp_drv_t *)user_ctx;
    if (lv_disp_flush_is_last(disp_driver)) {
        portENTER_CRITICAL_ISR(&probe_lock);
        if (in_flight.complete_us == 0) {
            completed = in_flight;
            completed.complete_us = esp_timer_get_time();
            in_flight.complete_us = -1;
            sample_ready = true;
        }
        portEXIT_CRITICAL_ISR(&probe_lock);
    }
    lv_disp_flush_ready(disp_driver);
    return false;
}

void example_lvgl_flush_cb(lv_disp_drv_t *drv, const lv_area_t *area, lv_color_t *color_map)
{
    esp_lcd_panel_handle_t panel_handle = (esp_lcd_panel_handle_t) drv->user_data;
    int offsetx1 = area->x1;
    int offsetx2 = area->x2;
    int offsety1 = area->y1;
    int offsety2 = area->y2;
    ++refresh_chunks;
    refresh_pixels += (unsigned)lv_area_get_size(area);
    if (lv_disp_flush_is_last(drv)) {
        if (next_mark.page_us != 0 || next_mark.stress || next_mark.motion != 0) {
            // LVGL waits for the previous transfer before submitting this block.
            portENTER_CRITICAL(&probe_lock);
            in_flight = (lvgl_probe_sample_t){
                .mark = next_mark, .chunks = refresh_chunks, .pixels = refresh_pixels,
            };
            portEXIT_CRITICAL(&probe_lock);
            next_mark = (lvgl_probe_mark_t){0};
        }
        refresh_chunks = 0;
        refresh_pixels = 0;
    }
    // copy a buffer's content to a specific area of the display
    ESP_ERROR_CHECK(esp_lcd_panel_draw_bitmap(panel_handle, offsetx1 + Offset_X,
        offsety1 + Offset_Y, offsetx2 + Offset_X + 1, offsety2 + Offset_Y + 1, color_map));
}

/*Read the touchpad*/
void example_touchpad_read( lv_indev_drv_t * drv, lv_indev_data_t * data )
{
    uint16_t touchpad_x[5] = {0};
    uint16_t touchpad_y[5] = {0};
    uint8_t touchpad_cnt = 0;

    /* Read touch controller data */
    static lv_indev_state_t last_state = LV_INDEV_STATE_REL;
    if (esp_lcd_touch_read_data(drv->user_data) != ESP_OK) {
        data->state = last_state;
        return;
    }

    /* Get coordinates */
    bool touchpad_pressed = esp_lcd_touch_get_coordinates(drv->user_data, touchpad_x, touchpad_y, NULL, &touchpad_cnt, 5);

    // printf("CCCCCCCCCCCCC=%d  \r\n",touchpad_cnt);
    if (touchpad_pressed && touchpad_cnt > 0) {
        data->point.x = touchpad_x[0];
        data->point.y = touchpad_y[0];
        data->state = LV_INDEV_STATE_PR;
        // printf("X=%u Y=%u num=%d \r\n", data->point.x, data->point.y,touchpad_cnt);
    } else {
        data->state = LV_INDEV_STATE_REL;
    }
    if (data->state != last_state) touch_edge_us = esp_timer_get_time();
    last_state = data->state;
}
/* Rotate display and touch, when rotated screen in LVGL. Called when driver parameters are updated. */
void example_lvgl_port_update_callback(lv_disp_drv_t *drv)
{
    esp_lcd_panel_handle_t panel_handle = (esp_lcd_panel_handle_t) drv->user_data;

    switch (drv->rotated) {
    case LV_DISP_ROT_NONE:
        // Rotate LCD display
        esp_lcd_panel_swap_xy(panel_handle, false);
        esp_lcd_panel_mirror(panel_handle, true, false);
        break;
    case LV_DISP_ROT_90:
        // Rotate LCD display
        esp_lcd_panel_swap_xy(panel_handle, true);
        esp_lcd_panel_mirror(panel_handle, true, true);
        break;
    case LV_DISP_ROT_180:
        // Rotate LCD display
        esp_lcd_panel_swap_xy(panel_handle, false);
        esp_lcd_panel_mirror(panel_handle, false, true);
        break;
    case LV_DISP_ROT_270:
        // Rotate LCD display
        esp_lcd_panel_swap_xy(panel_handle, true);
        esp_lcd_panel_mirror(panel_handle, false, false);
        break;
    }
}

//////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
lv_disp_t *disp;
void LVGL_Init(void)
{
    ESP_LOGI(TAG_LVGL, "Initialize LVGL library");
    lv_init();
    
    // LVGL counts pixels, the allocator counts bytes.
    const size_t bytes = LVGL_DRAW_PIXELS * sizeof(lv_color_t);
    const uint32_t caps = MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL;
    lv_color_t *buf1 = heap_caps_malloc(bytes, caps);
    lv_color_t *buf2 = heap_caps_malloc(bytes, caps);
    ESP_ERROR_CHECK(buf1 && buf2 ? ESP_OK : ESP_ERR_NO_MEM);
    lv_disp_draw_buf_init(&disp_buf, buf1, buf2, LVGL_DRAW_PIXELS);
    ESP_LOGI(TAG_LVGL, "DMA draw buffers: 2 x %zu bytes, %d rows", bytes, LVGL_DRAW_ROWS);

    ESP_LOGI(TAG_LVGL, "Register display driver to LVGL");
    lv_disp_drv_init(&disp_drv);                                                                        // Create a new screen object and initialize the associated device
    disp_drv.hor_res = EXAMPLE_LCD_H_RES;             
    disp_drv.ver_res = EXAMPLE_LCD_V_RES;                                                     // Horizontal pixel count
    // disp_drv.rotated = LV_DISP_ROT_90; // 图像旋转                                                            // Vertical axis pixel count
    disp_drv.flush_cb = example_lvgl_flush_cb;                                                          // Function : copy a buffer's content to a specific area of the display
    disp_drv.drv_update_cb = example_lvgl_port_update_callback;                                         // Function : Rotate display and touch, when rotated screen in LVGL. Called when driver parameters are updated. 
    disp_drv.draw_buf = &disp_buf;                                                                      // LVGL will use this buffer(s) to draw the screens contents
    disp_drv.user_data = panel_handle;                
    ESP_LOGI(TAG_LVGL,"Register display indev to LVGL");                                                  // Custom display driver user data
    disp = lv_disp_drv_register(&disp_drv);     
    
    lv_indev_drv_init ( &indev_drv );
    indev_drv.type = LV_INDEV_TYPE_POINTER;
    indev_drv.disp = disp;
    indev_drv.read_cb = example_touchpad_read;
    indev_drv.user_data = tp;
    lv_indev_drv_register( &indev_drv );

    /********************* LVGL *********************/
    ESP_LOGI(TAG_LVGL, "Install LVGL tick timer");
    // Tick interface for LVGL (using esp_timer to generate 2ms periodic event)
    const esp_timer_create_args_t lvgl_tick_timer_args = {
        .callback = &example_increase_lvgl_tick,
        .name = "lvgl_tick"
    };
    
    esp_timer_handle_t lvgl_tick_timer = NULL;
    ESP_ERROR_CHECK(esp_timer_create(&lvgl_tick_timer_args, &lvgl_tick_timer));
    ESP_ERROR_CHECK(esp_timer_start_periodic(lvgl_tick_timer, EXAMPLE_LVGL_TICK_PERIOD_MS * 1000));

}
