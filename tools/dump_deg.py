# -*- coding: utf-8 -*-
"""打印 font_deg_8x16（单元素数组）的点阵。"""
import io, re, os, sys
sys.stdout = io.TextIOWrapper(sys.stdout.buffer, encoding='utf-8', errors='replace')
os.chdir(r"D:\SourceCode\ESP-BMS")

t = io.open('components/lcd_display/lcd_font_data.c', encoding='utf-8').read()
m = re.search(r'const uint8_t font_deg_8x16\[1\]\[16\] = \{\s*\{(.*?)\}', t, re.S)
bs = [int(x, 16) for x in re.findall(r'0x([0-9A-Fa-f]{2})', m.group(1))]
print('=== font_deg_8x16 ° ===')
for y in range(16):
    print(''.join('#' if bs[y] & (0x80 >> x) else '.' for x in range(8)))
xs = [x for y in range(16) for x in range(8) if bs[y] & (0x80 >> x)]
ys = [y for y in range(16) for x in range(8) if bs[y] & (0x80 >> x)]
print(f'  墨迹 x {min(xs)}..{max(xs)}  y {min(ys)}..{max(ys)}')
