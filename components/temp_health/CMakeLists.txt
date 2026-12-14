# 温度通道健康度：判断"这一路温度到底有没有传感器"
#
# 起因（2026-10-10 用户实拍 + 说明）：美蒂斯控制器的**电机温度通道一定存在**，
# 但绝大多数电机根本没装温度传感器，于是控制器每帧都回一个固定值。
# 纯 C、不依赖 IDF（和 range_est 一样可以在 PC 上跑主机自检）。
idf_component_register(
    SRCS "temp_health.c"
    INCLUDE_DIRS "include"
)
