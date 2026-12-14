/**
 * ui_main — 主界面绘制（分带渲染 + 脏区重绘） 320×170
 *
 * 界面结构见 ui_layout.h 头图。渲染带（LCD_BAND_H=64）：
 *   带 0 (y   0-63) : SOC 卡片上半 + 三行数据卡片上半
 *   带 1 (y  64-127): SOC/数据卡片下半 + 中区卡片上部（y110-127）
 *   带 2 (y 128-169): 中区卡片下部 + 功率条 + MAX/MIN 卡
 *
 * 仅当对应数据变化时重绘对应带，避免整屏闪烁。
 */
#include "lcd_display.h"
#include "lcd_font_data.h"      /* font_ascii_8x16：圆圈图标里居中画字母要量墨迹 */
#include "ui_layout.h"
#include "qrcode_data.h"
#include "splash_img.h"
#include "boot_anim.h"
#include "nvs_config.h"
#include "bms_comm.h"
#include "ctrl_comm.h"
#include "range_est.h"
#include "temp_health.h"     /* 这一路温度到底有没有传感器（电机通道常挂 0） */

#include <stdio.h>
#include <string.h>
#include <math.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_timer.h"

/* ---------- 颜色映射 ---------- */

static uint16_t ui_color(uint8_t id)
{
    switch ((ui_color_id_t)id) {
    case UI_COLOR_YELLOW: return LCD_COLOR_YELLOW;
    case UI_COLOR_GREEN:  return LCD_COLOR_GREEN;
    case UI_COLOR_RED:    return LCD_COLOR_RED;
    case UI_COLOR_CYAN:   return LCD_COLOR_CYAN;
    case UI_COLOR_WHITE:  return LCD_COLOR_WHITE;
    case UI_COLOR_BLUE:   return LCD_COLOR_BLUE;
    case UI_COLOR_PINK:   return LCD_COLOR_PINK;
    case UI_COLOR_ROSE:   return LCD_COLOR_ROSE;
    default:              return LCD_COLOR_WHITE;
    }
}

/* ---------- 数值界面底色（Web 可配） ----------
 *
 * 两档独立：
 *   ui_card_bg() —— 所有圆角卡片的面板色（SOC / 三行数据 / 温度 / 安时 / 底部 / MAX-MIN / 功率条）
 *   ui_scr_bg()  —— 卡片之外整屏的背景色（卡片缝隙、圆角外）
 *
 * nvs 里存的是 ui_color_id_t 的**底色段**（UI_COLOR_CARD_NAVY=8 .. 15），
 * 转成 lcd_card_color 需要的 0..7 下标要减掉偏移。
 * 配置非法（旧固件残留 / NVS 损坏）时 lcd_card_color 会兜底到深海军蓝，
 * ui_color_is_background() 先判一次让语义更明确。
 */
static uint16_t ui_bg_from_cfg(uint8_t id, uint16_t fallback)
{
    if (!ui_color_is_background(id)) return fallback;
    return lcd_card_color((uint8_t)(id - UI_COLOR_CARD_NAVY));
}

static uint16_t ui_card_bg(void)
{
    return ui_bg_from_cfg(nvs_config_get()->card_bg_color, LCD_COLOR_CARD_NAVY);
}

static uint16_t ui_scr_bg(void)
{
    return ui_bg_from_cfg(nvs_config_get()->scr_bg_color, LCD_COLOR_CARD_NAVY);
}

/* ---------- 数值格式化 ---------- */

/* 当前控制器数据（速度表 / 控制器温度 / ★保护板离线兜底用）；ui_draw_main 每轮刷新。
   ⚠ 声明必须在 fmt_metric / pick_temp / draw_soc 之前（共享 static 铁律）。 */
static ctrl_data_t s_ctrl;

/* 本轮喂给 range_est 的输入。**渲染与脏判定必须共用这一份 + dyn_range_km() 这一个出口**：
   两处各写一遍就会出现"值变了但没标脏 → 不重绘"或反之（本项目刷新型显示的固有坑）。 */
static range_est_in_t s_rein;

/** 三格电信息的"有效值"：保护板在线 → 保护板数据；
 *  ★ 保护板断连重连期间 → 控制器母线数据（若控制器在线）：
 *    电压=母线电压、电流=母线电流、功率=power_w（ctrl_comm 内=vbus×ibus，
 *    控制器无原生功率字段时天然就是"母线电压×母线电流"）。
 *  保护板重新连上后自动切回保护板数据。其余指标不兜底（无对应控制器数据）。
 *  @return true=有可显示数值 */
static bool eff_metric_val(uint8_t id, const bms_data_t *d, float *v)
{
    if (d->online) {
        switch ((metric_id_t)id) {
        case METRIC_TOTAL_VOLTAGE: *v = d->total_voltage; return true;
        case METRIC_CURRENT:       *v = d->current;       return true;
        case METRIC_POWER:         *v = d->power;         return true;
        default:                   return false;
        }
    }
    if (s_ctrl.online) {
        switch ((metric_id_t)id) {
        case METRIC_TOTAL_VOLTAGE: *v = s_ctrl.vbus;    return true;
        case METRIC_CURRENT:       *v = s_ctrl.ibus;    return true;
        case METRIC_POWER:         *v = s_ctrl.power_w; return true;
        default:                   return false;
        }
    }
    return false;
}

/* 配置里哪些值会改变动态估算：①"速度满量程"当超速丢弃门限（v_max）；
   ②"是哪台设备"（BMS/控制器 MAC + 控制器类型）变了就清掉学到的 k。
   ★ 这两个 API（range_est_set_cfg / range_est_reset）原先**没有任何调用者**：
     v_max 恒 120 —— 量程设 60 的车跑到 70km/h 照样学习、量程设 200 的车过 120 就被判
     OVERRANGE；换保护板/换控制器后也继续用旧车学出来的 k。 */
static void range_est_sync_cfg(const app_config_t *cfg)
{
    static bool    s_first = true;
    static uint8_t s_sig[14];
    static uint16_t s_vmax;
    uint8_t sig[14];

    memcpy(sig,     cfg->bms_mac,  6);
    memcpy(sig + 6, cfg->ctrl_mac, 6);
    sig[12] = cfg->ctrl_type;
    sig[13] = (uint8_t)((cfg->bms_mac_valid ? 1 : 0) | (cfg->ctrl_mac_valid ? 2 : 0));

    const bool mac_changed  = !s_first && memcmp(sig, s_sig, sizeof(sig)) != 0;
    const bool vmax_changed = s_first || s_vmax != cfg->speed_max_kmh;
    memcpy(s_sig, sig, sizeof(sig));
    s_vmax = cfg->speed_max_kmh;

    if (vmax_changed) {
        range_est_cfg_t rc;
        range_est_cfg_defaults(&rc);
        rc.v_max_kmh = (float)cfg->speed_max_kmh;   /* 非法值由 set_cfg 自己回默认 */
        range_est_set_cfg(&rc);
    }
    /* range_est_reset() 内部会打日志说明它清掉了什么 */
    if (mac_changed) range_est_reset();
    s_first = false;
}

/** 动态估算的**唯一**出口：脏判定与渲染都走它，保证两处算出来的值一致。
 *  返回 <0 = 没有可用动态值（未勾选 / 还没学到 / 控制器或保护板断开 / 容量或总压未知），
 *  调用方回退静态 `remain_capacity × range_mul`。
 *  ★ cap 传的就是那个静态值 —— 动态续航**绝不允许**超过用户预设的系数续航
 *    （现场反馈：停一会儿车，动态续航已经大于满电系数续航了）。 */
static float dyn_range_km(const bms_data_t *d, const app_config_t *cfg)
{
    if (!cfg->range_dyn) return -1.0f;
    float cap = d->remain_capacity * cfg->range_mul;
    return range_est_km(&s_rein, cap);
}

/* 带符号量在**显示精度**下已经四舍五入到 0 时，把负号一起丢掉。
 * 现场实拍：停车待机电流只有 -0.04A，被打成 "-0.0A"、功率 "-0W"，看着像极性搞反了。
 * ⚠ half_step 必须和该格式的小数位一致（%.1f → 0.05，%.0f → 0.5）。 */
static float snap_signed_zero(float v, float half_step)
{
    return (v > -half_step && v < half_step) ? 0.0f : v;
}

static void fmt_metric(char *out, int n, uint8_t id, const bms_data_t *d,
                       const app_config_t *cfg)
{
    float fv;
    if (eff_metric_val(id, d, &fv)) {
        switch ((metric_id_t)id) {
        case METRIC_TOTAL_VOLTAGE: snprintf(out, n, "%.2fV", fv); return;
        case METRIC_CURRENT:
            fv = snap_signed_zero(fv, 0.05f);
            /* ≥100A 时省略小数，避免 "-120.6A" 溢出 152px 卡片 */
            if (fv >= 99.95f || fv <= -99.95f) snprintf(out, n, "%.0fA", fv);
            else                               snprintf(out, n, "%.1fA", fv);
            return;
        case METRIC_POWER: {
            /* ★ 用户约定（2026-10-11）：功率**不**按"负号=放电"印 —— 日常无论充放电都很少用
               负号表示功率。改成：放电 = 幅值不带符号，充电 = 显式 "+"。
               ⚠ 只改这里的印法：内部量仍是 +充/−放（range_est 的 Wh/km、功率条方向、
                 控制器 ctrl_cur_signed 换算、网页 diag 都不受影响）。 */
            const char *sg = (fv > 0.5f) ? "+" : "";   /* 0.5 = %.0f 的半格，别印出 "+0W" */
            float aw = fabsf(fv);
            if (aw >= 9999.5f) snprintf(out, n, "%s%.1fkW", sg, aw / 1000.0f);
            else               snprintf(out, n, "%s%.0fW", sg, aw);
            return;
        }
        default: break;     /* 其余指标走下面的原有逻辑 */
        }
    }
    if (!d->online) { snprintf(out, n, "--"); return; }
    switch ((metric_id_t)id) {
    case METRIC_CELL_MIN: snprintf(out, n, "%.3fV", d->cell_min_v); break;
    case METRIC_CELL_MAX: snprintf(out, n, "%.3fV", d->cell_max_v); break;
    case METRIC_CELL_AVG: snprintf(out, n, "%.3fV", d->cell_avg_v); break;
    case METRIC_REMAIN_RANGE: {
        /* 勾选"动态估算"(range_dyn) 时优先用 range_est；控制器断开/失联、还没学到、
           或容量/总压未知（老款 JK04 无容量偏移）→ 回退静态 `剩余容量 × range_mul`。
           动态值本身也被静态值当硬上限夹住（见 dyn_range_km）。 */
        float km = dyn_range_km(d, cfg);
        if (!(km >= 0.0f)) km = d->remain_capacity * cfg->range_mul;
        /* 里程最大 4 位数（9999），避免 5 位数值与"剩余里程"标签重叠 */
        if (km > 9999.0f)  km = 9999.0f;
        if (km < -999.0f)  km = -999.0f;
        snprintf(out, n, "%.0fKM", km);
        break;
    }
    default: snprintf(out, n, "--"); break;
    }
}

