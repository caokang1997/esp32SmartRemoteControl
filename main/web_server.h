/**
 * @file web_server.h
 * @brief HTTP 配置服务(内置网页 + JSON API)
 */
#pragma once

#include <stdbool.h>

#include "esp_err.h"

/** 启动 HTTP 服务(默认端口 80), 可重复调用 */
esp_err_t web_server_start(void);

/** 停止 HTTP 服务 */
esp_err_t web_server_stop(void);

/** 服务是否运行中 */
bool web_server_is_running(void);
