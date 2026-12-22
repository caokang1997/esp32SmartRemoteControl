/**
 * @file status_led.h
 * @brief 状态指示灯
 *
 * 热点开启: 常亮; 热点关闭: 熄灭; 红外学习: 闪烁。
 */
#pragma once

#include "esp_err.h"

/** 启动状态灯任务 */
esp_err_t status_led_start(void);
