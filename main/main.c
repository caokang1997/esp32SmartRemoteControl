/**
 * @file main.c
 * @brief 程序入口: 按依赖顺序初始化各功能模块
 */
#include <stdint.h>

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "app_config.h"
#include "button_monitor.h"
#include "cfg_store.h"
#include "ir_remote.h"
#include "rtc_ds3231.h"
#include "sched_task.h"
#include "status_led.h"
#include "time_keeper.h"
#include "web_server.h"
#include "wifi_ap.h"

static const char *TAG = "main";

/**
 * @brief BOOT 键长按 5 秒: 关闭 / 开启热点
 *
 * 关闭热点时一并停止 HTTP 服务, 设备继续走时与执行定时任务;
 * 再次长按即可重新开启, 无需重启。
 */
static void on_boot_long_press(void)
{
    if (wifi_ap_is_running()) {
        web_server_stop();
        wifi_ap_stop();
        ESP_LOGW(TAG, "热点已关闭(长按 BOOT 5 秒可重新开启)");
        return;
    }

    if (wifi_ap_start() == ESP_OK) {
        web_server_start();
        ESP_LOGI(TAG, "热点已开启, 手机连接后访问 http://192.168.4.1");
    } else {
        ESP_LOGE(TAG, "热点开启失败");
    }
}

/** 发射任务: 异步执行, 避免连发多帧阻塞按键监测任务 */
static void ir_send_task(void *arg)
{
    const ir_code_id_t id = (ir_code_id_t)(uintptr_t)arg;
    esp_err_t err = ir_remote_send(id);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "按键触发发射%s失败: %s", cfg_code_name(id), esp_err_to_name(err));
    }
    vTaskDelete(NULL);
}

static void trigger_send(ir_code_id_t id)
{
    if (xTaskCreate(ir_send_task, "ir_key_tx", 3072, (void *)(uintptr_t)id, 5, NULL) != pdPASS) {
        ESP_LOGW(TAG, "创建发射任务失败");
    }
}

static void on_boot_single_click(void)
{
    ESP_LOGI(TAG, "BOOT 单击: 发射开机码");
    trigger_send(IR_CODE_ON);
}

static void on_boot_double_click(void)
{
    ESP_LOGI(TAG, "BOOT 双击: 发射关机码");
    trigger_send(IR_CODE_OFF);
}

void app_main(void)
{
    ESP_LOGI(TAG, "========== ESP32 空调红外遥控器 ==========");

    /* 1. 配置存储(NVS) */
    ESP_ERROR_CHECK(cfg_store_init());

    /* 2. 红外收发(RMT) */
    ESP_ERROR_CHECK(ir_remote_init());

    /* 3. 外部时钟(缺失不影响运行, 仅失去掉电保持能力) */
    if (rtc_ds3231_init() != ESP_OK) {
        ESP_LOGW(TAG, "RTC 初始化失败, 继续启动");
    }
    time_keeper_init();

    /* 4. 热点与配置页面: 上电默认不开启, 需要时长按 BOOT 键开启 */
    ESP_LOGI(TAG, "热点默认关闭, 长按 BOOT 键 %d 秒可开启热点与配置页面",
             APP_BOOT_LONG_PRESS_MS / 1000);

    /* 5. 定时调度 */
    ESP_ERROR_CHECK(sched_task_start());

    /* 6. BOOT 单击开机 / 双击关机 / 长按切换热点 + 状态灯 */
    const boot_button_cbs_t btn_cbs = {
        .single_click = on_boot_single_click,
        .double_click = on_boot_double_click,
        .long_press   = on_boot_long_press,
    };
    ESP_ERROR_CHECK(button_monitor_start(&btn_cbs));
    ESP_ERROR_CHECK(status_led_start());
}
