#include "range_est.h"

#include <math.h>
#include <string.h>
#include "esp_log.h"

static const char *TAG = "range_est";

/* 默认参数（见 analysis/估算里程算法方案.md；2026-10-09 订正为能量基准） */
static const range_est_cfg_t k_default = {
    .v_min_kmh       = 5.0f,
    .p_min_w         = 50.0f,      /* 待机底流+灯光+仪表的功率量级远小于 50W，用它挡"没在开" */
    .v_max_kmh       = 120.0f,
    .tau_s           = 8.0f,
    .k_min_km_per_wh = 0.005f,     /* = 200 Wh/km，重载电摩/爬坡也够用 */
    .k_max_km_per_wh = 0.2f,       /* = 5 Wh/km，比这更省就不可能是两轮车 */
    .warm_n          = 5,
    .r_max_km        = 999.0f,
};

static range_est_cfg_t s_cfg;
static float           s_kf;         /* 续航率 km/Wh */
static float           s_warm_sum;   /* 首值：几个连续样本的累加 */
static int             s_warm_n;
static bool            s_valid;
static range_cond_t    s_cond;
static float           s_acc_s;      /* 距上次"真正吃进一个样本"的累计秒数（EMA 用） */
static float           s_hold_s;     /* 工况变化日志的最小间隔已累计（秒） */
static range_cond_t    s_logged_cond;/* 上一条已经打进日志的工况（变化没来得及打时不丢） */
static uint32_t        s_drop_over;  /* v > v_max 被丢弃的次数 */
static uint32_t        s_drop_band;  /* k 出合理性带被丢弃的样本数 */
static bool            s_capped;     /* 最近一次输出是否被静态 cap 夹住 */

const char *range_est_cond_name(range_cond_t c)
{
    switch (c) {
    case RANGE_COND_INVALID:   return "invalid";
    case RANGE_COND_STOPPED:   return "stopped";
    case RANGE_COND_CHARGING:  return "charging";
    case RANGE_COND_REGEN:     return "regen";
    case RANGE_COND_DRIVING:   return "driving";
    case RANGE_COND_COASTING:  return "coasting";
    default:                   return "overrange";
    }
}

/* ------------------------------------------------------------------ */
/* 纯函数                                                              */
/* ------------------------------------------------------------------ */

float range_est_core_rate(float speed_kmh, float p_disch_w)
{
    if (p_disch_w <= 0.0f) return -1.0f;      /* 非放电：km/Wh 无意义 */
    if (speed_kmh <= 0.0f) return -1.0f;
    return speed_kmh / p_disch_w;             /* [km/Wh] */
}

range_cond_t range_est_classify(float speed_kmh, float power_w,
                                bool ctrl_online, bool bms_online,
                                const range_est_cfg_t *cfg)
{
    if (!cfg) cfg = &k_default;

    if (!ctrl_online || !bms_online) return RANGE_COND_INVALID;
    if (speed_kmh > cfg->v_max_kmh)  return RANGE_COND_OVERRANGE;

    if (speed_kmh < cfg->v_min_kmh) {
        /* 车没动：反充 = 插枪充电；其余（含微小功率）都算静止 */
        if (power_w >= cfg->p_min_w) return RANGE_COND_CHARGING;
        return RANGE_COND_STOPPED;
    }

    /* 车在动 */
    if (power_w >= cfg->p_min_w)   return RANGE_COND_REGEN;    /* ★ 动能回收（刹车反充） */
    if (power_w <= -cfg->p_min_w)  return RANGE_COND_DRIVING;  /* 唯一学习工况 */
    return RANGE_COND_COASTING;                                /* 滑行：|P| 低于门限 */
}

/* ------------------------------------------------------------------ */
/* 状态机                                                              */
/* ------------------------------------------------------------------ */

void range_est_init(void)
{
    s_cfg = k_default;
    s_kf = 0.0f;
    s_warm_sum = 0.0f;
    s_warm_n = 0;
    s_valid = false;
    s_cond = RANGE_COND_INVALID;
    s_acc_s = 0.0f;
    s_hold_s = 0.0f;
    s_logged_cond = RANGE_COND_INVALID;
    s_drop_over = 0;
    s_drop_band = 0;
    s_capped = false;
}

