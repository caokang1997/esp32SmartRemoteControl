/**
 * @file cfg_store.h
 * @brief 业务配置(红外码 + 定时)的数据模型与 NVS 持久化接口
 *
 * 配置以单个 blob 形式存储在 NVS 中, 读写均由模块内部互斥锁保护,
 * 上层(HTTP 服务 / 定时任务 / 红外模块)通过接口获取副本即可。
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "app_config.h"

/* 红外通道编号: 0=关机码, 1=开机码 */
typedef enum {
    IR_CODE_OFF = 0,
    IR_CODE_ON  = 1,
    IR_CODE_MAX,
} ir_code_id_t;

/* 一路红外码: 交替的 mark/space 电平持续时间(us), 从 mark 开始 */
typedef struct {
    uint16_t count;
    uint16_t dur[APP_IR_MAX_DURATIONS];
} ir_code_t;

/* 一个定时时段: 每天固定时刻开机 / 关机 */
typedef struct {
    bool    enabled;
    uint8_t days;      /* bit0=周日 ... bit6=周六, 与 struct tm 的 tm_wday 对齐 */
    uint8_t on_hour;
    uint8_t on_min;
    uint8_t off_hour;
    uint8_t off_min;
} ac_schedule_t;

/* 全部需要持久化的配置 */
typedef struct {
    uint32_t      magic;
    uint16_t      version;
    uint8_t       schedule_count;  /* 实际使用的时段数量 */
    uint8_t       reserved;
    bool          schedule_enabled;
    ir_code_t     codes[IR_CODE_MAX];
    ac_schedule_t schedules[APP_MAX_SCHEDULES];
} app_config_t;

/** 初始化 NVS 并加载配置(无有效数据时使用默认值) */
esp_err_t cfg_store_init(void);

/** 获取当前配置副本 */
esp_err_t cfg_store_get(app_config_t *out);

/** 保存一路学习到的红外码并落盘 */
esp_err_t cfg_store_set_code(ir_code_id_t id, const uint16_t *dur, uint16_t count);

/** 清除一路红外码 */
esp_err_t cfg_store_clear_code(ir_code_id_t id);

/** 保存定时配置(整体覆盖) */
esp_err_t cfg_store_set_schedules(bool enabled, const ac_schedule_t *list, int count);

/** 通道名称(用于日志) */
const char *cfg_code_name(ir_code_id_t id);
