#include "nvs_config.h"

#include <string.h>
#include "nvs_flash.h"
#include "nvs.h"
#include "esp_log.h"
#include "esp_check.h"

static const char *TAG = "app_config";

/* NVS 键名（与原固件兼容） */
#define K_BMS_MAC      "bms_mac"
#define K_BLE_NAME     "ble_name"
#define K_WEB_PWD      "web_pwd"
#define K_CFG_IRD      "cfg_ird"     /* 配置模式误入保护的等待秒数：60 / 300 / 0=常驻 */
#define K_RANGE_MUL    "range_mul"
#define K_BMS_TYPE     "bms_type"
#define K_METRIC0      "metric0"
#define K_METRIC1      "metric1"
#define K_METRIC2      "metric2"
#define K_MCOLOR0      "mcolor0"
#define K_MCOLOR1      "mcolor1"
#define K_MCOLOR2      "mcolor2"
#define K_BOTTOM_D     "bottom_d"
#define K_BCOLOR       "bcolor"
#define K_TEMP_SRC     "temp_src"
#define K_PWR_DIS      "pwr_dis_base"
#define K_PWR_CHG      "pwr_chg_base"
#define K_PWR_Y        "pwr_y_pct"
#define K_PWR_R        "pwr_r_pct"
#define K_BRIGHT       "lcd_bright"
#define K_BRI100       "bri_100"     /* 一次性标记：出厂默认 80%→100% 的迁移只做一次 */
#define K_ROT180       "lcd_rot180"
#define K_DLT_G        "dlt_g_mv"
#define K_DLT_Y        "dlt_y_mv"
#define K_SOC_R        "soc_r_pct"
#define K_SOC_Y        "soc_y_pct"
#define K_SOC_CH       "soc_ch"
#define K_BOOT_ANIM    "boot_anim"
#define K_TMP_G        "tmp_g_c"
#define K_TMP_Y        "tmp_y_c"
/* 新增键 */
#define K_PBAR_LEN     "pbar_len"
#define K_PBAR_SIDE    "pbar_side"
#define K_PWR_MAX      "pwr_max_w"
#define K_PWR_CHG_MAX  "pwr_chg_max"  /* 【新】充电功率上限 W（0=跟随 pwr_max_w） */
#define K_SCR_H        "scr_h"
#define K_SCR_YOFF     "scr_yoff"
#define K_BLE_DTO      "ble_dto_ms"
#define K_CARD_BG      "card_bg"     /* 【新】卡片面板底色（ui_color_id_t 底色档） */
#define K_SCR_BG       "scr_bg"      /* 【新】卡片外整屏背景色（ui_color_id_t 底色档） */
#define K_BLE_TXP      "ble_txp"     /* 【旧】功率档位，编码有误（把 11 当 20dBm，实际 +9dBm），仅用于迁移 */
#define K_BLE_TXP2     "ble_txp2"    /* 【新】真实 esp_power_level_t（0..15 = -24..+20dBm），默认 15=+20dBm */

/* 【新】控制器（第三方电动车控制器） */
#define K_CTRL_TYPE    "ctrl_type"   /* 控制器类型 ctrl_type_t，0=不接 */
#define K_CTRL_MAC     "ctrl_mac"    /* 控制器 MAC（6B blob，与 bms_mac 同序） */
#define K_CTRL_NAME    "ctrl_name"   /* 控制器名称过滤；出厂留空，选"美蒂斯"时网页带出 MDS */
#define K_WHEEL_MM     "wheel_mm"    /* 轮径 mm，速度换算用 */
#define K_SPEED_MAX    "speed_max"   /* 速度表满量程 km/h */
#define K_SOC_MODE     "soc_mode"    /* 左上大卡：0=SOC百分比 1=速度表 */
#define K_CTRL_OK      "ctrl_ok"     /* 控制器连接测试已通过（网页门控用） */
#define K_RANGE_DYN    "range_dyn"   /* 【新】剩余里程动态估算开关 */
#define K_CTRL_ATYPE   "ctrl_atype"  /* 【新】控制器地址类型 0=PUBLIC 1=RANDOM（固件自动学） */
#define K_CTRL_CDIR    "ctrl_cdir"   /* 【新】母线电流方向 ctrl_cur_dir_t（0=自动按品牌） */
/* 【新】左上大卡速度表的分档配色 */
#define K_SP_TH1       "sp_th1"
#define K_SP_TH2       "sp_th2"
#define K_SP_TH3       "sp_th3"
#define K_SP_C1        "sp_c1"
#define K_SP_C2        "sp_c2"
#define K_SP_C3        "sp_c3"
#define K_SP_C4        "sp_c4"

static app_config_t s_cfg;
/* 简化：直接省锁，Web 与 UI 均为低频访问 */

