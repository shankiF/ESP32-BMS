# -*- coding: utf-8 -*-
"""统计各字库的墨迹指标，输出诊断表。"""
import io, re, os, sys

sys.stdout = io.TextIOWrapper(sys.stdout.buffer, encoding='utf-8', errors='replace')
os.chdir(r'D:\SourceCode\ESP-BMS')

t = io.open('components/lcd_display/lcd_font_data.c', encoding='utf-8').read()


def parse(text):
    a = {}
    for m in re.finditer(r'const uint8_t (\w+)\[(\d+)\]\[(\d+)\] = \{(.*?)\n\};', text, re.S):
        n = m.group(1); rows = int(m.group(2)); cols = int(m.group(3))
        vals = [int(x, 16) for x in re.findall(r'0x([0-9A-Fa-f]{2})', m.group(4))]
        a[n] = [[vals[r * cols:(r + 1) * cols] for r in range(rows)], rows, cols]
    for m in re.finditer(r'const char (\w+)\[\] = "(.*?)";', text):
        a[m.group(1)] = m.group(2)
    return a


A = parse(t)


def stats(arr, gw, gh, chars, label, tbl=None):
    stride = (gw + 7) // 8
    if tbl is None:
        tbl = "".join(chr(c) for c in range(32, 127))
    print(f'=== {label} ({arr} {gw}x{gh}) ===')
    print(f'  {"字":^4} {"墨宽":>5} {"墨高":>5} {"上":>3} {"下":>3} {"左":>3} {"右":>3}  触边')
    for ch in chars:
        i = tbl.index(ch)
        bits = A[arr][0][i]
        xs = [x for y in range(gh) for x in range(gw) if bits[y * stride + (x >> 3)] & (0x80 >> (x & 7))]
        ys = [y for y in range(gh) for x in range(gw) if bits[y * stride + (x >> 3)] & (0x80 >> (x & 7))]
        if not xs:
            print(f'  {ch:^4}  空字形!')
            continue
        clip = '⚠裁剪' if (min(xs) == 0 or max(xs) == gw - 1) else ''
        print(f'  {ch:^4} {max(xs)-min(xs)+1:5d} {max(ys)-min(ys)+1:5d} '
              f'{min(ys):3d} {gh-1-max(ys):3d} {min(xs):3d} {gw-1-max(xs):3d}  {clip}')
    print()


digits = '0123456789'
stats('font_num_16x32', 16, 32, digits, '16x32 数字', A['font_num_chars'])
stats('font_big_48x88', 48, 88, digits, '48x88 大数字', A['font_big_chars'])
letters = 'VAWKMCh'
stats('font_ascii_8x16', 8, 16, letters, '8x16 单位字母')
stats('font_ascii_12x24', 12, 24, letters, '12x24 单位字母')
