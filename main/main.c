/**
 * @file main.c
 * @brief 程序入口: 按依赖顺序初始化各功能模块
 */
#include "esp_log.h"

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

    /* 6. BOOT 长按切换热点 + 状态灯 */
    ESP_ERROR_CHECK(button_monitor_start(on_boot_long_press));
    ESP_ERROR_CHECK(status_led_start());
}
