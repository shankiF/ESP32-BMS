# -*- coding: utf-8 -*-
"""列出真正会上 LCD 的中文字符串（ui_main.c / bms_comm 状态文本），并检查字库覆盖。"""
import io, re, os, sys

sys.stdout = io.TextIOWrapper(sys.stdout.buffer, encoding='utf-8', errors='replace')
os.chdir(r"D:\SourceCode\ESP-BMS")

STR_RE = re.compile(r'"((?:[^"\\]|\\.)*)"')


def literals(path, strip_comments=True):
    t = io.open(path, encoding='utf-8').read()
    if strip_comments:
        t = re.sub(r'/\*.*?\*/', '', t, flags=re.S)
        t = re.sub(r'//[^\n]*', '', t)
    out = []
    for s in STR_RE.findall(t):
        if any(ord(c) > 0x2E7F for c in s):
            out.append(s)
    return out


print('=== ui_main.c 上屏中文字符串 ===')
ui = literals('components/lcd_display/ui_main.c')
for s in ui:
    print('  ', repr(s))

print()
print('=== bms_comm.c 状态文本 ===')
bc = literals('components/bms_comm/bms_comm.c')
state = [s for s in bc if any(ord(c) > 0x2E7F for c in s)]
for s in state:
    print('  ', repr(s))

# 字库覆盖
src = io.open('components/lcd_display/lcd_font_data.c', encoding='utf-8').read()
cover = set(re.search(r'const char font_cn_chars\[\] = "(.*?)";', src, re.S).group(1))

allscreen = set()
for s in ui + state:
    allscreen |= {c for c in s if ord(c) > 0x2E7F}

missing = sorted(allscreen - cover)
print()
print('=== 上屏文字缺字（会显示为实心方块） ===')
if missing:
    for ch in missing:
        print(f'  {ch}  U+{ord(ch):04X}')
else:
    print('  无')
print()
print('上屏文字总字数:', len(allscreen), ' 缺:', len(missing))
print()
print('字库中未被上屏文字使用（可清理）:', ' '.join(sorted(cover - allscreen)))
