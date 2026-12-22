/**
 * @file status_led.c
 * @brief 状态灯任务实现
 */
#include "status_led.h"

#include "driver/gpio.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "app_config.h"
#include "ir_remote.h"
#include "wifi_ap.h"

static void status_led_task(void *arg)
{
    (void)arg;

    const gpio_config_t io_cfg = {
        .pin_bit_mask = 1ULL << APP_PIN_STATUS_LED,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&io_cfg));
    gpio_set_level(APP_PIN_STATUS_LED, 0);

    bool blink_level = false;

    for (;;) {
        ir_learn_status_t learn;
        ir_remote_get_learn_status(&learn);

        bool on;
        if (learn.state == IR_LEARN_WAITING) {
            blink_level = !blink_level; /* 学习期间 5Hz 闪烁 */
            on = blink_level;
            gpio_set_level(APP_PIN_STATUS_LED, on ? 1 : 0);
            vTaskDelay(pdMS_TO_TICKS(100));
        } else {
            on = wifi_ap_is_running();
            gpio_set_level(APP_PIN_STATUS_LED, on ? 1 : 0);
            vTaskDelay(pdMS_TO_TICKS(200));
        }
    }
}

esp_err_t status_led_start(void)
{
    if (xTaskCreate(status_led_task, "status_led", 2560, NULL, 2, NULL) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}
