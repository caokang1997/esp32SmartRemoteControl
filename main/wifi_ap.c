/**
 * @file wifi_ap.c
 * @brief Wi-Fi 热点实现
 *
 * 设备工作在 AP 模式, 手机连接后访问 192.168.4.1 打开配置页面。
 * 热点支持运行时关闭/重新开启(由 BOOT 键长按触发)。
 */
#include "wifi_ap.h"

#include <stdio.h>
#include <string.h>

#include "esp_event.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_wifi.h"

#include "app_config.h"

static const char *TAG = "wifi";

static esp_netif_t *s_netif;
static char s_ssid[33];
static volatile uint8_t s_clients;
static bool s_initialized;
static volatile bool s_running;

static void wifi_event_handler(void *arg, esp_event_base_t base, int32_t event_id, void *data)
{
    (void)arg;
    (void)base;

    switch (event_id) {
    case WIFI_EVENT_AP_STACONNECTED: {
        const wifi_event_ap_staconnected_t *evt = (const wifi_event_ap_staconnected_t *)data;
        if (s_clients < APP_AP_MAX_CONN) {
            s_clients++;
        }
        ESP_LOGI(TAG, "设备接入: " MACSTR ", 当前 %u 台", MAC2STR(evt->mac), s_clients);
        break;
    }
    case WIFI_EVENT_AP_STADISCONNECTED: {
        const wifi_event_ap_stadisconnected_t *evt = (const wifi_event_ap_stadisconnected_t *)data;
        if (s_clients > 0) {
            s_clients--;
        }
        ESP_LOGI(TAG, "设备断开: " MACSTR ", 当前 %u 台", MAC2STR(evt->mac), s_clients);
        break;
    }
    default:
        break;
    }
}

/* 网卡、事件循环与 Wi-Fi 驱动只初始化一次, 后续开关只做 start/stop */
static esp_err_t wifi_ap_setup_once(void)
{
    if (s_initialized) {
        return ESP_OK;
    }

    ESP_ERROR_CHECK(esp_netif_init());

    esp_err_t err = esp_event_loop_create_default();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        return err;
    }

    s_netif = esp_netif_create_default_wifi_ap();
    if (s_netif == NULL) {
        return ESP_FAIL;
    }

    const wifi_init_config_t init_cfg = WIFI_INIT_CONFIG_DEFAULT();
    err = esp_wifi_init(&init_cfg);
    if (err != ESP_OK) {
        return err;
    }

    err = esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID,
                                              wifi_event_handler, NULL, NULL);
    if (err != ESP_OK) {
        return err;
    }

    uint8_t mac[6] = {0};
    esp_read_mac(mac, ESP_MAC_WIFI_SOFTAP);
    snprintf(s_ssid, sizeof(s_ssid), "%s-%02X%02X", APP_AP_SSID_PREFIX, mac[4], mac[5]);

    wifi_config_t wifi_cfg = {0};
    memcpy(wifi_cfg.ap.ssid, s_ssid, strlen(s_ssid));
    wifi_cfg.ap.ssid_len = (uint8_t)strlen(s_ssid);
    memcpy(wifi_cfg.ap.password, APP_AP_PASSWORD, strlen(APP_AP_PASSWORD));
    wifi_cfg.ap.channel = APP_AP_CHANNEL;
    wifi_cfg.ap.max_connection = APP_AP_MAX_CONN;
    wifi_cfg.ap.authmode = WIFI_AUTH_WPA2_PSK;
    wifi_cfg.ap.pmf_cfg.required = false;

    err = esp_wifi_set_mode(WIFI_MODE_AP);
    if (err != ESP_OK) {
        return err;
    }
    err = esp_wifi_set_config(WIFI_IF_AP, &wifi_cfg);
    if (err != ESP_OK) {
        return err;
    }

    s_initialized = true;
    ESP_LOGI(TAG, "AP 初始化完成, SSID=%s, 密码=%s", s_ssid, APP_AP_PASSWORD);
    return ESP_OK;
}

esp_err_t wifi_ap_start(void)
{
    esp_err_t err = wifi_ap_setup_once();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "AP 初始化失败: %s", esp_err_to_name(err));
        return err;
    }

    if (s_running) {
        return ESP_OK;
    }

    err = esp_wifi_start();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "启动热点失败: %s", esp_err_to_name(err));
        return err;
    }

    esp_wifi_set_ps(WIFI_PS_NONE); /* 热点无需省电 */
    s_running = true;
    ESP_LOGI(TAG, "热点已开启: %s, 访问 http://192.168.4.1", s_ssid);
    return ESP_OK;
}

esp_err_t wifi_ap_stop(void)
{
    if (!s_running) {
        return ESP_OK;
    }

    esp_err_t err = esp_wifi_stop();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "关闭热点失败: %s", esp_err_to_name(err));
        return err;
    }

    s_running = false;
    s_clients = 0;
    ESP_LOGW(TAG, "热点已关闭: %s", s_ssid);
    return ESP_OK;
}

bool wifi_ap_is_running(void)
{
    return s_running;
}

void wifi_ap_get_info(char *ssid, size_t ssid_len, char *ip, size_t ip_len, uint8_t *clients)
{
    if (ssid != NULL && ssid_len > 0) {
        snprintf(ssid, ssid_len, "%s", s_ssid);
    }

    if (ip != NULL && ip_len > 0) {
        esp_netif_ip_info_t ip_info = {0};
        if (s_netif != NULL && esp_netif_get_ip_info(s_netif, &ip_info) == ESP_OK) {
            const uint32_t addr = ip_info.ip.addr;
            snprintf(ip, ip_len, "%u.%u.%u.%u",
                     (unsigned)(addr & 0xFF), (unsigned)((addr >> 8) & 0xFF),
                     (unsigned)((addr >> 16) & 0xFF), (unsigned)((addr >> 24) & 0xFF));
        } else {
            snprintf(ip, ip_len, "192.168.4.1");
        }
    }

    if (clients != NULL) {
        *clients = s_clients;
    }
}
