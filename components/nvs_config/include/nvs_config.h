/**
 * nvs_config — 应用配置持久化（NVS 命名空间 car_cfg）
 *
 * 键名与原固件 v1.1 保持兼容，新增键：
 *   pbar_len  — 功率条长度百分比（30-100，默认 75）       【新功能】
 *   pbar_side — 功率条旁显示内容（0关/1单体最低/2单体最高/3压差，默认 1）【新功能】
 *
 * 已移除：授权（auth）相关的全部 NVS 状态。
 */
#pragma once

#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define CFG_NVS_NAMESPACE   "car_cfg"

/* 配置模式「误入保护」的三档（网页「配置模式无人重启」下拉，值就是秒数）。
 * 2026-10-27 从 2.4 那份 v1.6 同步过来：原先是 main.c 里写死的 60 秒。 */
#define CFG_IDLE_REBOOT_DEFAULT  60      /* 60 秒：出厂默认，也是 v2.36 一直的行为 */
#define CFG_IDLE_REBOOT_LONG     300     /* 5 分钟：手机不在手边时用这档 */
#define CFG_IDLE_REBOOT_NEVER      0     /* 常驻不重启 */
#define CFG_BLE_FILTER_MAX  24
#define CFG_WEB_PWD_MAX     16
#define CFG_WEB_PWD_DEFAULT "123456"

/* 控制器默认名称过滤：**留空**（正常模式按 MAC 直连、不依赖名字；
   配置模式扫描时列出全部设备由用户挑）。 */
#define CFG_CTRL_NAME_DEFAULT ""

/* BMS 类型 */
typedef enum {
    BMS_TYPE_JK = 0,    /* 极空保护板 */
    BMS_TYPE_ANT = 1,   /* 蚂蚁保护板 */
    BMS_TYPE_JBD = 2,   /* 嘉佰达 JBD / XiaoXiang 保护板 */
} bms_type_t;

/* 控制器类型（第三方电动车控制器，走独立的一条 BLE 连接）
 *   0 = 不接控制器（默认，行为与旧固件完全一致）
 * 未来新增控制器在此追加一项，并在 ctrl_comm 里加对应协议解析。 */
typedef enum {
    CTRL_TYPE_NONE = 0,     /* 不连接控制器 */
    CTRL_TYPE_MEIDISI = 1,  /* 美蒂斯（小程序通用、不限型号；协议见 analysis/美蒂斯控制器BLE协议逆向.md） */
    CTRL_TYPE_APT  = 2,     /* APT 控制器（协议见 components/ctrl_comm/apt_proto.h） */
    CTRL_TYPE_COUNT
} ctrl_type_t;

/* 控制器母线电流方向（本项目 BMS 层约定是 **+充电 / −放电**，见 bms_comm.h；
 *  控制器侧的原始数值极性各家不同，必须能配）。
 *   0 = 自动：按控制器品牌默认（见 ctrl_comm.c 的 k_cur_default）
 *   1 = 原始值为正 = 放电（美蒂斯 0x7E 实测如此：它是**无符号幅值**，
 *       现场证据——保护板断开时屏幕上显示的是控制器电流，但放电被画成了充电）
 *   2 = 原始值为正 = 充电（APT 的 +2..3 是 s16，极性尚未实车验证；若显示反了就切这里）
 * 换算只发生在 ctrl_comm 入库处，之后 ibus/power_w 与 BMS 同一套符号，
 * 三格电流/功率卡片、功率条、离线兜底全部自动跟着正确。 */
typedef enum {
    CTRL_CUR_AUTO = 0,
    CTRL_CUR_POS_DISCH = 1,
    CTRL_CUR_POS_CHARGE = 2,
    CTRL_CUR_DIR_COUNT
} ctrl_cur_dir_t;

/* 数据卡片可显示内容 */
typedef enum {
    METRIC_TOTAL_VOLTAGE = 0,   /* 总电压 */
    METRIC_CURRENT       = 1,   /* 电流 */
    METRIC_POWER         = 2,   /* 功率 */
    METRIC_CELL_MIN      = 3,   /* 单体最低电压 */
    METRIC_CELL_MAX      = 4,   /* 单体最高电压 */
    METRIC_CELL_AVG      = 5,   /* 单体平均电压 */
    METRIC_REMAIN_RANGE  = 6,   /* 剩余里程 */
    METRIC_COUNT
} metric_id_t;

