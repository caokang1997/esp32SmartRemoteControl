/**
 * @file sched_task.h
 * @brief 定时开关调度
 */
#pragma once

#include "esp_err.h"

/** 启动定时调度任务(500ms 轮询, 每分钟最多触发一次) */
esp_err_t sched_task_start(void);
