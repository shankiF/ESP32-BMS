#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
test_range_est.py — 估算里程算法（range_est）的离线行为校验

⚠ 本机没有可用于主机编译的 C 编译器，所以这里用 Python **镜像**同一套算法，
  验证"公式 / 工况表 / 冻结语义 / 上限夹取 / 回退条件"是否符合
  analysis/估算里程算法方案.md。C 侧另有同款黄金向量的 range_est_selftest()，开机打日志。
  ★ 改了 C 的算法必须同步改这里，否则两边各说各话（镜像法的唯一代价）。
    第 8 节专门抓"两边漂移"：它直接读 C / 头文件 / UI / 网页源码做断言。

2026-10-09 订正（现场反馈"停车一会儿，动态续航超过了满电的系数续航"）：
  1. 基准从 **km/Ah（v/I）** 换成 **km/Wh（v/P_disch）**：v/I 隐含"电压恒定"，
     学习期在高压、放电末期在低压，用 km/Ah 外推末段系统性偏乐观。
  2. 负载门限从 |I|≥0.5A 换成 **|P|≥50W**：0.5A 挡不住控制器待机底流 + 灯光 + 仪表，
     低速轻载会算出离谱的续航率（就是"一次算出 400km"那种）。
  3. 动态值有**硬上限 cap = remain_Ah × range_mul**（用户预设的系数续航），绝不超过。
  4. **控制器断开 → 无动态值**（回退静态），不再拿几十分钟前学到的 k 继续显示。
  5. **容量或总压未知 → 无动态值**（老款 JK04 没有剩余容量偏移，恒 0），
     不再被旧的下限夹成 "1KM" 那种假数据 —— 旧测试里那句"下限 1km"断言就是它同谋。
  6. 首值要**连续 warm_n 个带内样本取均值**，不再"一帧定终身"。
  7. 样本按 **fresh（是不是新到的一帧）** 计：渲染循环 10Hz 重喂同一帧不攒名额、不计数。
     否则第 6 条形同虚设（0.5s 就"学到"）。
  8. **断链即清 k**：任一来源离线过 → 学到的 k 作废，重连后重学（可能换了电池/控制器）。
  9. 被丢弃的样本要**留痕**（drop_over / drop_band），被静态 cap 压住要有 capped 标志，
     网页诊断页都能看到 —— "续航看着不对"时不用猜。

用法（GBK 终端须带编码）：
    PYTHONIOENCODING=utf-8 python tools/test_range_est.py
