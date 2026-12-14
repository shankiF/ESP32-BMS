#ifndef TEMP_HEALTH_H
#define TEMP_HEALTH_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** 温度通道健康度：判断"这一路温度到底有没有传感器"
 *
 *  起因（2026-10-10 现场）：美蒂斯/APT 的**电机温度通道一定在**，但绝大多数电机没装温度
 *  传感器，控制器每帧都回同一个值。协议里温度是 `℃ = raw − 偏置`（美蒂斯 50 / APT 55），
 *  所以"电机温度一直是 0.0℃"其实等价于"raw 恒等于偏置"—— 一个真传感器几乎不可能长期
 *  落在正好 0.0℃ 的离散值上。
 *
 *  两条判据（任一成立即判该通道无传感器）：
 *   ① 正好 0.0℃（显示精度下就是 0.0）**且**同一时刻另一路有效温度 ≥ TH_ZERO_REF_C。
 *      交叉证据：电池/控制器都已经 20~30℃，电机不可能正好 0.0℃。
 *      ★ 极寒不误判：电池也接近 0℃ 时第二条不成立 → 仍按有传感器显示。
 *   ② 骑行中（转速>0 或 |电流|>2A）连续 TH_FLAT_MS 纹丝不动（自身变化 < TH_MOVE_C），
 *      而另一路参考温度**一直在动**（真动过 ≥1 次，且它自己的纹丝不动时长 ≤ TH_FLAT_MS/4）
 *      —— 这条证明"不是环境本来就稳"，并覆盖"卡在某个非 0 死值"的控制器。
 *      ★ 没有活参考就不下结论：恒温环境下三路都不动 → 谁也不判。
 *      ★ 断连超过 60 秒的采样空洞不计入纹丝不动时长（否则"关机二十分钟"会变成证据）。
 *  两条都是**实时评估**（值一动就自动恢复），不加锁存，所以不会出现"判过一次就永久不显示"。
 *
 *  用法：每次界面刷新喂一次 temp_health_feed()；显示层与网页诊断读 temp_health_get()。
 */

#define TH_CH_BATT   0      /* 保护板 MOS/电池温度（BMS 侧唯一进轮播的那一路） */
#define TH_CH_CTRL   1      /* 控制器温度 */
#define TH_CH_MOTOR  2      /* 电机温度 */
#define TH_CH_NUM    3

#define TH_MOVE_C        0.2f       /* 超过这个差值算"这一路动过" */
#define TH_FLAT_MS   600000u        /* 判据②：骑行中纹丝不动多久（10 分钟） */
#define TH_ZERO_REF_C      5.0f     /* 判据①：另一路有效温度的下限 */
#define TH_ZERO_C          0.05f    /* "正好 0.0℃"：%.1f 显示精度下的半格 */

/* 判据命中的原因位掩码（网页诊断取证用） */
#define TH_WHY_ZERO  0x01           /* raw 恒等于偏置（显示正好 0.0℃） */
#define TH_WHY_FLAT  0x02           /* 骑行中纹丝不动 */

typedef struct {
    uint32_t now_ms;                /* 单调时钟（esp_timer），只在差值上用，不怕回绕 */
    float    t[TH_CH_NUM];          /* ℃；非工作区间 / NaN = 无数据 */
    bool     online[TH_CH_NUM];     /* 该通道的数据源此刻在不在（断连不参与判定） */
    bool     riding;                /* 转速>0 或 |I|>2A：电机该发热了 */
} th_sample_t;

typedef struct {
    bool     sensorless[TH_CH_NUM];
    uint8_t  why[TH_CH_NUM];        /* TH_WHY_* 位掩码，0 = 正常 */
    uint32_t flat_ms[TH_CH_NUM];    /* 该通道已连续"骑行中纹丝不动"多久 */
    uint32_t ref_flat_ms;           /* 取证：最"活"的那一路多久没动（无活参考=0xFFFFFFFF） */
} th_status_t;

void temp_health_reset(void);
void temp_health_feed(const th_sample_t *s);
void temp_health_get(th_status_t *out);

/** 取证：最"活"的参考通道多久没动（秒级判据②的证据强度） */
uint32_t temp_health_ref_flat_ms(void);

/** 便捷查询：这一路是否判定为"没接传感器"；ch 越界时返回 false（不拦显示） */
bool temp_health_sensorless(int ch);

/** 黄金向量自检（PC 上由 tools/run_host_selftest.py 跑；返回失败项数） */
int temp_health_selftest(void);

#ifdef __cplusplus
}
#endif
#endif /* TEMP_HEALTH_H */