static void cfg_defaults(app_config_t *c)
{
    memset(c, 0, sizeof(*c));
    c->bms_type = BMS_TYPE_JK;
    c->bms_mac_valid = false;
    c->ble_name_filter[0] = '\0';
    strcpy(c->web_pwd, CFG_WEB_PWD_DEFAULT);

    /* 三行：电压(柠檬黄) / 电流(黄绿) / 功率(浅红)，配色按原厂参考图 */
    c->metric[0] = METRIC_TOTAL_VOLTAGE;
    c->metric[1] = METRIC_CURRENT;
    c->metric[2] = METRIC_POWER;
    c->metric_color[0] = UI_COLOR_YELLOW;
    c->metric_color[1] = UI_COLOR_GREEN;
    c->metric_color[2] = UI_COLOR_ROSE;

    /* 底部宽卡片：剩余里程（薄荷青，参考图） */
    c->bottom_display = BOTTOM_REMAIN_RANGE;
    c->bottom_color = UI_COLOR_CYAN;

    /* 【新】速度表分档配色：默认 绿 → 黄 → 玫红 → 红（同功率条渐变，红色=最高档） */
    c->speed_th[0] = 25; c->speed_th[1] = 50; c->speed_th[2] = 75;
    c->speed_color[0] = UI_COLOR_GREEN;
    c->speed_color[1] = UI_COLOR_YELLOW;
    c->speed_color[2] = UI_COLOR_ROSE;
    c->speed_color[3] = UI_COLOR_RED;

    /* 数值界面底色：默认取参考图实测配色 ——
     *   方块内（数值下面）= 深海军蓝 #15416E
     *   方块外（屏幕底色）= 近黑 #00142C
     * ⚠ 两者**必须不同**：设成同色会让圆角方块整片融进背景、轮廓消失
     *   （用户已反馈"底色和方块圆角融成一块了"）。 */
    c->card_bg_color = UI_CARD_COLOR_DEFAULT;
    c->scr_bg_color  = UI_BG_COLOR_DEFAULT;

    c->temp_source = TEMP_SRC_BATTERY;
    c->temp_green_c = 45.0f;
    c->temp_yellow_c = 55.0f;

    c->power_max_w = 2000.0f;                /* 【新】功率上限（渐变条满格） */
    c->charge_power_max_w = 0.0f;            /* 【新】0 = 跟随 power_max_w（老配置升级后行为不变） */
    c->discharge_power_base = 2000.0f;
    c->charge_power_base = 2000.0f;
    c->pbar_yellow_pct = 50;
    c->pbar_red_pct = 80;
    c->pbar_len_pct = 75;                    /* 【新】功率条默认 75% 长度 */
    c->pbar_side = PBAR_SIDE_CELL_MIN;       /* 【新】默认旁边显示单体最低电压 */

    c->screen_brightness = 100;   /* 出厂默认全亮（原 80 用户反馈偏暗；见 cfg_load 的一次性迁移） */
    c->screen_rotate = 0;
    /* 1.9 寸 170×320（横屏 320×170）：ST7789 GRAM 为 240×320，
       可视 170 行居中 → 行偏移 (240-170)/2 = 35。若上下仍有黑边，网页微调 30~40 */
    c->screen_h = 170;
    c->screen_yoff = 35;
    c->boot_anim = 0;   /* 默认关闭开机动画（0=品牌页，1=小摩托，2=小兔子） */
    c->cfg_idle_reboot_s = CFG_IDLE_REBOOT_DEFAULT;   /* 误入保护 60 秒（v2.36 起的老行为） */

    c->soc_red_pct = 20;
    c->soc_yellow_pct = 50;
    c->soc_color_hi = UI_COLOR_GREEN;   /* 高电量（SOC≥黄阈值）默认绿 */
    c->delta_green_mv = 50;
    c->delta_yellow_mv = 100;

    c->range_mul = 1.0f;
    c->range_dyn = 0;           /* 默认关闭：行为与旧固件一致（网页勾选后启用动态估算） */

    c->ble_data_timeout_ms = 20000;          /* 连接后数据超时阈值：宽容以容忍丢包 */
    c->ble_tx_power = BLE_TX_POWER_DEFAULT;  /* BLE 发射功率：默认拉满 +20dBm（档位 15） */

    /* 【新】控制器（第三方电动车控制器）
     * 默认不接（NONE）→ 整条控制器链路不启用，老机器升级后行为完全不变。
     * 名称过滤默认**留空**（正常模式按 MAC 直连，不依赖广播名；扫描时列全部设备）。 */
    c->ctrl_type = CTRL_TYPE_NONE;
    c->ctrl_mac_valid = false;
    memcpy(c->ctrl_name_filter, CFG_CTRL_NAME_DEFAULT, sizeof(CFG_CTRL_NAME_DEFAULT));
    c->wheel_mm = 420;          /* 14 寸轮估；实车必须按仪表读数标定（协议文档 §7 注） */
    c->speed_max_kmh = 100;     /* 速度表满量程 */
    c->soc_mode = SOC_MODE_PERCENT;
    c->ctrl_ok = 0;             /* 未测试过之前，网页不允许选控制器相关选项 */
    c->ctrl_cur_dir = CTRL_CUR_AUTO;   /* 自动：按品牌默认（美蒂斯=正为放电） */
    c->ctrl_addr_type = 0;      /* 0=PUBLIC；固件连上后若发现是 RANDOM 会自动改存 */
}

/* ---- 校验 ---- */
bool nvs_config_is_valid_metric(uint8_t v)      { return v < METRIC_COUNT; }
bool nvs_config_is_valid_bottom(uint8_t v)
{
    return v == BOTTOM_REMAIN_RANGE || (v >= BOTTOM_TOTAL_VOLTAGE && v <= BOTTOM_CELL_AVG);
}
bool nvs_config_is_valid_color(uint8_t v)       { return v < UI_COLOR_COUNT; }
/* 底色档：只接受 8..UI_COLOR_COUNT-1。
   注意**不能**复用 is_valid_color —— 那个允许 0-7 的前景色，
   而前景色当底色会导致「深色文字压深色底」看不清（例如黄底白字）。 */
bool nvs_config_is_valid_bg_color(uint8_t v)    { return ui_color_is_background(v); }
/* 温度来源：0..2 是 BMS 自带，3/4 是控制器，5 是轮播（温度来源选项扩展） */
bool nvs_config_is_valid_temp_source(uint8_t v) { return v <= TEMP_SRC_ROTATE; }
bool nvs_config_is_valid_pbar_side(uint8_t v)   { return v <= PBAR_SIDE_DELTA; }
bool nvs_config_is_valid_tx_power(uint8_t v)    { return v <= BLE_TX_POWER_MAX; }
/* 误入保护只认这三档：不是"任意秒数"，因为网页下拉就只有三项，
   而手写 POST 塞进 1 秒会让设备每次进配置页 1 秒后重启 —— 谁也改不回来。 */