static const char *metric_label(uint8_t id)
{
    switch ((metric_id_t)id) {
    case METRIC_TOTAL_VOLTAGE: return "电压";
    case METRIC_CURRENT:       return "电流";
    case METRIC_POWER:         return "功率";
    case METRIC_CELL_MIN:      return "最低";
    case METRIC_CELL_MAX:      return "最高";
    case METRIC_CELL_AVG:      return "平均";
    case METRIC_REMAIN_RANGE:  return "里程";   /* 4 字标签会溢出卡片，用 2 字 */
    default:                   return "--";
    }
}

/* 底部宽卡片 id → metric id（兼容原固件取值） */
static uint8_t bottom_to_metric(uint8_t bottom)
{
    switch ((bottom_id_t)bottom) {
    case BOTTOM_REMAIN_RANGE:  return METRIC_REMAIN_RANGE;
    case BOTTOM_TOTAL_VOLTAGE: return METRIC_TOTAL_VOLTAGE;
    case BOTTOM_CURRENT:       return METRIC_CURRENT;
    case BOTTOM_POWER:         return METRIC_POWER;
    case BOTTOM_CELL_MIN:      return METRIC_CELL_MIN;
    case BOTTOM_CELL_MAX:      return METRIC_CELL_MAX;
    case BOTTOM_CELL_AVG:      return METRIC_CELL_AVG;
    default:                   return METRIC_REMAIN_RANGE;
    }
}

/* 本轮实际使用的温度来源（由 ui_draw_main 每轮写；轮播时每 3s 变一次；0xFF=无可用温度）。
   ⚠ 声明必须在 pick_temp 之前。 */
static uint8_t s_temp_now = 0xFF;

/* 温度来源选择。
 *  【新】控制器温度 / 电机温度来自控制器（ctrl_comm），控制器离线时返回 -1000（哨兵，
 *  由 draw_status 显示成 "--"）。这两项的"有效"只看控制器，与 BMS 是否在线无关。
 *  【新】TEMP_SRC_ROTATE：在"有数据的温度"之间每 3s 轮播（见 eff_temp_src）。 */
static bool temp_is_ctrl(uint8_t src)
{
    return src == (uint8_t)TEMP_SRC_CTRL || src == (uint8_t)TEMP_SRC_MOTOR;
}

/* 某个温度读数是否"有效"：剔除哨兵/离谱值，**并把 0℃ 当"没接传感器"**。
   轮播时用它判断"这个温度到底有没有传感器"。
   ★ 0℃ 算无效是用户现场要求（2026-10-10）：极空/控制器的空通道就是报 0 度，
     轮播到它等于每 3 秒插一个假读数。代价是真到 0℃ 时那一路会被跳过 —— 电瓶车场景取这条。
   ⚠ 这一条只作用于**轮播候选**；固定源不查它。但固定源仍可能被 temp_health 判成
     "无传感器"（读数恒 0.0℃ 而另一路已 ≥5℃，或骑行中长时间纹丝不动）→ 那时显示 "--"。
   （哨兵本身就在区间外：BMS 无数据是 -1000，控制器原始 0 减 50 偏置后是 -50。） */
static bool temp_read_ok(float t)
{
    return t > -40.0f && t < 150.0f && fabsf(t) >= 0.05f;
}

/* 温度来源 → temp_health 监控的通道号；-1 = 不在监控范围（MOS/均衡温度） */
static int th_ch_of(uint8_t src)
{
    switch ((temp_source_t)src) {
    case TEMP_SRC_BATTERY: return TH_CH_BATT;
    case TEMP_SRC_CTRL:    return TH_CH_CTRL;
    case TEMP_SRC_MOTOR:   return TH_CH_MOTOR;
    default:               return -1;
    }
}

/* 轮播：返回本 3 秒时隙应当显示的温度来源 id；全无有效数据返回 0xFF。
 *  规则：在有效项之间每 3s 切一个；只剩 1 项则固定显示它（不轮播）。
 *  ★ 两条排除线：① 读数本身不可信（temp_read_ok：哨兵/离谱值/正好 0 度）；
 *                  ② 该通道被判定"没接传感器"（temp_health，见 components/temp_health）。
 *     固定温度源也走②：判成无传感器时显示 "--"，比长期挂一个假读数好。 */
static uint8_t eff_temp_src(const bms_data_t *d, const app_config_t *cfg)
{
    if ((temp_source_t)cfg->temp_source != TEMP_SRC_ROTATE) {
        const uint8_t src = cfg->temp_source;
        return temp_health_sensorless(th_ch_of(src)) ? 0xFF : src;
    }

    uint8_t v[3];
    int n = 0;
    if (d->online     && temp_read_ok(d->temp_battery) && !temp_health_sensorless(TH_CH_BATT))
        v[n++] = (uint8_t)TEMP_SRC_BATTERY;
    if (s_ctrl.online && temp_read_ok(s_ctrl.t_ctrl)   && !temp_health_sensorless(TH_CH_CTRL))
        v[n++] = (uint8_t)TEMP_SRC_CTRL;
    if (s_ctrl.online && temp_read_ok(s_ctrl.t_motor)  && !temp_health_sensorless(TH_CH_MOTOR))
        v[n++] = (uint8_t)TEMP_SRC_MOTOR;

    if (n == 0) return 0xFF;
    if (n == 1) return v[0];
    /* 用绝对时间取模：天然每 3s 稳定切换，不需要额外计时器状态 */
    uint32_t slot = (uint32_t)(esp_timer_get_time() / 1000 / 3000) % (uint32_t)n;
    return v[slot];
}

/* 本次绘制实际使用的温度来源（由 ui_draw_main 每轮写 s_temp_now） */
static float pick_temp(const bms_data_t *d)
{
    switch ((temp_source_t)s_temp_now) {
    case TEMP_SRC_MOS:     return d->temp_mos;
    case TEMP_SRC_BALANCE: return d->temp_balance;
    case TEMP_SRC_CTRL:    return s_ctrl.online ? s_ctrl.t_ctrl  : -1000.0f;
    case TEMP_SRC_MOTOR:   return s_ctrl.online ? s_ctrl.t_motor : -1000.0f;
    case TEMP_SRC_BATTERY: return d->temp_battery;
    default:               return -1000.0f;   /* 0xFF：无可用温度 → 显示 "--" */
    }
}

/* 温度颜色：低于绿阈值绿 / 黄阈值以下黄 / 超过红 */
static uint16_t temp_color(float t, const app_config_t *cfg)
{
    if (t <= cfg->temp_green_c) return LCD_COLOR_GREEN;
    if (t <= cfg->temp_yellow_c) return LCD_COLOR_YELLOW;
    return LCD_COLOR_RED;
}

/* 压差颜色 */
static uint16_t delta_color(uint16_t mv, const app_config_t *cfg)
{
    if (mv <= cfg->delta_green_mv) return LCD_COLOR_GREEN;
    if (mv <= cfg->delta_yellow_mv) return LCD_COLOR_YELLOW;
    return LCD_COLOR_RED;
}

/* SOC 颜色/文本：高电量用可配置颜色（默认绿），中/低电量黄→红 */
static uint16_t soc_color(uint8_t soc, const app_config_t *cfg)
{
    if (soc >= cfg->soc_yellow_pct) return ui_color(cfg->soc_color_hi);
    if (soc >= cfg->soc_red_pct)    return LCD_COLOR_YELLOW;
    return LCD_COLOR_RED;
}

/* 【新】速度表数字配色：按速度分档（3 个阈值划 4 档，网页可配阈值与颜色）。
 *  默认 绿 → 黄 → 玫红 → 红（同功率条渐变，**红色=最高档**）。 */
static uint16_t speed_color_of(float sp, const app_config_t *cfg)
{
    if (sp <  (float)cfg->speed_th[0]) return ui_color(cfg->speed_color[0]);
    if (sp <  (float)cfg->speed_th[1]) return ui_color(cfg->speed_color[1]);
    if (sp <  (float)cfg->speed_th[2]) return ui_color(cfg->speed_color[2]);
    return ui_color(cfg->speed_color[3]);
}

/* ---------- 渲染状态 ---------- */

static ui_layout_t s_layout;
static bool        s_layout_ok;
static bms_data_t  s_last;
static bool        s_has_last;
/* 【新】控制器数据（速度表 / 控制器温度用），由 ui_draw_main 每轮刷新 */
static ctrl_data_t s_last_ctrl;
static bool        s_has_ctrl;

