#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
check_ctrl_current.py — 控制器母线电流"方向"链路是否完整（新增配置项最容易只改一半）

现场证据（2026-10-09 用户实拍）：保护板断开时屏幕显示的是控制器电流，但**方向是反的**
—— 放电被画成充电、功率条也朝充电方向走。美蒂斯 0x7E 在协议里是**大端无符号幅值**
（没有方向位），所以方向只能由配置给：默认"正=放电"，并允许用户翻转。

本项目统一约定：**+充电 / −放电**（见 bms_comm.h）。换算只允许发生在
ctrl_comm 的入库处（ctrl_cur_signed），下游（三格电流/功率、功率条、离线兜底）
才不会再各乘一次符号。

用法：PYTHONIOENCODING=utf-8 python tools/check_ctrl_current.py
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


nh = rd('components', 'nvs_config', 'include', 'nvs_config.h')
nc = rd('components', 'nvs_config', 'nvs_config.c')
cc = rd('components', 'ctrl_comm', 'ctrl_comm.c')
ch = rd('components', 'ctrl_comm', 'include', 'ctrl_comm.h')
web = rd('components', 'web_interface', 'web_interface.c')
html = rd('components', 'web_interface', 'www', 'index.html')
ui = rd('components', 'lcd_display', 'ui_main.c')

print('=== 1) NVS：字段 + 默认 + 读 + 存 + 校验 + 钳位（缺一即"存不住/老机器被清零"）===')
chk('头文件有 ctrl_cur_dir 字段与 ctrl_cur_dir_t 枚举',
    'uint8_t    ctrl_cur_dir;' in nh and 'CTRL_CUR_AUTO' in nh
    and 'CTRL_CUR_POS_DISCH' in nh and 'CTRL_CUR_POS_CHARGE' in nh
    and 'CTRL_CUR_DIR_COUNT' in nh)
chk('校验函数已声明并实现', 'bool nvs_config_is_valid_ctrl_cur_dir(uint8_t v);' in nh
    and 'nvs_config_is_valid_ctrl_cur_dir(uint8_t v)' in nc)
chk('cfg_defaults 显式给默认（自动）—— 缺键的老机器不会被清成 0 以外的值',
    re.search(r'c->ctrl_cur_dir\s*=\s*CTRL_CUR_AUTO', nc) is not None)
chk('NVS 读用 rd_u8（键不存在时不覆盖默认）',
    re.search(r'rd_u8\(h, K_CTRL_CDIR,\s*&s_cfg\.ctrl_cur_dir\)', nc) is not None
    and '#define K_CTRL_CDIR' in nc)
chk('NVS 写有对应 nvs_set_u8',
    re.search(r'nvs_set_u8\(h, K_CTRL_CDIR,\s*s_cfg\.ctrl_cur_dir\)', nc) is not None)
chk('cfg_validate 校验范围', 'nvs_config_is_valid_ctrl_cur_dir(c->ctrl_cur_dir)' in nc)
chk('cfg_sanitize 有逐字段钳位（非法只回默认，不整份回默认）',
    re.search(r'FIX\(ctrl_cur_dir,', nc) is not None)

print('\n=== 2) ctrl_comm：符号只在入库处换算一次 ===')
chk('ctrl_cur_signed() 已定义：正为放电时取反到本项目约定(+充/−放)',
    'static float ctrl_cur_signed(float raw_a)' in cc
    and '(dir == CTRL_CUR_POS_DISCH) ? -raw_a : raw_a' in cc)
chk('自动档按品牌默认，且美蒂斯默认=正为放电（现场照片确认）',
    'ctrl_cur_default_dir' in cc and 'return CTRL_CUR_POS_DISCH;' in cc)
n_use = len(re.findall(r'ctrl_cur_signed\(', cc))
chk('两条 update 路径（美蒂斯 / APT）都过它 —— 只改一条会出现"换品牌又反了"',
    n_use >= 3, '出现 %d 处（定义+2 处调用）' % n_use)
chk('power_w 由换算后的 ibus 相乘（不另乘符号）',
    cc.count('s_data.power_w    = s_data.vbus * s_data.ibus;') == 2)
chk('头文件写明 ibus 已是 +充/−放 约定', '已换算成本项目约定' in ch and '+充电 / −放电' in ch)

print('\n=== 3) Web：出参 + 入参 + 控件 + 回填 + 提交 ===')
chk('/api/config 输出 ctrl_cdir', '"ctrl_cdir"' in web)
chk('保存侧接受 ctrl_cdir 且过校验函数',
    re.search(r'num_get\(j, "ctrl_cdir", &v\) && nvs_config_is_valid_ctrl_cur_dir', web) is not None)
chk('页面有 3 个方向的下拉（自动/正为放电/正为充电）',
    'id="ctrl_cdir"' in html and html.count('数值为正 = 放电') >= 1
    and '数值为正 = 充电' in html and '自动（按品牌默认）' in html)
chk("load() 回填 $('ctrl_cdir').value", re.search(r"\$\('ctrl_cdir'\)\.value\s*=", html) is not None)
chk('save() 提交 ctrl_cdir', re.search(r"ctrl_cdir:\+\$\('ctrl_cdir'\)\.value", html) is not None)
chk('hint 说清"方向不对会看到放电显示成充电"', '放电显示成充电' in html)

print('\n=== 4) 旧注释不能留（"符号未标定"已不成立）===')
chk('ui_main.c 不再写"控制器电流符号未实车标定"',
    '控制器电流符号未实车标定' not in ui)

print('\n' + '=' * 56)
print('全部通过 ✓' if not FAIL else '%d 项失败 ✗: %s' % (len(FAIL), ', '.join(FAIL)))
raise SystemExit(0 if not FAIL else 1)
