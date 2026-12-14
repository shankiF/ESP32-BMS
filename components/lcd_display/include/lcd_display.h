/**
 * lcd_display — ST7789 显示驱动与主界面 UI
 *
 * 硬件（原理图 V1.0）：
 *   SCK=GPIO6  MOSI=GPIO7  CS=GPIO3  DC=GPIO2  RST=GPIO10  BL=GPIO5(PWM)
 *   3.2 寸 ST7789 240×320，横屏 320×170 可视区使用
 *
 * 渲染模型：分带渲染（与原固件的行缓冲 + 脏区刷写一致），
 *   ESP32-C3 内存不足以容纳全帧缓冲（153KB），按 BAND 绘制并即时刷写。
 */
#pragma once

#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"
#include "bms_comm.h"

#ifdef __cplusplus
extern "C" {
#endif

#define LCD_WIDTH       320
#define LCD_HEIGHT_PHYS 240             /* 面板 GRAM 物理高度（横屏） */
#define LCD_HEIGHT_DEF  170             /* 默认可视高度（用户屏 320×170） */
#define LCD_BAND_H      64              /* 渲染带高度（320×64×2 = 40KB DMA 缓冲） */
#define LCD_NUM_BANDS_MAX ((LCD_HEIGHT_PHYS + LCD_BAND_H - 1) / LCD_BAND_H)  /* 240 → 4 */

/* 可视区高度与 Y 偏移（Web 可配，适配 320×170 / 320×240 及有偏移的模组） */
int  lcd_height(void);
void lcd_set_height(int h);         /* 60..240 */
int  lcd_y_offset(void);
void lcd_set_y_offset(int y);       /* 0..180 */

/* 常用颜色 RGB565（绿/黄/青/玫红 按原厂参考图《电池界面功能说明》校准） */
#define LCD_COLOR_BG       0x0083   /* #06101D 深蓝黑底 */
#define LCD_COLOR_PANEL    0x10E5   /* 卡片底色 */
#define LCD_COLOR_WHITE    0xFFFF
#define LCD_COLOR_BLACK    0x0000
#define LCD_COLOR_GRAY     0x7BEF
#define LCD_COLOR_YELLOW   0xF7EC   /* #F7FF60 柠檬黄（参考图"电压"行） */
#define LCD_COLOR_GREEN    0x57E0   /* #50FE00 黄绿（参考图"电流"行） */
#define LCD_COLOR_RED      0xF800   /* 纯红（报警/SOC 低） */
#define LCD_COLOR_ROSE     0xFBAE   /* #FF7676 浅红（参考图"功率"行） */
#define LCD_COLOR_CYAN     0x77F9   /* #70FECF 薄荷青（参考图"剩余里程"行） */
#define LCD_COLOR_BLUE     0x04BF
#define LCD_COLOR_PINK     0xF81F

/* ---------------- 数值界面底色档（专为"卡片面板 / 整屏背景"设计的低饱和深色） ----------------
 *
 * ⚠ 这些**不是**前景色。前景色（上面的黄/绿/红…）是高亮高饱和的，拿来做底色会让
 *   同色系文字直接糊掉；反之底色拿去做文字又会看不清。Web 端用两个独立下拉框区分。
 *
 * 标定（参考图 + 教程实拍交叉验证）：
 *   教程实拍照片卡片内实测 RGB(0,68,124) = #00447C —— 就是这块屏实际显示的颜色，最权威
 *   《电池界面功能说明》卡片内实测 RGB(21,65,110) = #15416E —— 设计稿版本
 *   两者色相一致（深海军蓝），仅亮度差一档，取设计稿那档作为默认。
 *   旧值 LCD_COLOR_PANEL(0x10E5 → RGB 16,28,44) 明显偏灰偏暗，是本次修正的对象。
 */
#define LCD_COLOR_CARD_NAVY    0x120D   /* #15416E 深海军蓝 —— 方块内填充（参考图实测，默认） */
#define LCD_COLOR_CARD_TEAL    0x09C7   /* #0E3B38 深墨绿 */
#define LCD_COLOR_CARD_PLUM    0x30A7   /* #33163A 深紫 */
#define LCD_COLOR_CARD_UMBRA   0x18E4   /* #1E1F26 深炭灰（中性） */
#define LCD_COLOR_CARD_BROWN   0x3923   /* #3A2418 深棕 */
#define LCD_COLOR_CARD_OLIVE   0x2982   /* #2B3312 深橄榄 */
#define LCD_COLOR_CARD_SLATE   0x220B   /* #27405A 石板蓝（比 NAVY 亮，强光下更清楚） */
#define LCD_COLOR_CARD_MAROON  0x38A4   /* #3D1520 深酒红 */
#define LCD_COLOR_CARD_VOID    0x00A5   /* #00142C 近黑（参考图实测「方块外」屏幕底色） */

/** 底色档档数（与 nvs_config 的 ui_color_id_t 底色段一致：8..16 共 9 档） */
#define LCD_CARD_COLOR_COUNT   9

/** 底色档 id(0..7) → RGB565。非法 id 回退深海军蓝（不返回黑，避免误配置直接变全黑屏） */
uint16_t lcd_card_color(uint8_t idx);

uint16_t lcd_rgb(uint8_t r, uint8_t g, uint8_t b);

/* ---------------- 驱动 ---------------- */

/** 初始化 SPI、ST7789、背光 PWM、行缓冲 */
esp_err_t lcd_display_init(void);

/** 背光亮度 0-100 */
void lcd_set_brightness(uint8_t pct);

/** 旋转 180°（写入 MADCTL，立即生效） */
void lcd_set_rotate180(bool rot180);

/* ---------------- 分带绘制 ---------------- */

/** 开始一个绘制带：清空行缓冲为指定底色，后续绘制自动裁剪到 [band_y, band_y+band_h) */
void lcd_band_begin(int band_y, int band_h, uint16_t bg);

/** 当前带刷写到屏幕 */
void lcd_band_flush(void);

/**
 * 按面板物理高度整屏清黑（清 GRAM 0..239）。
 * 开机必须调用一次：GRAM 上电内容为随机噪点，若可视区小于物理高度，
 * 只刷可视区会留下永久花屏。
 */
void lcd_clear_all(void);
/** 整屏清 GRAM（全部物理行，含可视区外）—— 用**指定**底色。
 *  ★ 页面首绘要用 `lcd_clear_all_color(ui_scr_bg())` 而不是 `lcd_clear_all()`：
 *    后者固定用 LCD_COLOR_BG，而页面每个带刷的是配置的 scr_bg。两个色不一样时，
 *    可视区之外的那几行（`screen_h`/`yoff` 与模组实际可视范围不一致时就有）会留着
 *    第三种颜色 → 屏幕出现一条水平分界（实拍"底色分成两块"的根因）。
 *    参考固件 v1.1正式版.bin 的 connection_ui_draw 就是"整屏一次刷成同一个色"，
 *    所以它没有这个问题。 */
void lcd_clear_all_color(uint16_t bg);

/* 当前带状态（lcd_draw.c 内部使用） */
uint16_t *lcd_band_fb(void);
int       lcd_band_y(void);
int       lcd_band_h(void);

/* 绘制原语（坐标为屏幕坐标，自动裁剪到当前带） */
void lcd_fill_rect(int x, int y, int w, int h, uint16_t color);
void lcd_draw_rect(int x, int y, int w, int h, uint16_t color);
void lcd_fill_round_rect(int x, int y, int w, int h, int r, uint16_t color);
void lcd_draw_circle(int cx, int cy, int r, uint16_t color);
/** 单像素（写当前带缓冲，越界/出带自动裁剪）；给按角度逐点判定的图形用，如倒计时圆环 */
void lcd_pixel(int x, int y, uint16_t color);
void lcd_fill_circle(int cx, int cy, int r, uint16_t color);

/** 绘制 RGB565 位图（自动裁剪到当前带） */
void lcd_draw_img565(int x, int y, int w, int h, const uint16_t *pixels);
/** 绘制 RGB565 位图 + 颜色键控：跳过 == key 的像素（露出当前带底色）。
 *  开机动画用：动画 bin 抠掉的背景像素填 LCD_COLOR_CARD_VOID，
 *  键控后背景 = ui_scr_bg()，用户改 scr_bg 不会出现 tile 方块。 */
void lcd_draw_img565_key(int x, int y, int w, int h, const uint16_t *pixels, uint16_t key);

/** ASCII 文本 8×16，返回像素宽度 */
int  lcd_text(int x, int y, const char *s, uint16_t color);
/** 混合文本：中文 16×16 + ASCII 8×16（UTF-8 输入），返回像素宽度 */
int  lcd_text_cn(int x, int y, const char *utf8, uint16_t color);
/** 大号混合文本：中文 24×24 + ASCII 12×24（UTF-8 输入），返回像素宽度 */
int  lcd_text_cn24(int x, int y, const char *utf8, uint16_t color);
/** 数字 16×32（支持 0-9 % . - + : k W A h V L K M H 空格），返回像素宽度 */
int  lcd_num(int x, int y, const char *s, uint16_t color);
/** 大数字 48×88（0-9 % .），SOC 卡尽量填满，返回像素宽度 */
int  lcd_big(int x, int y, const char *s, uint16_t color);

/* ---- 中排（温度卡 + 安时卡）专用，照《电池界面功能说明》左侧比例 ---- */

/** 温度/压差文字：10×16 格（墨高 13，步进 10），支持 °（U+00B0）。
 *  参考图实测墨高 13.6、步进 9.7 —— 不能用 lcd_text(8×16)，会又小又挤。 */
int  lcd_text_mid(int x, int y, const char *utf8, uint16_t color);
/** 安时数字：16×22 格（墨高 22，步进 16）。参考图实测墨高 21.7、步进 15.6。 */
int  lcd_num_mid(int x, int y, const char *s, uint16_t color);
/** 小数位数字：12×18 格（墨高 14，是整数位的 0.636 —— 参考图小数点后一位明显小一号）。
 *  y 传整数位数字的顶即可，内部自动基线对齐。 */
int  lcd_num_frac(int x, int y, const char *s, uint16_t color);
/** Ah 小字：7×16 格、墨高 7、步进 7，贴卡片右上角（右缘与小数位对齐） */
int  lcd_text_ah(int x, int y, const char *s, uint16_t color);

/* ---------------- UI ---------------- */

/** 主界面（BMS 数据变化时调用；内部仅重绘变化的卡片） */
void ui_draw_main(const bms_data_t *bms);

/** 强制全量重绘主界面（配置变更/旋转后） */
void ui_invalidate(void);

/** 开机停留页的统一约定：@param abort 每帧/每 100ms 问一次，返回 true 就**立刻结束**开机画面。
 *  调用方（main.c）用它实现"开机时已经连上 BMS → 直接进主界面"，传 NULL = 播满全程。 */
typedef bool (*ui_boot_abort_cb)(void);

/** 开机品牌页（24×24 大字：靠北出品 / 必属好嘢），停留约 1.5s（原 2.5s） */
void ui_draw_splash(ui_boot_abort_cb abort_cb);

/** 开机动画：cfg.boot_anim 选择
 *    0 = 关闭（走 ui_draw_splash 品牌页）
 *    1 = 小摩托（熊猫骑车 + 霓虹"骑上我心爱的小摩托~"）
 *    2 = 小兔子（卡通兔 + julie 摩托彩字）
 *  两者均为左图右字，约 1.5s（原 2.5s：25 帧×100ms → 20 帧×75ms）。 */
void ui_draw_boot_anim(ui_boot_abort_cb abort_cb);

/** 连接中界面 */
void ui_draw_connecting(void);

/** 未配置 BMS 的待机引导界面 */
void ui_draw_idle(void);

/** WiFi 配置模式界面（显示 AP 名与配置地址） */
void ui_draw_config_mode(const char *ap_ssid, const char *addr_text);

/** 配置模式倒计时**圆环**（画在左列文字与二维码之间的空档，不改原版面）：
 *   secs > 0 ：黄色圆弧按比例扫过（末端亮白 = 旋转感），圆心显示剩余秒数
 *   secs == 0：满环 + "0"，调用方随即 esp_restart
 *   secs < 0 ：把环擦掉（有人访问过配置页 → 保护已取消）
 *  @param total_s 倒计时总秒数（由调用方给，别在两个模块里各抄一份宏）
 *  只重画圆环压到的那一两个渲染带，其余带一个像素都不碰（二维码不闪）。 */
void ui_config_countdown(int secs, int total_s);

#ifdef __cplusplus
}
#endif