bool nvs_config_is_valid_idle_reboot(uint16_t v)
{
    return v == CFG_IDLE_REBOOT_DEFAULT || v == CFG_IDLE_REBOOT_LONG ||
           v == CFG_IDLE_REBOOT_NEVER;
}
bool nvs_config_is_valid_ctrl_type(uint8_t v)   { return v < CTRL_TYPE_COUNT; }
bool nvs_config_is_valid_ctrl_cur_dir(uint8_t v){ return v < CTRL_CUR_DIR_COUNT; }
bool nvs_config_is_valid_soc_mode(uint8_t v)    { return v <= SOC_MODE_SPEED; }

static esp_err_t cfg_validate(app_config_t *c)
{
    ESP_RETURN_ON_FALSE(c->bms_type <= BMS_TYPE_JBD,
                        ESP_ERR_INVALID_ARG, TAG, "bad bms type");
    for (int i = 0; i < 3; i++) {
        ESP_RETURN_ON_FALSE(nvs_config_is_valid_metric(c->metric[i]), ESP_ERR_INVALID_ARG, TAG, "bad metric");
        ESP_RETURN_ON_FALSE(nvs_config_is_valid_color(c->metric_color[i]), ESP_ERR_INVALID_ARG, TAG, "bad color");
    }
    ESP_RETURN_ON_FALSE(nvs_config_is_valid_bottom(c->bottom_display), ESP_ERR_INVALID_ARG, TAG, "bad bottom display");
    ESP_RETURN_ON_FALSE(nvs_config_is_valid_color(c->bottom_color), ESP_ERR_INVALID_ARG, TAG, "bad bottom color");
    ESP_RETURN_ON_FALSE(nvs_config_is_valid_bg_color(c->card_bg_color),
                        ESP_ERR_INVALID_ARG, TAG, "bad card bg color");
    ESP_RETURN_ON_FALSE(nvs_config_is_valid_bg_color(c->scr_bg_color),
                        ESP_ERR_INVALID_ARG, TAG, "bad screen bg color");
    ESP_RETURN_ON_FALSE(nvs_config_is_valid_temp_source(c->temp_source), ESP_ERR_INVALID_ARG, TAG, "bad temp source");
    ESP_RETURN_ON_FALSE(c->power_max_w >= 100.0f && c->power_max_w <= 100000.0f,
                        ESP_ERR_INVALID_ARG, TAG, "bad power max");
    /* 充电上限允许 0（= 跟随 power_max_w），否则与放电上限同一区间 */
    ESP_RETURN_ON_FALSE(c->charge_power_max_w == 0.0f ||
                        (c->charge_power_max_w >= 100.0f && c->charge_power_max_w <= 100000.0f),
                        ESP_ERR_INVALID_ARG, TAG, "bad charge power max");
    ESP_RETURN_ON_FALSE(c->discharge_power_base >= 500.0f && c->discharge_power_base <= 20000.0f,
                        ESP_ERR_INVALID_ARG, TAG, "bad discharge power base");
    ESP_RETURN_ON_FALSE(c->charge_power_base >= 500.0f && c->charge_power_base <= 20000.0f,
                        ESP_ERR_INVALID_ARG, TAG, "bad charge power base");
    ESP_RETURN_ON_FALSE(c->pbar_yellow_pct >= 10 && c->pbar_yellow_pct <= 80 &&
                        c->pbar_red_pct >= 30 && c->pbar_red_pct <= 95 &&
                        c->pbar_red_pct - c->pbar_yellow_pct >= 20 &&
                        c->pbar_red_pct - c->pbar_yellow_pct <= 50,
                        ESP_ERR_INVALID_ARG, TAG, "bad power color percent");
    ESP_RETURN_ON_FALSE(c->pbar_len_pct >= 30 && c->pbar_len_pct <= 100,
                        ESP_ERR_INVALID_ARG, TAG, "bad pbar length");
    ESP_RETURN_ON_FALSE(nvs_config_is_valid_pbar_side(c->pbar_side),
                        ESP_ERR_INVALID_ARG, TAG, "bad pbar side");
    ESP_RETURN_ON_FALSE(c->screen_brightness <= 100, ESP_ERR_INVALID_ARG, TAG, "bad brightness");
    ESP_RETURN_ON_FALSE(c->screen_rotate <= 1, ESP_ERR_INVALID_ARG, TAG, "bad rotate");
    ESP_RETURN_ON_FALSE(c->screen_h >= 60 && c->screen_h <= 240,
                        ESP_ERR_INVALID_ARG, TAG, "bad screen height");
    ESP_RETURN_ON_FALSE(c->screen_yoff <= 180, ESP_ERR_INVALID_ARG, TAG, "bad screen y offset");
    ESP_RETURN_ON_FALSE(c->boot_anim <= 2, ESP_ERR_INVALID_ARG, TAG, "bad boot anim");
    ESP_RETURN_ON_FALSE(nvs_config_is_valid_idle_reboot(c->cfg_idle_reboot_s),
                        ESP_ERR_INVALID_ARG, TAG, "bad idle reboot seconds");
    ESP_RETURN_ON_FALSE(c->soc_red_pct < c->soc_yellow_pct && c->soc_yellow_pct <= 100,
                        ESP_ERR_INVALID_ARG, TAG, "bad soc thresholds");
    ESP_RETURN_ON_FALSE(nvs_config_is_valid_color(c->soc_color_hi),
                        ESP_ERR_INVALID_ARG, TAG, "bad soc color");
    ESP_RETURN_ON_FALSE(c->delta_green_mv < c->delta_yellow_mv,
                        ESP_ERR_INVALID_ARG, TAG, "bad delta thresholds");
    ESP_RETURN_ON_FALSE(c->temp_green_c < c->temp_yellow_c,
                        ESP_ERR_INVALID_ARG, TAG, "bad temp thresholds");
    ESP_RETURN_ON_FALSE(c->range_mul >= 0.1f && c->range_mul <= 20.0f,
                        ESP_ERR_INVALID_ARG, TAG, "bad factor");
    ESP_RETURN_ON_FALSE(c->ble_data_timeout_ms >= 5000 && c->ble_data_timeout_ms <= 60000,
                        ESP_ERR_INVALID_ARG, TAG, "bad ble data timeout");
    ESP_RETURN_ON_FALSE(nvs_config_is_valid_tx_power(c->ble_tx_power),
                        ESP_ERR_INVALID_ARG, TAG, "bad ble tx power");
    /* 【新】控制器相关 */
    ESP_RETURN_ON_FALSE(nvs_config_is_valid_ctrl_type(c->ctrl_type),
                        ESP_ERR_INVALID_ARG, TAG, "bad ctrl type");
    ESP_RETURN_ON_FALSE(nvs_config_is_valid_soc_mode(c->soc_mode),
                        ESP_ERR_INVALID_ARG, TAG, "bad soc mode");
    ESP_RETURN_ON_FALSE(c->ctrl_ok <= 1, ESP_ERR_INVALID_ARG, TAG, "bad ctrl ok");
    ESP_RETURN_ON_FALSE(c->ctrl_addr_type <= 1, ESP_ERR_INVALID_ARG, TAG, "bad ctrl addr type");
    ESP_RETURN_ON_FALSE(nvs_config_is_valid_ctrl_cur_dir(c->ctrl_cur_dir),
                        ESP_ERR_INVALID_ARG, TAG, "bad ctrl current dir");
    /* 【新】速度分档：阈值递增且在 1..300；颜色必须是合法前景色（不能是底色档） */
    ESP_RETURN_ON_FALSE(c->speed_th[0] >= 1 && c->speed_th[0] < c->speed_th[1] &&
                        c->speed_th[1] < c->speed_th[2] && c->speed_th[2] <= 300,
                        ESP_ERR_INVALID_ARG, TAG, "bad speed thresholds");
    for (int i = 0; i < 4; i++) {
        ESP_RETURN_ON_FALSE(c->speed_color[i] < UI_COLOR_CARD_NAVY,
                            ESP_ERR_INVALID_ARG, TAG, "bad speed color");
    }
    ESP_RETURN_ON_FALSE(c->range_dyn <= 1, ESP_ERR_INVALID_ARG, TAG, "bad range dyn");
    ESP_RETURN_ON_FALSE(c->wheel_mm >= 100 && c->wheel_mm <= 2000,
                        ESP_ERR_INVALID_ARG, TAG, "bad wheel mm");
    ESP_RETURN_ON_FALSE(c->speed_max_kmh >= 20 && c->speed_max_kmh <= 300,
                        ESP_ERR_INVALID_ARG, TAG, "bad speed max");
    return ESP_OK;
}