/* 三格电"有效值"上一轮快照（脏区比较用，见 ui_draw_main 的 eff_* 段注释） */
static float s_eff_v, s_eff_i, s_eff_p;
static uint8_t s_eff_mask;        /* bit0=电压 bit1=电流 bit2=功率：有有效值（两源全离线时为 0） */
/* 【新】剩余里程的"已显示值"（整数 km），用于判断动态估算是否真的让显示变了 */
static int         s_last_range_k = 0x7FFFFFFF;
/* 【新】左上大卡"停车回落"状态：速度表模式下停车(或控制器离线) >5s 时改为显示 SOC */
static bool        s_soc_fb;
/* 【新】本轮实际使用的温度来源（轮播时每 3s 变一次）与上一轮值（用于脏区判定） */
static uint8_t     s_temp_last = 0xFF;
/* 【新】速度表"已显示的整数 km/h"（哨兵 = 尚未比较过） */
static int         s_sp_last = 0x7FFFFFFF;
/* 【新】"连接电池中"界面：是否已画过 + 上次画的状态文本（相同则整帧跳过，避免每秒闪屏） */
static bool        s_conn_drawn;
static char        s_conn_text[48];

void ui_invalidate(void)
{
    s_layout_ok = false;
    s_has_last  = false;
    s_has_ctrl  = false;
    s_last_range_k = 0x7FFFFFFF;
    s_soc_fb    = false;
    s_temp_now  = 0xFF;
    s_temp_last = 0xFF;
    s_sp_last   = 0x7FFFFFFF;
    s_conn_drawn = false;          /* 下个界面重新整屏清一次 */
    s_conn_text[0] = '\0';
}

static const ui_layout_t *layout(void)
{
    if (!s_layout_ok) {
        ui_layout_calc(nvs_config_get(), &s_layout);
        s_layout_ok = true;
    }
    return &s_layout;
}

/* ---------- 各区域绘制（自动裁剪到当前带） ---------- */

/* 【新】速度表模式下的"停车回落"判定：停车（车速≈0）或控制器离线**持续超过 5s**
 *  就回落到 SOC 显示；车一动立刻回到速度表并重置计时。
 *  返回 true = 这一轮该显示 SOC。 */
static bool speed_card_fallback_soc(void)
{
    static uint32_t s_stop_since;                 /* 0 = 尚未进入停车计时 */
    uint32_t now = (uint32_t)(esp_timer_get_time() / 1000);
    bool moving = s_ctrl.online && s_ctrl.speed_kmh >= 2.0f;
    if (moving) { s_stop_since = 0; return false; }
    if (s_stop_since == 0) s_stop_since = now ? now : 1;   /* 用 0 当哨兵，避开 now==0 */
    return (uint32_t)(now - s_stop_since) >= 5000;
}

static void draw_soc(const bms_data_t *d, const app_config_t *cfg,
                     const ui_layout_t *lo)
{
    char buf[8];
    uint16_t col = d->online ? soc_color(d->soc, cfg) : LCD_COLOR_GRAY;
    const ui_rect_t *c = &lo->soc_card;

    /* SOC 大卡片：48×88 大数字尽量填满卡片；% 在右下角（参考原厂界面）；
       SOC=100 时不显示 %（3 位数占满） */
    lcd_fill_round_rect(c->x, c->y, c->w, c->h, 6, ui_card_bg());

    /* 【新】左上大卡可选为「速度表」（cfg->soc_mode == SOC_MODE_SPEED）。
       数据来自控制器（ctrl_comm）：速度 = (wheel_mm/1e6)·π·rpm·60；
       控制器离线时显示 "--"（大数字字库不含 '-'，所以离线走 24×24 文本）。
       ⚠ 停车/控制器离线持续 >5s → s_soc_fb=true，本函数改为显示 SOC
         （判定见 speed_card_fallback_soc），避免停车时一直占着速度表。 */
    if (cfg->soc_mode == SOC_MODE_SPEED && !s_soc_fb) {
        if (!s_ctrl.online) {
            const int w2 = 2 * 24;
            lcd_text_cn24(c->x + (c->w - w2) / 2, c->y + (c->h - 24) / 2,
                          "--", LCD_COLOR_GRAY);
            return;
        }
        int sp = (int)(s_ctrl.speed_kmh + 0.5f);
        if (sp < 0)   sp = 0;
        if (sp > 999) sp = 999;
        snprintf(buf, sizeof(buf), "%d", sp);
        int digits = (int)strlen(buf);
        int sx = c->x + (c->w - digits * 48) / 2;
        int sy = c->y + (c->h - 88) / 2;
        /* 【新】数字按速度分档取色（网页可配阈值/颜色；默认 绿→黄→玫红→红，红=最高档） */
        lcd_big(sx, sy, buf, speed_color_of(s_ctrl.speed_kmh, cfg));
        /* 右下单位 / 左下档位（8×16 小字，贴合卡片下缘）
           ⚠ 单位用**大写 KM/H + 白色**：小写 km 在 8×16 字库里字形很挤（m 要挤 3 个竖笔），
             而灰色在深色卡片上几乎看不见（用户实测反馈）。 */
        lcd_text(c->x + c->w - 4 - 4 * 8, c->y + c->h - 16 - 2, "KM/H", LCD_COLOR_WHITE);
        lcd_text(c->x + 4, c->y + c->h - 16 - 2, s_ctrl.gear_str, LCD_COLOR_YELLOW);
        return;
    }

    snprintf(buf, sizeof(buf), "%u", d->soc);
    int digits = (int)strlen(buf);
    bool show_pct = (d->soc < 100);
    int total = digits * 48 + (show_pct ? 18 : 0);
    int x = c->x + (c->w - total) / 2;
    int y = c->y + (c->h - 88) / 2;
    lcd_big(x, y, buf, col);
    if (show_pct)
        lcd_num(x + digits * 48 + 2, y + 88 - 32 - 4, "%", col);  /* 底对齐数字 */
}

/* ---------- 数值绘制（数字 16×32 + 单位字母 8×16，参考原固件） ---------- */

/** 右对齐绘制数值：数字部分 16×32，单位字母（V/A/W/KM/mV/kW）小一号 8×16 */
/* 数值与单位字母的间隙（右对齐整体不变，数字相对单位往左让 4px）。
 * 用户实拍反馈"剩余里程/电流最后一位数字和单位字母太贴近"。 */
#define NUM_UNIT_GAP 4

static void draw_value(int x_right, int y, const char *val, uint16_t col)
{
    char num[16];
    int u = 0;
    while (val[u] && !((val[u] >= 'A' && val[u] <= 'Z') ||
                       (val[u] >= 'a' && val[u] <= 'z'))) u++;
    memcpy(num, val, u);
    num[u] = '\0';
    int nw = u * 16;
    int uw = (int)strlen(val + u) * 8;
    int x = x_right - nw - uw - NUM_UNIT_GAP;
    if (u > 0) lcd_num(x, y, num, col);
    if (val[u]) lcd_text(x + nw + NUM_UNIT_GAP, y + 16, val + u, col);   /* 单位底对齐 */
}

/* 指标 → 圆圈图标字母 */
static char metric_icon(uint8_t id)
{
    switch ((metric_id_t)id) {
    case METRIC_CURRENT: return 'A';
    case METRIC_POWER:   return 'W';
    case METRIC_REMAIN_RANGE: return 'R';
    default:             return 'V';   /* 总压/单体电压类 */
    }
}

/** 把一个 8×16 ASCII 字符的**墨迹**精确居中画到 (cx, cy)。
 *  ⚠ 不能偷懒按"格中心"摆（即 lcd_text(cx-4, cy-8)）：字库里各字符的墨迹在 8×16 格内
 *     **并不居中** —— 实测 V/A/W 的墨迹中心在格内 (3,7)、L 在 (3.5,7)，而格中心是 (3.5,7.5)，
 *     按格中心画会**整体偏左上 1px**（用户对比朋友实机后指出"图标内文字没居中"）。
 *     所以这里现场量墨迹包围盒，按它的中心对齐。 */
static void draw_char_centered(int cx, int cy, char ch, uint16_t col)
{
    if (ch < 32 || ch > 126) return;
    const uint8_t *g = font_ascii_8x16[ch - 32];   /* 8×16，每行 1 字节（stride=1） */
    int minx = 8, maxx = -1, miny = 16, maxy = -1;
    for (int y = 0; y < 16; y++) {
        for (int x = 0; x < 8; x++) {
            if (g[y] & (0x80 >> x)) {
                if (x < minx) minx = x;
                if (x > maxx) maxx = x;
                if (y < miny) miny = y;
                if (y > maxy) maxy = y;
            }
        }
    }
    if (maxx < 0) return;                          /* 空格 */
    char s[2] = { ch, '\0' };
    lcd_text(cx - (minx + maxx) / 2, cy - (miny + maxy) / 2, s, col);
}

/* 圆圈字母图标（对齐参考界面的 Ⓥ Ⓐ Ⓦ 风格）
   r=11 用于 32 高卡片（比 r=10 更圆润、字周留白更足）；r=8 用于 20 高的 MAX/MIN 卡 */
static void draw_icon_r(int cx, int cy, char letter, uint16_t col, int r)
{
    lcd_draw_circle(cx, cy, r, col);
    draw_char_centered(cx, cy, letter, col);
}

static void draw_icon(int cx, int cy, char letter, uint16_t col)
{
    draw_icon_r(cx, cy, letter, col, 11);
}

static void draw_metrics(const bms_data_t *d, const app_config_t *cfg,
                         const ui_layout_t *lo)
{
    char val[16];
    for (int i = 0; i < 3; i++) {
        const ui_rect_t *r = &lo->metric[i];
        /* 圆角卡片底 */
        lcd_fill_round_rect(r->x, r->y, r->w, r->h, 6, ui_card_bg());

        uint8_t id = cfg->metric[i];
        const char *label = metric_label(id);
        uint16_t col = ui_color(cfg->metric_color[i]);

        /* 圆圈图标（颜色随指标颜色） */
        draw_icon(r->x + 14, r->y + r->h / 2, metric_icon(id), col);

        /* 标签（中文 16×16）垂直居中；整行同色（参考原厂界面） */
        lcd_text_cn(r->x + 27, r->y + (r->h - 16) / 2, label, col);

        /* 数值（数字 16×32 + 小单位）右对齐 */
        fmt_metric(val, sizeof(val), id, d, cfg);
        draw_value(r->x + r->w - 3, r->y + (r->h - 32) / 2, val, col);
    }
}

