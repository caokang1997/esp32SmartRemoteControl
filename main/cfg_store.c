/**
 * @file cfg_store.c
 * @brief 配置持久化实现 (NVS blob)
 */
#include "cfg_store.h"

#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "esp_log.h"

static const char *TAG = "cfg";

#define CFG_NVS_NAMESPACE   "ac_remote"
#define CFG_NVS_KEY         "config"
#define CFG_MAGIC           0x41435231u /* "ACR1" */
#define CFG_VERSION         2

static app_config_t     s_cfg;
static SemaphoreHandle_t s_lock;

/* nvs 读取时的临时缓冲区, 避免占用主任务栈 */
static app_config_t s_load_buf;

static void cfg_set_defaults(app_config_t *cfg)
{
    memset(cfg, 0, sizeof(*cfg));
    cfg->magic = CFG_MAGIC;
    cfg->version = CFG_VERSION;
    cfg->schedule_enabled = false;
}

static bool cfg_layout_valid(const app_config_t *cfg)
{
    if (cfg->magic != CFG_MAGIC || cfg->version != CFG_VERSION) {
        return false;
    }
    for (int i = 0; i < IR_CODE_MAX; i++) {
        if (cfg->codes[i].count > APP_IR_MAX_DURATIONS) {
            return false;
        }
    }
    if (cfg->schedule_count > APP_MAX_SCHEDULES) {
        return false;
    }
    for (int i = 0; i < APP_MAX_SCHEDULES; i++) {
        const ac_schedule_t *s = &cfg->schedules[i];
        if (s->days > 0x7F || s->on_hour > 23 || s->on_min > 59 ||
            s->off_hour > 23 || s->off_min > 59) {
            return false;
        }
    }
    return true;
}

static esp_err_t cfg_write_locked(void)
{
    nvs_handle_t handle;
    esp_err_t err = nvs_open(CFG_NVS_NAMESPACE, NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "打开 NVS 失败: %s", esp_err_to_name(err));
        return err;
    }

    err = nvs_set_blob(handle, CFG_NVS_KEY, &s_cfg, sizeof(s_cfg));
    if (err == ESP_OK) {
        err = nvs_commit(handle);
    }
    nvs_close(handle);

    if (err != ESP_OK) {
        ESP_LOGE(TAG, "写入配置失败: %s", esp_err_to_name(err));
    }
    return err;
}

esp_err_t cfg_store_init(void)
{
    s_lock = xSemaphoreCreateMutex();
    if (s_lock == NULL) {
        return ESP_ERR_NO_MEM;
    }

    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGW(TAG, "NVS 分区需要重新格式化");
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);

    cfg_set_defaults(&s_cfg);

    nvs_handle_t handle;
    err = nvs_open(CFG_NVS_NAMESPACE, NVS_READONLY, &handle);
    if (err == ESP_OK) {
        size_t len = sizeof(s_load_buf);
        memset(&s_load_buf, 0, sizeof(s_load_buf));
        err = nvs_get_blob(handle, CFG_NVS_KEY, &s_load_buf, &len);
        if (err == ESP_OK && len == sizeof(s_load_buf) && cfg_layout_valid(&s_load_buf)) {
            s_cfg = s_load_buf;
            ESP_LOGI(TAG, "已从 NVS 恢复配置");
        } else if (err == ESP_OK) {
            ESP_LOGW(TAG, "NVS 中的配置无效, 使用默认值");
        }
        nvs_close(handle);
    }

    ESP_LOGI(TAG, "配置就绪: 开机码=%u段, 关机码=%u段, 定时=%s",
             (unsigned)s_cfg.codes[IR_CODE_ON].count,
             (unsigned)s_cfg.codes[IR_CODE_OFF].count,
             s_cfg.schedule_enabled ? "开" : "关");
    return ESP_OK;
}

esp_err_t cfg_store_get(app_config_t *out)
{
    if (out == NULL || s_lock == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    *out = s_cfg;
    xSemaphoreGive(s_lock);
    return ESP_OK;
}

esp_err_t cfg_store_set_code(ir_code_id_t id, const uint16_t *dur, uint16_t count)
{
    if (id >= IR_CODE_MAX || dur == NULL || count == 0 || count > APP_IR_MAX_DURATIONS) {
        return ESP_ERR_INVALID_ARG;
    }

    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_cfg.codes[id].count = count;
    memcpy(s_cfg.codes[id].dur, dur, sizeof(uint16_t) * count);
    esp_err_t err = cfg_write_locked();
    xSemaphoreGive(s_lock);

    if (err == ESP_OK) {
        ESP_LOGI(TAG, "已保存%s: %u 段", cfg_code_name(id), (unsigned)count);
    }
    return err;
}

esp_err_t cfg_store_clear_code(ir_code_id_t id)
{
    if (id >= IR_CODE_MAX) {
        return ESP_ERR_INVALID_ARG;
    }

    xSemaphoreTake(s_lock, portMAX_DELAY);
    memset(&s_cfg.codes[id], 0, sizeof(ir_code_t));
    esp_err_t err = cfg_write_locked();
    xSemaphoreGive(s_lock);

    if (err == ESP_OK) {
        ESP_LOGI(TAG, "已清除%s", cfg_code_name(id));
    }
    return err;
}

esp_err_t cfg_store_set_schedules(bool enabled, const ac_schedule_t *list, int count)
{
    if (count < 0 || count > APP_MAX_SCHEDULES || (count > 0 && list == NULL)) {
        return ESP_ERR_INVALID_ARG;
    }

    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_cfg.schedule_enabled = enabled;
    s_cfg.schedule_count = (uint8_t)count;
    memset(s_cfg.schedules, 0, sizeof(s_cfg.schedules));
    if (count > 0) {
        memcpy(s_cfg.schedules, list, sizeof(ac_schedule_t) * count);
    }
    esp_err_t err = cfg_write_locked();
    xSemaphoreGive(s_lock);

    if (err == ESP_OK) {
        ESP_LOGI(TAG, "定时配置已保存: %s, %d 个时段", enabled ? "启用" : "停用", count);
    }
    return err;
}

const char *cfg_code_name(ir_code_id_t id)
{
    switch (id) {
    case IR_CODE_ON:  return "开机码";
    case IR_CODE_OFF: return "关机码";
    default:          return "未知码";
    }
}
