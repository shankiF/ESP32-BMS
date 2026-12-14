/**
 * ui_layout — 布局计算实现
 *
 * 所有坐标集中于此；调整任何区域大小/位置只改下面的常量。
 *
 * 屏幕坐标系：320×170 横屏
 *
 * ┌──────────────┬──────────────────────┐
 * │  SOC 大卡片   │  数据卡片 0 (可配置)  │
 * │  (仅数字+%)   │  数据卡片 1          │ y 4..106
 * │              │  数据卡片 2          │
 * ├─────────┬────┼──────────────────────┤
 * │温度/压差│安时 │  底部宽卡片(剩余里程) │ y 110..142
 * ├─────────┴────┼───────────┬──────────┤
 * │  功率渐变条   │  MAX 卡   │  MIN 卡   │ y 146..166
 * └──────────────┴───────────┴──────────┘
 */
#pragma once

#include <stdint.h>
#include <stdbool.h>
#include "nvs_config.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    int16_t x, y, w, h;
} ui_rect_t;

typedef struct {
    /* 左上：SOC 大卡片（仅数字+%，无中文状态文本） */
    ui_rect_t soc_card;         /* SOC 卡片背景 */
    ui_rect_t soc_digits;       /* SOC 大数字绘制区（卡内居中用） */
    /* 左中：温度/压差卡 + 安时卡（并排，安时右缘 = 功率条右缘） */
    ui_rect_t temp_card;        /* 温度(上排)/压差(下排) */
    ui_rect_t ah_card;          /* 剩余容量 Ah（独立卡片） */
    /* 右上：三行数据卡片（内容/颜色可配置） */
    ui_rect_t metric[3];
    /* 右中：底部宽卡片（默认剩余里程，保留） */
    ui_rect_t bottom;
    /* 底部左：功率条（绿→红渐变，双向条）：
       ★ 放电从**左**端起往右长，充电从**右**端起往左长（底轨渐变同镜像）。
       实现见 ui_main.c::draw_pbar()（`charging ? (iw-1-i) : i`）。 */
    ui_rect_t pbar;
    int16_t   pbar_cx;          /* 双向条中心 */
    int16_t   pbar_h;           /* 条厚度 */
    /* 底部右：MAX / MIN 单体电压圆角卡（带圆圈图标，风格同上方卡片） */
    ui_rect_t max_card;
    ui_rect_t min_card;
} ui_layout_t;

/** 根据配置计算布局（配置变更后重新调用） */
void ui_layout_calc(const app_config_t *cfg, ui_layout_t *lo);

#ifdef __cplusplus
}
#endif