void range_est_reset(void)
{
    /* 谁把学到的 k 清掉了要能看见（UI 在"设备配置变了"时调它） */
    if (s_valid || s_warm_n) {
        ESP_LOGI(TAG, "reset: drop learned k=%.4f km/Wh (warm %d)", (double)s_kf, s_warm_n);
    }
    s_kf = 0.0f;
    s_warm_sum = 0.0f;
    s_warm_n = 0;
    s_valid = false;
    s_cond = RANGE_COND_INVALID;
    s_acc_s = 0.0f;
}

void range_est_set_cfg(const range_est_cfg_t *cfg)
{
    s_cfg = cfg ? *cfg : k_default;
    /* 参数变更后旧 k 仍可用（它是物理量），不清零 */
    if (s_cfg.v_min_kmh < 0.0f) s_cfg.v_min_kmh = k_default.v_min_kmh;
    if (s_cfg.p_min_w    < 0.0f) s_cfg.p_min_w  = k_default.p_min_w;
    if (s_cfg.v_max_kmh <= s_cfg.v_min_kmh) s_cfg.v_max_kmh = k_default.v_max_kmh;
    if (s_cfg.tau_s <= 0.0f) s_cfg.tau_s = k_default.tau_s;
    if (s_cfg.k_min_km_per_wh <= 0.0f) s_cfg.k_min_km_per_wh = k_default.k_min_km_per_wh;
    if (s_cfg.k_max_km_per_wh <= s_cfg.k_min_km_per_wh)
        s_cfg.k_max_km_per_wh = k_default.k_max_km_per_wh;
    if (s_cfg.warm_n < 1) s_cfg.warm_n = k_default.warm_n;
    if (s_cfg.r_max_km <= 1.0f) s_cfg.r_max_km = k_default.r_max_km;
}

void range_est_cfg_defaults(range_est_cfg_t *out)
{
    if (out) *out = k_default;
}

