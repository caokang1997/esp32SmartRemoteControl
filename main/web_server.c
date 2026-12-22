/**
 * @file web_server.c
 * @brief HTTP 服务与配置页面接口
 *
 * 页面: GET /
 * 接口:
 *   GET  /api/status        设备状态、红外学习情况、定时配置
 *   POST /api/time          同步手机时间      {"epoch": 1700000000}
 *   POST /api/learn         开始学习红外码    {"code": "on"|"off"}
 *   POST /api/send          测试发射红外码    {"code": "on"|"off"}
 *   POST /api/code/clear    清除已学习红外码  {"code": "on"|"off"}
 *   POST /api/schedule      保存定时配置      {"enabled":true,"schedules":[...]}
 */
#include "web_server.h"

#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "esp_http_server.h"
#include "esp_log.h"

#include "app_config.h"
#include "cfg_store.h"
#include "ir_remote.h"
#include "rtc_ds3231.h"
#include "time_keeper.h"
#include "wifi_ap.h"

static const char *TAG = "web";

#define WEB_JSON_BODY_MAX 1024
#define WEB_TIME_MIN_EPOCH 1704067200.0  /* 2024-01-01 */
#define WEB_TIME_MAX_EPOCH 4102444800.0  /* 2100-01-01 */

/* 由 CMake EMBED_FILES 生成 */
extern const uint8_t index_html_start[] asm("_binary_index_html_start");
extern const uint8_t index_html_end[] asm("_binary_index_html_end");

/* ------------------------- 通用工具 ------------------------- */

static esp_err_t send_json(httpd_req_t *req, const cJSON *root)
{
    char *text = cJSON_PrintUnformatted(root);
    if (text == NULL) {
        return httpd_resp_send_500(req);
    }
    httpd_resp_set_type(req, "application/json; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    esp_err_t err = httpd_resp_sendstr(req, text);
    free(text);
    return err;
}

static esp_err_t send_error(httpd_req_t *req, const char *status, const char *message)
{
    cJSON *root = cJSON_CreateObject();
    if (root == NULL) {
        return httpd_resp_send_500(req);
    }
    cJSON_AddBoolToObject(root, "ok", false);
    cJSON_AddStringToObject(root, "error", message);
    httpd_resp_set_status(req, status);
    esp_err_t err = send_json(req, root);
    cJSON_Delete(root);
    return err;
}

static esp_err_t send_ok(httpd_req_t *req)
{
    cJSON *root = cJSON_CreateObject();
    if (root == NULL) {
        return httpd_resp_send_500(req);
    }
    cJSON_AddBoolToObject(root, "ok", true);
    esp_err_t err = send_json(req, root);
    cJSON_Delete(root);
    return err;
}

static esp_err_t read_json_body(httpd_req_t *req, cJSON **out)
{
    if (req->content_len <= 0 || req->content_len >= WEB_JSON_BODY_MAX) {
        return ESP_ERR_INVALID_SIZE;
    }

    char *buf = malloc((size_t)req->content_len + 1);
    if (buf == NULL) {
        return ESP_ERR_NO_MEM;
    }

    const int received = httpd_req_recv(req, buf, req->content_len);
    if (received <= 0) {
        free(buf);
        return ESP_FAIL;
    }
    buf[received] = '\0';

    cJSON *root = cJSON_Parse(buf);
    free(buf);
    if (root == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    *out = root;
    return ESP_OK;
}

static bool parse_code_id(const cJSON *root, ir_code_id_t *out)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(root, "code");
    if (!cJSON_IsString(item) || item->valuestring == NULL) {
        return false;
    }
    if (strcmp(item->valuestring, "on") == 0) {
        *out = IR_CODE_ON;
        return true;
    }
    if (strcmp(item->valuestring, "off") == 0) {
        *out = IR_CODE_OFF;
        return true;
    }
    return false;
}

static bool json_get_int(const cJSON *obj, const char *key, int min, int max, int *out)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(obj, key);
    if (!cJSON_IsNumber(item)) {
        return false;
    }
    const int value = (int)item->valuedouble;
    if (value < min || value > max) {
        return false;
    }
    *out = value;
    return true;
}