/* 底部宽卡片可显示内容（兼容原固件取值） */
typedef enum {
    BOTTOM_REMAIN_RANGE = 0,
    BOTTOM_TOTAL_VOLTAGE = 2,
    BOTTOM_CURRENT      = 3,
    BOTTOM_POWER        = 4,
    BOTTOM_CELL_MIN     = 5,
    BOTTOM_CELL_MAX     = 6,
    BOTTOM_CELL_AVG     = 7,
} bottom_id_t;

/* UI 颜色：0-7 是**前景色**（数字/标签），8 起是**底色**（卡片面板 / 卡片外背景）。
 *
 * ⚠ 底色档位不能用直接描点的方式判断"好不好看" —— 必须在真机上看文字对比度。
 *   所以底色一律选低饱和、低亮度的深色，且**避开与前景色同色相**。
 *
 * 标定来源：
 *   REF_PANEL #00447C —— 教程实拍照片卡片内实测（最权威，就是这块屏实际显示的颜色）
 *   REF_BG    #15416E —— 《电池界面功能说明》参考图卡片内实测（设计稿版本）
 *   两者色相一致（深海军蓝），仅亮度不同：实拍更亮（屏体伽马），设计稿更暗。
 */
typedef enum {
    UI_COLOR_YELLOW = 0,
    UI_COLOR_GREEN  = 1,
    UI_COLOR_RED    = 2,
    UI_COLOR_CYAN   = 3,
    UI_COLOR_WHITE  = 4,
    UI_COLOR_BLUE   = 5,
    UI_COLOR_PINK   = 6,
    UI_COLOR_ROSE   = 7,    /* #FF7676 浅红（参考图"功率"行） */

    /* ---- 底色档位（8 起，专为卡片/背景设计） ---- */
    UI_COLOR_CARD_NAVY   = 8,   /* #15416E 深海军蓝 —— 圆角方块内的填充色（参考图实测） */
    UI_COLOR_CARD_TEAL   = 9,   /* #0E3B38 深墨绿 */
    UI_COLOR_CARD_PLUM   = 10,  /* #33163A 深紫 */
    UI_COLOR_CARD_UMBRA  = 11,  /* #1E1F26 深炭灰（中性，适合长时间看） */
    UI_COLOR_CARD_BROWN  = 12,  /* #3A2418 深棕 */
    UI_COLOR_CARD_OLIVE  = 13,  /* #2B3312 深橄榄 */
    UI_COLOR_CARD_SLATE  = 14,  /* #27405A 石板蓝（蓝味淡、发灰；相对亮度 0.0468，实测比 NAVY 的
                                   0.0478 还低 2.1%，原注释"比 NAVY 更亮"不成立 —— 量的过程见
                                   ESP-BMS-2.4/tools/preview_card_bg.py，色值是两棵树共用的） */
    UI_COLOR_CARD_MAROON = 15,  /* #3D1520 深酒红 */
    UI_COLOR_CARD_VOID   = 16,  /* #00142C 近黑 —— 专用于「方块外」屏幕底色 */

    UI_COLOR_COUNT
} ui_color_id_t;

/** 默认「方块内」填充色档位 = 参考图实测 #15416E（用户要的"数值下面的颜色"） */
#define UI_CARD_COLOR_DEFAULT   UI_COLOR_CARD_NAVY
/**
 * 默认「方块外」屏幕底色档位 = 参考图实测 #00142C。
 *
 * ⚠ 这一档**必须与卡片色不同**，否则圆角方块会整片融进背景、轮廓完全消失
 *   （曾把两者都设成 CARD_NAVY，用户反馈"底色和方块圆角融成一块了"）。
 *   VOID 与 NAVY 解码后亮度比 1:3.3，圆角轮廓清晰可辨。
 */
#define UI_BG_COLOR_DEFAULT     UI_COLOR_CARD_VOID

/** 该档位是否为底色档（>= UI_COLOR_CARD_NAVY）。Web 层用它区分前景色/底色下拉框 */
static inline bool ui_color_is_background(uint8_t v)
{
    return v >= UI_COLOR_CARD_NAVY && v < UI_COLOR_COUNT;
}

/** 仅「方块外」屏幕底色可选（= VOID 那一档）。Web 端刷新率/底噪考虑上单列出 */
#define UI_COLOR_SCR_BG_ONLY   UI_COLOR_CARD_VOID

/* 温度来源
 *
 * ⚠ 3/4（控制器温度 / 电机温度）来自**控制器 BLE**（ctrl_type != NONE 时才有数据）。
 *   Web 端只在"控制器连接测试通过"后才放开这两项，避免只有 BMS 的用户误选
 *   —— 误选后该格永远显示 "--"。 */
