#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""check_mac_order.py —— BLE MAC 字节序一致性校验（2026-09-22 新增）

背景（血泪）：
    朋友的极空板子在网页扫描列表里显示成 `AC:33:44:1E:D4:28`，而他参考的另一个项目
    显示 `28:D4:1E:44:33:AC` —— 两者**完全倒序**。根因是同一固件里三种写法并存：
      · `bms_comm.c` 日志        ：val[5]..val[0]（→ 正确的大端字符串）
      · `web_interface.c` 扫描列表：mac[0]..mac[5]（→ 错误，直接按内存序打印）
      · `web_interface.c` POST 解析：sscanf 后按输入顺序存（→ 错误，与小端语义相反）
    后果：用户照着**正确**的 MAC 填进去，`memcmp` 与 NimBLE 给的原始字节永不相等 →
    死也搜不到；反而不填 MAC（走名称过滤，与字节序无关）能连上。

本脚本做静态回归：
    1. 两个规范转换函数存在且未被改名/删除；
    2. 全项目**不存在**裸的按内存序打印/解析 MAC 的代码；
    3. 扫描列表 / 配置回填 / 配置解析 三处网络出口都走规范函数；
    4. `bms_mac_from_str` 与 `bms_mac_to_str` 严格互逆（用 Python 重演一遍算法）。
