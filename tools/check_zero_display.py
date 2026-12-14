#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
check_zero_display.py — 屏幕上的"0"怎么显示（2026-10-10 用户实拍三条里的两条）

现场证据（170 屏实拍：74% / 79.65V / -0.1A / -6W / 30.1℃）：
1. **负的电流/功率是对的**，不是 bug：本项目统一 +充电 / −放电（bms_comm.h），
   极空 JK 原始电流就是"+充/−放"直接入库（bms_jk.c），功率 = 总压 × 同号电流。
   停车时整车仍在耗电（屏幕 + 控制器待机），所以显示 −0.1A / −6W。79.65V × 0.076A ≈ 6W ✓。
   ★ 美蒂斯的"电流方向"配置只在**保护板离线、用控制器兜底**时才影响这里；
     本图保护板在线，三格走的是 BMS 数据，跟控制器方向设置无关。
2. **但 0 附近不能带负号**：−0.04A 打成 "-0.0A"、−0.4℃ 打成 "-0°C"，看着就像极性错了。
   必须在 snprintf **之前**按该格式的小数位把值夹成 0（事后改字符串会漏掉 %.0f 那条路）。
   （电流、温度适用；功率自 v2.36 起改印法后不再需要。）
2b. **功率的印法换了**（2026-10-11 用户约定）：日常很少用负号表示功率，所以
    **放电 = 幅值不带符号（`6W`）**，**充电 = 显式带 `+`（`+6W`）**。
    ★ 只改 fmt_metric 里的印法：内部量仍然是 +充/−放 —— range_est 的 Wh/km、功率条方向、
      控制器 ctrl_cur_signed、网页 diag 全都不受影响。把符号约定一起改掉才是错的。
3. **温度轮播不显示 0 度**：极空/控制器的空通道就是报 0，轮播到它等于每 3 秒插一个假读数。
   ⚠ 这一条只作用于轮播候选（temp_read_ok）；固定源不查它 —— 但固定源会被 **temp_health**
   判成"无传感器"（读数恒 0.0℃ 而另一路已 ≥5℃，或骑行中长时间纹丝不动）→ 那时显示 "--"。
4. **temp_health（v2.35）**：电机温度通道在协议里一定存在，但绝大多数电机没装传感器，
   控制器每帧回同一个值。两条判据 + 断连不计 + 不锁存，细节见 components/temp_health/。
   本脚本只查"接线对不对"；判据本身的行为由 tools/run_host_selftest.py 跑**真 C** 黄金向量验。

