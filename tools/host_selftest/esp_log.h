/* esp_log.h — 主机侧替身（只给 tools/run_host_selftest.py 用）
 *
 * 目的：让 components/ 里的**真**自检代码（range_est_selftest / apt_selftest /
 * meidisi_selftest）能在 PC 上用 MSVC 编译并直接运行，而不是只靠 Python 镜像。
 * 日志原样打到 stdout，方便看它是**停在哪一步**失败的。
 */
#pragma once
#include <stdio.h>

#define ESP_LOGI(tag, fmt, ...) printf("I %s: " fmt "\n", tag, ##__VA_ARGS__)
#define ESP_LOGW(tag, fmt, ...) printf("W %s: " fmt "\n", tag, ##__VA_ARGS__)
#define ESP_LOGE(tag, fmt, ...) printf("E %s: " fmt "\n", tag, ##__VA_ARGS__)
#define ESP_LOGD(tag, fmt, ...) ((void)0)
#define ESP_LOGV(tag, fmt, ...) ((void)0)
