/**
 * @file sched_task.c
 * @brief 定时调度实现
 *
 * 每个时段包含"开机时刻"和"关机时刻"; 到达对应时刻且当天星期匹配时,
 * 发射学习到的开机码/关机码。通过 epoch 分钟数去重, 保证同一分钟只触发一次。
 */
#include "sched_task.h"

#include <stdlib.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"

#include "app_config.h"
#include "cfg_store.h"
#include "ir_remote.h"
#include "time_keeper.h"

static const char *TAG = "sched";

static void sched_task(void *arg)
{
    (void)arg;

    app_config_t *cfg = malloc(sizeof(app_config_t));
    if (cfg == NULL) {
        ESP_LOGE(TAG, "内存不足, 定时任务退出");
        vTaskDelete(NULL);
        return;
    }

    /* 记录每个时段上一次触发的分钟, 防止同一分钟重复发射 */
    int64_t last_on[APP_MAX_SCHEDULES];
    int64_t last_off[APP_MAX_SCHEDULES];
    for (int i = 0; i < APP_MAX_SCHEDULES; i++) {
        last_on[i] = -1;
        last_off[i] = -1;
    }

    ESP_LOGI(TAG, "定时任务已启动");

    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(500));

        if (!time_keeper_is_valid()) {
            continue; /* 时间未校准前不做任何定时动作 */
        }

        time_t now = 0;
        struct tm local;
        time_keeper_now(&local, &now);
        if (local.tm_year + 1900 < APP_RTC_VALID_YEAR) {
            continue;
        }

        cfg_store_get(cfg);
        if (!cfg->schedule_enabled) {
            continue;
        }

        const int64_t minute_key = (int64_t)now / 60;

        for (int i = 0; i < cfg->schedule_count; i++) {
            const ac_schedule_t *s = &cfg->schedules[i];
            if (!s->enabled || (s->days & (1u << local.tm_wday)) == 0) {
                continue;
            }

            if (local.tm_hour == s->on_hour && local.tm_min == s->on_min &&
                last_on[i] != minute_key) {
                last_on[i] = minute_key;
                ESP_LOGI(TAG, "时段%d 触发开机 %02u:%02u", i + 1, s->on_hour, s->on_min);
                if (ir_remote_send(IR_CODE_ON) != ESP_OK) {
                    ESP_LOGW(TAG, "开机指令发送失败(可能尚未学习)");
                }
            }

            if (local.tm_hour == s->off_hour && local.tm_min == s->off_min &&
                last_off[i] != minute_key) {
                last_off[i] = minute_key;
                ESP_LOGI(TAG, "时段%d 触发关机 %02u:%02u", i + 1, s->off_hour, s->off_min);
                if (ir_remote_send(IR_CODE_OFF) != ESP_OK) {
                    ESP_LOGW(TAG, "关机指令发送失败(可能尚未学习)");
                }
            }
        }
    }
}

esp_err_t sched_task_start(void)
{
    if (xTaskCreate(sched_task, "sched", 4096, NULL, 4, NULL) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}
