/* temp_health.c — 温度通道"有没有接传感器"的判定，见 temp_health.h 的说明
 *
 * 纯逻辑：不碰 FreeRTOS/NimBLE，所以 tools/run_host_selftest.py 能把这份真 C 编到 PC 上
 * 跑黄金向量（现场问题最烦的就是"只能刷机验证"）。日志走 esp_log.h（主机侧有替身）。 */
#include <math.h>
#include <string.h>

#include "esp_log.h"
#include "temp_health.h"

static const char *TAG = "temp_health";

/* 断连 / 暂停造成的采样空洞：超过这个间隔就不计入"纹丝不动"时长，
 * 否则"关掉屏幕二十分钟"会被当成"电机温度二十分钟没变"。 */
#define TH_GAP_MAX_MS     60000u
/* 判据②：参考通道要"活着"—— 至少真动过一次，且动得比被检通道明显勤（1/4 窗口内） */
#define TH_REF_ALIVE_MS   (TH_FLAT_MS / 4u)

typedef struct {
    bool     seeded;
    float    anchor;        /* 最近一次"动过"时的值 */
    uint8_t  moves;         /* 自开机以来真动过几次（0 = 只有一个样本，不能当参考） */
    uint32_t last_ms;
    uint32_t riding_ms;     /* 自上次动以来、处于骑行状态的累计时长 */
    bool     sensorless;
    uint8_t  why;
} th_ch_t;

static th_ch_t s_ch[TH_CH_NUM];

/* 工作区间：BMS 无数据是 -1000 哨兵，控制器 raw=0 减偏置后是 -50/-55，NaN 也在这里挡掉 */
static bool th_usable(float t)
{
    return t > -40.0f && t < 150.0f;
}

void temp_health_reset(void)
{
    memset(s_ch, 0, sizeof(s_ch));
}

void temp_health_feed(const th_sample_t *s)
{
    if (!s) return;

    for (int i = 0; i < TH_CH_NUM; i++) {
        th_ch_t *c = &s_ch[i];
        const float t = s->t[i];

        if (!s->online[i] || !th_usable(t)) {
            /* 断连或坏值：状态原样留着，但 last_ms 不更新 → 回来时那段空洞会被
               TH_GAP_MAX_MS 丢掉，不会把离线时间算成"纹丝不动"。 */
            continue;
        }

        if (!c->seeded) {
            c->seeded  = true;
            c->anchor  = t;
            c->last_ms = s->now_ms;
            continue;
        }

        uint32_t dt = s->now_ms - c->last_ms;      /* uint32 回绕下差值仍然正确 */
        if (dt > TH_GAP_MAX_MS) dt = 0;            /* 采样空洞：这段时间不算 */
        c->last_ms = s->now_ms;

        if (fabsf(t - c->anchor) >= TH_MOVE_C) {   /* 动过 → 窗口重新起算 */
            c->anchor = t;
            c->riding_ms = 0;
            if (c->moves < 250) c->moves++;
        } else if (s->riding) {
            c->riding_ms += dt;
        }
    }

    for (int i = 0; i < TH_CH_NUM; i++) {
        const th_ch_t *self = &s_ch[i];
        bool has_ref = false;                       /* 存在"活着"的参考通道 */
        bool other_warm = false;                    /* 判据①的交叉证据 */

        for (int j = 0; j < TH_CH_NUM; j++) {
            if (j == i) continue;
            if (!s->online[j] || !th_usable(s->t[j])) continue;
            if (s->t[j] >= TH_ZERO_REF_C) other_warm = true;
            if (s_ch[j].moves >= 1 && s_ch[j].riding_ms <= TH_REF_ALIVE_MS) has_ref = true;
        }

        uint8_t why = 0;
        /* ① 正好 0.0℃（raw 恒等于偏置）而别的通道已经 ≥5℃ */
        if (s->online[i] && th_usable(s->t[i]) &&
            fabsf(s->t[i]) < TH_ZERO_C && other_warm)
            why |= TH_WHY_ZERO;
        /* ② 骑行中长时间纹丝不动，而参考通道一直在动 */
        if (self->seeded && has_ref && self->riding_ms >= TH_FLAT_MS)
            why |= TH_WHY_FLAT;

        s_ch[i].why = why;
        s_ch[i].sensorless = (why != 0);
    }
}

/* 取证值：最"活"的那一路参考通道多久没动（没有活参考时给 0xFFFFFFFF） */
uint32_t temp_health_ref_flat_ms(void)
{
    uint32_t best = 0xFFFFFFFFu;
    for (int i = 0; i < TH_CH_NUM; i++) {
        if (!s_ch[i].seeded || s_ch[i].moves < 1) continue;
        if (s_ch[i].riding_ms < best) best = s_ch[i].riding_ms;
    }
    return best;
}

