/**
 * @file rtc_ds3231.c
 * @brief DS3231 驱动实现 (I2C 主机新驱动)
 */
#include "rtc_ds3231.h"

#include <string.h>

#include "driver/i2c_master.h"
#include "esp_log.h"

#include "app_config.h"

static const char *TAG = "rtc";

#define DS3231_REG_TIME     0x00
#define DS3231_REG_STATUS   0x0F
#define DS3231_OSF_BIT      0x80
#define DS3231_I2C_TIMEOUT  100 /* ms */

static i2c_master_bus_handle_t s_bus;
static i2c_master_dev_handle_t s_dev;
static bool s_present;

static uint8_t bcd_to_bin(uint8_t value)
{
    return (uint8_t)((value >> 4) * 10 + (value & 0x0F));
}

static uint8_t bin_to_bcd(uint8_t value)
{
    return (uint8_t)(((value / 10) << 4) | (value % 10));
}

static esp_err_t ds_read(uint8_t reg, uint8_t *buf, size_t len)
{
    return i2c_master_transmit_receive(s_dev, &reg, 1, buf, len, DS3231_I2C_TIMEOUT);
}

static esp_err_t ds_write(uint8_t reg, const uint8_t *buf, size_t len)
{
    uint8_t tmp[8];
    if (len + 1 > sizeof(tmp)) {
        return ESP_ERR_INVALID_ARG;
    }
    tmp[0] = reg;
    memcpy(&tmp[1], buf, len);
    return i2c_master_transmit(s_dev, tmp, len + 1, DS3231_I2C_TIMEOUT);
}

esp_err_t rtc_ds3231_init(void)
{
    const i2c_master_bus_config_t bus_cfg = {
        .i2c_port = APP_I2C_PORT,
        .sda_io_num = (gpio_num_t)APP_PIN_I2C_SDA,
        .scl_io_num = (gpio_num_t)APP_PIN_I2C_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };

    esp_err_t err = i2c_new_master_bus(&bus_cfg, &s_bus);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "创建 I2C 总线失败: %s", esp_err_to_name(err));
        return err;
    }

    const i2c_device_config_t dev_cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = APP_RTC_I2C_ADDR,
        .scl_speed_hz = APP_I2C_SPEED_HZ,
    };
    err = i2c_master_bus_add_device(s_bus, &dev_cfg, &s_dev);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "挂载 RTC 设备失败: %s", esp_err_to_name(err));
        return err;
    }

    err = i2c_master_probe(s_bus, APP_RTC_I2C_ADDR, DS3231_I2C_TIMEOUT);
    s_present = (err == ESP_OK);
    if (s_present) {
        ESP_LOGI(TAG, "DS3231 已连接 (SDA=GPIO%d, SCL=GPIO%d)",
                 APP_PIN_I2C_SDA, APP_PIN_I2C_SCL);
    } else {
        ESP_LOGW(TAG, "未检测到 DS3231(0x%02X), 时间将无法掉电保持", APP_RTC_I2C_ADDR);
    }
    return ESP_OK;
}

bool rtc_ds3231_is_present(void)
{
    return s_present;
}

esp_err_t rtc_ds3231_read(struct tm *out, bool *time_valid)
{
    if (!s_present) {
        return ESP_ERR_NOT_FOUND;
    }

    uint8_t raw[7];
    esp_err_t err = ds_read(DS3231_REG_TIME, raw, sizeof(raw));
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "读取时间失败: %s", esp_err_to_name(err));
        return err;
    }

    struct tm t = {0};
    t.tm_sec = bcd_to_bin(raw[0] & 0x7F);
    t.tm_min = bcd_to_bin(raw[1] & 0x7F);

    if (raw[2] & 0x40) { /* 12 小时制 */
        uint8_t hour = bcd_to_bin(raw[2] & 0x1F);
        if (raw[2] & 0x20) {
            hour = (uint8_t)((hour % 12) + 12);
        } else {
            hour %= 12;
        }
        t.tm_hour = hour;
    } else {
        t.tm_hour = bcd_to_bin(raw[2] & 0x3F);
    }

    uint8_t wday = bcd_to_bin(raw[3] & 0x07); /* 1~7, 1=周日 */
    t.tm_wday = (wday >= 1 && wday <= 7) ? (int)(wday - 1) : 0;
    t.tm_mday = bcd_to_bin(raw[4] & 0x3F);
    t.tm_mon = (int)bcd_to_bin(raw[5] & 0x1F) - 1;
    t.tm_year = (int)bcd_to_bin(raw[6]) + 100; /* 2000 年起 */
    t.tm_isdst = 0;

    bool valid = (t.tm_year + 1900) >= APP_RTC_VALID_YEAR &&
                 t.tm_mon >= 0 && t.tm_mon <= 11 &&
                 t.tm_mday >= 1 && t.tm_mday <= 31 &&
                 t.tm_hour <= 23 && t.tm_min <= 59 && t.tm_sec <= 59;

    uint8_t status = 0;
    if (ds_read(DS3231_REG_STATUS, &status, 1) == ESP_OK && (status & DS3231_OSF_BIT)) {
        valid = false; /* 曾发生掉电/停振, 时间不可信 */
    }

    if (out != NULL) {
        *out = t;
    }
    if (time_valid != NULL) {
        *time_valid = valid;
    }
    return ESP_OK;
}

esp_err_t rtc_ds3231_write(const struct tm *t)
{
    if (!s_present || t == NULL) {
        return ESP_ERR_NOT_FOUND;
    }

    const uint8_t raw[7] = {
        bin_to_bcd((uint8_t)t->tm_sec),
        bin_to_bcd((uint8_t)t->tm_min),
        bin_to_bcd((uint8_t)t->tm_hour),
        bin_to_bcd((uint8_t)((t->tm_wday % 7) + 1)),
        bin_to_bcd((uint8_t)t->tm_mday),
        bin_to_bcd((uint8_t)(t->tm_mon + 1)),
        bin_to_bcd((uint8_t)(t->tm_year % 100)),
    };

    esp_err_t err = ds_write(DS3231_REG_TIME, raw, sizeof(raw));
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "写入时间失败: %s", esp_err_to_name(err));
        return err;
    }

    /* 清除 OSF, 保留其它状态位 */
    uint8_t status = 0;
    if (ds_read(DS3231_REG_STATUS, &status, 1) == ESP_OK && (status & DS3231_OSF_BIT)) {
        status &= (uint8_t)~DS3231_OSF_BIT;
        ds_write(DS3231_REG_STATUS, &status, 1);
    }
    return ESP_OK;
}
