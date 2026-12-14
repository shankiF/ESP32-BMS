/**
 * range_est — 估算剩余里程（动态剩余续航）
 *
 * 算法背景见 analysis/估算里程算法方案.md；2026-10-09 按现场反馈做过一次基准订正。
 *
 * 核心（**以能量为单位**，不是以电荷为单位）：
 *   能耗续航率 k = v_kmh / P_disch   [km/Wh]   ← 只在"正常放电行驶"工况下学习（EMA）
 *   估算里程 R = k_f × remain_Ah × V_now  [km] ← 每轮都用**实时**剩余容量与实时总压重算
 *
 * 为什么不是 km/Ah（旧实现）：`v/I` 隐含"电池电压恒定"。同一 Ah 在 58V 与 45V 代表的能量
 * 差 20~30%，用学习期（高电压）的 k 外推到放电末期会**系统性偏乐观**。
 * 换成 km/Wh 后，电压下降、SOC 变化都被 `V_now` 自动吸收。
 *
 * ★ 五条硬约束（现场踩过的坑，别再改回去）：
 *   1) **永不超过静态系数续航**：调用方把 `remain_Ah × range_mul`（用户预设的 km/Ah）当 cap 传进来，
 *      动态值超过它就按 cap 出。轻载高速样本（如 25km/h、60W）会把 k 学成 0.4km/Wh，
 *      一辆 20Ah 的车能"算出"400km —— 现场看到的就是"停车了动态续航还超过满电续航"。
 *      被夹住时 `range_est_get_diag().capped=1`，网页能看到"动态被静态压住"这件事。
 *   2) **控制器断开 → 返回 -1（回退静态）**：不能继续拿几十分钟前学到的 k 显示，
 *      网页上「控制器断开/失联时自动改用里程系数」这条承诺由这里兑现。
 *   3) **容量或总压未知 → 返回 -1**：老款 JK04 板没有剩余容量偏移（恒 0），
 *      必须让调用方回退静态，而不是被下限夹成 "1KM" 这种假数据。
 *   4) **只数新帧**：学习样本按 `in->fresh` 计（见 range_est_in_t），渲染循环的重复帧不算。
 *   5) **断链即清 k**：任一来源离线过 → 学到的 k 作废、重连后重学（可能换了电池/控制器），
 *      与第 2 条一致：离线期间本来就不出动态值。
 *
 * 工况（只有 DRIVING 会更新 k_f，其余一律冻结）：
 *   INVALID   ：控制器或 BMS 离线
 *   STOPPED   ：v < V_MIN（停车/等红灯/怠速）
 *   CHARGING  ：v < V_MIN 且功率为充（插枪充电）
 *   REGEN     ：v ≥ V_MIN 且功率为充（★ 刹车动能回收：车在动但在给电池充电）
 *   DRIVING   ：v ≥ V_MIN 且放电功率 ≥ P_MIN（唯一学习工况）
 *   COASTING  ：v ≥ V_MIN 但 |P| < P_MIN（滑行）
 *   OVERRANGE ：v > V_MAX（异常样本，丢弃）
 *
 * ⚠ 门限为什么从电流改成**功率**：0.5A 的电流门限挡不住控制器待机底流 + 灯光 + 仪表，
 *   这些固定负载不随速度线性，`v/I` 在低速轻载时会炸出离谱的续航率。功率门限（默认 50W）
 *   直接把"没有在开"的样本挡在学习之外，量纲也和 k 一致。
 *
 * ⚠ 符号约定：本项目 BMS 层为 **+充电 / −放电**（见 bms_comm.h），三个协议都已归一
 *   （JK/JBD 原生如此，ANT 在 bms_ant.c 里取反）。因此"放电行驶"= current/power < 0。
 *   控制器 0x7E 母线电流如用于替代，必须先实车标定符号。
 */
#pragma once

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    RANGE_COND_INVALID = 0,
    RANGE_COND_STOPPED,
    RANGE_COND_CHARGING,
    RANGE_COND_REGEN,
    RANGE_COND_DRIVING,
    RANGE_COND_COASTING,
    RANGE_COND_OVERRANGE,
} range_cond_t;