typedef enum {
    TEMP_SRC_BATTERY = 0,   /* 电池温度 */
    TEMP_SRC_MOS     = 1,   /* MOS 温度 */
    TEMP_SRC_BALANCE = 2,   /* 均衡温度 */
    TEMP_SRC_CTRL    = 3,   /* 【新】控制器温度（来自控制器） */
    TEMP_SRC_MOTOR   = 4,   /* 【新】电机温度（来自控制器） */
    /* 【新】轮播：在"有数据的温度"之间每 3s 切换。
     *   规则（见 ui_main.c 的 eff_temp_src）：
     *     电机=0 → 电池+控制器轮播；电池=0 → 控制器+电机轮播；
     *     只剩 1 个有效 → 不轮播、固定显示它；全无数据 → 显示 "--"。 */
    TEMP_SRC_ROTATE  = 5,
} temp_source_t;

/* 左上大卡（SOC / 容量百分比）显示内容 【新】
 *   原固件该位置固定是「SOC 电量百分比」（大数字 + %）。
 *   接上控制器后可选为「速度表」（用控制器转速换算的速度）。
 *   ⚠ 仅当 ctrl_type != NONE 才有意义；Web 端门控，避免只有 BMS 的用户误选。 */
typedef enum {
    SOC_MODE_PERCENT = 0,   /* SOC 容量百分比（默认，与旧固件一致） */
    SOC_MODE_SPEED   = 1,   /* 速度表（来自控制器） */
} soc_mode_t;

/* 功率条旁显示内容 【新功能】 */
typedef enum {
    PBAR_SIDE_NONE     = 0,   /* 不显示 */
    PBAR_SIDE_CELL_MIN = 1,   /* 单体最低电压（默认） */
    PBAR_SIDE_CELL_MAX = 2,   /* 单体最高电压 */
    PBAR_SIDE_DELTA    = 3,   /* 压差 */
} pbar_side_t;

