/**
 * @file rtc_ds3231.h
 * @brief DS3231 高精度时钟芯片驱动(仅用 I2C 读写时间寄存器)
 *
 * 芯片由纽扣电池供电, 主电源掉电后继续走时; 芯片内时间为 UTC。
 */
#pragma once

#include <stdbool.h>
#include <time.h>

#include "esp_err.h"

/** 初始化 I2C 总线并探测芯片(未检测到也返回 ESP_OK, 仅影响时间掉电保持) */
esp_err_t rtc_ds3231_init(void);

/** 芯片是否在线 */
bool rtc_ds3231_is_present(void);

/**
 * @brief 读取芯片时间
 * @param out        输出的 UTC 时间
 * @param time_valid 时间是否可信(OSF 标志/数值范围检查)
 */
esp_err_t rtc_ds3231_read(struct tm *out, bool *time_valid);

/** 写入 UTC 时间并清除停振标志 */
esp_err_t rtc_ds3231_write(const struct tm *t);
