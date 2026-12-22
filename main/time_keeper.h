/**
 * @file time_keeper.h
 * @brief 系统时间管理: 启动时从 RTC 恢复, 页面同步手机时间
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <time.h>

#include "esp_err.h"

/** 设置时区, 并在 RTC 在线时恢复系统时间 */
esp_err_t time_keeper_init(void);

/** 系统时间是否已校准(用于定时任务判断) */
bool time_keeper_is_valid(void);

/** 同步时间: 写入系统时间与 RTC */
esp_err_t time_keeper_set_epoch(time_t epoch);

/** 获取当前 UTC 时间与本地时间 */
esp_err_t time_keeper_now(struct tm *local_out, time_t *epoch_out);