typedef struct {
    /* 蓝牙/BMS */
    bms_type_t bms_type;
    uint8_t    bms_mac[6];
    bool       bms_mac_valid;
    char       ble_name_filter[CFG_BLE_FILTER_MAX];

    /* 控制器（第三方电动车控制器，走第二条 BLE 连接）【新】
     *   ctrl_type == CTRL_TYPE_NONE 时整条控制器链路不启用（默认，等价旧固件） */
    uint8_t    ctrl_type;                            /* ctrl_type_t */
    uint8_t    ctrl_mac[6];
    bool       ctrl_mac_valid;
    char       ctrl_name_filter[CFG_BLE_FILTER_MAX]; /* 默认留空（不依赖名字；扫描列全部设备） */
    uint16_t   wheel_mm;                             /* 轮径 mm（速度换算，默认 420） */
    uint16_t   speed_max_kmh;                        /* 速度表满量程 km/h（默认 100）
                                         * ★ 2026-10-09 起还有第二个用途：动态估算的超速丢弃门限
                                         *   range_est_cfg_t.v_max_kmh（见 ui_main.c 的 range_est_sync_cfg）。
                                         *   设得比实际车速低 → 那部分里程不参与学习（诊断页 drop_over 计数）。 */
    /* 【新】"控制器已成功连过"标记：由网页在"控制器连接测试通过"后置 1。
     * 用于门控 —— 只有它=1 时，网页才允许选"速度表/控制器温度/电机温度"，
     * 避免只有 BMS 的用户误选（选了也永远是 "--"）。 */
    uint8_t    ctrl_ok;
    /* 【新】控制器的 BLE 地址类型（0=PUBLIC / 1=RANDOM）。
     * 由**固件在连接成功后自动记住**：部分控制器用随机地址广播，用 PUBLIC 连必然失败，
     * 所以连接时两种都试一遍，哪个成功就存哪个，下次直接用它（省一次失败等待）。 */
    uint8_t    ctrl_addr_type;

    /* 【新】母线电流方向 ctrl_cur_dir_t（0=自动按品牌 / 1=正为放电 / 2=正为充电）。
     * 现场证据：保护板断开时屏幕显示的控制器电流是反的（放电画成充电、功率条朝充电）
     * → 见 ctrl_comm.c::ctrl_cur_sign()。 */
    uint8_t    ctrl_cur_dir;

    /* Web */
    char       web_pwd[CFG_WEB_PWD_MAX + 1];
    /* 配置模式「误入保护」的等待秒数：进了配置模式却没人用（没打开过配置页、也没连上 AP），
     * 到点自动重启回正常模式。存**秒数**而不是序号：main.c 的倒计时循环直接拿它用。
     * 只允许 CFG_IDLE_REBOOT_* 那三档，其余一律按非法回退默认 ——
     * 手写 POST 塞个 1 进来，设备就会每次进配置页 1 秒后重启，谁也改不回来。
     * ★ 只对**已配置**的设备生效：未配置设备没有正常模式可回，那条路径恒为常驻。 */
    uint16_t   cfg_idle_reboot_s;

    /* 主界面三行数据卡片 */
    uint8_t    metric[3];
    uint8_t    metric_color[3];

    /* 数值界面底色 【新】
     *   card_bg = 所有圆角卡片（SOC / 三行数据 / 温度 / 安时 / 底部 / MAX-MIN / 功率条）的面板色
     *   scr_bg  = 卡片之外整屏背景色（卡片之间缝隙、圆角外）
     * 取值均为 ui_color_id_t 的底色档（>= UI_COLOR_CARD_NAVY），
     * 用 nvs_config_is_valid_bg_color() 校验（不能用 is_valid_color，那个只认前景色） */
    uint8_t    card_bg_color;
    uint8_t    scr_bg_color;

    /* 底部宽卡片（默认剩余里程，保留） */
    uint8_t    bottom_display;
    uint8_t    bottom_color;

    /* 【新】左上大卡"速度表"的按速度分档配色：3 个阈值划出 4 档。
     *   默认 绿 → 黄 → 玫红 → 红（同功率条渐变，**红色=最高档**）。
     *   颜色取 ui_color_id_t 的**前景色**（0..7），网页用同一个颜色下拉框。 */
    uint16_t   speed_th[3];             /* 档位阈值 km/h，默认 25 / 50 / 75（须递增） */
    uint8_t    speed_color[4];          /* 4 档颜色，默认 绿/黄/玫红/红 */

    /* 温度 */
    uint8_t    temp_source;
    float      temp_green_c;
    float      temp_yellow_c;

    /* 功率条 */
    float      power_max_w;             /* 【新】功率上限 W：渐变条满格基准（放电侧；充电侧未单设时共用） */
    float      charge_power_max_w;      /* 【新】充电功率上限 W：0 = 跟随 power_max_w（默认） */
    float      discharge_power_base;    /* 放电功率条满格功率 W（power_max_w 未设时的回退） */
    float      charge_power_base;       /* 充电功率条满格功率 W（power_max_w 未设时的回退） */
    uint8_t    pbar_yellow_pct;         /* 黄色起点 % */
    uint8_t    pbar_red_pct;            /* 红色起点 % */
    uint8_t    pbar_len_pct;            /* 功率条长度 % (30-100) 【新】 */
    uint8_t    pbar_side;               /* 功率条旁显示 【新】 */
    uint8_t    soc_mode;                /* 【新】左上大卡：0=SOC百分比 1=速度表(soc_mode_t) */

    /* 屏幕 */
    uint8_t    screen_brightness;       /* 0-100 */
    uint8_t    screen_rotate;           /* 0=横屏 1=旋转180° */
    uint16_t   screen_h;                /* 可视高度（170/240，默认 170）【新】 */
    uint8_t    screen_yoff;             /* 可视区 Y 偏移（0-180，默认 0）【新】 */
    uint8_t    boot_anim;               /* 开机画面：0=品牌页(默认) 1=小摩托 2=小兔子 */

    /* 阈值 */
    uint8_t    soc_red_pct;
    uint8_t    soc_yellow_pct;
    uint8_t    soc_color_hi;            /* 高电量（≥黄阈值）颜色，ui_color_id_t【新】 */
    uint16_t   delta_green_mv;
    uint16_t   delta_yellow_mv;

    /* 里程 */
    float      range_mul;               /* 剩余里程系数 km/Ah (0.1-20.0)
                                         * ★ 它同时也是动态估算的**硬上限**（见 range_est_km 的 cap）：
                                         *   设太小会把动态值一直压住，请按实际骑出来的 km/Ah 设。 */
    /* 【新】剩余里程"动态估算"开关（网页勾选）：
     *   1 = 用 range_est 按"控制器速度 × BMS 功率/总压/剩余容量"实时估算（k 单位 km/Wh）；
     *       以下情况自动回退 range_mul 静态估算：控制器断开/失联、算法尚无有效值、
     *       剩余容量或总压未知（老款 JK04 无容量偏移）。
     *       动态值**永不超过**静态值（remain_Ah × range_mul）。
     *   0 = 始终用静态估算（默认，行为与旧固件一致）。 */
    uint8_t    range_dyn;

    /* 连接稳定性 */
    uint16_t   ble_data_timeout_ms;     /* 数据中断判定 ms (5000-60000)，默认 20000：
                                           只决定界面何时把数值刷成 "--"，**不再触发断线重连**
                                           （链路活性另判，见 bms_comm.c 的 LINK_SILENCE_MS） */
    uint8_t    ble_tx_power;            /* BLE 发射功率档位 esp_power_level_t（0..15，-24..20dBm），默认 15=P20 */
} app_config_t;

