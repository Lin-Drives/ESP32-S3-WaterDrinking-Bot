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
        "app/drink_voice.c"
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
    PRIV_REQUIRES bt driver esp_adc esp_driver_i2s nvs_flash
        esp_wifi esp_netif esp_event esp_http_server esp_hw_support json
)

if(CONFIG_GUDU_WIFI_LAN)
    target_sources(${COMPONENT_LIB} PRIVATE
        "app/drink_wifi.c" "app/drink_lan_app.c" "app/drink_lan_http.c")
    target_add_binary_data(${COMPONENT_LIB} "${CMAKE_CURRENT_LIST_DIR}/web/lan_phone.html" TEXT)
    target_add_binary_data(${COMPONENT_LIB} "${CMAKE_CURRENT_LIST_DIR}/web/lan_phone.js" TEXT)
endif()

if(CONFIG_GUDU_SPRITES)
    target_sources(${COMPONENT_LIB} PRIVATE "ui/gudu_assets.c")
endif()

set(GUDU_REMINDER_PCM "${CMAKE_CURRENT_LIST_DIR}/voice/gudu_reminder.pcm" CACHE FILEPATH
    "Short reminder in raw mono 16000 Hz signed 16-bit little-endian PCM")
if(EXISTS "${GUDU_REMINDER_PCM}")
    file(SIZE "${GUDU_REMINDER_PCM}" gudu_prompt_bytes)
    math(EXPR gudu_prompt_remainder "${gudu_prompt_bytes} % 2")
    if(gudu_prompt_bytes LESS 2 OR gudu_prompt_bytes GREATER 128000 OR gudu_prompt_remainder)
        message(FATAL_ERROR "Reminder PCM must contain 1 to 64000 complete mono samples")
    endif()
    configure_file("${GUDU_REMINDER_PCM}" "${CMAKE_CURRENT_BINARY_DIR}/gudu_reminder.pcm" COPYONLY)
    target_add_binary_data(${COMPONENT_LIB} "${CMAKE_CURRENT_BINARY_DIR}/gudu_reminder.pcm" BINARY)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE DRINK_VOICE_PLAYBACK)
endif()
