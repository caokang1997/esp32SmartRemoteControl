/**
 * @file button_monitor.c
 * @brief BOOT 按键长按检测实现
 *
 * 10ms 采样 + 30ms 去抖; 按下后计时达到 APP_BOOT_LONG_PRESS_MS 触发一次回调,
 * 松开前不会重复触发。
 */
#include "button_monitor.h"

#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "app_config.h"

static const char *TAG = "button";

static boot_button_cb_t s_long_press_cb;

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

    ESP_LOGI(TAG, "BOOT 键监测已启动, 长按 %d ms 切换热点", APP_BOOT_LONG_PRESS_MS);

    for (;;) {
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
                press_start_us = esp_timer_get_time();
                long_fired = false;
                ESP_LOGD(TAG, "BOOT 按下");
            } else {
                press_start_us = 0;
                ESP_LOGD(TAG, "BOOT 松开");
            }
        }

        if (pressed && !long_fired && press_start_us != 0 &&
            (esp_timer_get_time() - press_start_us) >= (int64_t)APP_BOOT_LONG_PRESS_MS * 1000) {
            long_fired = true;
            ESP_LOGI(TAG, "检测到长按, 执行热点切换");
            if (s_long_press_cb != NULL) {
                s_long_press_cb();
            }
        }

        vTaskDelay(pdMS_TO_TICKS(10));
    }
}

esp_err_t button_monitor_start(boot_button_cb_t long_press_cb)
{
    s_long_press_cb = long_press_cb;

    if (xTaskCreate(button_task, "button", 3072, NULL, 6, NULL) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}