"""
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
C_DIRS = ['components', 'main']
SCAN_EXT = ('.c', '.h')

fail = []
warn = []


def read(p):
    with open(p, 'r', encoding='utf-8', errors='replace') as f:
        return f.read()


def strip_comments(s):
    s = re.sub(r'/\*.*?\*/', '', s, flags=re.S)
    s = re.sub(r'//[^\n]*', '', s)
    return s


# 收集所有源文件（保留原始 + 去注释两版）
files = {}
for d in C_DIRS:
    base = os.path.join(ROOT, d)
    for dp, _, fns in os.walk(base):
        for fn in fns:
            if not fn.endswith(SCAN_EXT):
                continue
            p = os.path.join(dp, fn)
            raw = read(p)
            files[p] = (raw, strip_comments(raw))

print('=' * 68)
print('BLE MAC 字节序一致性校验')
print('=' * 68)

# ---------------- 1. 规范函数存在 ----------------
print('\n[1] 规范转换函数是否到位')
h_path = os.path.join(ROOT, 'components', 'bms_comm', 'include', 'bms_comm.h')
c_path = os.path.join(ROOT, 'components', 'bms_comm', 'bms_scanner.c')
_, h = files.get(h_path, ('', ''))
_, c = files.get(c_path, ('', ''))

for fn_, where, txt in (('bms_mac_to_str', 'bms_comm.h', h),
                        ('bms_mac_from_str', 'bms_comm.h', h),
                        ('bms_mac_to_str', 'bms_scanner.c', c),
                        ('bms_mac_from_str', 'bms_scanner.c', c)):
    if fn_ not in txt:
        fail.append(f'{where} 缺少 {fn_}')

# 逆序实现必须在（val[5]..val[0] / m[5-i]）
if 'val[5], val[4], val[3], val[2], val[1], val[0]' not in c:
    fail.append('bms_scanner.c: bms_mac_to_str 未按倒序输出（val[5]..val[0]）')
if 'm[5 - i]' not in c and 'm[5-i]' not in c:
    fail.append('bms_scanner.c: bms_mac_from_str 未按倒序写回（m[5-i]）')
if not fail:
    print('    OK  两个规范函数 + 双向倒序实现均在')

# ---------------- 2. 裸的按内存序打印/解析 ----------------
print('\n[2] 是否残留裸内存序写法（禁止）')
# 典型错误：printf 里连续 mac[0]..mac[5] / addr.val[0]..val[5] 不带倒序
BAD_PATTERNS = [
    (r'%02X:%02X:%02X:%02X:%02X:%02X[^\n]*?mac\[0\]', 'printf 直接按 mac[0..5] 打印'),
    (r'addr\.val\[0\][^\n]*addr\.val\[5\]', 'printf 直接按 addr.val[0..5] 打印'),
    (r'sscanf\([^;]*mac\[0\]', 'sscanf 直接写进 mac[0..5]'),
]
hits = 0
for p, (raw, clean) in files.items():
    # 规范化函数自身是唯一允许出现 val[5]..val[0] 的地方
    if os.path.basename(p) == 'bms_scanner.c':
        # 该文件的实现处允许，但下面单独检查是否只有一处
        pass
    for pat, desc in BAD_PATTERNS:
        for m in re.finditer(pat, clean, flags=re.S):
            seg = m.group(0)
            hits += 1
            fail.append(f'{os.path.relpath(p, ROOT)}: {desc} → {seg[:70].strip()}')
if hits == 0:
    print('    OK  未发现裸内存序打印/解析')

# 额外：全项目（除 bms_scanner.c 的规范实现外）不得再出现 val[5], val[4] 这种手写倒序
print('\n[3] 手写倒序是否已收敛到唯一入口')
manual = []
for p, (raw, clean) in files.items():
    rel = os.path.relpath(p, ROOT)
    if rel.replace('\\', '/') == 'components/bms_comm/bms_scanner.c':
        continue
    for m in re.finditer(r'val\[5\]\s*,\s*val\[4\]', clean):
        manual.append(rel)
    for m in re.finditer(r'addr\.val\[5\]', clean):
        manual.append(rel)
if manual:
    for rel in sorted(set(manual)):
        # 头文件里的注释已被剥掉，出现即真代码
        warn.append(f'{rel}: 仍手写倒序打印（应改用 bms_mac_to_str）')
    print('    WARN ' + '；'.join(sorted(set(manual))))
else:
    print('    OK  手写倒序已收敛到 bms_scanner.c 唯一入口')

# ---------------- 4. 三个网络出口都走规范函数 ----------------
print('\n[4] 网络出口/入口是否统一走规范函数')
w_path = os.path.join(ROOT, 'components', 'web_interface', 'web_interface.c')
_, w = files.get(w_path, ('', ''))
checks = [
    ('扫描列表 JSON', r'bms_mac_to_str\(items\[i\]\.mac', 'web_interface.c 扫描列表未用 bms_mac_to_str'),
    ('配置回填', r'bms_mac_to_str\(c->bms_mac', 'web_interface.c 配置回填未用 bms_mac_to_str'),
    ('配置解析', r'bms_mac_from_str\(n->valuestring', 'web_interface.c 配置解析未用 bms_mac_from_str'),
]
ok4 = True
for name, pat, msg in checks:
    if re.search(pat, w):
        print(f'    OK  {name}')
    else:
        ok4 = False
        fail.append(msg)
if not ok4:
    pass

# ---------------- 5. 内存序：NVS / memcmp 侧必须是同一原始字节 ----------------
print('\n[5] 存储与比较必须使用同一原始字节序')
b_path = os.path.join(ROOT, 'components', 'bms_comm', 'bms_comm.c')
_, b = files.get(b_path, ('', ''))
if 'memcmp(ev->disc.addr.val, cfg->bms_mac, 6)' not in b:
    fail.append('bms_comm.c: 广播匹配不再是 addr.val vs bms_mac 的 6 字节比较，请复核字节序')
else:
    print('    OK  匹配仍为 addr.val(小端) vs bms_mac(小端) 6 字节比较')
n_path = os.path.join(ROOT, 'components', 'nvs_config', 'nvs_config.c')
_, n = files.get(n_path, ('', ''))
if 'nvs_get_blob(h, K_BMS_MAC, s_cfg.bms_mac, &len) == ESP_OK && len == 6' not in n:
    warn.append('nvs_config.c: bms_mac 读取方式变化，请确认仍存小端原始 6 字节')
else:
    print('    OK  NVS 仍以 6 字节 blob 存小端原始值')

# ---------------- 6. 算法互逆自证（Python 重演） ----------------
print('\n[6] 转换算法互逆性自证')

def to_str(val):
    return '%02X:%02X:%02X:%02X:%02X:%02X' % (val[5], val[4], val[3], val[2], val[1], val[0])

def from_str(s):
    m = [int(x, 16) for x in s.split(':')]
    return [m[5 - i] for i in range(6)]

# 用户实拍的真实值
nimbles = [0xAC, 0x33, 0x44, 0x1E, 0xD4, 0x28]
expect = '28:D4:1E:44:33:AC'   # 参考项目 / 手机 App 显示
got = to_str(nimbles)
if got != expect:
    fail.append(f'算法自证失败：to_str({nimbles}) = {got}，应为 {expect}')
else:
    print(f'    OK  小端 {["%02X" % x for x in nimbles]} → 大端 {got}（与参考项目一致）')

if from_str(expect) != nimbles:
    fail.append(f'算法自证失败：from_str("{expect}") 未回到原始小端字节')
else:
    print(f'    OK  "{expect}" → 小端 {"%02X" % 0}' if False else
          f'    OK  "{expect}" → 小端 {["%02X" % x for x in nimbles]}（严格互逆）')

# 随机往返 1000 次
import random
bad = 0
for _ in range(1000):
    v = [random.randrange(256) for _ in range(6)]
    if from_str(to_str(v)) != v:
        bad += 1
if bad:
    fail.append(f'随机往返失败 {bad}/1000 次')
else:
    print('    OK  随机往返 1000 次全部一致')

# ---------------- 结论 ----------------
print('\n' + '=' * 68)
if warn:
    print('警告：')
    for x in warn:
        print('  ! ' + x)
if fail:
    print('失败：')
    for x in fail:
        print('  ✗ ' + x)
    print('\n结果：FAIL')
    sys.exit(1)
print('结果：ALL PASS —— MAC 字节序全链路一致')
sys.exit(0)
