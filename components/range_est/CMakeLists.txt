# 估算里程组件：由"控制器速度 + BMS 功率/总压/剩余容量"估算剩余续航
#
# range_est.c —— 算法本体（含 range_est_selftest() 黄金向量自检）
# 只用到 ESP_LOG*，而 log 是 IDF 给每个组件的公共依赖，不用在这里显式写。
idf_component_register(
    SRCS "range_est.c"
    INCLUDE_DIRS "include"
)
