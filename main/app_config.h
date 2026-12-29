/**
 * @file app_config.h
 * @brief 全局硬件引脚与业务参数配置
 *
 * 参考接线(ESP-WROOM-32E):
 *   红外发射: GPIO4  -> 三极管基极(限流电阻), 红外 LED 串限流电阻接 5V
 *   红外接收: GPIO14 <- TSOP4838/HS0038 OUT, 接收头 VCC/GND 就近加 100nF 去耦
 *   时钟芯片: GPIO21(SDA)/GPIO22(SCL) -> DS3231, 需 4.7k 上拉, VBAT 接 CR2032
 *
 * 所有可调参数集中于此, 便于更换硬件或扩展功能。
 */
#pragma once

/* ---------------- 红外 ---------------- */
#define APP_PIN_IR_TX               4    /* 红外发射 LED(经三极管驱动) */
#define APP_PIN_IR_RX               14   /* 红外接收头(TSOP/HS0038 类, 输出低有效) */
#define APP_IR_CARRIER_HZ           38000
#define APP_IR_MAX_DURATIONS        600  /* 单路编码最多保存的电平段数(容纳双段/多帧整组) */
#define APP_IR_MIN_DURATIONS        8    /* 少于该段数视为无效信号 */
#define APP_IR_LEARN_TIMEOUT_MS     20000
#define APP_IR_TX_TIMEOUT_MS        2000
#define APP_IR_TX_REPEAT            3    /* 一次发射连发的帧数, 匹配空调遥控器连发行为 */
#define APP_IR_TX_REPEAT_GAP_MS     40   /* 连发帧间隔(ms) */

/* ---------------- I2C / RTC ---------------- */
#define APP_I2C_PORT                0
#define APP_PIN_I2C_SDA             21
#define APP_PIN_I2C_SCL             22
#define APP_I2C_SPEED_HZ            100000
#define APP_RTC_I2C_ADDR            0x68 /* DS3231 固定地址 */
#define APP_RTC_VALID_YEAR          2024 /* 早于该年份视为时间未校准 */

/* ---------------- 按键与状态指示 ---------------- */
#define APP_PIN_BOOT_BTN            0    /* BOOT 按键(GPIO0, 低有效), 单击/双击发射, 长按切换热点 */
#define APP_BOOT_LONG_PRESS_MS      5000 /* 长按判定时间 */
#define APP_BOOT_DOUBLE_CLICK_MS    350  /* 双击判定窗口(ms) */
#define APP_PIN_STATUS_LED          27   /* 状态灯: 热点开启常亮, 红外学习时闪烁 */

/* ---------------- Wi-Fi 热点 ---------------- */
#define APP_AP_SSID_PREFIX          "AC-Remote"
#define APP_AP_PASSWORD             "12345678"
#define APP_AP_CHANNEL              1
#define APP_AP_MAX_CONN             4

/* ---------------- 时区 ---------------- */
/* 系统时间统一使用 UTC, 页面展示与定时判断按该时区换算 */
#define APP_TZ_STRING               "CST-8"
#define APP_TZ_NAME                 "北京时间(UTC+8)"

/* ---------------- 定时 ---------------- */
#define APP_MAX_SCHEDULES           4
