/**
 * @file button_monitor.c
 * @brief BOOT 按键单击 / 双击 / 长按检测实现
 *
 * 10ms 采样 + 30ms 去抖:
 *   - 按下达到 APP_BOOT_LONG_PRESS_MS: 触发长按回调
 *   - 短按松开后 APP_BOOT_DOUBLE_CLICK_MS 内无第二次短按: 触发单击回调
 *   - 窗口内出现第二次短按: 触发双击回调
 */
#include "button_monitor.h"

#include <string.h>

#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "app_config.h"

static const char *TAG = "button";

static boot_button_cbs_t s_cbs;

static void button_task(void *arg)
{
    (void)arg;

    const gpio_config_t io_cfg = {
        .pin_bit_mask = 1ULL << APP_PIN_BOOT_BTN,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&io_cfg));

    bool raw_last = false;
    int raw_same = 0;
    bool pressed = false;
    bool long_fired = false;
    int64_t press_start_us = 0;
    int64_t pending_click_us = 0; /* 最近一次短按松开时刻, 非 0 表示等待单击确认 */

    ESP_LOGI(TAG, "BOOT 键监测已启动: 单击开机 / 双击关机 / 长按 %d ms 切换热点",
             APP_BOOT_LONG_PRESS_MS / 1000);

    const int64_t dbl_window_us = (int64_t)APP_BOOT_DOUBLE_CLICK_MS * 1000;

    for (;;) {
        const int64_t now = esp_timer_get_time();
        const bool raw = (gpio_get_level(APP_PIN_BOOT_BTN) == 0); /* 按下为低电平 */

        if (raw == raw_last) {
            if (raw_same < 100) {
                raw_same++;
            }
        } else {
            raw_same = 0;
            raw_last = raw;
        }

        /* 连续 3 次采样(约 30ms)一致才更新按键状态 */
        if (raw_same == 2 && raw != pressed) {
            pressed = raw;
            if (pressed) {
                press_start_us = now;
                long_fired = false;
                ESP_LOGD(TAG, "BOOT 按下");
            } else {
                press_start_us = 0;
                if (!long_fired) {
                    /* 一次短按松开 */
                    if (pending_click_us != 0 && (now - pending_click_us) < dbl_window_us) {
                        pending_click_us = 0; /* 取消待确认的单击 */
                        ESP_LOGI(TAG, "检测到双击");
                        if (s_cbs.double_click != NULL) {
                            s_cbs.double_click();
                        }
                    } else {
                        pending_click_us = now; /* 等待双击窗口或确认为单击 */
                        ESP_LOGD(TAG, "BOOT 短按松开");
                    }
                }
                long_fired = false;
            }
        }

        if (pressed && !long_fired && press_start_us != 0 &&
            (now - press_start_us) >= (int64_t)APP_BOOT_LONG_PRESS_MS * 1000) {
            long_fired = true;
            pending_click_us = 0; /* 长按优先, 取消未完成的单击/双击判定 */
            ESP_LOGI(TAG, "检测到长按, 执行热点切换");
            if (s_cbs.long_press != NULL) {
                s_cbs.long_press();
            }
        }

        if (!pressed && pending_click_us != 0 && (now - pending_click_us) >= dbl_window_us) {
            pending_click_us = 0;
            ESP_LOGI(TAG, "检测到单击");
            if (s_cbs.single_click != NULL) {
                s_cbs.single_click();
            }
        }

        vTaskDelay(pdMS_TO_TICKS(10));
    }
}

esp_err_t button_monitor_start(const boot_button_cbs_t *cbs)
{
    memset(&s_cbs, 0, sizeof(s_cbs));
    if (cbs != NULL) {
        s_cbs = *cbs;
    }

    if (xTaskCreate(button_task, "button", 3072, NULL, 6, NULL) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}