range_cond_t range_est_update(const range_est_in_t *in, float dt_s)
{
    if (!in) return s_cond;

    float dt = dt_s;
    if (!(dt > 0.0f)) dt = 0.001f;    /* dt 异常：按瞬时处理 */
    if (dt > 5.0f)    dt = 5.0f;      /* 长时间没喂：不让 α 饱和到 1 */
    s_acc_s += dt;                    /* ★ 时间一律累加，只在真正吃进样本时清零 */

    range_cond_t cond = range_est_classify(in->speed_kmh, in->power_w,
                                          in->ctrl_online, in->bms_online, &s_cfg);

    if (cond == RANGE_COND_OVERRANGE && in->fresh) s_drop_over++;

    if (cond == RANGE_COND_INVALID) {
        /* ★ 约束 5：链路断过 → 学到的 k 失去依据（可能换了电池/控制器，或开机后重连），
           清掉让重连后重学。离线期间 range_est_km 本来就返回 -1，这里保证重连后
           不会接着显示几十分钟前那个 k（就是约束 2 抱怨的那件事的根）。 */
        if (s_valid || s_warm_n) {
            ESP_LOGI(TAG, "link down → drop learned k=%.4f km/Wh", (double)s_kf);
            s_kf = 0.0f;
            s_warm_sum = 0.0f;
            s_warm_n = 0;
            s_valid = false;
        }
        s_acc_s = 0.0f;
    } else if (cond == RANGE_COND_DRIVING && in->fresh) {
        float k = range_est_core_rate(in->speed_kmh, -in->power_w);
        /* 合理性带外的样本直接丢：低速轻载（含待机底流）算出的 k 会离谱地大，
           放进来等于"一次 400km"那种现场看到的假续航 */
        if (k >= s_cfg.k_min_km_per_wh && k <= s_cfg.k_max_km_per_wh) {
            float span = s_acc_s;      /* 本样本与上一个被消费样本之间的真实时长 */
            s_acc_s = 0.0f;            /* 这个样本已被消费，重新开始计时 */
            if (!s_valid) {
                s_warm_sum += k;
                /* 连续 N 个**新帧**样本取均值才生效，不再"一帧定终身" */
                if (++s_warm_n >= s_cfg.warm_n) {
                    s_kf = s_warm_sum / (float)s_warm_n;
                    s_valid = true;
                    ESP_LOGI(TAG, "learned k=%.4f km/Wh (%.1f Wh/km) from %d samples",
                             (double)s_kf, (s_kf > 0.0f ? 1.0f / s_kf : 0.0f), s_warm_n);
                }
            } else {
                float a = 1.0f - expf(-span / s_cfg.tau_s);
                if (a < 0.0f) a = 0.0f;
                if (a > 1.0f) a = 1.0f;
                s_kf = a * k + (1.0f - a) * s_kf;
            }
        } else if (k > 0.0f) {
            s_drop_band++;
            s_warm_sum = 0.0f;
            s_warm_n = 0;             /* 坏样本打断"连续"，重新攒首值 */
        }
    } else if (cond != RANGE_COND_DRIVING) {
        /* 停车/滑行/回收都打断连续性（但不清掉已经学到的 k）。
           DRIVING 但 !fresh 时**不**打断 —— 那只是同一帧被渲染循环重喂。 */
        s_warm_sum = 0.0f;
        s_warm_n = 0;
    }
    /* ★ 冻结语义：除 DRIVING 之外一律不动 k_f —— 这是"排除静止/怠速/回收干扰"的落点。
       而 R 每轮都用**实时** remain_ah 与 volt 重算（见 range_est_km），
       所以回收/充电把电量补回来时里程会自然回升，不需要额外建模。 */

    /* 工况变化要能看见（现场"续航看着不对"时第一个要问的就是它当时在哪个工况）。
       ★ 节流期间不丢事件：s_logged_cond 保持旧值，等间隔到了再补打，
         旧写法把 cond 无条件写回 s_cond → 被节流掉的那次变化永远消失。 */
    s_hold_s += dt;
    if (cond != s_logged_cond && s_hold_s >= 2.0f) {
        s_hold_s = 0.0f;
        ESP_LOGI(TAG, "cond %s -> %s (v=%.1f P=%+.0fW k=%.4f%s)",
                 range_est_cond_name(s_logged_cond), range_est_cond_name(cond),
                 (double)in->speed_kmh, (double)in->power_w, (double)s_kf,
                 s_valid ? "" : " learning");
        s_logged_cond = cond;
    }

    s_cond = cond;
    return cond;
}

bool  range_est_valid(void) { return s_valid; }
float range_est_rate(void)  { return s_valid ? s_kf : 0.0f; }
range_cond_t range_est_cond(void) { return s_cond; }

void range_est_get_diag(range_est_diag_t *out)
{
    if (!out) return;
    out->warm_left  = (s_valid || s_warm_n >= s_cfg.warm_n) ? 0 : (int)(s_cfg.warm_n - s_warm_n);
    out->drop_over  = s_drop_over;
    out->drop_band  = s_drop_band;
    out->capped     = s_capped ? 1 : 0;
}

float range_est_km(const range_est_in_t *in, float cap_km)
{
    s_capped = false;
    if (!in || !s_valid) return -1.0f;                 /* 还没学到 → 交调用方兜底 */
    /* ★ 控制器断开就退回静态：k 是"上次骑行风格"的产物，车都连上了还在用它毫无意义
       （网页里「控制器断开自动改用里程系数」那条承诺在这里兑现） */
    if (!in->ctrl_online || !in->bms_online) return -1.0f;
    /* ★ 容量或总压未知也不能出动态值。老款 JK04 没有剩余容量偏移（恒 0），
       旧实现用 r_min 把它夹成 "1KM" —— 那是假数据，不是"快没电"。 */
    if (in->remain_ah <= 0.01f || in->volt <= 1.0f) return -1.0f;

    float r = s_kf * in->remain_ah * in->volt;         /* km/Wh × Wh = km */
    /* ★ 硬上限：绝不允许超过用户预设的系数续航（remain_Ah × range_mul）。
       轻载样本会把 k 学得过小（Wh/km 过低），算出"比满电还多"的里程。
       cap<=0 只可能是 remain 或 range_mul 为 0，那种情况上面已经返回 -1，
       所以这里就是"静态参照有效"的分支。 */
    if (cap_km > 0.0f && r > cap_km) { r = cap_km; s_capped = true; }
    if (r > s_cfg.r_max_km) r = s_cfg.r_max_km;
    if (r < 0.0f) r = 0.0f;
    return r;
}

