/**
 * @file time_keeper.c
 * @brief 时间管理实现
 *
 * 约定: 系统时间与 DS3231 均保存 UTC, 定时判断与界面展示通过 TZ 换算为本地时间。
 */
#include "time_keeper.h"

#include <stdlib.h>
#include <sys/time.h>

#include "esp_log.h"

#include "app_config.h"
#include "rtc_ds3231.h"

static const char *TAG = "time";

#define TIME_VALID_EPOCH 1704067200 /* 2024-01-01 00:00:00 UTC */

/* 把 UTC 的 struct tm 转成 epoch (newlib 未提供 timegm) */
static time_t tm_utc_to_epoch(const struct tm *t)
{
    const int year = t->tm_year + 1900;
    const int month = t->tm_mon + 1;

    const int y = year - (month <= 2 ? 1 : 0);
    const int era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = (unsigned)(y - era * 400);
    const unsigned doy = (153u * (unsigned)(month + (month > 2 ? -3 : 9)) + 2u) / 5u
                       + (unsigned)t->tm_mday - 1u;
    const unsigned doe = yoe * 365u + yoe / 4u - yoe / 100u + doy;
    const long days = (long)era * 146097L + (long)doe - 719468L;

    return (time_t)days * 86400 + t->tm_hour * 3600 + t->tm_min * 60 + t->tm_sec;
}

esp_err_t time_keeper_init(void)
{
    setenv("TZ", APP_TZ_STRING, 1);
    tzset();

    if (!rtc_ds3231_is_present()) {
        ESP_LOGW(TAG, "无外部 RTC: 上电后需通过配置页面同步时间");
        return ESP_OK;
    }

    struct tm rtc_tm;
    bool valid = false;
    if (rtc_ds3231_read(&rtc_tm, &valid) == ESP_OK && valid) {
        struct timeval tv = {.tv_sec = tm_utc_to_epoch(&rtc_tm), .tv_usec = 0};
        settimeofday(&tv, NULL);
        ESP_LOGI(TAG, "已从 DS3231 恢复时间(UTC): %04d-%02d-%02d %02d:%02d:%02d",
                 rtc_tm.tm_year + 1900, rtc_tm.tm_mon + 1, rtc_tm.tm_mday,
                 rtc_tm.tm_hour, rtc_tm.tm_min, rtc_tm.tm_sec);
    } else {
        ESP_LOGW(TAG, "DS3231 时间无效(首次使用?), 等待手机同步");
    }
    return ESP_OK;
}

bool time_keeper_is_valid(void)
{
    return time(NULL) >= (time_t)TIME_VALID_EPOCH;
}

esp_err_t time_keeper_set_epoch(time_t epoch)
{
    if (epoch < (time_t)TIME_VALID_EPOCH) {
        return ESP_ERR_INVALID_ARG;
    }

    struct timeval tv = {.tv_sec = epoch, .tv_usec = 0};
    if (settimeofday(&tv, NULL) != 0) {
        return ESP_FAIL;
    }

    struct tm utc_tm;
    gmtime_r(&epoch, &utc_tm);

    if (rtc_ds3231_is_present()) {
        esp_err_t err = rtc_ds3231_write(&utc_tm);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "写入 RTC 失败: %s", esp_err_to_name(err));
            return err;
        }
    }

    ESP_LOGI(TAG, "时间已同步(UTC): %04d-%02d-%02d %02d:%02d:%02d",
             utc_tm.tm_year + 1900, utc_tm.tm_mon + 1, utc_tm.tm_mday,
             utc_tm.tm_hour, utc_tm.tm_min, utc_tm.tm_sec);
    return ESP_OK;
}

esp_err_t time_keeper_now(struct tm *local_out, time_t *epoch_out)
{
    const time_t now = time(NULL);
    if (epoch_out != NULL) {
        *epoch_out = now;
    }
    if (local_out != NULL) {
        localtime_r(&now, local_out);
    }
    return ESP_OK;
}
