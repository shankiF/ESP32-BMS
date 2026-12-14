# -*- coding: utf-8 -*-
"""检查生成的字模墨迹是否越界/位置正确"""
import re, sys, io
sys.stdout = io.TextIOWrapper(sys.stdout.buffer, encoding='utf-8', errors='replace')

T = open(r'D:\SourceCode\ESP-BMS\components\lcd_display\lcd_font_data.c', encoding='utf-8').read()

def seg(arr):
    m = re.search(r'const uint8_t ' + arr + r'\[', T)
    end = T.index('\n};', m.start())
    return T[m.start():end]

def ink(arr, gw, gh, ch):
    stride = (gw + 7) // 8
    for line in seg(arr).splitlines():
        mm = re.match(r'\s*\{(.*)\}, /\* (.*?) \*/\s*$', line)
        if mm and mm.group(2) == ch:
            bs = [int(x, 16) for x in mm.group(1).split(',')]
            xs = [x for y in range(gh) for x in range(gw)
                  if bs[y * stride + (x >> 3)] & (0x80 >> (x & 7))]
            ys = [y for y in range(gh) for x in range(gw)
                  if bs[y * stride + (x >> 3)] & (0x80 >> (x & 7))]
            if not xs:
                print(f'{arr} [{ch}] 空!'); return
            clipped = min(xs) == 0 or max(xs) == gw - 1
            print(f'{arr} [{ch}] 宽 {max(xs)-min(xs)+1}/{gw} (列{min(xs)}..{max(xs)}) '
                  f'高 {max(ys)-min(ys)+1}/{gh} (行{min(ys)}..{max(ys)})'
                  + ('  ← 触边(可能裁剪)' if clipped else ''))
            return
    print(f'{arr} [{ch}] 未找到')

ink('font_num_16x32', 16, 32, '%')
ink('font_num_16x32', 16, 32, '.')
ink('font_num_16x32', 16, 32, '0')
ink('font_big_48x88', 48, 88, '%')
ink('font_big_48x88', 48, 88, '.')
ink('font_big_48x88', 48, 88, '0')
ink('font_big_48x88', 48, 88, '9')
ink('font_deg_8x16', 8, 16, '°')
ink('font_ascii_8x16', 8, 16, 'W')
ink('font_ascii_8x16', 8, 16, 'M')
ink('font_ascii_8x16', 8, 16, '0')
ink('font_ascii_8x16', 8, 16, '.')
ink('font_ascii_12x24', 12, 24, 'W')
ink('font_ascii_12x24', 12, 24, '%')
ink('font_ascii_12x24', 12, 24, '0')
ink('font_ascii_12x24', 12, 24, '.')

# 中排（温度卡 + 安时卡）字库 —— 参考图左侧比例
print('--- 中排字库 ---')
ink('font_mid_16x22', 16, 22, '0')
ink('font_mid_16x22', 16, 22, '8')
ink('font_mid_16x22', 16, 22, '.')
ink('font_frac_12x18', 12, 18, '0')
ink('font_frac_12x18', 12, 18, '8')
ink('font_temp_10x16', 10, 16, '0')
ink('font_temp_10x16', 10, 16, '.')
ink('font_temp_10x16', 10, 16, 'C')
ink('font_ah_7x16', 7, 16, 'A')
ink('font_ah_7x16', 7, 16, 'h')