/* ---- NVS 读写辅助 ---- */
static void rd_u8(nvs_handle_t h, const char *k, uint8_t *v)        { nvs_get_u8(h, k, v); }
static void rd_u16(nvs_handle_t h, const char *k, uint16_t *v)      { nvs_get_u16(h, k, v); }
static void rd_f32(nvs_handle_t h, const char *k, float *v)
{
    uint32_t raw = 0;
    if (nvs_get_u32(h, k, &raw) == ESP_OK) memcpy(v, &raw, 4);
}
static void wr_f32(nvs_handle_t h, const char *k, float v)
{
    uint32_t raw;
    memcpy(&raw, &v, 4);
    nvs_set_u32(h, k, raw);
}

/** 逐字段自愈：把非法的那一项单独打回默认，**不牵连其它字段**。
 *
 *  ⚠ 为什么不能"任一字段非法 → cfg_defaults(整份)"（本次复查找到的真雷，会丢 BMS MAC）：
 *    cfg_validate 里有多条**耦合**规则（功率条红-黄差值必须 20~50、SOC/压差/温度阈值须递增、
 *    速度三阈值须递增），还有两个**页面上已经不能再编辑**的旧键（pbar_len_pct / pbar_side）。
 *    历史版本或手工 POST 只要写过其中任何一条，整份回退就会把 **bms_mac / 名称过滤**一起清掉，
 *    现场表现为"升级后突然连不上保护板"，而 main.c 又因"未配置"把设备锁在配置模式。
 *  所以：**加载路径**用本函数逐字段修；**保存路径**继续用 cfg_validate 明确拒绝（带字段名）。
 */