/** 本轮输入。渲染与脏判定必须共用**同一份**（见 ui_main.c 的 dyn_range_km()） */
typedef struct {
    float speed_kmh;
    float current_a;      /* BMS 电流，+充 / −放 */
    float power_w;        /* BMS 功率 = 总压 × 电流，+充 / −放 */
    float volt;           /* 实时总压 V（把 Ah 换算成 Wh） */
    float remain_ah;      /* 实时剩余容量 Ah；未知（老板）填 0 → 不出动态值 */
    bool  ctrl_online;
    bool  bms_online;
    /** ★ 本帧数据是不是**新到的一帧**（调用方比较 BMS 的 last_update_ms 得出）。
     *  渲染循环约 10Hz，而保护板 1 帧/秒上下；没有这个标志时"攒够 warm_n 个样本"
     *  会被同一帧重复计数凑满 → 0.5 秒就"学到"k，等于"一帧定终身"换了个形式。
     *  非 fresh 的调用只推进时间（s_acc_s），不吃样本。 */
    bool  fresh;
} range_est_in_t;

typedef struct {
    float v_min_kmh;      /* 静止门限，默认 5 */
    float p_min_w;        /* 有效放电功率门限，默认 50 */
    float v_max_kmh;      /* 合理性上限，默认 120 */
    float tau_s;          /* 续航率 EMA 时间常数，默认 8s */
    float k_min_km_per_wh;/* 续航率下界（=200Wh/km），默认 0.005 */
    float k_max_km_per_wh;/* 续航率上界（=5Wh/km），默认 0.2 */
    int   warm_n;         /* 首值要几个连续有效样本取均值才生效，默认 5（不再"一帧定终身"） */
    float r_max_km;       /* 输出上限，默认 999 */
} range_est_cfg_t;

void range_est_init(void);
void range_est_reset(void);
/** 覆盖参数（NULL = 恢复默认） */
void range_est_set_cfg(const range_est_cfg_t *cfg);
/** 把当前默认参数抄出来，供调用方在默认值基础上只改个别字段
 *  （否则调用方就得在 UI 里重抄一遍常量表 —— 参数会两头漂）。 */
void range_est_cfg_defaults(range_est_cfg_t *out);

/** 喂入当前信号并推进算法；返回本次判定的工况 */
range_cond_t range_est_update(const range_est_in_t *in, float dt_s);

/** 是否已学到可信的续航率 */
bool range_est_valid(void);

/**
 * 估算剩余里程。返回 **< 0 = 没有可用的动态值**（未学到 / 控制器或 BMS 离线 /
 * 容量或总压未知），调用方应回退静态 `remain_capacity × range_mul`。
 * @param cap_km 静态系数续航（>0 时作为**硬上限**：动态值绝不超过它）
 */
float range_est_km(const range_est_in_t *in, float cap_km);

/** 当前续航率 k_f [km/Wh]，诊断用；无效时返回 0 */
float range_est_rate(void);
/** 最近一次判定的工况 */
range_cond_t range_est_cond(void);

/** 取证计数（现场"续航看着不对"时先看这几个数，别猜） */
typedef struct {
    int      warm_left;     /* 还差几个**新帧**样本才生效；已学到 = 0 */
    uint32_t drop_over;     /* 因 v > v_max_kmh 被丢弃的调用次数（挡真实高速=设错了） */
    uint32_t drop_band;     /* 因 k 落在合理性带外被丢弃的样本数（挡假续航） */
    uint8_t  capped;        /* 最近一次 range_est_km() 是否被静态 cap 夹住 */
} range_est_diag_t;
void range_est_get_diag(range_est_diag_t *out);

/* ---------- 纯函数（离线黄金向量 / 单测用，不碰全局） ---------- */

/** 续航率 = v / 放电功率 [km/Wh]；非放电（或 v<=0）返回 -1 */
float range_est_core_rate(float speed_kmh, float power_w);

/** 工况分类（纯函数，按功率判负载） */
range_cond_t range_est_classify(float speed_kmh, float power_w,
                                bool ctrl_online, bool bms_online,
                                const range_est_cfg_t *cfg);

/** 工况英文名（日志用） */
const char *range_est_cond_name(range_cond_t c);

/** 自检（黄金向量）：全部通过返回 true。启动时调用一次并打日志。 */
bool range_est_selftest(void);

#ifdef __cplusplus
}
#endif