用法：PYTHONIOENCODING=utf-8 python tools/check_zero_display.py
"""
import io
import os
import re
import sys

sys.stdout = io.TextIOWrapper(sys.stdout.buffer, encoding='utf-8', errors='replace')
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
FAIL = []


def rd(*p):
    return io.open(os.path.join(ROOT, *p), encoding='utf-8', errors='replace').read()


def chk(name, cond, extra=''):
    print(('  OK   ' if cond else '  FAIL ') + name + ('' if cond else '   ' + extra))
    if not cond:
        FAIL.append(name)


ui = rd('components', 'lcd_display', 'ui_main.c')
jk = rd('components', 'bms_comm', 'bms_jk.c')

print('=== 1) 符号约定不能被改坏（负极 = 放电，是正确读数）===')
chk('JK 电流按原始符号入库并写明 +充/−放',
    re.search(r'out->current\s*=\s*current;\s*/\*\s*JK: \+充电 / -放电\s*\*/', jk) is not None)
chk('JK 功率 = 总压 × 同号电流（不另乘符号）', 'out->power = total_v * current;' in jk)
chk('ui_main.c 里电流/功率仍走 eff_metric_val（唯一出口）',
    '*v = d->current;' in ui and '*v = d->power;' in ui)

print('\n=== 2) 显示精度下已经是 0 的值不能带负号 ===')
chk('有 snap_signed_zero() 这个唯一换算点',
    re.search(r'static float snap_signed_zero\(float v, float half_step\)', ui) is not None)
n_use = len(re.findall(r'snap_signed_zero\(', ui)) - 1        # 去掉定义处
chk('电流 / 温度 两处仍要用（功率改成幅值印法后不再需要）', n_use >= 2, '实际 %d 处' % n_use)
# ⚠ 必须先把范围收到 fmt_metric() 体内：`case METRIC_CURRENT:` 在 eff_metric_val() 里
#    也有一份，从全文搜会先命中它，然后一路吞到别的 case 上（假失败）。
fm = re.search(r'static void fmt_metric\(.*?\n\}\n', ui, re.S)
fmb = fm.group(0) if fm else ''
chk('fmt_metric() 找得到（校验范围）', bool(fm))
cur = re.search(r'case METRIC_CURRENT:(.*?)return;', fmb, re.S)
chk('电流：%.1f 的半格 0.05 在格式化**之前**夹',
    cur is not None and 'snap_signed_zero(fv, 0.05f)' in cur.group(1)
    and cur.group(1).index('snap_signed_zero') < cur.group(1).index('snprintf'))
pw = re.search(r'case METRIC_POWER: \{(.*?)\n        \}', fmb, re.S)
chk('功率 case 块找得到（下面三条的范围）', pw is not None)
chk('★ 用户约定：放电=幅值不带符号，充电=显式 "+"',
    pw is not None and 'fabsf(fv)' in pw.group(1)
    and '(fv > 0.5f) ? "+" : ""' in pw.group(1))
chk('W 与 kW 两档都带 %s 前缀（漏一档会出现"充电不带 +"）',
    pw is not None and '%s%.0fW' in pw.group(1) and '%s%.1fkW' in pw.group(1))
chk('功率印法不再需要 snap_signed_zero（幅值本来就不会出现 "-0"）',
    pw is not None and 'snap_signed_zero' not in pw.group(1))
chk('★ 只改印法：喂给 range_est 的功率仍是 +充/−放 的原始值',
    's_rein.power_w    = bms->power;' in ui and '与 current 同号' in ui)
chk('温度负数档（%.0f）也夹，避免 "-0°C"',
    re.search(r'snap_signed_zero\(tm, 0\.5f\)\)', ui) is not None)

print('\n=== 3) 温度轮播：0 度当"没接传感器" ===')
tr = re.search(r'static bool temp_read_ok\(float t\)\s*\{(.*?)\n\}', ui, re.S)
chk('temp_read_ok() 里排除 0（|t| < 0.05）',
    tr is not None and 'fabsf(t) >= 0.05f' in tr.group(1))
chk('旧结论"冰点是合法读数、不能拿 t != 0 当无传感器"已随现场反馈撤掉',
    tr is not None and '不能再拿' not in tr.group(1))
chk('轮播候选三路全过 temp_read_ok（漏一路就还会轮播到假 0 度）',
    ui.count('temp_read_ok(d->temp_battery)') == 1
    and ui.count('temp_read_ok(s_ctrl.t_ctrl)') == 1
    and ui.count('temp_read_ok(s_ctrl.t_motor)') == 1)
fx = re.search(r'!=\s*TEMP_SRC_ROTATE\)\s*\{(.*?)uint8_t v\[3\];', ui, re.S)
chk('固定源分支找得到（下面两条的范围）', fx is not None)
chk('固定源**不**走 temp_read_ok（0 度本身照样显示）',
    fx is not None and 'temp_read_ok' not in fx.group(1))
chk('★ 但固定源要过 temp_health：判成无传感器就显示 --，不挂假读数',
    fx is not None and 'temp_health_sensorless(th_ch_of(src))' in fx.group(1))
chk('temp_read_ok 的注释已说明"固定源仍可能被 temp_health 拦"（不留旧结论）',
    '固定源仍可能被 temp_health' in ui or 'temp_health 判成' in ui)

print('\n=== 4) temp_health：两条无传感器判据接对线了吗 ===')
th = rd('components', 'temp_health', 'temp_health.c')
thh = rd('components', 'temp_health', 'include', 'temp_health.h')
chk('组件存在且两条判据都在（①正好 0.0℃+另一路 ≥5℃ / ②骑行中纹丝不动+有活参考）',
    'TH_WHY_ZERO' in th and 'TH_WHY_FLAT' in th
    and 'TH_ZERO_REF_C' in thh and 'TH_FLAT_MS' in thh)
chk('判据②要"活参考"（真动过 ≥1 次），恒温环境一个都不判',
    'moves >= 1' in th and 'TH_REF_ALIVE_MS' in th)
chk('采样空洞（断连 >60s）不计入纹丝不动时长', 'TH_GAP_MAX_MS' in th)
chk('判定不锁存：值一动 riding_ms/moves 就重置', re.search(r'c->riding_ms = 0;\s*\n\s*if \(c->moves', th) is not None)
i_feed = ui.find('temp_health_feed(&th);')
i_src = ui.find('s_temp_now = eff_temp_src(bms, cfg);')
chk('每轮刷新先喂 temp_health，**再**选温度来源（顺序反了会慢一轮）',
    i_feed >= 0 and i_src >= 0 and i_feed < i_src)
chk('喂样时"骑行"同时看控制器转速与两个电流源（保护板离线时 bms->current 是陈旧值）',
    's_ctrl.speed_kmh > 0.5f' in ui and 'fabsf(bms->current) > 2.0f' in ui
    and 'fabsf(s_ctrl.ibus) > 2.0f' in ui)
chk('轮播三路全过 temp_health_sensorless（漏一路就还会轮播到假读数）',
    ui.count('!temp_health_sensorless(TH_CH_BATT)') == 1
    and ui.count('!temp_health_sensorless(TH_CH_CTRL)') == 1
    and ui.count('!temp_health_sensorless(TH_CH_MOTOR)') == 1)
chk('th_ch_of() 只映射被监控的三路，MOS/均衡返回 -1（不拦显示）',
    re.search(r'default:\s*return -1;', ui) is not None)
chk('两个消费者都声明了依赖（漏一个就是链接错误）',
    'temp_health' in rd('components', 'lcd_display', 'CMakeLists.txt')
    and 'temp_health' in rd('components', 'web_interface', 'CMakeLists.txt'))
web = rd('components', 'web_interface', 'web_interface.c')
html = rd('components', 'web_interface', 'www', 'index.html')
chk('/api/diag 输出三路 sl/why/flat + 活参考',
    all(k in web for k in ('th_batt_sl', 'th_ctrl_why', 'th_motor_flat', 'th_ref_flat')))
chk('网页诊断把结论渲染成一行（现场一眼可证）',
    'thStr' in html and '无传感器' in html and "(thStr)+" in html)
chk('组件在 PC 上跑真 C 黄金向量（不是 Python 镜像）',
    'temp_health' in rd('tools', 'run_host_selftest.py')
    and 'temp_health_selftest()' in rd('tools', 'host_selftest', 'host_main.c'))

print('\n' + '=' * 56)
print('全部通过 ✓' if not FAIL else '%d 项失败 ✗: %s' % (len(FAIL), ', '.join(FAIL)))
raise SystemExit(0 if not FAIL else 1)