/* ------------------------- 页面 ------------------------- */

static esp_err_t index_get_handler(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-cache");
    return httpd_resp_send(req, (const char *)index_html_start,
                           (ssize_t)(index_html_end - index_html_start));
}

/* ------------------------- 状态 ------------------------- */

static esp_err_t status_get_handler(httpd_req_t *req)
{
    app_config_t *cfg = malloc(sizeof(app_config_t));
    if (cfg == NULL) {
        return send_error(req, "500 Internal Server Error", "内存不足");
    }
    cfg_store_get(cfg);

    ir_learn_status_t learn;
    ir_remote_get_learn_status(&learn);

    char ssid[33] = {0};
    char ip[16] = {0};
    uint8_t clients = 0;
    wifi_ap_get_info(ssid, sizeof(ssid), ip, sizeof(ip), &clients);

    time_t now = 0;
    time_keeper_now(NULL, &now);

    cJSON *root = cJSON_CreateObject();
    if (root == NULL) {
        free(cfg);
        return httpd_resp_send_500(req);
    }

    cJSON_AddBoolToObject(root, "ok", true);
    cJSON_AddNumberToObject(root, "time", (double)now);
    cJSON_AddBoolToObject(root, "time_valid", time_keeper_is_valid());
    cJSON_AddBoolToObject(root, "rtc_present", rtc_ds3231_is_present());
    cJSON_AddStringToObject(root, "tz", APP_TZ_STRING);
    cJSON_AddStringToObject(root, "ap_ssid", ssid);
    cJSON_AddStringToObject(root, "ip", ip);
    cJSON_AddNumberToObject(root, "clients", clients);

    cJSON *codes = cJSON_AddObjectToObject(root, "codes");
    cJSON *on = cJSON_AddObjectToObject(codes, "on");
    cJSON_AddBoolToObject(on, "learned", cfg->codes[IR_CODE_ON].count >= APP_IR_MIN_DURATIONS);
    cJSON_AddNumberToObject(on, "count", cfg->codes[IR_CODE_ON].count);

    cJSON *off = cJSON_AddObjectToObject(codes, "off");
    cJSON_AddBoolToObject(off, "learned", cfg->codes[IR_CODE_OFF].count >= APP_IR_MIN_DURATIONS);
    cJSON_AddNumberToObject(off, "count", cfg->codes[IR_CODE_OFF].count);

    cJSON *learn_obj = cJSON_AddObjectToObject(root, "learn");
    cJSON_AddNumberToObject(learn_obj, "state", (int)learn.state);
    cJSON_AddNumberToObject(learn_obj, "target", (int)learn.target);
    cJSON_AddNumberToObject(learn_obj, "count", learn.count);
    cJSON_AddStringToObject(learn_obj, "message", learn.message);

    cJSON_AddBoolToObject(root, "schedule_enabled", cfg->schedule_enabled);
    cJSON *list = cJSON_AddArrayToObject(root, "schedules");
    for (int i = 0; i < cfg->schedule_count; i++) {
        const ac_schedule_t *s = &cfg->schedules[i];
        cJSON *item = cJSON_CreateObject();
        if (item == NULL) {
            break;
        }
        cJSON_AddBoolToObject(item, "enabled", s->enabled);
        cJSON_AddNumberToObject(item, "days", s->days);
        cJSON_AddNumberToObject(item, "on_hour", s->on_hour);
        cJSON_AddNumberToObject(item, "on_min", s->on_min);
        cJSON_AddNumberToObject(item, "off_hour", s->off_hour);
        cJSON_AddNumberToObject(item, "off_min", s->off_min);
        cJSON_AddItemToArray(list, item);
    }

    free(cfg);
    esp_err_t err = send_json(req, root);
    cJSON_Delete(root);
    return err;
}

/* ------------------------- 时间同步 ------------------------- */

