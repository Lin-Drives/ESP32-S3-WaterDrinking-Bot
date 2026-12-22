# M2.1: keep the vendor examples on disk but out of the offline firmware.
idf_component_register(
    SRCS
        "main.c"
        "app/diag_comm.c"
        "app/confirm_guard.c"
        "app/drink_confirmation.c"
        "app/drink_clock.c"
        "app/drink_clock_ble.c"
        "app/drink_record_date.c"
        "app/drink_history.c"
        "app/drink_history_nvs.c"
        "app/drink_rtc.c"
        "app/drink_fsm.c"
        "app/drink_settings.c"
        "app/drink_intake.c"
        "app/drink_power.c"
        "app/drink_power_board.c"
        "app/drink_timer_store.c"
        "ui/drink_ui.c"
        "ui/drink_ui_flow.c"
        "ui/gudu.c"
        "ui/drink_font.c"
        "LCD_Driver/Vernon_ST7789T/Vernon_ST7789T.c"
        "LCD_Driver/ST7789.c"
        "Touch_Driver/esp_lcd_touch/esp_lcd_touch.c"
        "Touch_Driver/CST328.c"
        "LVGL_Driver/LVGL_Driver.c"
        "I2C_Driver/I2C_Driver.c"
    INCLUDE_DIRS
        "."
        "app"
        "I2C_Driver"
        "ui"
        "LCD_Driver"
        "LCD_Driver/Vernon_ST7789T"
        "Touch_Driver"
        "Touch_Driver/esp_lcd_touch"
        "LVGL_Driver"
    PRIV_REQUIRES bt driver esp_adc nvs_flash
)

if(CONFIG_GUDU_SPRITES)
    target_sources(${COMPONENT_LIB} PRIVATE "ui/gudu_assets.c")
endif()
