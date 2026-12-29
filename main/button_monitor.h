/**
 * @file button_monitor.h
 * @brief BOOT 按键监测(GPIO0, 低有效)
 *
 * BOOT 键在上电复位时用于进入下载模式; 固件运行期间:
 *   - 单击: 发射开机码
 *   - 双击: 发射关机码
 *   - 长按 5 秒: 切换热点
 */
#pragma once

#include "esp_err.h"

typedef void (*boot_button_cb_t)(void);

typedef struct {
    boot_button_cb_t single_click; /* 单击回调 */
    boot_button_cb_t double_click; /* 双击回调 */
    boot_button_cb_t long_press;   /* 长按回调 */
} boot_button_cbs_t;

/** 启动按键监测任务 */
esp_err_t button_monitor_start(const boot_button_cbs_t *cbs);