static esp_err_t time_post_handler(httpd_req_t *req)
{
    cJSON *root = NULL;
    if (read_json_body(req, &root) != ESP_OK) {
        return send_error(req, "400 Bad Request", "请求体不是合法 JSON");
    }

    const cJSON *epoch_item = cJSON_GetObjectItemCaseSensitive(root, "epoch");
    if (!cJSON_IsNumber(epoch_item)) {
        cJSON_Delete(root);
        return send_error(req, "400 Bad Request", "缺少 epoch 字段");
    }
    const double epoch = epoch_item->valuedouble;
    cJSON_Delete(root);

    if (epoch < WEB_TIME_MIN_EPOCH || epoch >= WEB_TIME_MAX_EPOCH) {
        return send_error(req, "400 Bad Request", "时间数值超出允许范围");
    }

    if (time_keeper_set_epoch((time_t)epoch) != ESP_OK) {
        return send_error(req, "500 Internal Server Error", "写入时间失败, 请检查 RTC");
    }

    cJSON *resp = cJSON_CreateObject();
    if (resp == NULL) {
        return httpd_resp_send_500(req);
    }
    cJSON_AddBoolToObject(resp, "ok", true);
    cJSON_AddNumberToObject(resp, "time", (double)time(NULL));
    esp_err_t err = send_json(req, resp);
    cJSON_Delete(resp);
    return err;
}

/* ------------------------- 红外学习 / 发射 ------------------------- */

static esp_err_t learn_post_handler(httpd_req_t *req)
{
    cJSON *root = NULL;
    if (read_json_body(req, &root) != ESP_OK) {
        return send_error(req, "400 Bad Request", "请求体不是合法 JSON");
    }

    ir_code_id_t id;
    if (!parse_code_id(root, &id)) {
        cJSON_Delete(root);
        return send_error(req, "400 Bad Request", "code 参数应为 on 或 off");
    }
    cJSON_Delete(root);

    esp_err_t err = ir_remote_start_learn(id);
    if (err == ESP_ERR_INVALID_STATE) {
        return send_error(req, "409 Conflict", "已有学习任务进行中, 请稍候");
    }
    if (err != ESP_OK) {
        return send_error(req, "500 Internal Server Error", "启动学习失败");
    }
    return send_ok(req);
}

static esp_err_t send_post_handler(httpd_req_t *req)
{
    cJSON *root = NULL;
    if (read_json_body(req, &root) != ESP_OK) {
        return send_error(req, "400 Bad Request", "请求体不是合法 JSON");
    }

    ir_code_id_t id;
    if (!parse_code_id(root, &id)) {
        cJSON_Delete(root);
        return send_error(req, "400 Bad Request", "code 参数应为 on 或 off");
    }
    cJSON_Delete(root);

    esp_err_t err = ir_remote_send(id);
    if (err == ESP_ERR_NOT_FOUND) {
        return send_error(req, "400 Bad Request", "该路红外码尚未学习");
    }
    if (err != ESP_OK) {
        return send_error(req, "500 Internal Server Error", "红外发射失败");
    }
    return send_ok(req);
}

static esp_err_t code_clear_post_handler(httpd_req_t *req)
{
    cJSON *root = NULL;
    if (read_json_body(req, &root) != ESP_OK) {
        return send_error(req, "400 Bad Request", "请求体不是合法 JSON");
    }

    ir_code_id_t id;
    if (!parse_code_id(root, &id)) {
        cJSON_Delete(root);
        return send_error(req, "400 Bad Request", "code 参数应为 on 或 off");
    }
    cJSON_Delete(root);

    if (cfg_store_clear_code(id) != ESP_OK) {
        return send_error(req, "500 Internal Server Error", "清除失败");
    }
    return send_ok(req);
}

/* ------------------------- 定时配置 ------------------------- */

