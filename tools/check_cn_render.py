# -*- coding: utf-8 -*-
"""渲染所有上屏中文状态文本，确认无实心方块（乱码）。"""
import io, os, re, sys
from PIL import Image, ImageDraw, ImageFont

sys.stdout = io.TextIOWrapper(sys.stdout.buffer, encoding='utf-8', errors='replace')
os.chdir(r"D:\SourceCode\ESP-BMS")

# 解析字库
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
CN = A['font_cn_chars']

STRINGS = [
    "连接电池中...",
    "搜索保护板...",
    "已连接，读取数据...",
    "数据超时，重试...",
    "数据超时，重连...",
    "测试结束",
    "未配置",
    "未配置保护板",
    "连续重启3次进入配置模式",
    "靠北出品",
    "必属好嘢",
]

Z = 3
PAD = 8
fnt = ImageFont.truetype(r"C:\Windows\Fonts\consola.ttf", 14)
W = 640
H = 30 + len(STRINGS) * 22

img = Image.new("RGB", (W, H), (6, 16, 29))
d = ImageDraw.Draw(img)
d.text((PAD, 6), "上屏中文状态文本渲染检查（无方块 = 通过）", font=fnt, fill=(255, 220, 120))

missing = set()
for i, s in enumerate(STRINGS):
    y = 30 + i * 22
    x = PAD + 8
    d.text((PAD, y + 4), f"{i+1:2d}", font=fnt, fill=(110, 130, 150))
    for ch in s:
        if ord(ch) < 0x80:
            # ASCII 8x16
            idx = ord(ch) - 32
            if 0 <= idx < 95:
                bits = A['font_ascii_8x16'][0][idx]
                for yy in range(16):
                    for xx in range(8):
                        if bits[yy] & (0x80 >> xx):
                            img.putpixel((x + xx, y + yy), (200, 210, 220))
            x += 8
        elif ch == '°':
            bits = A['font_deg_8x16'][0][0]
            for yy in range(16):
                for xx in range(8):
                    if bits[yy] & (0x80 >> xx):
                        img.putpixel((x + xx, y + yy - 2), (200, 210, 220))
            x += 8
        else:
            if ch in CN:
                bits = A['font_cn_16x16'][0][CN.index(ch)]
                for yy in range(16):
                    for xx in range(16):
                        if bits[yy * 2 + (xx >> 3)] & (0x80 >> (xx & 7)):
                            img.putpixel((x + xx, y + yy), (200, 210, 220))
            else:
                missing.add(ch)
                for yy in range(16):
                    for xx in range(16):
                        img.putpixel((x + xx, y + yy), (255, 40, 40))
            x += 16
    if x > W - PAD:
        print(f"⚠ 第{i+1}行超宽: {s}")

img = img.resize((W * Z // 2, H * Z // 2), Image.NEAREST)
out = r"D:\SourceCode\ESP-BMS\analysis\cn_text_check.png"
img.save(out)
print("已生成:", out, img.size)
print("缺字:", missing if missing else "无 ✓")