static void cfg_sanitize(app_config_t *c)
{
    app_config_t df;
    cfg_defaults(&df);
    int fixed = 0;

#define FIX(field, bad) do {                                            \
        if (bad) {                                                      \
            ESP_LOGW(TAG, "字段 %s 非法 → 回默认", #field);             \
            memcpy(&(c->field), &(df.field), sizeof(c->field));        \
            fixed++;                                                    \
        }                                                               \
    } while (0)

    FIX(bms_type, c->bms_type > BMS_TYPE_JBD);
    for (int i = 0; i < 3; i++) {
        FIX(metric[i],       !nvs_config_is_valid_metric(c->metric[i]));
        FIX(metric_color[i], !nvs_config_is_valid_color(c->metric_color[i]));
    }
    for (int i = 0; i < 4; i++)
        FIX(speed_color[i], c->speed_color[i] >= UI_COLOR_CARD_NAVY);
    FIX(bottom_display,   !nvs_config_is_valid_bottom(c->bottom_display));
    FIX(bottom_color,     !nvs_config_is_valid_color(c->bottom_color));
    FIX(card_bg_color,    !nvs_config_is_valid_bg_color(c->card_bg_color));
    FIX(scr_bg_color,     !nvs_config_is_valid_bg_color(c->scr_bg_color));
    FIX(temp_source,      !nvs_config_is_valid_temp_source(c->temp_source));
    FIX(soc_color_hi,     !nvs_config_is_valid_color(c->soc_color_hi));
    FIX(power_max_w,      c->power_max_w < 100.0f || c->power_max_w > 100000.0f);
    FIX(charge_power_max_w, c->charge_power_max_w != 0.0f &&
        (c->charge_power_max_w < 100.0f || c->charge_power_max_w > 100000.0f));
    FIX(discharge_power_base, c->discharge_power_base < 500.0f || c->discharge_power_base > 20000.0f);
    FIX(charge_power_base,    c->charge_power_base < 500.0f || c->charge_power_base > 20000.0f);
    FIX(pbar_len_pct, c->pbar_len_pct < 30 || c->pbar_len_pct > 100);
    FIX(pbar_side,    !nvs_config_is_valid_pbar_side(c->pbar_side));
    FIX(screen_brightness, c->screen_brightness > 100);
    FIX(screen_rotate,     c->screen_rotate > 1);
    FIX(boot_anim,         c->boot_anim > 2);
    FIX(cfg_idle_reboot_s, !nvs_config_is_valid_idle_reboot(c->cfg_idle_reboot_s));
    FIX(range_mul,         c->range_mul < 0.1f || c->range_mul > 20.0f);
    FIX(ble_data_timeout_ms, c->ble_data_timeout_ms < 5000 || c->ble_data_timeout_ms > 60000);
    FIX(ble_tx_power,      !nvs_config_is_valid_tx_power(c->ble_tx_power));
    FIX(ctrl_type,         !nvs_config_is_valid_ctrl_type(c->ctrl_type));
    FIX(soc_mode,          !nvs_config_is_valid_soc_mode(c->soc_mode));
    FIX(ctrl_ok,           c->ctrl_ok > 1);
    FIX(ctrl_addr_type,    c->ctrl_addr_type > 1);
    FIX(ctrl_cur_dir,      !nvs_config_is_valid_ctrl_cur_dir(c->ctrl_cur_dir));
    FIX(range_dyn,         c->range_dyn > 1);
    FIX(wheel_mm,          c->wheel_mm < 100 || c->wheel_mm > 2000);
    FIX(speed_max_kmh,     c->speed_max_kmh < 20 || c->speed_max_kmh > 300);

    /* --- 耦合规则：整对回默认（比"猜一个合法值"更可预测，也不会静默改变用户意图） --- */
    if (c->pbar_yellow_pct < 10 || c->pbar_yellow_pct > 80 ||
        c->pbar_red_pct < 30 || c->pbar_red_pct > 95 ||
        (int)c->pbar_red_pct - (int)c->pbar_yellow_pct < 20 ||
        (int)c->pbar_red_pct - (int)c->pbar_yellow_pct > 50) {
        ESP_LOGW(TAG, "功率条黄/红起点组合非法（%u/%u）→ 回默认",
                 (unsigned)c->pbar_yellow_pct, (unsigned)c->pbar_red_pct);
        c->pbar_yellow_pct = df.pbar_yellow_pct;
        c->pbar_red_pct    = df.pbar_red_pct;
        fixed++;
    }
    if (c->soc_red_pct >= c->soc_yellow_pct || c->soc_yellow_pct > 100) {
        ESP_LOGW(TAG, "SOC 阈值不递增（%u/%u）→ 回默认",
                 (unsigned)c->soc_red_pct, (unsigned)c->soc_yellow_pct);
        c->soc_red_pct = df.soc_red_pct; c->soc_yellow_pct = df.soc_yellow_pct;
        fixed++;
    }
    if (c->delta_green_mv >= c->delta_yellow_mv) {
        ESP_LOGW(TAG, "压差阈值不递增 → 回默认");
        c->delta_green_mv = df.delta_green_mv; c->delta_yellow_mv = df.delta_yellow_mv;
        fixed++;
    }
    if (c->temp_green_c >= c->temp_yellow_c) {
        ESP_LOGW(TAG, "温度阈值不递增 → 回默认");
        c->temp_green_c = df.temp_green_c; c->temp_yellow_c = df.temp_yellow_c;
        fixed++;
    }
    if (c->speed_th[0] < 1 || c->speed_th[0] >= c->speed_th[1] ||
        c->speed_th[1] >= c->speed_th[2] || c->speed_th[2] > 300) {
        ESP_LOGW(TAG, "速度分档阈值不递增/越界 → 回默认");
        memcpy(c->speed_th, df.speed_th, sizeof(c->speed_th));
        fixed++;
    }
    /* 可视高度 + Y 偏移必须整体落在 240 行 GRAM 内：以前只分别校验（h≤240、yoff≤180），
       组合出 h=240/yoff=30 会让 RASET 终点 = 269（旋转 180° 时偏移还算成负数）→ 整屏错位。
       偏移是"更次要"的那个，所以保住高度、把 yoff 钳进剩余空间。 */
    if (c->screen_h < 60 || c->screen_h > 240) {
        ESP_LOGW(TAG, "可视高度非法（%u）→ 回默认", (unsigned)c->screen_h);
        c->screen_h = df.screen_h; fixed++;
    }
    if ((unsigned)c->screen_h + (unsigned)c->screen_yoff > 240) {
        uint8_t allow = (uint8_t)(240 - c->screen_h);
        ESP_LOGW(TAG, "可视高度+Y偏移=%u 超出 240 行 GRAM → Y 偏移钳到 %u",
                 (unsigned)c->screen_h + (unsigned)c->screen_yoff, (unsigned)allow);
        c->screen_yoff = allow; fixed++;
    }

#undef FIX
    if (fixed)
        ESP_LOGW(TAG, "配置自检：修正 %d 处（只动非法字段；MAC/名称过滤等身份字段未受影响）", fixed);
}

