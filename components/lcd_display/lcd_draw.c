/**
 * lcd_draw — 分带渲染绘制原语
 *
 * 所有函数直接写入 lcd_st7789.c 管理的行缓冲 s_band_fb，
 * 坐标为屏幕坐标（320×170），自动裁剪到当前带 [band_y, band_y+band_h)。
 * 带外内容被丢弃——调用方（ui_main.c）按带组织绘制即可实现"画满一屏"。
 */
#include "lcd_display.h"
#include "lcd_font_data.h"

#include <string.h>
#include <stddef.h>
#include <math.h>

/* ---------- 像素（带裁剪） ---------- */

static inline void px(int x, int y, uint16_t color)
{
    if (x < 0 || x >= LCD_WIDTH) return;
    int by = y - lcd_band_y();
    if (by < 0 || by >= lcd_band_h()) return;
    lcd_band_fb()[by * LCD_WIDTH + x] = color;
}

uint16_t lcd_rgb(uint8_t r, uint8_t g, uint8_t b)
{
    return (uint16_t)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
}

/* 底色档 id → RGB565。入参是「底色段内的下标」(0..LCD_CARD_COLOR_COUNT-1)，
   由调用方（ui_main.c）把 nvs 里的 ui_color_id_t（8..15）减掉偏移后传入。
   非法值回退深海军蓝而不是黑色 —— 配置损坏时屏幕还能看，不会一片全黑。 */
uint16_t lcd_card_color(uint8_t idx)
{
    static const uint16_t tbl[LCD_CARD_COLOR_COUNT] = {
        LCD_COLOR_CARD_NAVY,    /* 0 #15416E 方块内填充（默认） */
        LCD_COLOR_CARD_TEAL,    /* 1 #0E3B38 */
        LCD_COLOR_CARD_PLUM,    /* 2 #33163A */
        LCD_COLOR_CARD_UMBRA,   /* 3 #1E1F26 */
        LCD_COLOR_CARD_BROWN,   /* 4 #3A2418 */
        LCD_COLOR_CARD_OLIVE,   /* 5 #2B3312 */
        LCD_COLOR_CARD_SLATE,   /* 6 #27405A */
        LCD_COLOR_CARD_MAROON,  /* 7 #3D1520 */
        LCD_COLOR_CARD_VOID,    /* 8 #00142C 方块外屏幕底色 */
    };
    return (idx < LCD_CARD_COLOR_COUNT) ? tbl[idx] : LCD_COLOR_CARD_NAVY;
}

/* ---------- 基础图形 ---------- */

void lcd_fill_rect(int x, int y, int w, int h, uint16_t color)
{
    if (w <= 0 || h <= 0) return;
    int y0 = y > lcd_band_y() ? y : lcd_band_y();
    int y1 = y + h < lcd_band_y() + lcd_band_h() ? y + h : lcd_band_y() + lcd_band_h();
    int x0 = x > 0 ? x : 0;
    int x1 = x + w < LCD_WIDTH ? x + w : LCD_WIDTH;
    for (int yy = y0; yy < y1; yy++) {
        uint16_t *row = &lcd_band_fb()[(yy - lcd_band_y()) * LCD_WIDTH];
        for (int xx = x0; xx < x1; xx++) row[xx] = color;
    }
}

void lcd_draw_rect(int x, int y, int w, int h, uint16_t color)
{
    if (w <= 0 || h <= 0) return;
    lcd_fill_rect(x, y, w, 1, color);
    lcd_fill_rect(x, y + h - 1, w, 1, color);
    lcd_fill_rect(x, y, 1, h, color);
    lcd_fill_rect(x + w - 1, y, 1, h, color);
}

/* 圆角实心矩形：中间矩形 + 四角实心圆（同色，重叠无缝） */
void lcd_fill_round_rect(int x, int y, int w, int h, int r, uint16_t color)
{
    if (w <= 0 || h <= 0) return;
    if (r <= 0) { lcd_fill_rect(x, y, w, h, color); return; }
    if (r > w / 2) r = w / 2;
    if (r > h / 2) r = h / 2;
    lcd_fill_rect(x + r, y, w - 2 * r, h, color);
    lcd_fill_rect(x, y + r, w, h - 2 * r, color);
    lcd_fill_circle(x + r,         y + r,         r, color);
    lcd_fill_circle(x + w - 1 - r, y + r,         r, color);
    lcd_fill_circle(x + r,         y + h - 1 - r, r, color);
    lcd_fill_circle(x + w - 1 - r, y + h - 1 - r, r, color);
}

