/**
 * ui_layout — 布局计算实现（纵向自适应：320×170 与 320×240 均铺满）
 *
 * 所有坐标集中于此；调整任何区域大小/位置只改下面的常量。
 *
 * 版面分区（MARGIN=4）：
 *   上区            : SOC 大卡片 | 三行数据卡片（行高随屏高自适应）
 *   中区 h40        : 温度/压差卡(64) + 安时卡(84) | 底部宽卡片
 *   下区 h20 贴底    : 功率条 | MAX 卡 | MIN 卡
 */
#include "ui_layout.h"
#include "lcd_display.h"

/* ---------- 布局常量（调布局只改这里） ---------- */

#define MARGIN          4       /* 屏幕四周留白 */
#define COL_GAP         8       /* 左右列间距 */
#define ROW_GAP         4       /* 上/中/下三区之间的行距 */

#define TOP_Y           4
#define MID_H           40      /* 中区高度（温度卡/安时卡/底部宽卡片）
                                   参考图实测 38.9px（SOC 卡宽 469图内px = 152设备px
                                   反推），取 40：170 屏下 SOC 卡仍剩 94 高，够 88 大数字 */
#define BOT_H           20      /* 下区高度（功率条 + MAX/MIN 卡），固定 */

#define LEFT_W          152     /* 左列宽（SOC/温度/安时/功率条） */

/* 中排两卡宽度：参考图实测 温度 65.1 : 安时 51.9（比例 1.254）
   但参考图中排右侧另有元素，我们这里要铺满 LEFT_W，故按比例缩放后
   取 温度 64 + gap 4 + 安时 84 = 152 */
#define TEMP_CARD_W     64      /* 温度·压差卡宽（参考图 65.1） */
#define AH_CARD_W       (LEFT_W - TEMP_CARD_W - 4)       /* 安时卡宽 84 */
#define SIDE_CARD_W     74      /* MAX / MIN 卡宽（右列对半分） */

#define METRIC_ROW_GAP  3       /* 行间距 */

#define PBAR_THICK      16      /* 功率条厚度 */

#define SOC_DIGITS_H    64      /* SOC 大数字 40×64 */

void ui_layout_calc(const app_config_t *cfg, ui_layout_t *lo)
{
    (void)cfg;   /* 版面不受功率条长度/旁显配置影响 */

    const int ui_h    = lcd_height();
    const int right_x = MARGIN + LEFT_W + COL_GAP;        /* 164 */
    const int right_w = LCD_WIDTH - right_x - MARGIN;     /* 152 */

    /* 三区纵向自适应：下区贴底、中区固定高、上区吃掉剩余高度
       170 → 上区 102 / 行高 32；240 → 上区 172 / 行高 55 */
    const int bot_y = ui_h - MARGIN - BOT_H;
    const int mid_y = bot_y - ROW_GAP - MID_H;
    const int top_h = mid_y - ROW_GAP - TOP_Y;
    const int row_h = (top_h - 2 * METRIC_ROW_GAP) / 3;

    /* --- 左上：SOC 大卡片（仅数字+%） --- */
    lo->soc_card.x = MARGIN;
    lo->soc_card.y = TOP_Y;
    lo->soc_card.w = LEFT_W;
    lo->soc_card.h = top_h;

    lo->soc_digits.x = MARGIN + 4;
    lo->soc_digits.y = TOP_Y + (top_h - SOC_DIGITS_H) / 2;
    lo->soc_digits.w = LEFT_W - 8;
    lo->soc_digits.h = SOC_DIGITS_H;

    /* --- 左中：温度/压差卡 + 独立安时卡（安时右缘 = 功率条右缘） --- */
    lo->temp_card.x = MARGIN;
    lo->temp_card.y = mid_y;
    lo->temp_card.w = TEMP_CARD_W;
    lo->temp_card.h = MID_H;

    lo->ah_card.x = MARGIN + TEMP_CARD_W + 4;
    lo->ah_card.y = mid_y;
    lo->ah_card.w = AH_CARD_W;
    lo->ah_card.h = MID_H;

    /* --- 右上：三行数据卡片 --- */
    for (int i = 0; i < 3; i++) {
        lo->metric[i].x = right_x;
        lo->metric[i].y = TOP_Y + i * (row_h + METRIC_ROW_GAP);
        lo->metric[i].w = right_w;
        lo->metric[i].h = row_h;
    }

    /* --- 右中：底部宽卡片 --- */
    lo->bottom.x = right_x;
    lo->bottom.y = mid_y;
    lo->bottom.w = right_w;
    lo->bottom.h = MID_H;

    /* --- 下区左：功率条（右缘对齐安时卡右缘） --- */
    lo->pbar.x = MARGIN;
    lo->pbar.y = bot_y + (BOT_H - PBAR_THICK) / 2;
    lo->pbar.w = LEFT_W;
    lo->pbar.h = PBAR_THICK;
    lo->pbar_cx = MARGIN + LEFT_W / 2;
    lo->pbar_h = PBAR_THICK;

    /* --- 下区右：MAX / MIN 单体电压圆角卡（横向并排，与上方卡片同风格） --- */
    lo->max_card.x = right_x;
    lo->max_card.y = bot_y;
    lo->max_card.w = SIDE_CARD_W;
    lo->max_card.h = BOT_H;

    lo->min_card.x = right_x + SIDE_CARD_W + 4;
    lo->min_card.y = bot_y;
    lo->min_card.w = right_w - SIDE_CARD_W - 4;
    lo->min_card.h = BOT_H;
}
