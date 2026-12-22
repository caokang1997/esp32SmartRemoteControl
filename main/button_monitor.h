/**
 * @file button_monitor.h
 * @brief BOOT 按键监测(GPIO0, 低有效)
 *
 * BOOT 键在上电复位时用于进入下载模式; 固件运行期间长按 5 秒可切换热点。
 */
#pragma once

#include "esp_err.h"

typedef void (*boot_button_cb_t)(void);

/** 启动按键监测任务, 长按触发回调 */
esp_err_t button_monitor_start(boot_button_cb_t long_press_cb);
