#include "ST7789.h"
#include "PCF85063.h"
#include "QMI8658.h"
#include "SD_MMC.h"
#include "Wireless.h"
#include "LVGL_Example.h"
#include "BAT_Driver.h"
#include "PWR_Key.h"
#include "PCM5101.h"

#include "esp_lcd_touch.h"   //for touch pannel

// 日志标签
static const char *TAG = "CST328_Monitor";

void Driver_Loop(void *parameter)
{
    Wireless_Init();
    while(1)
    {
        QMI8658_Loop();
        PCF85063_Loop();
        BAT_Get_Volts();
        PWR_Loop();
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    vTaskDelete(NULL);
}
void Driver_Init(void)
{
    PWR_Init();
    BAT_Init();
    I2C_Init();
    PCF85063_Init();
    QMI8658_Init();
    Flash_Searching();
    xTaskCreatePinnedToCore(
        Driver_Loop, 
        "Other Driver task",
        4096, 
        NULL, 
        3, 
        NULL, 
        0);
}

void touch_monitor_task(void *parameter) {
    // 存储触摸点信息（CST328支持单点触摸）
    
    bool last_touched = false;
    uint16_t touch_point_x[5];
    uint16_t touch_point_y[5];
    uint16_t touch_strength;
    uint8_t touch_point_num;
    uint8_t touch_point_max_num = 5; //显式传递5，支持5个触摸点

    while (1) {
        // 读取触摸数据
        esp_err_t ret = esp_lcd_touch_read_data(tp);  //调用通用框架读取函数
        if (ret != ESP_OK) {
            ESP_LOGI(TAG, "触摸数据读取失败");
        }

        //esp_lcd_touch_get_coordinates(tp, &touch_point_x, &touch_point_y, &touch_strength, &touch_point_num, touch_point_max_num); //single point
        esp_lcd_touch_get_coordinates(tp, touch_point_x, touch_point_y, &touch_strength, &touch_point_num, touch_point_max_num);  //multi points

        if (touch_point_num > 0)
        {
            // 触摸按下或持续触摸
            ESP_LOGI(TAG, "识别触摸点数量: num=%d", touch_point_num);
            ESP_LOGI(TAG, "触摸坐标1: X=%d, Y=%d", touch_point_x[0], touch_point_y[0]);
            //ESP_LOGI(TAG, "触摸坐标2: X=%d, Y=%d", touch_point_x[1], touch_point_y[1]);
            //ESP_LOGI(TAG, "触摸坐标3: X=%d, Y=%d", touch_point_x[2], touch_point_y[2]);
            //ESP_LOGI(TAG, "触摸坐标4: X=%d, Y=%d", touch_point_x[3], touch_point_y[3]);
            //ESP_LOGI(TAG, "触摸坐标5: X=%d, Y=%d", touch_point_x[4], touch_point_y[4]);
            last_touched = true;
        }
        else if (last_touched)
        {
            // 触摸释放（仅在状态变化时输出）
            ESP_LOGI(TAG, "触摸已释放");
            last_touched = false;            
        }

        vTaskDelay(50 / portTICK_PERIOD_MS);
        //vTaskDelay(100 / portTICK_PERIOD_MS);
    }
}

// 在应用初始化中调用此函数启动触摸监测
void start_touch_monitor() {
    // 创建触摸监测任务
    xTaskCreatePinnedToCore(
        touch_monitor_task,    // 任务函数
        "touch_monitor",       // 任务名称
        4096,                  // 任务栈大小
        NULL,                  // 传递参数
        1,                     // 任务优先级
        NULL,                  // 任务句柄
        0                      // 运行的CPU核心（0或1）
    );
    //ESP_LOGI(TAG, "触摸监测任务已启动");
}

void lvgl_task(void *parameter) {
    while (1) {
        lv_timer_handler();  // 处理 LVGL 定时器（含渲染）
        vTaskDelay(10 / portTICK_PERIOD_MS);
        //vTaskDelay(pdMS_TO_TICKS(5));  // 短延时，释放 CPU 给 IDLE0
    }

    // while (1) {
    //     // 记录 LVGL 处理开始时间
    //     int64_t start = esp_timer_get_time();
        
    //     // 处理 LVGL 定时器和渲染（核心函数）
    //     lv_timer_handler();
        
    //     // 计算 LVGL 处理耗时
    //     int64_t cost = esp_timer_get_time() - start;
        
    //     // 若耗时超过 10ms，强制释放 CPU 给 IDLE0
    //     if (cost < 10000) {  // 10000 微秒 = 10ms
    //         vTaskDelay(pdMS_TO_TICKS(1));  // 短延时，确保 IDLE0 执行
    //     } else {
    //         // 若单次处理已超 10ms，直接释放 CPU（避免累积超时）
    //         vTaskDelay(0);  // 触发任务调度，不实际延时
    //     }
    // }
}

void lvgl_task_monitor() {
    // 创建触摸监测任务
    xTaskCreatePinnedToCore(
        lvgl_task,    // 任务函数
        "lvgl_task_monitor",       // 任务名称
        4096,                  // 任务栈大小
        NULL,                  // 传递参数
        2,                     // 任务优先级
        NULL,                  // 任务句柄
        0                      // 运行的CPU核心（0或1）
    );
    //ESP_LOGI(TAG, "触摸监测任务已启动");
}

void app_main(void)
{
    //char stats_buf[1024];  //tasks time consume test

    Driver_Init();

    SD_Init();
    LCD_Init();
    Audio_Init();
    // Play_Music("/sdcard","AAA.mp3");
    LVGL_Init();   // returns the screen object

/********************* Demo *********************/
    Lvgl_Example1();
    // lv_demo_widgets();
    // lv_demo_keypad_encoder();
    // lv_demo_benchmark();
    // lv_demo_stress();
    // lv_demo_music();

    //while (1) {
        //int64_t start = esp_timer_get_time(); //time consume start
        // raise the task priority of LVGL and/or reduce the handler period can improve the performance
        //vTaskDelay(pdMS_TO_TICKS(10));
        // The task running lv_timer_handler should have lower priority than that running `lv_tick_inc`
        //lv_timer_handler();  
        //xTaskCreatePinnedToCore(lvgl_task, "lvgl_task", 4096, NULL, 2, NULL, 0);

        // 启动触摸监测
        //start_touch_monitor();
        // 启动LVGL任务
        lvgl_task_monitor();

        // int64_t cost = (esp_timer_get_time()) - start;
        // if (cost > 1000000) {  // 若耗时超过 1s，打印警告
        //     ESP_LOGW(TAG, "main task logic cost too long: %lld ms", cost/1000);
        // }
        
        // vTaskGetRunTimeStats(stats_buf);
        // ESP_LOGI(TAG, "Task stats:\n%s", stats_buf);   //会一直循环输出，占用core0资源
    //}
}






