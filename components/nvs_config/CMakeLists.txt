# 配置管理组件：NVS 持久化读写
idf_component_register(
    SRCS "nvs_config.c"
    INCLUDE_DIRS "include"
    REQUIRES nvs_flash
)
