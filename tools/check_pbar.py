# -*- coding: utf-8 -*-
"""功率条（pbar）方向与上限的离线校验。

两点需求（2026-09-28）：
  1) **充电从右向左**增长，放电保持左→右；
     且整条（暗色底轨 + 亮色充填）一起镜像，保证"起点绿 → 终点红"。
  2) 充电功率上限可单独设置（charge_power_max_w，0 = 跟随 power_max_w）。

⚠ 这里专门盯一个易犯错的写法：充填的颜色**只能按"距起点的距离 i"取**，
   不能按列号取 —— 充电时列号是反的，按列号取会让"低功率"落在红端，
   看起来像已经满格（本次实现时真踩过，已修）。

用法：python tools/check_pbar.py
"""
import os
import re

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
UI = open(os.path.join(ROOT, 'components', 'lcd_display', 'ui_main.c'),
          encoding='utf-8').read()
CFGH = open(os.path.join(ROOT, 'components', 'nvs_config', 'include',
                         'nvs_config.h'), encoding='utf-8').read()

OK = True


def chk(cond, msg):
    global OK
    print(('  OK   ' if cond else '  FAIL ') + msg)
    if not cond:
        OK = False


IW = 20  # 模拟条宽（列数）


def simulate(charging, pct, iw=IW):
    """按 ui_main.c draw_pbar() 的算法模拟，返回每列字符：
       大写 = 亮色充填（G绿/Y黄/R红），小写 = 暗色底轨，'.' = 未画。"""
    cols = []
    for i in range(iw):                      # 底轨：按列号取色
        t = (iw - 1 - i) / (iw - 1) if charging else i / (iw - 1)
        cols.append('gry'[0 if t < 1 / 3 else (1 if t < 2 / 3 else 2)])
    fill = int(round(pct * iw))
    for i in range(fill):                    # 充填：按距起点距离取色
        t = i / (iw - 1)
        x = iw - 1 - i if charging else i
        cols[x] = 'GYR'[0 if t < 1 / 3 else (1 if t < 2 / 3 else 2)]
    return ''.join(cols)


print('[1] 配置字段')
chk('charge_power_max_w' in CFGH, 'app_config_t 有 charge_power_max_w（充电上限）')
chk('power_max_w' in CFGH, 'app_config_t 有 power_max_w（放电上限/充电回退）')

print('\n[2] 放电：左→右，起点绿')
d25 = simulate(False, 0.25)
d100 = simulate(False, 1.0)
print('      25%%: %s' % d25)
print('     100%%: %s' % d100)
chk(d25[:5].isupper() and d25[5:].islower(), '放电 25%%：左侧 1/4 亮、其余为暗轨')
chk(d25[0] == 'G', '放电起点（最左）为绿')
chk(d100[-1] == 'R', '放电满格时最右端为红')
chk(d100.isupper(), '放电满格：整条亮')

print('\n[3] 充电：右→左，起点仍是绿（整条镜像）')
c25 = simulate(True, 0.25)
c100 = simulate(True, 1.0)
print('      25%%: %s' % c25)
print('     100%%: %s' % c100)
chk(c25[-5:].isupper() and c25[:-5].islower(), '充电 25%%：右侧 1/4 亮、其余为暗轨')
chk(c25[-1] == 'G', '充电起点（最右）为绿 ← 按列号取色会在这里变成红')
chk(c100[0] == 'R', '充电满格时最左端为红')
chk(c100.isupper(), '充电满格：整条亮')
chk(d25 != c25, '充/放两条不同（方向确实相反）')

print('\n[4] 反例：若按列号取色会出什么错（确认本校验有效）')
bad = list(simulate(True, 0.25))
for i in range(int(round(0.25 * IW))):
    # 错误写法充填循环：x 与 t 都取 (iw-1-i) —— 充电起点会落到红端
    x = IW - 1 - i
    t = (IW - 1 - i) / (IW - 1)
    bad[x] = 'GYR'[0 if t < 1 / 3 else (1 if t < 2 / 3 else 2)]
bad = ''.join(bad)
print('      错版: %s' % bad)
chk(bad[-1] != 'G', '错版在充电起点（最右）不是绿 → 说明本校验能抓到该 bug')

print('\n[5] 源码静态检查（防止改回按列号取色）')
m = re.search(r'static void draw_pbar\(.*?\n\}', UI, re.S)
chk(m is not None, '找到 draw_pbar()')
body = m.group(0) if m else ''
chk('charging' in body, 'draw_pbar 里按 charging 决定方向')
chk('(float)i / (float)(iw - 1)' in body,
    '充填渐变参数 = 距起点距离 i（不是列号）')
fill_loop = re.search(r'for \(int i = 0; i < fill; i\+\+\) \{(.*?)\n\s*\}', body, re.S)
chk(fill_loop is not None and 'charging ?' not in fill_loop.group(1).split('pbar_gradient')[0],
    '充填循环里 pbar_gradient 之前不出现 charging 三元式')
chk('charge_power_max_w' in body, '充电时优先用 charge_power_max_w')

print('\n' + '=' * 54)
print('全部通过 ✓' if OK else '存在失败项 ✗')
raise SystemExit(0 if OK else 1)
