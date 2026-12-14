#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
check_connect_screen.py — 「连接电池中」界面必须保持参考固件那套版式

背景（2026-10-09 实拍）：重连界面出现**两行一模一样的"连接电池中…"**，
且底色明显分成上下两块。反汇编参考固件 v1.1正式版.bin 的 connection_ui_draw
(@0x42018648，tag "connect_ui"，日志名串 0x3c1167a4) 得到它的三笔：
    ① fill(0,0,320,170, 黑)                        ← 整屏一次刷成同一个色
    ② 大字白 RGB(255,255,255) 居中 y=34  "连接电池中..."      (0x3c0fdf8c)
    ③ 小字薄荷青 RGB(113,255,208) 居中 y=102  "连续重启"+"3"+"次进入配置模式..."
       (0x3c0fdf34 / 0x3c0f32a8 / 0x3c0fdf44)
★ 参考固件**没有进度条**：该函数只有 1 次填充 + 3 次文字，重连循环
  (0x4200f500..0x4200fb00) 里也没有别的绘制调用 —— 那条薄荷青文字是固定串（"3" 是常量）。

本脚本静态守住这三条：整屏底色只有一种、标题不重复、版式坐标与参考一致。
用法：PYTHONIOENCODING=utf-8 python tools/check_connect_screen.py
"""
import io
import os
import re
import sys

sys.stdout = io.TextIOWrapper(sys.stdout.buffer, encoding='utf-8', errors='replace')
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
UI = os.path.join(ROOT, 'components', 'lcd_display', 'ui_main.c')
DRV = os.path.join(ROOT, 'components', 'lcd_display', 'lcd_st7789.c')
HDR = os.path.join(ROOT, 'components', 'lcd_display', 'include', 'lcd_display.h')
ui, drv, hdr = (io.open(p, encoding='utf-8').read() for p in (UI, DRV, HDR))

FAIL = []


def chk(name, cond, extra=''):
    print(('  OK   ' if cond else '  FAIL ') + name + ('' if cond else '   ' + extra))
    if not cond:
        FAIL.append(name)


print('=== 1) 整屏只能有一种底色（实拍"底色分两块"的根因）===')
chk('驱动提供 lcd_clear_all_color(bg) 且 lcd_clear_all() 只是它的包装',
    'void lcd_clear_all_color(uint16_t bg)' in drv
    and 'lcd_clear_all_color(LCD_COLOR_BG)' in drv)
pages = re.findall(r'\nvoid (ui_draw_\w+)\([^)]*\)\{(.*?)(?=\nvoid |\Z)', ui, re.S)
bad = [name for name, body in pages if re.search(r'\blcd_clear_all\(\)', body)]
chk('所有整屏页面都用**本页底色**清 GRAM（不再残留 LCD_COLOR_BG 第二种色）',
    not bad, '仍用裸 lcd_clear_all(): %s' % bad)
chk('头文件写明了为什么不能用裸 lcd_clear_all()',
    '底色分成两块' in hdr or '水平分界' in hdr)

print('\n=== 2) 标题与阶段文本不能重复（实拍两行一样的字）===')
m = re.search(r'void ui_draw_connecting\(void\)\s*\{(.*?)\n\}', ui, re.S)
fn = m.group(1) if m else ''
chk('ui_draw_connecting 存在', bool(fn))
chk('★ 阶段文本 == 标题时，第二行换成参考那句固定提示（不再画两行同样的字）',
    'strcmp(txt, TITLE)' in fn and '连续重启3次进入配置模式' in fn)
chk('标题只画一次（TITLE 常量，不在第二行复用）',
    fn.count('TITLE') >= 2 and 'LCD_COLOR_WHITE' in fn)
chk('第二行用薄荷青（参考 RGB(113,255,208) = 我们调色板的 LCD_COLOR_CYAN）',
    'LCD_COLOR_CYAN' in fn)

print('\n=== 3) 版式坐标照抄参考固件（320×170 下 y=34 / y=102）===')
chk('y=34 大字标题 + y=102 小字提示',
    re.search(r'\{\s*34\s*\+\s*dy,\s*24,', fn) is not None
    and re.search(r'\{\s*102\s*\+\s*dy,\s*16,', fn) is not None)
chk('非 170 高的屏按 (h-170)/2 整体平移（170 屏下偏移=0 → 与参考逐像素一致）',
    '(lcd_height() - 170) / 2' in fn)
chk('状态没变就整帧跳过（避免每秒重发 ~150KB SPI 造成闪烁）',
    's_conn_drawn && strcmp(' in fn)

print('\n' + '=' * 54)
print('全部通过 ✓' if not FAIL else '%d 项失败 ✗: %s' % (len(FAIL), ', '.join(FAIL)))
raise SystemExit(0 if not FAIL else 1)
