/** @file
 * @brief Test board and FreeRTOS declarations for the headless LVGL fixture.
 */
#pragma once

#include "host_sdk.h"
#include "lvgl.h"

#define pdPASS pdTRUE
#define pdMS_TO_TICKS(ms) ((ms) / portTICK_PERIOD_MS)
#define MALLOC_CAP_INTERNAL 1
#define MALLOC_CAP_8BIT 2
#define MALLOC_CAP_DMA 4
#define MALLOC_CAP_SPIRAM 8

extern uint8_t LCD_Backlight;

/** @brief Initialize the host display and pointer. */
void LVGL_Init(void);

/** @brief Stub for board power-button polling. */
void PWR_Loop(void);

/**
 * @brief Stub for applying backlight PWM.
 * @param[in] value Requested brightness percentage.
 */
void Set_Backlight(uint8_t value);

/** @brief Stub for pausing App execution during a FIFO burst. */
void vTaskSuspendAll(void);

/**
 * @brief Stub for resuming App execution after a burst.
 * @return True when a task was resumed.
 */
int xTaskResumeAll(void);

/**
 * @brief Stub for delay in the firmware task.
 * @param[in] ticks Number of ticks.
 */
void vTaskDelay(TickType_t ticks);

/**
 * @brief Capture a nonblocking UI event.
 * @param[in] queue Event queue.
 * @param[in] item Event to capture.
 * @param[in] wait Must be zero.
 * @return True for an accepted event.
 */
int xQueueSend(QueueHandle_t queue, const void *item, TickType_t wait);

/**
 * @brief Supply a synthetic free memory watermark.
 * @param[in] caps Heap capability flags.
 * @return Fixed free memory.
 */
size_t heap_caps_get_minimum_free_size(uint32_t caps);

/**
 * @brief Supply a synthetic free block measurement.
 * @param[in] caps Heap capability flags.
 * @return Fixed contiguous space.
 */
size_t heap_caps_get_largest_free_block(uint32_t caps);

/**
 * @brief Supply a synthetic current free heap.
 * @param[in] caps Heap capability flags.
 * @return Fixed free memory.
 */
size_t heap_caps_get_free_size(uint32_t caps);
