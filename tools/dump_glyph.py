# -*- coding: utf-8 -*-
"""以 ASCII art 打印指定字形，便于检查笔画质量（是否糊/缺笔画/触边）。"""
import io, re, os, sys

ROOT = r"D:\SourceCode\ESP-BMS"
os.chdir(ROOT)

with io.open('components/lcd_display/lcd_font_data.c', encoding='utf-8') as f:
    T = f.read()


def parse(text):
    arrs = {}
    for m in re.finditer(r'const uint8_t (\w+)\[(\d+)\]\[(\d+)\] = \{(.*?)\n\};', text, re.S):
        name, rows, cols, body = m.group(1), int(m.group(2)), int(m.group(3)), m.group(4)
        vals = [int(x, 16) for x in re.findall(r'0x([0-9A-Fa-f]{2})', body)]
        arrs[name] = [[vals[r * cols:(r + 1) * cols] for r in range(rows)], rows, cols]
    for m in re.finditer(r'const char (\w+)\[\] = "(.*?)";', text):
        arrs[m.group(1)] = m.group(2)
    return arrs


A = parse(T)

def show(arr, gw, gh, ch):
    stride = (gw + 7) // 8
    if arr in ('font_num_16x32', 'font_big_48x88'):
        tbl = A['font_num_chars'] if arr == 'font_num_16x32' else A['font_big_chars']
    elif arr in ('font_cn_16x16', 'font_cn_24x24'):
        tbl = A['font_cn_chars']
    else:
        tbl = "".join(chr(c) for c in range(32, 127))
    idx = tbl.index(ch)
    bits = A[arr][0][idx]
    print(f'=== {arr} [{ch}]  idx={idx}  {gw}x{gh} ===')
    ink_x = [x for y in range(gh) for x in range(gw) if bits[y * stride + (x >> 3)] & (0x80 >> (x & 7))]
    ink_y = [y for y in range(gh) for x in range(gw) if bits[y * stride + (x >> 3)] & (0x80 >> (x & 7))]
    for y in range(gh):
        print(''.join('#' if bits[y * stride + (x >> 3)] & (0x80 >> (x & 7)) else '.' for x in range(gw)))
    if ink_x:
        print(f'  墨迹: x {min(ink_x)}..{max(ink_x)} (宽 {max(ink_x)-min(ink_x)+1}/{gw})   '
              f'y {min(ink_y)}..{max(ink_y)} (高 {max(ink_y)-min(ink_y)+1}/{gh})')
        if min(ink_x) == 0 or max(ink_x) == gw - 1:
            print('  ⚠ 左右触边 → 可能被裁剪')
    else:
        print('  ⚠ 空字形！')
    print()


import sys
args = sys.argv[1:]
if not args:
    show('font_num_16x32', 16, 32, '6')
    show('font_num_16x32', 16, 32, '7')
    show('font_big_48x88', 48, 88, '9')
else:
    for a in args:
        arr, gw, gh, ch = a.split(',')
        show(arr, int(gw), int(gh), ch)