static void cfg_load(nvs_handle_t h)
{
    size_t len;

    len = sizeof(s_cfg.bms_mac);
    if (nvs_get_blob(h, K_BMS_MAC, s_cfg.bms_mac, &len) == ESP_OK && len == 6) {
        s_cfg.bms_mac_valid = true;
    }
    /* ★ 传给 nvs_get_str 的 length 是**含结尾   的整个缓冲大小**。
       以前写 sizeof-1：一旦存了 23 个字符（需要 24 字节）就返回 ESP_ERR_NVS_INVALID_LENGTH
       且**不改动 out**，于是"保存得进去、重启后静默变空"—— 名称过滤形同失效，
       还可能匹配到别的板子。缓冲区不够时 nvs 只会回报所需长度，不会越界。 */
    len = sizeof(s_cfg.ble_name_filter);
    nvs_get_str(h, K_BLE_NAME, s_cfg.ble_name_filter, &len);
    len = sizeof(s_cfg.web_pwd);
    nvs_get_str(h, K_WEB_PWD, s_cfg.web_pwd, &len);
    rd_u16(h, K_CFG_IRD, &s_cfg.cfg_idle_reboot_s);

    rd_u8(h, K_BMS_TYPE, (uint8_t *)&s_cfg.bms_type);
    rd_u8(h, K_METRIC0, &s_cfg.metric[0]);
    rd_u8(h, K_METRIC1, &s_cfg.metric[1]);
    rd_u8(h, K_METRIC2, &s_cfg.metric[2]);
    rd_u8(h, K_MCOLOR0, &s_cfg.metric_color[0]);
    rd_u8(h, K_MCOLOR1, &s_cfg.metric_color[1]);
    rd_u8(h, K_MCOLOR2, &s_cfg.metric_color[2]);
    rd_u8(h, K_BOTTOM_D, &s_cfg.bottom_display);
    rd_u8(h, K_BCOLOR, &s_cfg.bottom_color);
    rd_u8(h, K_CARD_BG, &s_cfg.card_bg_color);
    rd_u8(h, K_SCR_BG, &s_cfg.scr_bg_color);
    rd_u8(h, K_TEMP_SRC, &s_cfg.temp_source);
    rd_f32(h, K_TMP_G, &s_cfg.temp_green_c);
    rd_f32(h, K_TMP_Y, &s_cfg.temp_yellow_c);
    rd_f32(h, K_PWR_MAX, &s_cfg.power_max_w);
    rd_f32(h, K_PWR_CHG_MAX, &s_cfg.charge_power_max_w);
    rd_f32(h, K_PWR_DIS, &s_cfg.discharge_power_base);
    rd_f32(h, K_PWR_CHG, &s_cfg.charge_power_base);
    rd_u8(h, K_PWR_Y, &s_cfg.pbar_yellow_pct);
    rd_u8(h, K_PWR_R, &s_cfg.pbar_red_pct);
    rd_u8(h, K_PBAR_LEN, &s_cfg.pbar_len_pct);
    rd_u8(h, K_PBAR_SIDE, &s_cfg.pbar_side);
    rd_u8(h, K_BRIGHT, &s_cfg.screen_brightness);
    /* ★ 出厂默认亮度 80% → 100%（用户反馈偏暗）。只改 cfg_defaults 对**已存过值**的机器没用
       （NVS 里躺着 80），所以要做一次迁移。
       ⚠ 不能"见到 80 就改成 100" —— 那样用户以后手动设的 80% 会被每次开机顶掉。
         用一个一次性标记键：迁过（或本机存过别的值）就不再碰。 */
    uint8_t bri_migrated = 0;
    if (nvs_get_u8(h, K_BRI100, &bri_migrated) != ESP_OK) {
        uint8_t stored = 0;
        if (nvs_get_u8(h, K_BRIGHT, &stored) == ESP_OK && stored == 80) {
            s_cfg.screen_brightness = 100;
            nvs_set_u8(h, K_BRIGHT, 100);
            ESP_LOGW(TAG, "亮度一次性迁移：出厂默认 80%% → 100%%（想调暗在配置页拖回去，之后不会再被改）");
        }
        nvs_set_u8(h, K_BRI100, 1);
        nvs_commit(h);
    }
    rd_u8(h, K_ROT180, &s_cfg.screen_rotate);
    rd_u16(h, K_SCR_H, &s_cfg.screen_h);
    rd_u8(h, K_SCR_YOFF, &s_cfg.screen_yoff);
    rd_u8(h, K_BOOT_ANIM, &s_cfg.boot_anim);
    rd_u8(h, K_SOC_R, &s_cfg.soc_red_pct);
    rd_u8(h, K_SOC_Y, &s_cfg.soc_yellow_pct);
    rd_u8(h, K_SOC_CH, &s_cfg.soc_color_hi);
    rd_u16(h, K_DLT_G, &s_cfg.delta_green_mv);
    rd_u16(h, K_DLT_Y, &s_cfg.delta_yellow_mv);
    rd_f32(h, K_RANGE_MUL, &s_cfg.range_mul);
    rd_u8(h, K_RANGE_DYN, &s_cfg.range_dyn);
    rd_u16(h, K_BLE_DTO, &s_cfg.ble_data_timeout_ms);
    /* BLE 发射功率：2026-09-28 换用 v2 编码（真实 esp_power_level_t，见 nvs_config.h 注释）。
       旧键 ble_txp 存的是"网页 dBm 标签的序号"（0..11 → -12..20dBm），
       新表只是在最前面多了 -24..-15 四档 → **new = old + 4** 就能原样保住用户当初选的功率
       （旧 11「20dBm」→ 新 15 = 真实 +20dBm；旧 11 若照原值喂给控制器其实只有 +9dBm）。
       新键不存在才迁移；两个键都没有（老老固件）则保留 cfg_defaults 的 15。 */
    if (nvs_get_u8(h, K_BLE_TXP2, &s_cfg.ble_tx_power) != ESP_OK) {
        uint8_t old_lvl = 0;
        if (nvs_get_u8(h, K_BLE_TXP, &old_lvl) == ESP_OK) {
            s_cfg.ble_tx_power = (old_lvl <= 11) ? (uint8_t)(old_lvl + 4) : BLE_TX_POWER_DEFAULT;
            ESP_LOGW(TAG, "ble_txp 迁移: 旧档 %u → 新档 %u（旧编码把 11 当成 20dBm，实际 +9dBm）",
                     (unsigned)old_lvl, (unsigned)s_cfg.ble_tx_power);
        }
    }

    /* 【新】控制器（第三方电动车控制器） */
    len = sizeof(s_cfg.ctrl_mac);
    if (nvs_get_blob(h, K_CTRL_MAC, s_cfg.ctrl_mac, &len) == ESP_OK && len == 6) {
        s_cfg.ctrl_mac_valid = true;
    }
    len = sizeof(s_cfg.ctrl_name_filter);      /* 同上：含终结符，见 K_BLE_NAME 处注释 */
    nvs_get_str(h, K_CTRL_NAME, s_cfg.ctrl_name_filter, &len);
    /* 这里**原先**有一条"存的就是 MDS → 清空"的迁移（当年出厂默认写死 MDS，后来改成留空）。
       2026-10-09 撤掉：现在"选美蒂斯自动带出 MDS"是用户主动选的合法值，那条迁移会在每次开机
       把他刚存的 MDS 抹成空（还每次刷一条 WARN），等于这个功能永远存不住。
       老机器上残留的 "MDS" 不再自动清 —— 想清空在配置页删掉即可。 */
    rd_u8(h, K_CTRL_TYPE, &s_cfg.ctrl_type);
    rd_u8(h, K_SOC_MODE, &s_cfg.soc_mode);
    rd_u8(h, K_CTRL_OK, &s_cfg.ctrl_ok);
    rd_u8(h, K_CTRL_ATYPE, &s_cfg.ctrl_addr_type);
    rd_u8(h, K_CTRL_CDIR,  &s_cfg.ctrl_cur_dir);   /* 老机器缺键 → 保持默认(自动) */
    rd_u16(h, K_SP_TH1, &s_cfg.speed_th[0]);
    rd_u16(h, K_SP_TH2, &s_cfg.speed_th[1]);
    rd_u16(h, K_SP_TH3, &s_cfg.speed_th[2]);
    rd_u8(h, K_SP_C1, &s_cfg.speed_color[0]);
    rd_u8(h, K_SP_C2, &s_cfg.speed_color[1]);
    rd_u8(h, K_SP_C3, &s_cfg.speed_color[2]);
    rd_u8(h, K_SP_C4, &s_cfg.speed_color[3]);
    rd_u16(h, K_WHEEL_MM, &s_cfg.wheel_mm);
    rd_u16(h, K_SPEED_MAX, &s_cfg.speed_max_kmh);

    /* ★ 先逐字段自愈，再校验。顺序不能反、也不能只用 cfg_validate：
       任一字段非法就 cfg_defaults(整份) 会连 BMS MAC / 名称过滤一起清掉
       （耦合规则与已下线的 pbar_len/pbar_side 都能触发它），现场就成了"升级后连不上保护板"。 */
    cfg_sanitize(&s_cfg);
    if (cfg_validate(&s_cfg) != ESP_OK) {
        ESP_LOGE(TAG, "sanitize 后仍非法（sanitize 未覆盖到新加的规则？）→ 整份回默认");
        cfg_defaults(&s_cfg);
    }
}

