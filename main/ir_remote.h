/**
 * @file ir_remote.h
 * @brief 红外发射 / 学习模块 (RMT 硬件外设)
 *
 * - 发射: 使用 RMT TX + 38kHz 载波, 按学习到的电平序列原样回放
 * - 学习: 使用 RMT RX 捕获接收头解调后的电平序列, 转为交替的 us 时长
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "cfg_store.h"

typedef enum {
    IR_LEARN_IDLE = 0,    /* 空闲 */
    IR_LEARN_WAITING = 1, /* 正在等待遥控器信号 */
    IR_LEARN_SUCCESS = 2, /* 学习成功并已保存 */
    IR_LEARN_FAILED = 3,  /* 学习失败(超时/信号无效) */
} ir_learn_state_t;

typedef struct {
    ir_learn_state_t state;
    ir_code_id_t     target;      /* 本次学习的通道 */
    uint16_t         count;       /* 学习到的电平段数 */
    char             message[96]; /* 状态描述, 用于页面展示 */
} ir_learn_status_t;

/** 初始化 RMT 发射与接收通道 */
esp_err_t ir_remote_init(void);

/** 发射指定通道已学习的红外码(阻塞至发送完成) */
esp_err_t ir_remote_send(ir_code_id_t id);

/** 异步启动一次学习; 立即返回, 进度通过 ir_remote_get_learn_status() 查询 */
esp_err_t ir_remote_start_learn(ir_code_id_t id);

/** 读取学习状态副本 */
void ir_remote_get_learn_status(ir_learn_status_t *out);
