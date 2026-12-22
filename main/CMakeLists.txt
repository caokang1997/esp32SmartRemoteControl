idf_component_register(
    SRCS
        "main.c"
        "cfg_store.c"
        "ir_remote.c"
        "rtc_ds3231.c"
        "time_keeper.c"
        "sched_task.c"
        "wifi_ap.c"
        "web_server.c"
        "button_monitor.c"
        "status_led.c"
    INCLUDE_DIRS "."
    # 配置页面直接打包进固件, 无需文件系统
    EMBED_FILES "web/index.html"
    REQUIRES
        nvs_flash
        esp_wifi
        esp_netif
        esp_event
        esp_http_server
        esp_driver_rmt
        esp_driver_i2c
        esp_driver_gpio
        esp_timer
        json
)
