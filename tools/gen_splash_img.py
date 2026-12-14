# -*- coding: utf-8 -*-
"""把开机表情图转成 RGB565 C 数组（有序抖动，80×80）"""
import io, os, sys
sys.stdout = io.TextIOWrapper(sys.stdout.buffer, encoding='utf-8', errors='replace')
from PIL import Image

ROOT = r"D:\SourceCode\ESP-BMS"
SRC = os.path.join(ROOT, "tools", "assets", "splash_cat.png")
OUT = os.path.join(ROOT, "components", "lcd_display", "splash_img.c")
OUTH = os.path.join(ROOT, "components", "lcd_display", "include", "splash_img.h")

SIZE = 80
BG = (6, 16, 29)                    # LCD_COLOR_BG #06101D，透明区域合成到深蓝黑底

# 4×4 Bayer 抖动阈值 (0..15)/16
BAYER = [[0, 8, 2, 10], [12, 4, 14, 6], [3, 11, 1, 9], [15, 7, 13, 5]]

def quant(v, bits, t):
    """量化到 bits 位，frac > 阈值则进位（有序抖动）"""
    lv = (1 << bits) - 1
    x = v / 255.0 * lv
    f = int(x)
    if f < lv and (x - f) > t:
        f += 1
    return min(f, lv)

im = Image.open(SRC).convert("RGBA")
# 等比缩放后贴到 SIZE×SIZE 画布（居中），透明区合成 BG 色
im.thumbnail((SIZE, SIZE), Image.LANCZOS)
canvas = Image.new("RGBA", (SIZE, SIZE), BG + (255,))
canvas.paste(im, ((SIZE - im.width) // 2, (SIZE - im.height) // 2), im)
px = canvas.convert("RGB").load()

data = []
for y in range(SIZE):
    for x in range(SIZE):
        r, g, b = px[x, y]
        t = BAYER[y % 4][x % 4] / 16.0
        r5 = quant(r, 5, t)
        g6 = quant(g, 6, t)
        b5 = quant(b, 5, t)
        data.append((r5 << 11) | (g6 << 5) | b5)

with io.open(OUT, "w", encoding="utf-8") as f:
    f.write("/* 自动生成：tools/gen_splash_img.py — 请勿手改 */\n")
    f.write('#include "splash_img.h"\n\n')
    f.write(f"const uint16_t splash_img[{SIZE * SIZE}] = {{\n")
    for i in range(0, len(data), 12):
        f.write("    " + ",".join(f"0x{v:04X}" for v in data[i:i + 12]) + ",\n")
    f.write("};\n")

with io.open(OUTH, "w", encoding="utf-8") as f:
    f.write("/* 自动生成：tools/gen_splash_img.py — 请勿手改 */\n#pragma once\n\n#include <stdint.h>\n\n")
    f.write(f"#define SPLASH_IMG_W {SIZE}\n")
    f.write(f"#define SPLASH_IMG_H {SIZE}\n")
    f.write(f"extern const uint16_t splash_img[{SIZE * SIZE}];\n")

print(f"OK: splash_img {SIZE}x{SIZE} ({SIZE * SIZE * 2} bytes)")