/* 左中两卡：温度/压差卡（左） + 独立安时卡（右）
 *
 * ⚠ 版面归属别搞反（此前注释写错，2026-09-22 修正）：
 *   参考图左下那格是「安时卡」，内容是 **剩余容量 54.8 Ah**（Ah 小字在数字右上）；
 *   「温度/压差卡」是它**左边那格**，两行小字：上行电池温度 35.8°C、下行压差 30 mV。
 *   两者宽度差一倍 —— 安时卡 AH_CARD_W = 84，温度卡 TEMP_CARD_W = 64（共 LEFT_W=152）。
 *
 * 完全照《电池界面功能说明》左侧比例（中区高 40）：
 *   温度卡：两行铺满中区，每行 10×16 格（墨高 13，步进 10）—— 参考图实测
 *           墨高 13.6、步进 9.7，所以不能用 8×16，否则又小又挤。
 *   安时卡：整数位 16×22 大数字（参考图墨高 21.7、步进 15.6）+ 小数位 12×18，
 *           Ah 小字（墨高 7）右下对齐压在小数位上方（详见下方绘制处注释）。
 */
static void draw_status(const bms_data_t *d, const app_config_t *cfg,
                        const ui_layout_t *lo)
{
    char buf[16];

    /* ---- 温度/压差卡：两行 10×16，上行温度 / 下行压差 ---- */
    const ui_rect_t *t = &lo->temp_card;
    lcd_fill_round_rect(t->x, t->y, t->w, t->h, 6, ui_card_bg());

    /* 两行各占中区一半；文字墨高 13 < 行高 20，居中留呼吸感 */
    const int row_h = t->h / 2;                    /* 40 / 2 = 20 */
    const int ty1   = t->y + (row_h - 16) / 2;     /* 上行格顶 */
    const int ty2   = t->y + row_h + (row_h - 16) / 2;

    float tm = pick_temp(d);
    /* 控制器温度源只要"控制器在线"即可显示；其余温度源看 BMS 是否在线；0xFF = 无可用温度 */
    bool  tm_ok = (s_temp_now == 0xFF) ? false
                : (temp_is_ctrl(s_temp_now) ? s_ctrl.online : d->online);
    if (tm_ok && tm > -100.0f) {
        /* "35.8°C" —— ° 用专用 10×16 字形（圆环靠格右上，与数字和 C 都有间隙）。
           卡内可用 62px、步进 10 -> 最多 6 字符。
           "35.8°C" = 6 字符 ✓；"-35.8°C" = 7 字符 ✗ -> 负数时省掉小数（"-36°C" = 5）*/
        if (tm < 0.0f) snprintf(buf, sizeof(buf), "%.0f\xC2\xB0" "C", snap_signed_zero(tm, 0.5f));
        else           snprintf(buf, sizeof(buf), "%.1f\xC2\xB0" "C", tm);
        lcd_text_mid(t->x + 2, ty1, buf, temp_color(tm, cfg));
    } else {
        lcd_text_mid(t->x + 2, ty1, "--", LCD_COLOR_GRAY);
    }

    if (d->online) {
        /* 压差来自对端字节（JK04 走 IEEE754 解释），坏帧可以是 NaN/负数；
           `(uint16_t)NaN` 是未定义行为，先把外部数据夹进合法区间再转整型。 */
        float dv = d->cell_delta_v;
        if (!(dv >= 0.0f)) dv = 0.0f;         /* NaN 与负数都归 0 */
        if (dv > 65.0f) dv = 65.0f;           /* 上限 65535 mV，避免整型回绕 */
        uint16_t dmv = (uint16_t)(dv * 1000.0f + 0.5f);
        /* 参考图下行是 "30 mV" —— 数字与单位之间留一个空格（实测间隔 15px）。
           卡内可用宽 = 卡宽-2-2；10×16 步进 10，所以最多放 6 个字符。
           压差正常是几十 mV，但若真出现 "-123 mV"（7 字符）会溢出，
           此时退回不带空格的紧凑写法。 */
        if (dmv >= 1000) snprintf(buf, sizeof(buf), "%umV", dmv);       /* 溢出兜底 */
        else             snprintf(buf, sizeof(buf), "%u mV", dmv);      /* 参考图写法 */
        lcd_text_mid(t->x + 2, ty2, buf, delta_color(dmv, cfg));
    } else {
        lcd_text_mid(t->x + 2, ty2, "--", LCD_COLOR_GRAY);
    }

    /* ---- 安时卡：整数位 16×22 大数字 + 小数位 12×18 小数字 + Ah 小字 ---- */
    const ui_rect_t *a = &lo->ah_card;
    lcd_fill_round_rect(a->x, a->y, a->w, a->h, 6, ui_card_bg());

    /* 把 "54.8" 拆成整数部分 "54." 与小数位 "8"：
     * 参考图（规格卡实测）整数位墨高 33、小数位墨高 21 -> 比值 0.636，
     * 小数点后那一位**明显小一号**，不能和整数位用同尺寸字库（用户已指出）。
     * 小数点仍留在整数位字库里（它本来就是 3×3 的小点）。 */
    const char *ints = "--", *frac = "";
    char ibuf[12];
    if (d->online) {
        snprintf(buf, sizeof(buf), "%.1f", d->remain_capacity);
        /* "54.8" -> ints="54."  frac="8"；无小数点时 frac 为空 */
        const char *dot = strchr(buf, '.');
        if (dot) {
            size_t n = (size_t)(dot - buf) + 1;        /* 含小数点 */
            if (n >= sizeof(ibuf)) n = sizeof(ibuf) - 1;
            memcpy(ibuf, buf, n); ibuf[n] = '\0';
            ints = ibuf;
            frac = dot + 1;
        } else {
            ints = buf;
        }
    }

    /* 右对齐整簇：参考图里 "Ah" 的右缘与小数位数字的右缘**完全对齐**
     * （实测都距卡片右内缘 5px），也就是 Ah 正压在小数点后那一位的上方。
     * 所以不能把数字在卡内居中、Ah 另贴右上角 —— 必须整簇靠右排：
     *   [整数位+小数点][小数位]   ← 同一基线
     *                  [Ah]      ← 右缘与小数位对齐，压在其上方
     */
    const int PAD_R = 3;                              /* 簇距卡片右内缘 */
    const int nw    = (int)strlen(ints) * 16 + (int)strlen(frac) * 12;
    int nx = a->x + a->w - PAD_R - nw;
    if (nx < a->x + 2) nx = a->x + 2;                 /* 溢出兜底：贴左边 */

    /* 数字 22 高、卡高 40 -> 上下各留 9px 居中 */
    const int ny = a->y + (a->h - 22) / 2;
    int ex = lcd_num_mid(nx, ny, ints, LCD_COLOR_WHITE);   /* 整数位 + 小数点 */
    /* 小数位：同一基线（lcd_num_frac 内部自行对齐），紧接小数点右侧 */
    int fx = nx + ex;
    int fw = 0;
    if (frac[0]) fw = lcd_num_frac(fx, ny, frac, LCD_COLOR_WHITE);

    /* Ah 小字：右缘与小数位右缘对齐（无小数位时退化为贴卡片右内缘），
     * 垂直贴卡片顶部。参考图墨高 11 设备px；本字库 7×16 格、墨高 7，
     * 取 y = a->y + 2 使墨迹落在卡片顶部留白区。颜色为白色。 */
    const int ah_x = (fw > 0 ? fx + fw : a->x + a->w - PAD_R) - 14;  /* "Ah" 字宽 2×7 */
    lcd_text_ah(ah_x, a->y + 2, "Ah", LCD_COLOR_WHITE);
}

static void draw_bottom(const bms_data_t *d, const app_config_t *cfg,
                        const ui_layout_t *lo)
{
    char val[16];
    const ui_rect_t *r = &lo->bottom;
    lcd_fill_round_rect(r->x, r->y, r->w, r->h, 6, ui_card_bg());

    uint8_t mid = bottom_to_metric(cfg->bottom_display);
    uint16_t col = ui_color(cfg->bottom_color);

    if (mid == METRIC_REMAIN_RANGE) {
        /* 剩余里程（参考原厂界面）：无圆圈图标，四字标签 + 右对齐数值 */
        lcd_text_cn(r->x + 4, r->y + (r->h - 16) / 2, "剩余里程", col);
        fmt_metric(val, sizeof(val), mid, d, cfg);
        draw_value(r->x + r->w - 2, r->y, val, col);
        return;
    }

    /* 其余指标与三行数据卡片同风格：圆圈图标 + 中文标签 + 右对齐数值 */
    draw_icon(r->x + 14, r->y + r->h / 2, metric_icon(mid), col);
    lcd_text_cn(r->x + 27, r->y + (r->h - 16) / 2, metric_label(mid), col);
    fmt_metric(val, sizeof(val), mid, d, cfg);
    draw_value(r->x + r->w - 3, r->y, val, col);
}

/* 功率渐变色：t=0 绿 → t=0.5 黄 → t=1 红（左端绿同"电流"行色系） */
static uint16_t pbar_gradient(float t)
{
    if (t < 0.0f) t = 0.0f;
    else if (t > 1.0f) t = 1.0f;
    uint8_t r, g, b;
    if (t < 0.5f) {
        float k = t * 2.0f;                       /* 绿 → 黄 */
        r = (uint8_t)(k * 255.0f);
        g = (uint8_t)(254.0f - k * 34.0f);
        b = (uint8_t)(54.0f * (1.0f - k));
    } else {
        float k = (t - 0.5f) * 2.0f;              /* 黄 → 红 */
        r = 255;
        g = (uint8_t)(220.0f - k * 175.0f);
        b = (uint8_t)(40.0f * (1.0f - k));
    }
    return lcd_rgb(r, g, b);
}