esp_err_t nvs_config_save(void)
{
    esp_err_t err = cfg_validate(&s_cfg);
    if (err != ESP_OK) return err;

    nvs_handle_t h;
    ESP_RETURN_ON_ERROR(nvs_open(CFG_NVS_NAMESPACE, NVS_READWRITE, &h), TAG, "nvs open failed");

    /* MAC 无效时必须删键而不是写全零 blob，
       否则下次启动 load 会把 00:00:00:00:00:00 当成已配置 MAC */
    if (s_cfg.bms_mac_valid) {
        nvs_set_blob(h, K_BMS_MAC, s_cfg.bms_mac, 6);
    } else {
        nvs_erase_key(h, K_BMS_MAC);
    }
    nvs_set_str(h, K_BLE_NAME, s_cfg.ble_name_filter);
    nvs_set_str(h, K_WEB_PWD, s_cfg.web_pwd);
    nvs_set_u16(h, K_CFG_IRD, s_cfg.cfg_idle_reboot_s);
    nvs_set_u8(h, K_BMS_TYPE, (uint8_t)s_cfg.bms_type);
    nvs_set_u8(h, K_METRIC0, s_cfg.metric[0]);
    nvs_set_u8(h, K_METRIC1, s_cfg.metric[1]);
    nvs_set_u8(h, K_METRIC2, s_cfg.metric[2]);
    nvs_set_u8(h, K_MCOLOR0, s_cfg.metric_color[0]);
    nvs_set_u8(h, K_MCOLOR1, s_cfg.metric_color[1]);
    nvs_set_u8(h, K_MCOLOR2, s_cfg.metric_color[2]);
    nvs_set_u8(h, K_BOTTOM_D, s_cfg.bottom_display);
    nvs_set_u8(h, K_BCOLOR, s_cfg.bottom_color);
    nvs_set_u8(h, K_CARD_BG, s_cfg.card_bg_color);
    nvs_set_u8(h, K_SCR_BG, s_cfg.scr_bg_color);
    nvs_set_u8(h, K_TEMP_SRC, s_cfg.temp_source);
    wr_f32(h, K_TMP_G, s_cfg.temp_green_c);
    wr_f32(h, K_TMP_Y, s_cfg.temp_yellow_c);
    wr_f32(h, K_PWR_MAX, s_cfg.power_max_w);
    wr_f32(h, K_PWR_CHG_MAX, s_cfg.charge_power_max_w);
    wr_f32(h, K_PWR_DIS, s_cfg.discharge_power_base);
    wr_f32(h, K_PWR_CHG, s_cfg.charge_power_base);
    nvs_set_u8(h, K_PWR_Y, s_cfg.pbar_yellow_pct);
    nvs_set_u8(h, K_PWR_R, s_cfg.pbar_red_pct);
    nvs_set_u8(h, K_PBAR_LEN, s_cfg.pbar_len_pct);
    nvs_set_u8(h, K_PBAR_SIDE, s_cfg.pbar_side);
    nvs_set_u8(h, K_BRIGHT, s_cfg.screen_brightness);
    nvs_set_u8(h, K_ROT180, s_cfg.screen_rotate);
    nvs_set_u16(h, K_SCR_H, s_cfg.screen_h);
    nvs_set_u8(h, K_SCR_YOFF, s_cfg.screen_yoff);
    nvs_set_u8(h, K_BOOT_ANIM, s_cfg.boot_anim);
    nvs_set_u8(h, K_SOC_R, s_cfg.soc_red_pct);
    nvs_set_u8(h, K_SOC_Y, s_cfg.soc_yellow_pct);
    nvs_set_u8(h, K_SOC_CH, s_cfg.soc_color_hi);
    nvs_set_u16(h, K_DLT_G, s_cfg.delta_green_mv);
    nvs_set_u16(h, K_DLT_Y, s_cfg.delta_yellow_mv);
    wr_f32(h, K_RANGE_MUL, s_cfg.range_mul);
    nvs_set_u8(h, K_RANGE_DYN, s_cfg.range_dyn);
    nvs_set_u16(h, K_BLE_DTO, s_cfg.ble_data_timeout_ms);
    nvs_set_u8(h, K_BLE_TXP2, s_cfg.ble_tx_power);
    nvs_erase_key(h, K_BLE_TXP);   /* 迁移完成后旧键不再读，留着只会误导 */

    /* 【新】控制器：MAC 无效时删键（同 bms_mac 的理由，避免全零 blob 被当成已配置） */
    if (s_cfg.ctrl_mac_valid) {
        nvs_set_blob(h, K_CTRL_MAC, s_cfg.ctrl_mac, 6);
    } else {
        nvs_erase_key(h, K_CTRL_MAC);
    }
    nvs_set_str(h, K_CTRL_NAME, s_cfg.ctrl_name_filter);
    nvs_set_u8(h, K_CTRL_TYPE, s_cfg.ctrl_type);
    nvs_set_u8(h, K_SOC_MODE, s_cfg.soc_mode);
    nvs_set_u8(h, K_CTRL_OK, s_cfg.ctrl_ok);
    nvs_set_u8(h, K_CTRL_ATYPE, s_cfg.ctrl_addr_type);
    nvs_set_u8(h, K_CTRL_CDIR,  s_cfg.ctrl_cur_dir);
    nvs_set_u16(h, K_SP_TH1, s_cfg.speed_th[0]);
    nvs_set_u16(h, K_SP_TH2, s_cfg.speed_th[1]);
    nvs_set_u16(h, K_SP_TH3, s_cfg.speed_th[2]);
    nvs_set_u8(h, K_SP_C1, s_cfg.speed_color[0]);
    nvs_set_u8(h, K_SP_C2, s_cfg.speed_color[1]);
    nvs_set_u8(h, K_SP_C3, s_cfg.speed_color[2]);
    nvs_set_u8(h, K_SP_C4, s_cfg.speed_color[3]);
    nvs_set_u16(h, K_WHEEL_MM, s_cfg.wheel_mm);
    nvs_set_u16(h, K_SPEED_MAX, s_cfg.speed_max_kmh);

    err = nvs_commit(h);
    nvs_close(h);
    return err;
}

