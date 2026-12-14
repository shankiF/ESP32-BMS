/**
 * web_interface — WiFi AP 配置模式（无授权码版本）
 *
 * 启动热点 "CAR-BMS"（开放网络），内置 DNS 强制门户 + HTTP 配置页。
 * 相比原固件 v1.1：
 *   - 移除 /auth 授权码端点与锁定逻辑
 *   - 保留登录密码（默认 123456，可修改）
 *   - 功率条改为固定布局：绿→红渐变 + 可配功率上限(pwr_max_w)；
 *     长度/旁显(pbar_len/pbar_side)配置已移除（NVS 键保留不用）
 */
#pragma once

#include "esp_err.h"
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

#define WEB_AP_SSID     "CAR-BMS"
#define WEB_AP_ADDR     "192.168.4.1"

/** 进入配置模式：启动 AP + DNS 强制门户 + HTTP 服务 */
esp_err_t web_config_start(void);

/** 停止（重启前调用，释放端口） */
void web_config_stop(void);

bool web_config_active(void);

/** 配置模式"误入保护"①：开机以来**有没有人真正访问过**网页/接口（打开页面、拉配置、
 *  轮询诊断、控制器诊断、保存都算；只连上 AP 不算）。 */
bool web_interface_has_visit(void);

/** 配置模式"误入保护"②：AP 上有没有已关联的客户端（手机连上 CAR-BMS 即为真，
 *  哪怕还没打开网页）。★ 判据必须同时看这条：连 Wi-Fi 这一步本身就常常要几十秒。 */
bool web_interface_ap_has_client(void);

#ifdef __cplusplus
}
#endif
