/** @file
 * @brief Initialize the board and start the offline App and UI tasks.
 */
#include "LVGL_Driver.h"

#include "diag_comm.h"
#include "drink_power_board.h"
#include "drink_ui.h"
#include "drink_voice.h"

/**
 * @brief Initialize board peripherals and queues, then start the application tasks.
 */
void app_main(void)
{
    drink_power_hold_init();
    LCD_Init();
    ESP_ERROR_CHECK(diag_comm_init() ? ESP_OK : ESP_ERR_NO_MEM);
    drink_voice_init();
    BaseType_t created = xTaskCreatePinnedToCore(diag_app_task, "app", DRINK_APP_STACK_BYTES, NULL, 3, NULL, 0);
    ESP_ERROR_CHECK(created == pdPASS ? ESP_OK : ESP_ERR_NO_MEM);
    created = xTaskCreatePinnedToCore(drink_ui_task, "ui", DRINK_UI_STACK_BYTES, NULL, 2, NULL, 0);
    ESP_ERROR_CHECK(created == pdPASS ? ESP_OK : ESP_ERR_NO_MEM);
}
