# 控制器通信组件：第三方控制器（电动车控制器）BLE 协议
#
# 当前：美蒂斯 / APT
#   meidisi_proto.c —— 美蒂斯 纯协议层（无平台依赖，可离线自检）
#   apt_proto.c     —— APT 控制器纯协议层（同上）
#   ctrl_comm.c     —— BLE 连接/发现/轮询/解析（第 2 条连接，复用 bms_comm 已初始化的 NimBLE）
# 未来：在此目录追加其它控制器协议，保持"一种控制器一个协议文件"的结构。
idf_component_register(
    SRCS "meidisi_proto.c" "apt_proto.c" "ctrl_comm.c"
    INCLUDE_DIRS "include"
    REQUIRES bt nvs_config esp_timer
    PRIV_REQUIRES bms_comm
)