void temp_health_get(th_status_t *out)
{
    if (!out) return;
    memset(out, 0, sizeof(*out));
    for (int i = 0; i < TH_CH_NUM; i++) {
        out->sensorless[i] = s_ch[i].sensorless;
        out->why[i]        = s_ch[i].why;
        out->flat_ms[i]    = s_ch[i].riding_ms;
    }
    out->ref_flat_ms = temp_health_ref_flat_ms();
}

bool temp_health_sensorless(int ch)
{
    if (ch < 0 || ch >= TH_CH_NUM) return false;   /* 没监控的通道（MOS/均衡）不拦显示 */
    return s_ch[ch].sensorless;
}

/* ---------------- 黄金向量 ---------------- */

static void put(th_sample_t *s, int ch, float t)
{
    s->t[ch] = t;
    s->online[ch] = true;
}

static int g_fail;

static void expect(const char *name, int ch, bool want, uint8_t why_mask)
{
    th_status_t st;
    temp_health_get(&st);
    const bool ok = (st.sensorless[ch] == want) &&
                    (want ? ((st.why[ch] & why_mask) != 0) : (st.why[ch] == 0));
    if (!ok) {
        g_fail++;
        ESP_LOGE(TAG, "FAIL %s（sensorless=%d why=0x%02x flat=%us）",
                 name, (int)st.sensorless[ch], st.why[ch], (unsigned)st.flat_ms[ch]);
    }
}