/* BLE 发射功率档位：取值即 esp_power_level_t（ESP32-C3 上限 P20 = +20dBm）。
   ⚠ 这张表 2026-09-28 才修正 —— 之前注释/网页把档位 11 当成"20dBm 最大"，
     实际 C3 头文件里 11 = ESP_PWR_LVL_P9 = **+9dBm**（等于把上行功率砍了 11dB，
     是"连得上却收不到数据、频繁断联"的首要嫌疑）。
     真实表（D:\esp-idf-env\v6.0.2\esp-idf\components\bt\include\esp32c3\include\esp_bt.h:570）：
       0:-24 1:-21 2:-18 3:-15 4:-12 5:-9 6:-6 7:-3 8:0 9:+3 10:+6 11:+9 12:+12 13:+15 14:+18 15:+20
     注意老 ESP32（经典款）的枚举从 -12 起，网上大量例子里 "7=P9" 那种写法在 C3 上是错的。 */
#define BLE_TX_POWER_MAX     15     /* ESP_PWR_LVL_P20 = +20dBm */
#define BLE_TX_POWER_DEFAULT 15     /* 默认拉满：车底/电池仓场景本就余量不足 */

/**
 * 初始化配置系统：打开 NVS、读取配置，缺失键写入默认值。
 * 会处理 nvs 初始化失败时的 erase+retry。
 */
esp_err_t nvs_config_init(void);

/** 获取当前配置（只读指针，进程内单例） */
const app_config_t *nvs_config_get(void);

/** 获取可变副本指针；修改后调用 nvs_config_save() 落盘 */
app_config_t *nvs_config_edit(void);

/** 校验并保存全部配置到 NVS */
esp_err_t nvs_config_save(void);

/** 校验并一次性提交整份配置：合法才写入活配置 + 落盘；非法则活配置保持原样。
 *  网页保存必须走这里（不要边改 s_cfg 边指望 save() 去拒绝）。 */
esp_err_t nvs_config_commit(const app_config_t *snapshot);

/** 恢复出厂默认（清空并写入默认值，不重启） */
esp_err_t nvs_config_factory_reset(void);

/* ---- 便捷校验函数（Web 层共用） ---- */
bool nvs_config_is_valid_metric(uint8_t v);
bool nvs_config_is_valid_bottom(uint8_t v);
bool nvs_config_is_valid_color(uint8_t v);
/** 底色档校验：必须 >= UI_COLOR_CARD_NAVY 且 < UI_COLOR_COUNT */
bool nvs_config_is_valid_bg_color(uint8_t v);
bool nvs_config_is_valid_temp_source(uint8_t v);
bool nvs_config_is_valid_pbar_side(uint8_t v);
/** 控制器类型校验：0 .. CTRL_TYPE_COUNT-1 */
bool nvs_config_is_valid_ctrl_type(uint8_t v);
/** 母线电流方向是否合法（ctrl_cur_dir_t：0 自动 / 1 正为放电 / 2 正为充电） */
bool nvs_config_is_valid_ctrl_cur_dir(uint8_t v);
/** 左上大卡模式校验：0=SOC 容量百分比 / 1=速度表 */
bool nvs_config_is_valid_soc_mode(uint8_t v);
/** BLE 发射功率档位校验：0..BLE_TX_POWER_MAX（ESP32-C3 上限 20dBm） */
bool nvs_config_is_valid_tx_power(uint8_t v);
/** 配置模式误入保护的等待秒数：只认 60 / 300 / 0 三档 */
bool nvs_config_is_valid_idle_reboot(uint16_t v);

#ifdef __cplusplus
}
#endif
