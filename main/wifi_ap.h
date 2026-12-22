/**
 * @file wifi_ap.h
 * @brief Wi-Fi 热点(AP)管理
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

/** 启动 SoftAP(可重复调用, 初始化只执行一次) */
esp_err_t wifi_ap_start(void);

/** 关闭 SoftAP, 之后可通过 wifi_ap_start() 重新开启 */
esp_err_t wifi_ap_stop(void);

/** 热点当前是否处于开启状态 */
bool wifi_ap_is_running(void);

/** 读取热点名称、IP 与当前接入设备数 */
void wifi_ap_get_info(char *ssid, size_t ssid_len, char *ip, size_t ip_len, uint8_t *clients);