/* ------------------------------------------------------------------ */
/* 自检（黄金向量）                                                     */
/* ------------------------------------------------------------------ */

static bool near(float a, float b, float eps) { return fabsf(a - b) <= eps; }

bool range_est_selftest(void)
{
    const range_est_cfg_t *d = &k_default;

    /* 输入构造器：v / 功率（+充 −放）/ 总压 / 剩余容量。默认 fresh=1（新到的一帧） */
    #define IN(v, p, vol, ah) ((range_est_in_t){ .speed_kmh = (v), .current_a = 0.0f, \
        .power_w = (p), .volt = (vol), .remain_ah = (ah), .ctrl_online = true, \
        .bms_online = true, .fresh = true })
    #define INOFF(v, p, vol, ah) ((range_est_in_t){ .speed_kmh = (v), .current_a = 0.0f, \
        .power_w = (p), .volt = (vol), .remain_ah = (ah), .ctrl_online = false, \
        .bms_online = true, .fresh = true })
    /* 同一帧被渲染循环重喂（fresh=0） */
    #define INSTALE(v, p, vol, ah) ((range_est_in_t){ .speed_kmh = (v), .current_a = 0.0f, \
        .power_w = (p), .volt = (vol), .remain_ah = (ah), .ctrl_online = true, \
        .bms_online = true, .fresh = false })

    /* 1) 工况分类（功率门限） */
    if (range_est_classify(30.0f, -500.0f, true, true, d) != RANGE_COND_DRIVING)   return false;
    if (range_est_classify(25.0f,  300.0f, true, true, d) != RANGE_COND_REGEN)     return false;
    if (range_est_classify(30.0f,   -20.0f, true, true, d) != RANGE_COND_COASTING) return false;
    if (range_est_classify( 0.0f,    -5.0f, true, true, d) != RANGE_COND_STOPPED)  return false;
    if (range_est_classify( 0.0f,   300.0f, true, true, d) != RANGE_COND_CHARGING) return false;
    if (range_est_classify(30.0f,  -500.0f, false, true, d) != RANGE_COND_INVALID) return false;
    if (range_est_classify(30.0f,  -500.0f, true, false, d) != RANGE_COND_INVALID) return false;
    if (range_est_classify(200.0f, -500.0f, true, true, d) != RANGE_COND_OVERRANGE) return false;

    /* 2) 续航率纯函数：30km/h、放电 600W → 0.05 km/Wh（= 20 Wh/km） */
    if (!near(range_est_core_rate(30.0f, 600.0f), 0.05f, 1e-6f)) return false;
    if (range_est_core_rate(30.0f, -600.0f) > 0.0f) return false;  /* 充电方向无意义 */
    if (range_est_core_rate(0.0f, 600.0f) > 0.0f) return false;

    range_est_init();

    /* 3) 首值要连续 warm_n 个样本，不再一帧定终身 */
    for (int i = 0; i < d->warm_n - 1; i++)
        range_est_update(&IN(30.0f, -600.0f, 48.0f, 20.0f), 0.1f);
    if (range_est_valid()) return false;
    range_est_update(&IN(30.0f, -600.0f, 48.0f, 20.0f), 0.1f);
    if (!range_est_valid()) return false;
    if (!near(range_est_rate(), 0.05f, 1e-4f)) return false;

    /* 3b) ★ 重复帧不计数：渲染循环 10Hz 重喂同一帧（fresh=0）绝不能攒下样本。
           旧实现按调用次数攒 warm_n → 0.5s 就"学到"k，等于"一帧定终身"换个形式留下。 */
    range_est_init();
    for (int i = 0; i < 30; i++)
        range_est_update(&INSTALE(30.0f, -600.0f, 48.0f, 20.0f), 0.1f);
    if (range_est_valid()) return false;
    {
        range_est_diag_t dg;
        range_est_get_diag(&dg);
        if (dg.warm_left != d->warm_n) return false;    /* 一个样本都没攒下 */
    }
    /* 重学到 k=0.05，供下面几段使用 */
    for (int i = 0; i < d->warm_n; i++)
        range_est_update(&IN(30.0f, -600.0f, 48.0f, 20.0f), 0.1f);
    if (!near(range_est_rate(), 0.05f, 1e-4f)) return false;

    /* 4) 能量基准：R = 0.05 × 20Ah × 48V = 48km（cap 给 60 不触发） */
    range_est_in_t drv = IN(30.0f, -600.0f, 48.0f, 20.0f);
    float r0 = range_est_km(&drv, 60.0f);
    if (!near(r0, 48.0f, 0.2f)) return false;

    /* 5) ★ 硬上限：动态值不许超过静态系数续航（30km/h@200W → k=0.15 → 想算出 144km） */
    range_est_init();
    for (int i = 0; i < d->warm_n; i++)
        range_est_update(&IN(30.0f, -200.0f, 48.0f, 20.0f), 0.1f);
    if (!range_est_valid()) return false;
    range_est_in_t light = IN(30.0f, -200.0f, 48.0f, 20.0f);
    if (!near(range_est_km(&light, 60.0f), 60.0f, 0.01f)) return false;   /* 被 cap 夹住 */
    {
        /* ★ "被压住"必须可见：现场看到动态值一直等于静态值时，这个标志就是答案 */
        range_est_diag_t dg;
        range_est_get_diag(&dg);
        if (!dg.capped) return false;
        range_est_km(&light, 500.0f);
        range_est_get_diag(&dg);
        if (dg.capped) return false;
    }
    if (range_est_km(&light, 0.0f) < 100.0f) return false;                /* 不给 cap 时确实很大 */

    /* 6a) 功率门限挡住"没在开"：25km/h、30W = 滑行，永远学不到 k */
    range_est_init();
    for (int i = 0; i < 30; i++)
        range_est_update(&IN(25.0f, -30.0f, 48.0f, 20.0f), 0.1f);
    if (range_est_valid()) return false;
    if (range_est_cond() != RANGE_COND_COASTING) return false;

    /* 6b) 合理性带外的样本不学：50km/h、放电 200W → k=0.25 km/Wh（4Wh/km，两轮车不可能） */
    for (int i = 0; i < 30; i++)
        range_est_update(&IN(50.0f, -200.0f, 48.0f, 20.0f), 0.1f);
    if (range_est_cond() != RANGE_COND_DRIVING) return false;
    if (range_est_valid()) return false;

    /* 重新学到 k=0.15，后面几段都在这个状态下检查"冻结" */
    for (int i = 0; i < d->warm_n; i++)
        range_est_update(&IN(30.0f, -200.0f, 48.0f, 20.0f), 0.1f);
    if (!range_est_valid()) return false;
    if (!near(range_est_rate(), 0.15f, 1e-4f)) return false;

    /* 7) 停车冻结：k 不变 → 同输入下 R 完全不动（现场"停着不动数字还在爬"就是这条） */
    for (int i = 0; i < 60; i++)
        range_est_update(&IN(0.0f, -5.0f, 48.0f, 20.0f), 0.1f);
    if (range_est_cond() != RANGE_COND_STOPPED) return false;
    if (!near(range_est_rate(), 0.15f, 1e-4f)) return false;
    float r_park = range_est_km(&light, 0.0f);
    for (int i = 0; i < 100; i++)
        range_est_update(&IN(0.0f, -3.0f, 48.0f, 20.0f), 0.1f);
    if (!near(range_est_km(&light, 0.0f), r_park, 1e-4f)) return false;

    /* 8) ★ 动能回收不污染 k；充回电量 → 实时 remain 上升 → R 自动回升 */
    for (int i = 0; i < 30; i++)
        range_est_update(&IN(25.0f, 800.0f, 48.0f, 20.0f), 0.1f);
    if (range_est_cond() != RANGE_COND_REGEN) return false;
    if (!near(range_est_rate(), 0.15f, 1e-4f)) return false;
    range_est_in_t charged = IN(25.0f, 800.0f, 48.0f, 20.3f);
    if (!(range_est_km(&charged, 0.0f) > range_est_km(&light, 0.0f))) return false;

    /* 9) 滑行 / 插枪充电：冻结 */
    for (int i = 0; i < 30; i++)
        range_est_update(&IN(30.0f, -20.0f, 48.0f, 20.0f), 0.1f);
    if (range_est_cond() != RANGE_COND_COASTING) return false;
    for (int i = 0; i < 30; i++)
        range_est_update(&IN(0.0f, 300.0f, 48.0f, 20.0f), 0.1f);
    if (range_est_cond() != RANGE_COND_CHARGING) return false;
    if (!near(range_est_rate(), 0.15f, 1e-4f)) return false;

    /* 10) ★ 控制器断开 → 返回 <0，让调用方回退静态（不是继续显示 stale 的动态值） */
    range_est_in_t off = INOFF(30.0f, -600.0f, 48.0f, 20.0f);
    if (!(range_est_km(&off, 60.0f) < 0.0f)) return false;

    /* 11) ★ 容量/总压未知（老款 JK04 无容量偏移，remain 恒 0）→ <0，不能变成 "1KM" */
    range_est_in_t noCap = IN(30.0f, -600.0f, 48.0f, 0.0f);
    if (!(range_est_km(&noCap, 0.0f) < 0.0f)) return false;
    range_est_in_t noVolt = IN(30.0f, -600.0f, 0.0f, 20.0f);
    if (!(range_est_km(&noVolt, 0.0f) < 0.0f)) return false;

    /* 12) 夹取上限 */
    range_est_in_t huge = IN(30.0f, -200.0f, 400.0f, 500.0f);
    if (range_est_km(&huge, 0.0f) != d->r_max_km) return false;

    /* 13) ★ 断链即清 k（约束 5）：重连后不许接着用几十分钟前那个 k */
    range_est_init();
    for (int i = 0; i < d->warm_n; i++)
        range_est_update(&IN(30.0f, -600.0f, 48.0f, 20.0f), 0.1f);
    if (!range_est_valid()) return false;
    range_est_update(&INOFF(30.0f, -600.0f, 48.0f, 20.0f), 0.1f);   /* 控制器掉线一帧 */
    if (range_est_valid()) return false;                            /* 学到的东西必须作废 */
    if (range_est_km(&drv, 60.0f) >= 0.0f) return false;
    for (int i = 0; i < d->warm_n; i++)                             /* 重连后重新攒样本 */
        range_est_update(&IN(30.0f, -600.0f, 48.0f, 20.0f), 0.1f);
    if (!near(range_est_rate(), 0.05f, 1e-4f)) return false;

    /* 14) ★ 取证计数：被丢弃的样本要留痕，不能静默丢（"续航一直学不出来"得能查） */
    range_est_init();
    for (int i = 0; i < 7; i++)
        range_est_update(&IN(200.0f, -600.0f, 48.0f, 20.0f), 0.1f);   /* v > v_max */
    for (int i = 0; i < 4; i++)
        range_est_update(&IN(50.0f, -200.0f, 48.0f, 20.0f), 0.1f);    /* k=0.25 出合理性带 */
    {
        range_est_diag_t dg;
        range_est_get_diag(&dg);
        if (dg.drop_over != 7) return false;
        if (dg.drop_band != 4) return false;
        if (range_est_valid()) return false;
    }

    range_est_init();     /* 自检不留状态 */
    return true;
}