"""
import math
import os
import re

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

# ---- 与 components/range_est/range_est.c 的默认参数保持一致 ----
V_MIN = 5.0
P_MIN = 50.0        # W（旧版是 I_MIN=0.5A）
V_MAX = 120.0
TAU   = 8.0
K_MIN = 0.005       # km/Wh（= 200 Wh/km）
K_MAX = 0.2         # km/Wh（= 5 Wh/km）
WARM_N = 5
R_MAX = 999.0

INVALID, STOPPED, CHARGING, REGEN, DRIVING, COASTING, OVERRANGE = range(7)
CNAME = {INVALID: "无效", STOPPED: "停车", CHARGING: "插枪充电", REGEN: "动能回收",
         DRIVING: "放电行驶", COASTING: "滑行", OVERRANGE: "异常"}


def classify(v, p, ctrl_ok, bms_ok):
    """工况分类（镜像 range_est_classify；p = BMS 功率，+充 / −放）"""
    if not ctrl_ok or not bms_ok:
        return INVALID
    if v > V_MAX:
        return OVERRANGE
    if v < V_MIN:
        return CHARGING if p >= P_MIN else STOPPED
    if p >= P_MIN:
        return REGEN          # ★ 刹车动能回收：车在动但在给电池充电
    if p <= -P_MIN:
        return DRIVING        # 唯一学习工况
    return COASTING


def core_rate(v, p_disch):
    """续航率 km/Wh = 速度 / 放电功率（p_disch 取正的放电量）"""
    if p_disch <= 0 or v <= 0:
        return -1.0
    return v / p_disch


class Est:
    """镜像 range_est.c 的状态机（含取证计数）"""

    def __init__(self):
        self.kf = 0.0
        self.valid = False
        self.cond = INVALID
        self.warm_sum = 0.0
        self.warm_n = 0
        self.acc = 0.0            # 距上次"真正吃进一个样本"的累计秒数
        self.drop_over = 0        # v > V_MAX 丢弃
        self.drop_band = 0        # k 出合理性带丢弃
        self.capped = False       # 最近一次 km() 是否被静态 cap 夹住

    @property
    def warm_left(self):
        return 0 if (self.valid or self.warm_n >= WARM_N) else WARM_N - self.warm_n

    def update(self, s, dt=0.1):
        d = dt if dt > 0 else 0.001
        d = min(d, 5.0)
        self.acc += d             # ★ 时间一律累加，只在消费样本时清零
        c = classify(s["v"], s["p"], s["ctrl"], s["bms"])
        self.cond = c
        if c == OVERRANGE and s["fresh"]:
            self.drop_over += 1
        if c == INVALID:
            # ★ 约束 5：链路断过 → 学到的 k 作废，重连后重学
            if self.valid or self.warm_n:
                self.kf = 0.0
                self.warm_sum, self.warm_n = 0.0, 0
                self.valid = False
            self.acc = 0.0
        elif c == DRIVING and s["fresh"]:
            k = core_rate(s["v"], -s["p"])
            if K_MIN <= k <= K_MAX:
                span = self.acc
                self.acc = 0.0
                if not self.valid:
                    self.warm_sum += k
                    self.warm_n += 1
                    if self.warm_n >= WARM_N:
                        self.kf = self.warm_sum / self.warm_n
                        self.valid = True
                else:
                    a = max(0.0, min(1.0, 1 - math.exp(-span / TAU)))
                    self.kf = a * k + (1 - a) * self.kf
            elif k > 0:
                self.drop_band += 1
                self.warm_sum, self.warm_n = 0.0, 0      # 带外样本打断"连续"
        elif c != DRIVING:
            # DRIVING 但非 fresh 时**不**打断：那只是渲染循环重喂同一帧
            self.warm_sum, self.warm_n = 0.0, 0
        return c

    def km(self, s, cap):
        """镜像 range_est_km(in, cap_km)：<0 = 没有动态值，调用方回退静态"""
        self.capped = False
        if not self.valid:
            return -1.0
        if not s["ctrl"] or not s["bms"]:
            return -1.0                                  # ★ 断开 → 静态
        if s["remain"] <= 0.01 or s["vol"] <= 1.0:
            return -1.0                                  # ★ 容量/总压未知 → 静态
        r = self.kf * s["remain"] * s["vol"]
        if cap > 0 and r > cap:
            r = cap                                      # ★ 硬上限：不超过预设系数续航
            self.capped = True
        return max(0.0, min(R_MAX, r))


def IN(v, p, vol, remain, ctrl=True, bms=True, fresh=True):
    return dict(v=v, p=p, vol=vol, remain=remain, ctrl=ctrl, bms=bms, fresh=fresh)


FAIL = []


def chk(name, cond, extra=""):
    print(("  OK   " if cond else "  FAIL ") + name + ("" if cond else "   " + extra))
    if not cond:
        FAIL.append(name)


def rd(*p):
    return open(os.path.join(ROOT, *p), encoding='utf-8').read()


print("=== 1) 工况分类（功率门限）===")
for nm, v, p, co, bo, exp in [
        ("放电行驶 30km/h 600W", 30, -600, True, True, DRIVING),
        ("动能回收 25km/h +300W", 25, 300, True, True, REGEN),
        ("滑行 30km/h 20W", 30, -20, True, True, COASTING),
        ("停车/红灯", 0, -5, True, True, STOPPED),
        ("插枪充电", 0, 300, True, True, CHARGING),
        ("控制器离线", 30, -600, False, True, INVALID),
        ("BMS 离线", 30, -600, True, False, INVALID),
        ("超速异常", 200, -600, True, True, OVERRANGE)]:
    got = classify(v, p, co, bo)
    chk(f"{nm} → {CNAME[exp]}", got == exp, f"实际={CNAME[got]}")

print("\n=== 2) 续航率公式（能量基准）===")
chk("30km/h 放电 600W → 0.05 km/Wh（=20Wh/km）", abs(core_rate(30, 600) - 0.05) < 1e-6)
chk("充电方向无意义（返回负）", core_rate(30, -600) < 0)
chk("静止无意义（返回负）", core_rate(0, 600) < 0)
chk("km/Wh 与 Wh/km 互为倒数", abs(1.0 / core_rate(30, 600) - 20.0) < 1e-3)

print("\n=== 3) 首值预热（不再一帧定终身）===")
e = Est()
mid = IN(30, -600, 48, 20)
for _ in range(WARM_N - 1):
    e.update(mid)
chk(f"前 {WARM_N - 1} 个样本仍无效", not e.valid and e.km(mid, 0.0) < 0)
e.update(mid)
chk("第 5 个样本生效，取的是均值", e.valid and abs(e.kf - 0.05) < 1e-6)

print("\n=== 3b) ★ 重复帧不计数（fresh 门控）===")
e1 = Est()
mid2 = IN(30, -600, 48, 20, fresh=False)
for _ in range(30):
    e1.update(mid2)
chk("渲染循环重喂同一帧 30 次仍学不到", not e1.valid)
chk("一个样本都没攒下（warm_left 仍是 5）", e1.warm_left == WARM_N, f"left={e1.warm_left}")
for _ in range(WARM_N):
    e1.update(IN(30, -600, 48, 20))
chk("改成真新帧后正常学到", e1.valid and abs(e1.kf - 0.05) < 1e-6)
e1b = Est()
for _ in range(WARM_N - 1):
    e1b.update(IN(30, -600, 48, 20))
chk("预热差 1 个时 warm_left=1", e1b.warm_left == 1)
e1b.update(IN(30, -600, 48, 20, fresh=False))
chk("非新帧不补齐最后一个名额", e1b.warm_left == 1 and not e1b.valid)

print("\n=== 4) 输出与 cap 上限（★ 现场那次的根因）===")
r0 = e.km(mid, 60.0)
chk("R = 0.05 × 20Ah × 48V = 48km", abs(r0 - 48.0) < 0.2, f"R={r0:.2f}")
chk("没被夹住时 capped=False", e.capped is False)
e2 = Est()
light = IN(30, -200, 48, 20)        # 轻载：k = 0.15 → 本来想算出 144km
for _ in range(WARM_N):
    e2.update(light)
chk("轻载样本学到 k=0.15 km/Wh", e2.valid and abs(e2.kf - 0.15) < 1e-6)
chk("★ cap=60 时动态值被夹到 60（不许超过预设系数续航）",
    abs(e2.km(light, 60.0) - 60.0) < 0.01, f"got={e2.km(light, 60.0):.1f}")
chk("★ 被压住这件事有标志位（网页能看到）", e2.capped is True)
e2.km(light, 500.0)
chk("cap 宽松时不报 capped", e2.capped is False)
chk("不给 cap 时确实是 144（证明夹取真的在起作用）", e2.km(light, 0.0) > 100.0)
chk("上限 999km 仍生效", e2.km(IN(30, -200, 400, 500), 0.0) == R_MAX)

print("\n=== 5) 门限与合理性带（挡掉离谱样本）===")
e3 = Est()
for _ in range(30):
    e3.update(IN(25, -30, 48, 20))     # 30W：待机底流量级 → 滑行
chk("★ |P|<50W 判滑行，学不到 k", not e3.valid and e3.cond == COASTING)
for _ in range(30):
    e3.update(IN(50, -200, 48, 20))    # k=0.25 超上界（4Wh/km，两轮车不可能）
chk("带外样本不学（工况仍是行驶但拿不到 k）", not e3.valid and e3.cond == DRIVING)

print("\n=== 6) 冻结语义（停车/回收/滑行/充电）===")
e4 = Est()
drv = IN(30, -200, 48, 20)             # k=0.15 → 144km（cap 给 999 不夹）
for _ in range(WARM_N):
    e4.update(drv)
kp, rp = e4.kf, e4.km(drv, 999.0)
for _ in range(100):
    e4.update(IN(0, -3, 48, 20))       # 停车 10s
chk("★ 停车期间 R 完全不动（同输入）", e4.km(drv, 999.0) == rp)
chk("停车工况 = STOPPED，k 也没被改写", e4.cond == STOPPED and abs(e4.kf - kp) < 1e-9)
for _ in range(30):
    e4.update(IN(25, 800, 48, 20))     # 动能回收
chk("★ 动能回收不污染 k", abs(e4.kf - kp) < 1e-6 and e4.cond == REGEN)
charged = IN(25, 800, 48, 20.3)
chk("回收充回电量 → 实时容量升 → R 自动回升", e4.km(charged, 999.0) > rp)
for _ in range(30):
    e4.update(IN(30, -20, 48, 20))
chk("滑行冻结", e4.cond == COASTING and abs(e4.kf - kp) < 1e-9)
for _ in range(30):
    e4.update(IN(0, 300, 48, 20))
chk("插枪充电冻结", e4.cond == CHARGING and abs(e4.kf - kp) < 1e-9)

print("\n=== 7) 回退条件（★ 必须全是 -1，不能是假数据）===")
chk("控制器断开 → -1（回退静态系数续航）", e4.km(IN(30, -600, 48, 20, ctrl=False), 60.0) < 0)
chk("BMS 断开 → -1", e4.km(IN(30, -600, 48, 20, bms=False), 60.0) < 0)
chk("★ 剩余容量未知（老款 JK04 恒 0）→ -1，不是 1KM", e4.km(IN(30, -600, 48, 0.0), 0.0) < 0)
chk("总压未知 → -1", e4.km(IN(30, -600, 0.0, 20), 0.0) < 0)
chk("未学到时也是 -1", Est().km(drv, 0.0) < 0)

print("\n=== 7b) ★ 断链即清 k（重连不拿旧值显示）===")
e5 = Est()
re_connect = IN(30, -600, 48, 20)
for _ in range(WARM_N):
    e5.update(re_connect)
chk("先学到 k", e5.valid and abs(e5.kf - 0.05) < 1e-6)
e5.update(IN(30, -600, 48, 20, ctrl=False))
chk("控制器掉一帧 → 学到的 k 作废", not e5.valid and e5.kf == 0.0)
chk("掉线期间输出 -1", e5.km(re_connect, 60.0) < 0)
for _ in range(WARM_N - 1):
    e5.update(re_connect)
chk("重连后要重新攒满 warm_n（差 1 个还不生效）", not e5.valid)
e5.update(re_connect)
chk("重连重学到同样的 k", e5.valid and abs(e5.kf - 0.05) < 1e-6)

print("\n=== 7c) 丢弃计数（学不出来时得能查是哪一步挡的）===")
e6 = Est()
for _ in range(7):
    e6.update(IN(200, -600, 48, 20))
for _ in range(4):
    e6.update(IN(50, -200, 48, 20))       # k=0.25 出合理性带
chk("drop_over 计数 = 超速调用数", e6.drop_over == 7, f"={e6.drop_over}")
chk("drop_band 计数 = 带外样本数", e6.drop_band == 4, f"={e6.drop_band}")
before = e6.drop_over
e6.update(IN(200, -600, 48, 20, fresh=False))      # 同一帧被渲染循环重喂
chk("重复的超速帧不重复计数", e6.drop_over == before, f"{before}→{e6.drop_over}")

print("\n=== 8) C / UI / 网页 一致性（防两边漂移）===")
src = rd('components', 'range_est', 'range_est.c')
hdr = rd('components', 'range_est', 'include', 'range_est.h')
ui = rd('components', 'lcd_display', 'ui_main.c')
web = rd('components', 'web_interface', 'web_interface.c')
html = rd('components', 'web_interface', 'www', 'index.html')
web_cmake = rd('components', 'web_interface', 'CMakeLists.txt')
chk("默认参数两边一致（p_min_w 50 / warm_n 5 / k 上界 0.2）",
    ".p_min_w         = 50.0f" in src and ".warm_n          = 5" in src
    and ".k_max_km_per_wh = 0.2f" in src)
chk("C / 头文件里已无电流门限 i_min_a（换成功率）",
    "i_min_a" not in src and "i_min_a" not in hdr)
chk("R 用能量：k × remain_ah × volt", "s_kf * in->remain_ah * in->volt" in src)
chk("★ cap 上限夹取在 C 里存在（并置 capped 标志）",
    "if (cap_km > 0.0f && r > cap_km) { r = cap_km; s_capped = true; }" in src)
chk("★ 控制器断开在 C 里回退", "if (!in->ctrl_online || !in->bms_online) return -1.0f;" in src)
chk("★ 容量/总压未知在 C 里回退",
    "if (in->remain_ah <= 0.01f || in->volt <= 1.0f) return -1.0f;" in src)
chk("UI 只剩一个动态出口 dyn_range_km（渲染与脏判定共用同一份输入）",
    ui.count("dyn_range_km(") >= 4 and "range_est_km(d->remain_capacity)" not in ui)
chk("UI 喂的是功率/总压/容量（range_est_in_t）",
    "s_rein.power_w" in ui and "s_rein.volt" in ui and "range_est_update(&s_rein, dt)" in ui)
chk("UI 用 >=0 判有效（动态值真的为 0km 时不能被当成无效回退成静态）",
    "if (!(km >= 0.0f))" in ui and "float dv = dyn_range_km(bms, cfg);" in ui)
chk("★ fresh 门控两边都在（头字段 + C 消费点 + UI 生产者）",
    "bool  fresh;" in hdr and "cond == RANGE_COND_DRIVING && in->fresh" in src
    and "s_rein.fresh" in ui and "bms->last_update_ms" in ui)
chk("★ 断链清 k 在 C 里存在（镜像的 INVALID 分支不是空话）",
    "cond == RANGE_COND_INVALID" in src and "link down → drop learned k" in src)
chk("丢弃计数在 C 里存在（超速 / 出带 各有计数）",
    "s_drop_over++" in src and "s_drop_band++" in src)
chk("工况变化日志不因节流丢事件（s_logged_cond 而不是无条件写回）",
    "s_logged_cond" in src and "cond_name(s_cond)" not in src)
chk("头文件声明的 range_est_cond_name 真的有定义（不是悬空符号）",
    "const char *range_est_cond_name(range_cond_t c)" in src)
chk("动态续航取证上了诊断页（工况/续航率/预热/丢弃/被压住）",
    all(k in web for k in ("range_cond", "range_kf_x10000", "range_valid",
                           "range_warm_left", "range_drop_over", "range_drop_band",
                           "range_capped"))
    and "RANGE_COND" in html and "d.range_kf_x10000" in html
    and "d.range_drop_band" in html and "d.range_capped" in html)
chk("web_interface 依赖 range_est（否则编不过）", "range_est" in web_cmake)
chk("★ v_max 由配置页「速度满量程」喂入（speed_max_kmh 不再是死字段）",
    "rc.v_max_kmh = (float)cfg->speed_max_kmh;" in ui
    and "range_est_set_cfg(&rc);" in ui and "range_est_cfg_defaults(&rc);" in ui
    and "void range_est_cfg_defaults(range_est_cfg_t *out);" in hdr
    and "void range_est_cfg_defaults(range_est_cfg_t *out)" in src)
chk("★ 换设备（MAC/控制器类型）会调 range_est_reset()（不再是零调用 API）",
    "if (mac_changed) range_est_reset();" in ui and "cfg->bms_mac" in ui
    and "cfg->ctrl_mac" in ui)
chk("网页把「影响动态里程」写在速度满量程旁边（用户看得见的耦合）",
    re.search(r'id="speed_max"[\s\S]{0,260}动态里程', html) is not None)
chk("C 侧 selftest 覆盖 cap / 断开 / 无容量 / 重复帧 / 丢弃计数",
    all(k in src for k in ("range_est_km(&light, 60.0f)", "INOFF", "noCap",
                           "INSTALE", "drop_over != 7", "drop_band != 4")))

print("\n" + "=" * 50)
print("全部通过" if not FAIL else f"{len(FAIL)} 项失败：" + ", ".join(FAIL))
raise SystemExit(1 if FAIL else 0)
