idf_component_register(SRCS "main.c"
                       INCLUDE_DIRS "."
                       REQUIRES nvs_flash nvs_config bms_comm ctrl_comm range_est lcd_display web_interface)