int temp_health_selftest(void)
{
    th_sample_t s;
    g_fail = 0;

    /* ---- 判据① ---- */
    temp_health_reset();
    memset(&s, 0, sizeof(s));
    s.now_ms = 1000;
    put(&s, TH_CH_BATT, 30.1f);
    put(&s, TH_CH_CTRL, 28.0f);
    put(&s, TH_CH_MOTOR, 0.0f);
    temp_health_feed(&s);
    expect("电机恒 0.0℃ 而电池 30℃ → 判无传感器（raw 恒 50）", TH_CH_MOTOR, true, TH_WHY_ZERO);
    expect("电池自己有读数 → 不误判", TH_CH_BATT, false, 0);

    temp_health_reset();                       /* 极寒：另一路没到 5℃ → 0 度可能是真的 */
    memset(&s, 0, sizeof(s));
    s.now_ms = 1000;
    put(&s, TH_CH_BATT, 2.0f);
    put(&s, TH_CH_CTRL, 1.5f);
    put(&s, TH_CH_MOTOR, 0.0f);
    temp_health_feed(&s);
    expect("★ 极寒不误判：另一路没到 5℃ 时 0.0℃ 照样显示", TH_CH_MOTOR, false, 0);

    temp_health_reset();                       /* 判据①对三路通用 */
    memset(&s, 0, sizeof(s));
    s.now_ms = 1000;
    put(&s, TH_CH_BATT, 0.0f);
    put(&s, TH_CH_CTRL, 20.0f);
    put(&s, TH_CH_MOTOR, 21.0f);
    temp_health_feed(&s);
    expect("判据①不只针对电机：电池恒 0℃ 而控制器 20℃ → 判电池", TH_CH_BATT, true, TH_WHY_ZERO);

    /* ---- 判据② ---- */
    temp_health_reset();
    for (int k = 0; k <= 11; k++) {            /* 骑 11 分钟，电池每分钟爬 0.3℃ */
        memset(&s, 0, sizeof(s));
        s.now_ms = 1000u + (uint32_t)k * 60000u;
        s.riding = true;
        put(&s, TH_CH_BATT, 30.0f + (float)k * 0.3f);
        put(&s, TH_CH_CTRL, 33.0f);
        put(&s, TH_CH_MOTOR, 25.0f);           /* 卡在非 0 的死值上 */
        temp_health_feed(&s);
    }
    expect("卡在 25.0℃ 死值：骑 11 分钟不动而电池一直在爬 → 判无传感器", TH_CH_MOTOR, true, TH_WHY_FLAT);

    memset(&s, 0, sizeof(s));                  /* 值一动 → 立刻恢复（不锁存） */
    s.now_ms = 1000u + 12u * 60000u;
    s.riding = true;
    put(&s, TH_CH_BATT, 33.5f);
    put(&s, TH_CH_CTRL, 33.0f);
    put(&s, TH_CH_MOTOR, 41.0f);
    temp_health_feed(&s);
    expect("★ 值一动就自动恢复，判定结果不锁存", TH_CH_MOTOR, false, 0);

    temp_health_reset();                       /* 窗口不够长 */
    for (int k = 0; k <= 3; k++) {
        memset(&s, 0, sizeof(s));
        s.now_ms = 1000u + (uint32_t)k * 60000u;
        s.riding = true;
        put(&s, TH_CH_BATT, 30.0f + (float)k * 0.5f);
        put(&s, TH_CH_CTRL, 32.0f);
        put(&s, TH_CH_MOTOR, 25.0f);
        temp_health_feed(&s);
    }
    expect("骑行不满 10 分钟不下结论", TH_CH_MOTOR, false, 0);

    temp_health_reset();                       /* 停车：不累计 */
    for (int k = 0; k <= 60; k++) {
        memset(&s, 0, sizeof(s));
        s.now_ms = 1000u + (uint32_t)k * 60000u;
        put(&s, TH_CH_BATT, 30.0f);
        put(&s, TH_CH_CTRL, 32.0f);
        put(&s, TH_CH_MOTOR, 25.0f);
        temp_health_feed(&s);
    }
    expect("★ 停车 1 小时不动也不算：只有骑行状态才累计时长", TH_CH_MOTOR, false, 0);

    temp_health_reset();                       /* 恒温环境：谁都不动 */
    for (int k = 0; k <= 20; k++) {
        memset(&s, 0, sizeof(s));
        s.now_ms = 1000u + (uint32_t)k * 60000u;
        s.riding = true;
        put(&s, TH_CH_BATT, 30.0f);
        put(&s, TH_CH_CTRL, 32.0f);
        put(&s, TH_CH_MOTOR, 25.0f);
        temp_health_feed(&s);
    }
    expect("★ 没有活参考就不下结论（真·恒温环境不误判）", TH_CH_MOTOR, false, 0);

    temp_health_reset();                       /* 采样空洞：离线那 20 分钟不算 */
    for (int k = 0; k <= 4; k++) {
        memset(&s, 0, sizeof(s));
        s.now_ms = 1000u + (uint32_t)k * 60000u;
        s.riding = true;
        put(&s, TH_CH_BATT, 30.0f + (float)k * 0.5f);
        put(&s, TH_CH_CTRL, 32.0f);
        put(&s, TH_CH_MOTOR, 25.0f);
        temp_health_feed(&s);
    }
    for (int k = 5; k <= 25; k++) {            /* 电机通道断 21 分钟 */
        memset(&s, 0, sizeof(s));
        s.now_ms = 1000u + (uint32_t)k * 60000u;
        s.riding = true;
        s.t[TH_CH_MOTOR] = -1000.0f;           /* online=false + 哨兵值 */
        s.online[TH_CH_MOTOR] = false;
        put(&s, TH_CH_BATT, 32.5f + (float)(k - 20) * 0.1f);
        put(&s, TH_CH_CTRL, 32.0f);
        temp_health_feed(&s);
    }
    for (int k = 26; k <= 30; k++) {           /* 回来 5 分钟：累计 10 分钟以内 */
        memset(&s, 0, sizeof(s));
        s.now_ms = 1000u + (uint32_t)k * 60000u;
        s.riding = true;
        put(&s, TH_CH_BATT, 34.0f);
        put(&s, TH_CH_CTRL, 32.0f);
        put(&s, TH_CH_MOTOR, 25.0f);
        temp_health_feed(&s);
    }
    {
        th_status_t st;
        temp_health_get(&st);
        if (st.flat_ms[TH_CH_MOTOR] > 660000u) {
            g_fail++;
            ESP_LOGE(TAG, "FAIL 采样空洞被算进纹丝不动时长（flat=%us）",
                     (unsigned)st.flat_ms[TH_CH_MOTOR]);
        }
    }
    expect("★ 断连 21 分钟不计入纹丝不动（4+5=9 分钟 < 10）", TH_CH_MOTOR, false, 0);

    temp_health_reset();                       /* 坏值 */
    memset(&s, 0, sizeof(s));
    s.now_ms = 1000;
    s.t[TH_CH_BATT] = NAN; s.online[TH_CH_BATT] = true;
    s.t[TH_CH_CTRL] = -1000.0f; s.online[TH_CH_CTRL] = true;
    s.t[TH_CH_MOTOR] = 0.0f; s.online[TH_CH_MOTOR] = false;
    temp_health_feed(&s);
    expect("NaN / 哨兵 / 离线：不判也不崩", TH_CH_MOTOR, false, 0);

    temp_health_reset();
    return g_fail;
}