/* 渐变色调暗（×0.36）：作为功率条全程可见的底轨（RGB565 各分量直接缩放） */
static uint16_t pbar_dim(uint16_t c)
{
    uint8_t r = ((c >> 11) & 0x1F) * 36 / 100;
    uint8_t g = ((c >> 5) & 0x3F) * 36 / 100;
    uint8_t b = (c & 0x1F) * 36 / 100;
    return (uint16_t)((r << 11) | (g << 5) | b);
}

/* MAX/MIN 单体电压卡：圆角底 + 圆圈图标(ⓗ/ⓛ) + 数值 + 单位 V */
static void draw_cell_card(const ui_rect_t *r, char icon, float v,
                           uint16_t col, bool online)
{
    char buf[8];
    lcd_fill_round_rect(r->x, r->y, r->w, r->h, 6, ui_card_bg());
    draw_icon_r(r->x + 12, r->y + r->h / 2, icon, col, 8);

    if (online) snprintf(buf, sizeof(buf), "%.3f", v);
    else        snprintf(buf, sizeof(buf), "-.---");
    int ty = r->y + (r->h - 16) / 2;
    lcd_text(r->x + 22, ty, buf, col);
    lcd_text(r->x + 22 + (int)strlen(buf) * 8, ty, "V", LCD_COLOR_GRAY);
}

/* 功率条：
   - **放电**从左端起向右增长，**充电**从右端起向左增长（2026-09-28 按用户要求改）；
     充电时整条（暗色底轨 + 亮色充填）**一起镜像**，保证"起点绿 → 终点红"的方向感不变，
     否则充电低功率就会落在红端、看着像已经满格。
   - 满格上限：充电用 cfg->charge_power_max_w（0 = 跟随 power_max_w），
     放电用 cfg->power_max_w；两者都可在网页"功率条"里配。 */
static void draw_pbar(const bms_data_t *d, const app_config_t *cfg,
                      const ui_layout_t *lo)
{
    const ui_rect_t *r = &lo->pbar;

    /* 圆角底条 */
    lcd_fill_round_rect(r->x, r->y, r->w, r->h, 6, ui_card_bg());

    int iw = r->w - 4;                          /* 圆角内可用宽度 */
    if (iw > 1) {
        /* ★ 功率同源兜底：保护板离线且控制器在线 → 控制器母线功率（vbus×ibus），
           与三格"功率"卡片一致；保护板重连后自动切回。
           控制器电流的**方向**已在 ctrl_comm 入库处换算成本项目约定（+充/−放），
           美蒂斯由现场实拍确认（放电曾被画成充电），可用网页"控制器电流方向"翻转。 */
        float pw = 0.0f;
        bool  pw_ok = eff_metric_val(METRIC_POWER, d, &pw);
        bool  charging = (pw > 0.0f);           /* JK 约定：+充电 / -放电 */

        /* 暗色渐变底轨：全条可见，绿(起点)→黄→红(终点) */
        for (int i = 0; i < iw; i++) {
            float t = (float)(charging ? (iw - 1 - i) : i) / (float)(iw - 1);
            uint16_t col = pbar_gradient(t);
            lcd_fill_rect(r->x + 2 + i, r->y + 2, 1, r->h - 4, pbar_dim(col));
        }

        if (pw_ok && fabsf(pw) > 0.5f) {
            float base;
            if (charging) {
                base = cfg->charge_power_max_w;         /* 0 = 跟随通用上限 */
                if (base <= 1.0f) base = cfg->power_max_w;
                if (base <= 1.0f) base = cfg->charge_power_base;
            } else {
                base = cfg->power_max_w;
                if (base <= 1.0f) base = cfg->discharge_power_base;
            }
            if (base <= 1.0f) base = 2000.0f;

            float pct = fabsf(pw) / base;
            if (pct > 1.0f) pct = 1.0f;
            int fill = (int)(pct * iw + 0.5f);
            if (fill > iw) fill = iw;

            /* 亮色充填：从各自起点（放电=最左列 / 充电=最右列）开始向另一端延伸。
               ⚠ 颜色只按"距起点的距离 i"取，不能按列号取 —— 列号在充电时是反的，
                 按列号取会让充电低功率落在红端，看着像已经满格。 */
            for (int i = 0; i < fill; i++) {
                uint16_t col = pbar_gradient((float)i / (float)(iw - 1));
                int x = r->x + 2 + (charging ? (iw - 1 - i) : i);
                lcd_fill_rect(x, r->y + 2, 1, r->h - 4, col);
            }
        }
    }

    /* 右下：MAX / MIN 单体电压圆角卡（横向并排，风格同上方卡片） */
    draw_cell_card(&lo->max_card, 'H', d->cell_max_v, LCD_COLOR_BLUE, d->online);
    draw_cell_card(&lo->min_card, 'L', d->cell_min_v, LCD_COLOR_RED,  d->online);
}

/* ---------- 分带调度 ---------- */

/* 区域是否与渲染带 [by, by+bh) 相交（240 高屏分 4 带） */
static bool band_hits(const ui_rect_t *r, int by, int bh)
{
    return r->y < by + bh && r->y + r->h > by;
}

static void draw_band(int idx, const bms_data_t *d, const app_config_t *cfg,
                      const ui_layout_t *lo)
{
    int y = idx * LCD_BAND_H;
    int h = lcd_height() - y;               /* 最后一带高度不足 64 */
    if (h > LCD_BAND_H) h = LCD_BAND_H;
    lcd_band_begin(y, h, ui_scr_bg());

    /* 只绘制与该带相交的区域，任意屏高都正确 */
    if (band_hits(&lo->soc_card, y, h)) {
        draw_soc(d, cfg, lo);
        draw_metrics(d, cfg, lo);
    }
    if (band_hits(&lo->temp_card, y, h)) {
        draw_status(d, cfg, lo);
        draw_bottom(d, cfg, lo);
    }
    if (band_hits(&lo->pbar, y, h)) {
        draw_pbar(d, cfg, lo);
    }

    lcd_band_flush();
}