/** 单像素（写入当前带缓冲，越界/出带自动裁剪）。
 *  给"按角度逐点判定"的图形用（倒计时圆环等）—— 这类图形无法用矩形/整圆表达。 */
void lcd_pixel(int x, int y, uint16_t color)
{
    px(x, y, color);
}

void lcd_draw_circle(int cx, int cy, int r, uint16_t color)
{
    if (r <= 0) return;
    /* 判定：像素到圆心的距离落在 [r-0.5, r+0.5] 环带内。
       用整数比较（整体 ×4，避免开方/浮点）：
           (2r-1)²  ≤  4·(dx²+dy²)  ≤  (2r+1)²
       ⚠ 不用中点法（Bresenham）的原因：它在某些半径上会**缺格**
         （实测 r=8 比理想圆少 4 个点）→ 圆上出现平段，看着不圆润
         （用户对比朋友实机后反馈 "圆形不够圆润"）。本算法在任意 r 都是规整的。 */
    long lin  = (long)(2 * r - 1) * (2 * r - 1);
    long lout = (long)(2 * r + 1) * (2 * r + 1);
    for (int dy = -r; dy <= r; dy++) {
        for (int dx = -r; dx <= r; dx++) {
            long t = 4L * ((long)dx * dx + (long)dy * dy);
            if (t >= lin && t <= lout) px(cx + dx, cy + dy, color);
        }
    }
}

void lcd_fill_circle(int cx, int cy, int r, uint16_t color)
{
    if (r <= 0) return;
    for (int dy = -r; dy <= r; dy++) {
        int w = (int)(0.5f + sqrtf((float)(r * r - dy * dy)));
        for (int dx = -w; dx <= w; dx++) px(cx + dx, cy + dy, color);
    }
}

/* ---------- 通用位图字形绘制 ---------- */

/**
 * 绘制 1bpp 字形（行主序，每行 stride 字节，MSB 在左），带裁剪。
 * gw/gh 为字形像素尺寸。返回字形宽度 gw。
 */
static int draw_glyph(int x, int y, const uint8_t *bits, int gw, int gh,
                      int stride, uint16_t color)
{
    for (int row = 0; row < gh; row++) {
        int sy = y + row;
        if (sy < lcd_band_y() || sy >= lcd_band_y() + lcd_band_h()) continue;
        const uint8_t *line = bits + row * stride;
        for (int col = 0; col < gw; col++) {
            if (line[col >> 3] & (0x80 >> (col & 7))) px(x + col, sy, color);
        }
    }
    return gw;
}

/* RGB565 图像（开机表情图等），带裁剪 */
void lcd_draw_img565(int x, int y, int w, int h, const uint16_t *pixels)
{
    for (int row = 0; row < h; row++) {
        int sy = y + row;
        if (sy < lcd_band_y() || sy >= lcd_band_y() + lcd_band_h()) continue;
        const uint16_t *line = pixels + row * w;
        for (int col = 0; col < w; col++) px(x + col, sy, line[col]);
    }
}

/* RGB565 图像 + 颜色键控（跳过 == key 的像素，露出底带底色）。
 * 开机动画专用：动画 bin 里"抠掉背景"的像素全部填 LCD_COLOR_CARD_VOID，
 * 键控后动画背景 = ui_scr_bg()，用户改了 scr_bg 底色也不会出现 tile 方块。
 * 前提：动画素材内部不含与 key 相同的像素（tools/gen_boot_anim.py 生成后离线校验）。 */
void lcd_draw_img565_key(int x, int y, int w, int h, const uint16_t *pixels, uint16_t key)
{
    for (int row = 0; row < h; row++) {
        int sy = y + row;
        if (sy < lcd_band_y() || sy >= lcd_band_y() + lcd_band_h()) continue;
        const uint16_t *line = pixels + row * w;
        for (int col = 0; col < w; col++) {
            uint16_t v = line[col];
            if (v != key) px(x + col, sy, v);
        }
    }
}

/* ---------- 文本 ---------- */

/* ASCII 8×16：可打印 32-126 */
int lcd_text(int x, int y, const char *s, uint16_t color)
{
    int cx = x;
    for (; *s; s++) {
        uint8_t c = (uint8_t)*s;
        if (c < 32 || c > 126) c = '?';
        draw_glyph(cx, y, font_ascii_8x16[c - 32], 8, 16, 1, color);
        cx += 8;
    }
    return cx - x;
}

