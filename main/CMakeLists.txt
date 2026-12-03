idf_component_register(
    SRCS "main.c"
         "app_config.c"
         "app_font_cjk_16.c"
         "app_ui.c"
         "app_audio.c"
         "battery_status.c"
         "app_provision.c"
         "icom_protocol.c"
         "icom_net.c"
         "waterfall.c"
    INCLUDE_DIRS "."
    REQUIRES bsp esp_event esp_hw_support esp_netif esp_system esp_timer esp_wifi
             esp_http_server nvs_flash lvgl esp_lvgl_port
)
