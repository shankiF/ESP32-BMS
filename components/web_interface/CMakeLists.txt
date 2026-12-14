idf_component_register(SRCS "web_interface.c"
                       INCLUDE_DIRS "include"
                       EMBED_FILES "www/index.html"
                       REQUIRES esp_wifi esp_http_server esp_netif nvs_flash
                                nvs_config bms_comm ctrl_comm range_est temp_health cjson lwip esp_timer)