static esp_err_t schedule_post_handler(httpd_req_t *req)
{
    cJSON *root = NULL;
    if (read_json_body(req, &root) != ESP_OK) {
        return send_error(req, "400 Bad Request", "请求体不是合法 JSON");
    }

    const cJSON *arr = cJSON_GetObjectItemCaseSensitive(root, "schedules");
    if (!cJSON_IsArray(arr)) {
        cJSON_Delete(root);
        return send_error(req, "400 Bad Request", "schedules 应为数组");
    }

    const int count = cJSON_GetArraySize(arr);
    if (count > APP_MAX_SCHEDULES) {
        cJSON_Delete(root);
        return send_error(req, "400 Bad Request", "时段数量超出上限");
    }

    ac_schedule_t list[APP_MAX_SCHEDULES];
    memset(list, 0, sizeof(list));

    int index = 0;
    const cJSON *item = NULL;
    cJSON_ArrayForEach(item, arr) {
        ac_schedule_t *s = &list[index];
        int on_hour = 0, on_min = 0, off_hour = 0, off_min = 0, days = 0;

        if (!json_get_int(item, "on_hour", 0, 23, &on_hour) ||
            !json_get_int(item, "on_min", 0, 59, &on_min) ||
            !json_get_int(item, "off_hour", 0, 23, &off_hour) ||
            !json_get_int(item, "off_min", 0, 59, &off_min) ||
            !json_get_int(item, "days", 0, 0x7F, &days)) {
            cJSON_Delete(root);
            return send_error(req, "400 Bad Request", "时段字段缺失或超出范围");
        }

        const cJSON *enabled_item = cJSON_GetObjectItemCaseSensitive(item, "enabled");
        s->enabled = cJSON_IsBool(enabled_item) ? cJSON_IsTrue(enabled_item) : true;
        s->days = (uint8_t)days;
        s->on_hour = (uint8_t)on_hour;
        s->on_min = (uint8_t)on_min;
        s->off_hour = (uint8_t)off_hour;
        s->off_min = (uint8_t)off_min;
        index++;
    }

    const cJSON *enabled_item = cJSON_GetObjectItemCaseSensitive(root, "enabled");
    const bool schedule_enabled = cJSON_IsBool(enabled_item) && cJSON_IsTrue(enabled_item);
    cJSON_Delete(root);

    if (cfg_store_set_schedules(schedule_enabled, list, count) != ESP_OK) {
        return send_error(req, "500 Internal Server Error", "保存定时配置失败");
    }
    return send_ok(req);
}

/* ------------------------- 启动 / 停止服务 ------------------------- */

static httpd_handle_t s_server;

esp_err_t web_server_start(void)
{
    if (s_server != NULL) {
        return ESP_OK;
    }

    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.max_uri_handlers = 12;
    config.stack_size = 8192;
    config.lru_purge_enable = true;
    config.recv_wait_timeout = 10;
    config.send_wait_timeout = 10;

    esp_err_t err = httpd_start(&s_server, &config);
    if (err != ESP_OK) {
        s_server = NULL;
        ESP_LOGE(TAG, "启动 HTTP 服务失败: %s", esp_err_to_name(err));
        return err;
    }

    static const httpd_uri_t uris[] = {
        {.uri = "/",              .method = HTTP_GET,  .handler = index_get_handler},
        {.uri = "/api/status",    .method = HTTP_GET,  .handler = status_get_handler},
        {.uri = "/api/time",      .method = HTTP_POST, .handler = time_post_handler},
        {.uri = "/api/learn",     .method = HTTP_POST, .handler = learn_post_handler},
        {.uri = "/api/send",      .method = HTTP_POST, .handler = send_post_handler},
        {.uri = "/api/code/clear", .method = HTTP_POST, .handler = code_clear_post_handler},
        {.uri = "/api/schedule",  .method = HTTP_POST, .handler = schedule_post_handler},
    };

    for (size_t i = 0; i < sizeof(uris) / sizeof(uris[0]); i++) {
        err = httpd_register_uri_handler(s_server, &uris[i]);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "注册接口 %s 失败: %s", uris[i].uri, esp_err_to_name(err));
            httpd_stop(s_server);
            s_server = NULL;
            return err;
        }
    }

    ESP_LOGI(TAG, "HTTP 配置服务已启动, 共注册 %u 个接口",
             (unsigned)(sizeof(uris) / sizeof(uris[0])));
    return ESP_OK;
}

esp_err_t web_server_stop(void)
{
    if (s_server == NULL) {
        return ESP_OK;
    }

    esp_err_t err = httpd_stop(s_server);
    s_server = NULL;
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "HTTP 配置服务已停止");
    } else {
        ESP_LOGE(TAG, "停止 HTTP 服务失败: %s", esp_err_to_name(err));
    }
    return err;
}

bool web_server_is_running(void)
{
    return s_server != NULL;
}