void ui_draw_main(const bms_data_t *bms)
{
    const app_config_t *cfg = nvs_config_get();
    const ui_layout_t *lo = layout();

    /* 【新】刷新控制器数据（左上速度表 / 控制器温度用） */
    ctrl_comm_get_data(&s_ctrl);
    /* 速度表：只在"显示的整数 km/h / 分档颜色 / 档位 / 在线"变化时才重绘
       —— 速度是浮点，逐帧比浮点会导致 10Hz 无谓刷屏 */
    int  sp_now   = (int)(s_ctrl.speed_kmh + 0.5f);
    bool sp_dirty = !s_has_ctrl
        || sp_now != s_sp_last
        || s_ctrl.online != s_last_ctrl.online
        || s_ctrl.gear   != s_last_ctrl.gear
        || speed_color_of(s_ctrl.speed_kmh, cfg) != speed_color_of(s_last_ctrl.speed_kmh, cfg);
    s_sp_last = sp_now;

    /* 【新】推进"剩余里程"动态估算：喂 BMS 侧的能量数据（功率/总压/剩余容量）。
       dt 用 esp_timer 实测；不满足工况时算法内部只冻结续航率，输出保持稳定。
       ★ 只有 range_dyn 勾选时才显示动态值，但**始终喂**：否则勾选后要等一段骑行才学到 k。 */
    bool range_dirty = false;
    {
        static uint32_t s_rs_ms;
        uint32_t now_ms = (uint32_t)(esp_timer_get_time() / 1000);
        float dt = s_rs_ms ? (float)(now_ms - s_rs_ms) / 1000.0f : 0.0f;
        s_rs_ms = now_ms;
        range_est_sync_cfg(cfg);              /* 速度满量程 → v_max；换设备 → 清 k */
        s_rein.speed_kmh  = s_ctrl.speed_kmh;
        s_rein.current_a  = bms->current;
        s_rein.power_w    = bms->power;          /* 与 current 同号：+充 / −放 */
        s_rein.volt       = bms->total_voltage;
        s_rein.remain_ah  = bms->remain_capacity;/* 0 = 未知（老板），range_est_km 会拒绝出动态值 */
        s_rein.ctrl_online = s_ctrl.online;
        s_rein.bms_online  = bms->online;
        /* ★ 只有"新到的一帧"才算一个学习样本：渲染循环 ~10Hz，保护板 1 帧/秒上下，
           不加这个标志时 warm_n=5 会在 0.5s 内被同一帧凑满 → 又变成"一帧定终身"。 */
        static uint32_t s_re_last_upd;
        s_rein.fresh = (bms->last_update_ms != s_re_last_upd);
        s_re_last_upd = bms->last_update_ms;
        range_est_update(&s_rein, dt);

        if (cfg->range_dyn) {
            float dv = dyn_range_km(bms, cfg);
            float rr = (dv >= 0.0f) ? dv : (bms->remain_capacity * cfg->range_mul);
            int   rk = (int)(rr + (rr >= 0.0f ? 0.5f : -0.5f));   /* 与 "%.0f" 对齐 */
            if (rk != s_last_range_k) { range_dirty = true; s_last_range_k = rk; }
        }
    }

    /* 【新】温度通道健康度：判"这一路到底有没有接传感器"（电机温度通道一定在，
       但绝大多数电机没装传感器 → 控制器每帧回同一个值）。喂样必须在 eff_temp_src()
       之前：轮播候选要用它的结论。 */
    {
        th_sample_t th;
        memset(&th, 0, sizeof(th));
        th.now_ms   = (uint32_t)(esp_timer_get_time() / 1000);
        th.t[TH_CH_BATT]  = bms->temp_battery;
        th.online[TH_CH_BATT] = bms->online;
        th.t[TH_CH_CTRL]  = s_ctrl.t_ctrl;
        th.t[TH_CH_MOTOR] = s_ctrl.t_motor;
        th.online[TH_CH_CTRL] = th.online[TH_CH_MOTOR] = s_ctrl.online;
        /* "骑行中"= 轮子在转或在出力：真接着传感器的电机这两种情况一定发热。
           两个电流源都看：保护板离线时 bms->current 是陈旧值。 */
        th.riding = (s_ctrl.speed_kmh > 0.5f) || (fabsf(bms->current) > 2.0f)
                                                 || (fabsf(s_ctrl.ibus) > 2.0f);
        temp_health_feed(&th);
    }

    /* 【新】本轮温度来源（轮播时每 3s 变一次；0xFF=无可用温度） */
    s_temp_now = eff_temp_src(bms, cfg);

    /* ★ 三格电"有效值"脏区：保护板离线兜底期间显示的是控制器母线数据，
       控制器数据变化（保护板字段不变）也必须触发重绘，否则三格/功率条冻结在旧值。
       eff_* 同时被 fmt_metric / draw_pbar 使用；两源都离线时为 0（显示 "--"）。 */
    float eff_v = 0.0f, eff_i = 0.0f, eff_p = 0.0f;
    const bool ok_v = eff_metric_val(METRIC_TOTAL_VOLTAGE, bms, &eff_v);
    const bool ok_i = eff_metric_val(METRIC_CURRENT,       bms, &eff_i);
    const bool ok_p = eff_metric_val(METRIC_POWER,         bms, &eff_p);
    /* ★ 有效性也要参与脏判定：两源全离线时三个值都是 0.0f，与"在线且读数正好 0V/0A/0W"
       不可区分 → 从 "--" 恢复成 0.00 的那一帧不会重绘（该刷不刷）。 */
    const uint8_t eff_mask = (uint8_t)((ok_v ? 1 : 0) | (ok_i ? 2 : 0) | (ok_p ? 4 : 0));
    bool eff_dirty = (eff_mask != s_eff_mask)
                  || (eff_v != s_eff_v) || (eff_i != s_eff_i) || (eff_p != s_eff_p);
    s_eff_mask = eff_mask;
    s_eff_v = eff_v; s_eff_i = eff_i; s_eff_p = eff_p;

    /* 【新】左上大卡"停车回落"：速度表模式下停车(或控制器离线) >5s → 改显示 SOC */
    bool soc_fb = ((soc_mode_t)cfg->soc_mode == SOC_MODE_SPEED) && speed_card_fallback_soc();
    /* 控制器浮点先量化到**显示精度**（温度 %.1f℃）再比：美蒂斯 1s / APT 200ms 一帧，
       裸浮点几乎每帧都变 → 只要温度源取控制器，dirtyB 恒真、每帧全带重绘，
       而屏幕上那两位数字根本没变（白花带宽，也让"谁在驱动重绘"难取证）。
       速度不在这里比：左上大卡由 sp_dirty（按取整 km/h）负责。 */
    #define T10(x) ((int)((x) * 10.0f + ((x) >= 0.0f ? 0.5f : -0.5f)))
    bool ctrl_dirty = !s_has_ctrl
        || s_ctrl.online    != s_last_ctrl.online
        || s_ctrl.gear      != s_last_ctrl.gear
        || T10(s_ctrl.t_ctrl)  != T10(s_last_ctrl.t_ctrl)
        || T10(s_ctrl.t_motor) != T10(s_last_ctrl.t_motor);
    #undef T10

    bool force = !s_has_last;
    /* 上区：SOC + 三卡片（含所有 metric 数据源字段） */
    bool dirtyA = force
        || bms->online != s_last.online
        || bms->soc != s_last.soc
        || bms->total_voltage != s_last.total_voltage
        || bms->current != s_last.current
        || bms->power != s_last.power
        || bms->cell_min_v != s_last.cell_min_v
        || bms->cell_max_v != s_last.cell_max_v
        || bms->cell_avg_v != s_last.cell_avg_v;
    /* 下区：温度/压差/容量 + 底部卡片（底部可显示功率） */
    bool dirtyB = force
        || bms->online != s_last.online            /* ★ 掉线/重连本身要刷（"--" ⇄ 数值） */
        || bms->cell_avg_v != s_last.cell_avg_v    /* ★ 底部宽卡可选"单体平均电压"，只标 A 带会留旧墨 */
        || bms->temp_battery != s_last.temp_battery
        || bms->temp_mos != s_last.temp_mos
        || bms->temp_balance != s_last.temp_balance
        || bms->cell_delta_v != s_last.cell_delta_v
        || bms->remain_capacity != s_last.remain_capacity
        || bms->power != s_last.power;
    /* 功率条 + MAX/MIN 卡 */
    bool dirtyC = force || bms->power != s_last.power || bms->online != s_last.online
        || bms->cell_max_v != s_last.cell_max_v || bms->cell_min_v != s_last.cell_min_v;

    /* 控制器只影响用到它的两处：左上大卡（速度表）/ 温度卡（控制器·电机温度）。
       速度表处于"停车回落"时卡片显示的是 SOC，不必因速度变化重绘。 */
    if ((soc_mode_t)cfg->soc_mode == SOC_MODE_SPEED && !s_soc_fb) dirtyA |= sp_dirty;
    if (temp_is_ctrl(s_temp_now))                                 dirtyB |= ctrl_dirty;
    /* 轮播：温度来源每 3s 换一个 → 必须重绘温度卡 */
    if (s_temp_now != s_temp_last) { dirtyB = true; s_temp_last = s_temp_now; }
    /* 左上大卡在 "SOC ⇄ 速度表" 之间切换 */
    if (soc_fb != s_soc_fb) { dirtyA = true; s_soc_fb = soc_fb; }
    /* 剩余里程：既可出现在三行卡片（上带）也可在底部卡（中带）→ 两个带都标脏。
       ⚠ 顺带修掉旧问题：remain_capacity 变化原先只标中带，
       若把"剩余里程"放在三行卡片里就不会刷新。 */
    if (bms->remain_capacity != s_last.remain_capacity) { dirtyA = true; dirtyB = true; }
    if (range_dirty) { dirtyA = true; dirtyB = true; }
    /* ★ 兜底显示值变化：三格卡（上带 A）、底部宽卡可显示电压/电流/功率（中带 B）、
       功率条（下带 C）都要跟着刷 */
    if (eff_dirty) { dirtyA = true; dirtyB = true; dirtyC = true; }

    /* 按可视高度分带，仅刷新含变化区域的带 */
    int bands = (lcd_height() + LCD_BAND_H - 1) / LCD_BAND_H;
    for (int i = 0; i < bands; i++) {
        int by = i * LCD_BAND_H;
        int bh = lcd_height() - by;
        if (bh > LCD_BAND_H) bh = LCD_BAND_H;

        bool dirty = false;
        if (band_hits(&lo->soc_card, by, bh))  dirty |= dirtyA;
        if (band_hits(&lo->temp_card, by, bh)) dirty |= dirtyB;
        if (band_hits(&lo->pbar, by, bh))      dirty |= dirtyC;
        /* ★ MAX/MIN 卡由 dirtyC 驱动，却不在 lo->pbar 矩形里：带边界一旦错位
           （bot_y ≡ 63 mod 64，或改掉 LCD_BAND_H），压差/极值卡就永不重绘。 */
        if (band_hits(&lo->max_card, by, bh) || band_hits(&lo->min_card, by, bh))
            dirty |= dirtyC;
        if (dirty) draw_band(i, bms, cfg, lo);
    }

    s_last = *bms;
    s_has_last = true;
    s_last_ctrl = s_ctrl;
    s_has_ctrl = true;
}

/* ---------- 全屏界面 ---------- */

/* ★ 必须**逐码点**累加宽度。旧写法用两个 while 各自跳过"整段同类字节"，
   于是"连续多个中文"只算一个 16px —— "未配置保护板" 真实 96px 被算成 16px，
   draw_lines 的 x=(LCD_WIDTH-w)/2 就把整行推到右边几十像素，长句直接被右边缘裁掉。
   ⚠ tools/sim_ui.py 的 cn_w() 是逐字符正确算法，所以预览图永远居中 —— 这个 bug 被掩盖了。 */
static int utf8_seq_len(unsigned char lead)
{
    if (lead >= 0xF0) return 4;
    if (lead >= 0xE0) return 3;
    if (lead >= 0xC0) return 2;
    return 1;
}

static int cn_width(const char *utf8)
{
    int w = 0;
    for (const unsigned char *p = (const unsigned char *)utf8; *p; ) {
        if (*p < 0x80) { w += 8; p += 1; continue; }
        w += 16;
        p += utf8_seq_len(*p);
    }
    return w;
}

/* 大号混合文本宽度：中文 24×24，ASCII 12×24 */
static int cn_width24(const char *utf8)
{
    int w = 0;
    for (const unsigned char *p = (const unsigned char *)utf8; *p; ) {
        if (*p < 0x80) { w += 12; p += 1; continue; }
        w += 24;
        p += utf8_seq_len(*p);
    }
    return w;
}

/* 全屏界面统一入口：整屏清黑后按带绘制若干居中文本行 */
typedef struct {
    int         y;
    int         h;          /* 行高（16 或 24），用于跨带判断 */
    const char *s;
    uint16_t    col;
    bool        cn;         /* true=中文 16×16 混排，false=纯 ASCII 8×16 */
    bool        big;        /* true=中文 24×24 + ASCII 12×24 大字 */
} ui_line_t;

