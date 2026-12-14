# BMS 通信组件：BLE 扫描、连接管理、JK/ANT/JBD 协议解析
idf_component_register(
    SRCS "bms_comm.c" "bms_scanner.c" "bms_jk.c" "bms_ant.c" "bms_jbd.c"
    INCLUDE_DIRS "include"
    REQUIRES bt nvs_config esp_timer
    PRIV_REQUIRES esp_coex
)