/* UTF-8 解码出单个码点，返回消耗字节数（0=非法） */
static int utf8_decode(const char *s, uint32_t *cp)
{
    uint8_t c = (uint8_t)s[0];
    if (c < 0x80) { *cp = c; return 1; }
    if ((c & 0xE0) == 0xC0 && (uint8_t)s[1]) {
        *cp = ((c & 0x1F) << 6) | ((uint8_t)s[1] & 0x3F); return 2;
    }
    if ((c & 0xF0) == 0xE0 && (uint8_t)s[1] && (uint8_t)s[2]) {
        *cp = ((c & 0x0F) << 12) | (((uint8_t)s[1] & 0x3F) << 6) | ((uint8_t)s[2] & 0x3F);
        return 3;
    }
    return 0;
}

/* 在 UTF-8 字符表中查找码点索引，找不到返回 -1 */
static int cn_index(uint32_t cp)
{
    const char *p = font_cn_chars;
    int idx = 0;
    while (*p) {
        uint32_t c;
        int n = utf8_decode(p, &c);
        if (n == 0) break;
        if (c == cp) return idx;
        p += n; idx++;
    }
    return -1;
}

/* 混合文本：中文 16×16，ASCII 8×16（UTF-8 输入） */
int lcd_text_cn(int x, int y, const char *utf8, uint16_t color)
{
    int cx = x;
    while (*utf8) {
        uint32_t cp;
        int n = utf8_decode(utf8, &cp);
        if (n == 0) break;
        if (cp < 0x80) {
            uint8_t c = (cp < 32 || cp > 126) ? '?' : (uint8_t)cp;
            draw_glyph(cx, y, font_ascii_8x16[c - 32], 8, 16, 1, color);
            cx += 8;
        } else if (cp == 0xB0) {
            /* ° 度符号：专用 8×16 字形（手绘圆环，靠格子上方）。
               上移 2px 让圆环顶部与数字/字母的顶线对齐，视觉上不再
               像"贴着数字"，同时字库本体已靠格右缘，与 "C" 留出间隙。 */
            draw_glyph(cx, y - 2, font_deg_8x16[0], 8, 16, 1, color);
            cx += 8;
        } else {
            int i = cn_index(cp);
            if (i >= 0) draw_glyph(cx, y, font_cn_16x16[i], 16, 16, 2, color);
            else        lcd_fill_rect(cx, y, 16, 16, color);  /* 缺字：实块 */
            cx += 16;
        }
        utf8 += n;
    }
    return cx - x;
}

/* 大号混排：中文 24×24 + ASCII 12×24（UTF-8 输入），返回像素宽度 */
int lcd_text_cn24(int x, int y, const char *utf8, uint16_t color)
{
    int cx = x;
    while (*utf8) {
        uint32_t cp;
        int n = utf8_decode(utf8, &cp);
        if (n == 0) break;
        if (cp < 0x80) {
            uint8_t c = (cp < 32 || cp > 126) ? '?' : (uint8_t)cp;
            draw_glyph(cx, y, font_ascii_12x24[c - 32], 12, 24, 2, color);
            cx += 12;
        } else {
            int i = cn_index(cp);
            if (i >= 0) draw_glyph(cx, y, font_cn_24x24[i], 24, 24, 3, color);
            else        lcd_fill_rect(cx, y, 24, 24, color);  /* 缺字：实块 */
            cx += 24;
        }
        utf8 += n;
    }
    return cx - x;
}

/* 数字字体 16×32（font_num_chars 子集，逐字符宽 16） */int lcd_num(int x, int y, const char *s, uint16_t color)
{
    int cx = x;
    for (; *s; s++) {
        const char *p = strchr(font_num_chars, *s);
        if (p == NULL || *s == '\0') {
            /* 缺字：跳一格 */
            cx += 16;
            continue;
        }
        draw_glyph(cx, y, font_num_16x32[(int)(p - font_num_chars)], 16, 32, 2, color);
        cx += 16;
    }
    return cx - x;
}