/** 按带绘制若干居中文本行。
 *  @param full_clear 是否先整屏清 GRAM。
 *  ⚠ **只有"本屏第一次绘制"才传 true**：整屏清要连发 4 个带（≈150KB SPI），期间屏幕处于
 *     "已清成清屏色、还没画回来"的中间态。而"连接电池中"界面每秒会重绘一次 ——
 *     每秒都清一次的话，肉眼就是**背景闪一下 / 被分成几段**
 *     （清屏色 LCD_COLOR_BG 与配置的屏幕底色 scr_bg 是两个不同的色）。
 *     后续重绘传 false 即可：每个带本来就会被 lcd_band_begin 整带重刷，旧文字自然被覆盖。 */
static void draw_lines(const ui_line_t *lines, int n, bool full_clear)
{
    /* 用**本页自己的底色**清整个 GRAM（不是固定的 LCD_COLOR_BG）：
       否则可视区之外那几行留着另一种颜色 → 底色出现水平分界（实拍"分两块"）。 */
    if (full_clear) lcd_clear_all_color(ui_scr_bg());

    int bands = (lcd_height() + LCD_BAND_H - 1) / LCD_BAND_H;
    for (int b = 0; b < bands; b++) {
        int by = b * LCD_BAND_H;
        int bh = lcd_height() - by;
        if (bh > LCD_BAND_H) bh = LCD_BAND_H;

        /* ★ 空带也必须 band_begin + flush：full_clear 是用 LCD_COLOR_BG 清的整屏，而本页底色
           是配置的 scr_bg —— 跳过空带等于那一截永远留着清屏色，屏幕出现一条水平分界
           （就是"背景分段"的残留路径；170 屏下是底部约 1/4，240 屏配置下更明显）。 */
        lcd_band_begin(by, bh, ui_scr_bg());
        /* 行区间（y..y+h）与带相交才需要绘制，跨越带边界的行两个带都要画 */
        bool any = false;
        for (int i = 0; i < n; i++)
            if (lines[i].y < by + bh && lines[i].y + lines[i].h > by) { any = true; break; }
        if (!any) { lcd_band_flush(); continue; }
        for (int i = 0; i < n; i++) {
            const ui_line_t *l = &lines[i];
            if (l->y >= by + bh || l->y + l->h <= by) continue;
            int w = l->big ? cn_width24(l->s)
                           : (l->cn ? cn_width(l->s) : (int)strlen(l->s) * 8);
            int x = (LCD_WIDTH - w) / 2;
            if (l->big)      lcd_text_cn24(x, l->y, l->s, l->col);
            else if (l->cn)  lcd_text_cn(x, l->y, l->s, l->col);
            else             lcd_text(x, l->y, l->s, l->col);
        }
        lcd_band_flush();
    }
}

/** 开机动画：左图 + 右字。由 cfg->boot_anim 选择（见 boot_anim.h 的 BOOT_ANIM_*）：
 *    1 = 小摩托：熊猫骑车(88×88×12帧) + 霓虹"骑上我心爱的小摩托~"(186×23×10帧)
 *    2 = 小兔子：卡通兔(88×88×3帧)   + julie 摩托彩字(186×23×10帧)
 *    0 = 关闭 → 调用方应走 ui_draw_splash()
 *  两种动画**左列对齐（都是 x=32）**，右侧文字 x 各自按宽度算右边距，版式保持一致。
 *  ★ 时长 2.5s → 1.5s（20 帧 × 75ms）；@param abort_cb 每帧后问一次，
 *    真就立刻结束 —— 配合 main.c"开机时蓝牙已经连上就直接进主界面"。 */
void ui_draw_boot_anim(ui_boot_abort_cb abort_cb)
{
    const int STEP_MS  = 75;      /* 原 100ms/帧 */
    const int TOTAL_MS = 1500;    /* 原 2500ms */

    const app_config_t *cfg = nvs_config_get();
    const bool rabbit = (cfg->boot_anim == BOOT_ANIM_RABBIT);

    int h = lcd_height();
    int cy = h / 2;

    const int LW = rabbit ? BOOT_RABBIT_W : BOOT_PANDA_W;
    const int LH = rabbit ? BOOT_RABBIT_H : BOOT_PANDA_H;
    const int lx = rabbit ? BOOT_RABBIT_X : BOOT_PANDA_X;
    const int rx = rabbit ? BOOT_JULIE_X  : BOOT_MOTO_X;
    const int RW = rabbit ? BOOT_JULIE_W  : BOOT_MOTO_W;
    const int RH = rabbit ? BOOT_JULIE_H  : BOOT_MOTO_H;
    const int ly = cy - LH / 2;
    const int ry = cy - RH / 2;

    lcd_clear_all_color(ui_scr_bg());   /* 整屏刷成本页底色，避免可视区外留第二种颜色 */
    int bands = (h + LCD_BAND_H - 1) / LCD_BAND_H;
    for (int t = 0; t < TOTAL_MS; t += STEP_MS) {
        /* 左图每帧都换（帧号取模自动循环）；右字 10 帧铺满整段 */
        const int fi = t / STEP_MS;
        const uint16_t *lf = rabbit ? boot_rabbit_frame(fi) : boot_panda_frame(fi);
        const uint16_t *rf = rabbit ? boot_julie_frame(t * 10 / TOTAL_MS)
                                    : boot_moto_frame(t * 10 / TOTAL_MS);
        for (int b = 0; b < bands; b++) {
            int by = b * LCD_BAND_H;
            int bh = h - by;
            if (bh > LCD_BAND_H) bh = LCD_BAND_H;
            lcd_band_begin(by, bh, ui_scr_bg());
            if (ly < by + bh && ly + LH > by)
                lcd_draw_img565_key(lx, ly, LW, LH, lf, LCD_COLOR_CARD_VOID);
            if (ry < by + bh && ry + RH > by)
                lcd_draw_img565_key(rx, ry, RW, RH, rf, LCD_COLOR_CARD_VOID);
            lcd_band_flush();
        }
        if (abort_cb && abort_cb()) break;
        vTaskDelay(pdMS_TO_TICKS(STEP_MS));
    }
}

/** 开机品牌页：左侧表情图 + 右侧 24×24 大字（靠北出品 / 必属好嘢）
 *  「图 + 间隙 + 文字」作为一个整块在屏幕内水平居中：
 *    块宽 = 80 + 12 + 96 = 188 -> 左右边距各 (320-188)/2 = 66
 *  （此前 img_x 固定 20、文字在余下区域居中 -> 整体偏左 20px，猫太靠左，用户已指出） */
void ui_draw_splash(ui_boot_abort_cb abort_cb)
{
    const int HOLD_MS = 1500;     /* 原来调用方死等 2500ms */
    int h = lcd_height();
    int cy = h / 2;

    const int BLOCK_W = SPLASH_IMG_W + 12 + 4 * 24;   /* 188 */
    const int img_x   = (LCD_WIDTH - BLOCK_W) / 2;    /* 66 */
    const int img_y   = cy - SPLASH_IMG_H / 2;

    /* 文字紧贴图片右侧（整块内部不再二次居中） */
    const int x1 = img_x + SPLASH_IMG_W + 12;

    lcd_clear_all_color(ui_scr_bg());   /* 整屏刷成本页底色，避免可视区外留第二种颜色 */
    int bands = (h + LCD_BAND_H - 1) / LCD_BAND_H;
    for (int b = 0; b < bands; b++) {
        int by = b * LCD_BAND_H;
        int bh = h - by;
        if (bh > LCD_BAND_H) bh = LCD_BAND_H;
        lcd_band_begin(by, bh, ui_scr_bg());

        /* 跨带内容两个带都画 */
        if (img_y < by + bh && img_y + SPLASH_IMG_H > by)
            lcd_draw_img565(img_x, img_y, SPLASH_IMG_W, SPLASH_IMG_H, splash_img);
        if (cy - 30 < by + bh && cy - 30 + 24 > by)
            lcd_text_cn24(x1, cy - 30, "靠北出品", LCD_COLOR_CYAN);
        if (cy + 4 < by + bh && cy + 4 + 24 > by)
            lcd_text_cn24(x1, cy + 4, "必属好嘢", LCD_COLOR_YELLOW);

        lcd_band_flush();
    }

    /* 停留：每 100ms 问一次能否提前走（蓝牙已连上就直接进主界面） */
    for (int t = 0; t < HOLD_MS; t += 100) {
        vTaskDelay(pdMS_TO_TICKS(100));
        if (abort_cb && abort_cb()) break;
    }
}

/* 版式照抄参考固件 v1.1正式版.bin 的 connection_ui_draw（@0x42018648，日志名串
   0x3c1167a4、tag "connect_ui"）。反汇编出来的它就是三笔：
     ① fill(0,0,320,170, 黑)                     ← 整屏一次刷成同一个色
     ② 大字 白 RGB(255,255,255) 居中 y=34  "连接电池中..."        (0x3c0fdf8c)
     ③ 小字 薄荷青 RGB(113,255,208) 居中 y=102 "连续重启"+"3"+"次进入配置模式..."
                                                (0x3c0fdf34/0x3c0f32a8/0x3c0fdf44)
   ★ **没有进度条**：该函数只有 1 次填充 + 3 次文字，重连循环(0x4200f500..0x4200fb00)
     里也没有任何别的绘制调用 —— 那条薄荷青文字是固定串（"3" 是常量，不是计数），
     看着像进度其实是它。我们调色板里的 LCD_COLOR_CYAN(0x77F9=#70FECF) 就是同一个青。
   ★ 与参考的唯一差别：阶段文本 ≠ 标题时，第二行显示**实时阶段**（现场判断卡在哪一步，
     这是 v2.14 起就有的取证通路）；阶段就是"连接电池中..."时回到参考那句固定提示。
     旧版把标题和阶段文本各画一行，而两者常常是同一句 → 实拍那种"两行一模一样的字"。 */