/* 擦除 NVS 分区上的所有命名空间（car_cfg、boot 计数等），
   确保恢复出厂不残留任何旧设置 */
static void erase_all_namespaces(void)
{
    nvs_iterator_t it = NULL;
    esp_err_t res = nvs_entry_find("nvs", NULL, NVS_TYPE_ANY, &it);
    while (res == ESP_OK) {
        nvs_entry_info_t info;
        nvs_entry_info(it, &info);
        res = nvs_entry_next(&it);              /* 先推进再擦，避免迭代器失效 */
        nvs_handle_t h;
        if (nvs_open(info.namespace_name, NVS_READWRITE, &h) == ESP_OK) {
            nvs_erase_all(h);
            nvs_commit(h);
            nvs_close(h);
            ESP_LOGI(TAG, "factory: erased namespace %s", info.namespace_name);
        }
    }
    nvs_release_iterator(it);
}

esp_err_t nvs_config_factory_reset(void)
{
    erase_all_namespaces();
    cfg_defaults(&s_cfg);
    return nvs_config_save();
}

esp_err_t nvs_config_init(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_RETURN_ON_ERROR(err, TAG, "nvs init failed");

    cfg_defaults(&s_cfg);

    nvs_handle_t h;
    err = nvs_open(CFG_NVS_NAMESPACE, NVS_READWRITE, &h);
    if (err == ESP_OK) {
        cfg_load(h);
        nvs_close(h);
    }
    ESP_LOGI(TAG, "config loaded: bms=%d pbar_len=%d%% pbar_side=%d",
             s_cfg.bms_type, s_cfg.pbar_len_pct, s_cfg.pbar_side);
    return ESP_OK;
}

const app_config_t *nvs_config_get(void) { return &s_cfg; }
app_config_t *nvs_config_edit(void)      { return &s_cfg; }

/** 提交一份候选配置：**先校验副本**，合法才落到活配置并写 flash。
 *  ⚠ 不能用"直接改 nvs_config_edit() 返回的活指针 + save() 失败就算了"那条路：
 *    save() 校验失败时 RAM 里已经留下新（非法）值，屏幕当场按坏值渲染，
 *    重启后又"莫名恢复" —— 用户只看到一句"保存失败"，极难归因。 */
esp_err_t nvs_config_commit(const app_config_t *snap)
{
    if (!snap) return ESP_ERR_INVALID_ARG;
    app_config_t tmp = *snap;
    if (cfg_validate(&tmp) != ESP_OK) return ESP_ERR_INVALID_ARG;   /* 哪个字段坏了由 cfg_validate 打日志 */
    s_cfg = tmp;
    return nvs_config_save();
}