/* 大数字 48×88（0-9 % .，Arial Bold），SOC 卡尽量填满 */
int lcd_big(int x, int y, const char *s, uint16_t color)
{
    int cx = x;
    for (; *s; s++) {
        const char *p = strchr(font_big_chars, *s);
        if (p == NULL) { cx += 48; continue; }
        draw_glyph(cx, y, font_big_48x88[(int)(p - font_big_chars)], 48, 88, 6, color);
        cx += 48;
    }
    return cx - x;
}

/* ---------- 中排（温度卡 + 安时卡）专用，照《电池界面功能说明》左侧比例 ----------
 *
 * 参考图实测（SOC 卡宽 469图内px = 152设备px 反推）：
 *   温度文字：墨高 13.6、步进 9.7   -> 10×16 格、墨高 13
 *   安时数字：墨高 21.7、步进 15.6  -> 16×22 格、墨高 22
 *   安时 Ah ：墨高  6.8             ->  8×16 格、墨高  7
 *
 * 血泪规则不变：格宽 = 推进量，墨宽必须 < 格宽，否则相邻字符粘连。
 */

/* 温度/压差文字：10×16 格，支持 °（U+00B0 用同格专用字形） */
int lcd_text_mid(int x, int y, const char *utf8, uint16_t color)
{
    int cx = x;
    while (*utf8) {
        uint32_t cp;
        int n = utf8_decode(utf8, &cp);
        if (n == 0) break;
        if (cp == 0xB0) {
            /* ° 度符号：10×16 专用字形，圆环手绘在格子右上，
               与左侧数字、右侧 "C" 都天然留出间隙（不再粘连）。 */
            draw_glyph(cx, y, font_deg_temp_10x16[0], 10, 16, 2, color);
            cx += 10;
        } else if (cp < 0x80) {
            uint8_t c = (cp < 32 || cp > 126) ? '?' : (uint8_t)cp;
            draw_glyph(cx, y, font_temp_10x16[c - 32], 10, 16, 2, color);
            cx += 10;
        } else {
            /* 中排温度卡只有 ASCII，真出现中文就退回 16×16 小字 */
            int i = cn_index(cp);
            if (i >= 0) draw_glyph(cx, y, font_cn_16x16[i], 16, 16, 2, color);
            else        lcd_fill_rect(cx, y, 10, 16, color);
            cx += 16;
        }
        utf8 += n;
    }
    return cx - x;
}

/* 安时数字：16×22 格（font_num_chars 同字符集） */
int lcd_num_mid(int x, int y, const char *s, uint16_t color)
{
    int cx = x;
    for (; *s; s++) {
        const char *p = strchr(font_num_chars, *s);
        if (p == NULL) { cx += 16; continue; }
        draw_glyph(cx, y, font_mid_16x22[(int)(p - font_num_chars)], 16, 22, 2, color);
        cx += 16;
    }
    return cx - x;
}

/* 小数位数字：12×18 格（墨高 14 = 整数位 0.636，参考图如此）。
 * y 传入的是**整数位数字的顶**，内部自动把小数位推到与整数位同底（基线对齐）：
 *   整数位墨高 21 -> 底 = y+20；小数位格高 18、数字墨底在格内第 15 行
 *   -> 小数位格顶 = (y+20) - 15 = y + 5。 */
int lcd_num_frac(int x, int y, const char *s, uint16_t color)
{
    const int gy = y + 5;                 /* 基线对齐后的格顶 */
    int cx = x;
    for (; *s; s++) {
        const char *p = strchr(font_num_chars, *s);
        if (p == NULL) { cx += 12; continue; }
        draw_glyph(cx, gy, font_frac_12x18[(int)(p - font_num_chars)], 12, 18, 2, color);
        cx += 12;
    }
    return cx - x;
}

/* Ah 小字：7×16 格、墨高 7、步进 7（参考图 pitch 7.2，所以不能用 8px 格，否则字母间空隙过大）。
 * 参考图里 "Ah" 的右缘与小数位数字右缘完全对齐（都距卡片右内缘 5px），
 * 即 Ah 正压在小数点后那一位的上方。调用方传入的就是**右缘对齐后的左起点**。 */
int lcd_text_ah(int x, int y, const char *s, uint16_t color)
{
    int cx = x;
    for (; *s; s++) {
        uint8_t c = (*s < 32 || *s > 126) ? '?' : (uint8_t)*s;
        draw_glyph(cx, y, font_ah_7x16[c - 32], 7, 16, 1, color);
        cx += 7;
    }
    return cx - x;
}