void ui_draw_connecting(void)
{
    static const char TITLE[] = "连接电池中...";
    const char *txt = bms_comm_get_state_text();
    const char *line2 = (txt[0] && strcmp(txt, TITLE) == 0)
                        ? "连续重启3次进入配置模式..." : txt;

    /* 状态没变就整帧跳过（重绘要发 ~150KB SPI，且会闪） */
    if (s_conn_drawn && strcmp(line2, s_conn_text) == 0) return;
    bool first = !s_conn_drawn;
    s_conn_drawn = true;
    strncpy(s_conn_text, line2, sizeof(s_conn_text) - 1);
    s_conn_text[sizeof(s_conn_text) - 1] = '\0';

    /* 参考固件按 320×170 定 y=34/102；屏幕更高（240 模组）时整组往下平移居中，
       170 屏下偏移为 0 → 与参考逐像素一致。 */
    int dy = (lcd_height() - 170) / 2;
    if (dy < 0) dy = 0;
    const ui_line_t lines[] = {
        { 34 + dy,  24, TITLE, LCD_COLOR_WHITE, true,  true  },
        { 102 + dy, 16, line2, LCD_COLOR_CYAN,  true,  false },
    };
    draw_lines(lines, 2, first);
}

/** 未配置 BMS 的待机引导界面（只在进入时画一次 → 允许整屏清） */
void ui_draw_idle(void)
{
    int cy = lcd_height() / 2;
    const ui_line_t lines[] = {
        { cy - 24, 16, "未配置保护板",         LCD_COLOR_YELLOW, true, false },
        { cy + 4,  16, "连续重启3次进入配置模式", LCD_COLOR_GRAY,   true, false },
    };
    draw_lines(lines, 2, true);
}

/* 绘制二维码位图（qrcode_data.c，内容 http://192.168.4.1，含静区） */
static void draw_qr(int x, int y, int scale, uint16_t fg, uint16_t bg)
{
    for (int r = 0; r < QR_SIZE; r++) {
        for (int c = 0; c < QR_SIZE; c++) {
            bool black = qr_bitmap[r][c >> 3] & (0x80 >> (c & 7));
            lcd_fill_rect(x + c * scale, y + r * scale, scale, scale,
                          black ? fg : bg);
        }
    }
}

/** 配置模式界面的圆环几何：画在"左列文字右缘"与"二维码左缘"之间的空档里
 *  （用户实拍红圈位置），**不动原版面**。
 *  @param h  可视高度（lcd_height()）
 *  @param qx 二维码左缘（由调用方按同一公式算出）
 *  ⚠ 左列最宽一行不是固定的：170 屏是 5 个 24 字（右缘 128），
 *    240 屏多出的 IP 行是 11 个 12px ASCII（右缘 140）→ 按 tall 取，否则环会蹭到 IP。 */
static void cfg_ring_geom(int h, int qx, int *cx, int *cy, int *r)
{
    const int text_right = 8 + ((h >= 200) ? 11 * 12 : 5 * 24);
    int gapw = qx - text_right;
    int rr = gapw / 2 - 4;              /* 左右各留 4px，别贴到文字/二维码上 */
    if (rr > 22) rr = 22;               /* 170 屏空档 68px → 取上限 r=22 */
    if (rr < 8)  rr = 8;
    *cx = text_right + gapw / 2;
    *cy = h - 40;                       /* 实拍里圈落在底部文字行右侧 */
    if (*cy + rr > h - 2) *cy = h - 2 - rr;
    if (*cy - rr < 2)     *cy = rr + 2;
    *r = rr;
}

/** 倒计时圆环：轨道暗灰，已走过的部分黄色弧线扫过、末端 0.35rad 亮白 = 旋转感，
 *  圆心是剩余秒数。角度用 atan2f（每帧约 130 个环带像素、每秒一次，代价可忽略）。 */
static void cfg_draw_ring(int cx, int cy, int r, int secs, int total_s)
{
    const float PI2 = 6.2831853f;
    if (total_s < 1) total_s = 1;
    float swept = (float)(total_s - secs) / (float)total_s * PI2;
    long lin  = (long)(2 * r - 1) * (2 * r - 1);
    long lout = (long)(2 * r + 1) * (2 * r + 1);

    for (int dy = -r - 1; dy <= r + 1; dy++) {
        for (int dx = -r - 1; dx <= r + 1; dx++) {
            long t4 = 4L * ((long)dx * dx + (long)dy * dy);
            if (t4 < lin || t4 > lout) continue;      /* 只画环带，与 lcd_draw_circle 同判据 */
            float ang = atan2f((float)dx, (float)-dy); /* 0 = 正上方，顺时针 */
            if (ang < 0.0f) ang += PI2;
            uint16_t col;
            if (ang <= swept)
                col = (ang > swept - 0.35f) ? LCD_COLOR_WHITE : LCD_COLOR_YELLOW;
            else
                col = LCD_COLOR_GRAY;
            lcd_pixel(cx + dx, cy + dy, col);
        }
    }
    char nb[12];                 /* %d 最坏 11 字符（-2147483648）+ 终结符，gcc 按这个上界判 */
    snprintf(nb, sizeof(nb), "%d", secs);
    lcd_text(cx - (int)strlen(nb) * 4, cy - 8, nb, LCD_COLOR_WHITE);
}

/** 画配置模式的一个渲染带（含该带内的二维码 / 左列文字 / 倒计时环）。
 *  @param secs <0 = 不画环；否则画环。整屏与"只刷环"两条路径共用它，版面才不会漂。 */
static void cfg_band(int by, int bh, int h, bool tall, int secs, int total_s)
{
    lcd_band_begin(by, bh, ui_scr_bg());

    /* 右侧：二维码（白底黑码，4px/模块 → 116×116） */
    const int qs = 4;
    const int qw = QR_SIZE * qs;
    const int qx = LCD_WIDTH - qw - 8;
    int qy = (h - qw) / 2 - 6;
    if (qy < 6) qy = 6;
    draw_qr(qx, qy, qs, LCD_COLOR_BLACK, LCD_COLOR_WHITE);

    /* 左侧：大字标题 + 操作说明（中文 24×24 / ASCII 12×24）。
     * 2026-10-08 重排：版本行已按要求删除 → 左列整块**垂直居中**、行距加大；
     * 240 屏多一行 IP（tall），170 屏省略（二维码里有）。
     * ⚠ 版面按用户要求**保持原样**：倒计时是圆环，不挤压这里的行距。 */
    const int title_h = 24;
    const int gap     = 14;                    /* 标题与正文的间距 */
    const int lh      = tall ? 34 : 28;        /* 正文行距 */
    const int n_lines = tall ? 5 : 4;
    const int lx = 8;
    int ly = (h - (title_h + gap + n_lines * lh)) / 2;
    if (ly < 6) ly = 6;
    lcd_text_cn24(lx, ly, "WIFI配置模式", LCD_COLOR_GREEN);

    ly += title_h + gap;
    lcd_text_cn24(lx, ly, "打开手机WIFI", LCD_COLOR_WHITE);
    ly += lh;
    lcd_text_cn24(lx, ly, "连接CAR-BMS", LCD_COLOR_WHITE);
    ly += lh;
    lcd_text_cn24(lx, ly, "打开浏览器", LCD_COLOR_WHITE);
    ly += lh;
    lcd_text_cn24(lx, ly, "扫码二维码", LCD_COLOR_WHITE);
    if (tall) {
        ly += lh;
        lcd_text_cn24(lx, ly, "192.168.4.1", LCD_COLOR_CYAN);
    }
    /* （软件版本行已删：用户要求去掉，腾出高度） */

    if (secs >= 0) {
        int cx, cy, r;
        cfg_ring_geom(h, qx, &cx, &cy, &r);
        cfg_draw_ring(cx, cy, r, secs, total_s);
    }
    lcd_band_flush();
}

/** 配置模式界面（参考用户实拍：左大字文案 + 右二维码，扫码直达配置页）
 *  倒计时环由 ui_config_countdown() 单独刷，这里只画静态版面。 */
void ui_draw_config_mode(const char *ap_ssid, const char *addr_text)
{
    (void)ap_ssid; (void)addr_text;   /* AP 与地址固定：CAR-BMS / 192.168.4.1 */

    lcd_clear_all_color(ui_scr_bg());   /* 整屏刷成本页底色，避免可视区外留第二种颜色 */

    int h = lcd_height();
    bool tall = (h >= 200);           /* 240 屏显示 IP 行，170 屏省略（二维码里有） */
    int bands = (h + LCD_BAND_H - 1) / LCD_BAND_H;
    for (int b = 0; b < bands; b++) {
        int by = b * LCD_BAND_H;
        int bh = h - by;
        if (bh > LCD_BAND_H) bh = LCD_BAND_H;
        cfg_band(by, bh, h, tall, -1, 0);     /* 首绘不画环，等 ui_config_countdown 来画 */
    }
}

/** 刷新倒计时圆环：只重画环压到的那一两个带，其余带一个像素都不碰（二维码不闪）。
 *  secs < 0 → 那些带按"无环"重绘 = 把环擦掉（有人访问过配置页，保护已取消）。 */
void ui_config_countdown(int secs, int total_s)
{
    int h = lcd_height();
    bool tall = (h >= 200);
    const int qs = 4;
    const int qx = LCD_WIDTH - QR_SIZE * qs - 8;
    int cx, cy, r;
    cfg_ring_geom(h, qx, &cx, &cy, &r);

    int y0 = cy - r - 2, y1 = cy + r + 2;
    int bands = (h + LCD_BAND_H - 1) / LCD_BAND_H;
    for (int b = 0; b < bands; b++) {
        int by = b * LCD_BAND_H;
        int bh = h - by;
        if (bh > LCD_BAND_H) bh = LCD_BAND_H;
        if (by > y1 || by + bh <= y0) continue;      /* 环不在这个带里 */
        cfg_band(by, bh, h, tall, secs, total_s);
    }
}
