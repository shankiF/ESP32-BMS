# -*- coding: utf-8 -*-
"""键控安全校验：动画里 == 键色的像素必须全部与边框连通（即都是"抠掉的背景"）。
若素材内部出现孤立键色像素，固件 lcd_draw_img565_key 会在素材上打出孔洞。"""
import io, os, sys
sys.stdout = io.TextIOWrapper(sys.stdout.buffer, encoding='utf-8', errors='replace')
from collections import deque

ROOT = r"D:\SourceCode\ESP-BMS"
BD = os.path.join(ROOT, "components", "lcd_display")
KEY = 0x00A5                       # LCD_COLOR_CARD_VOID —— 固件键控色

SPEC = {
    "panda":  ("boot_anim_panda.bin",  88, 88, 12),
    "moto":   ("boot_anim_moto.bin",   186, 23, 10),
    "rabbit": ("boot_anim_rabbit.bin", 88, 88, 3),
    "julie":  ("boot_anim_julie.bin",  186, 23, 10),
}

ok = True
for name, (fn, w, h, n) in SPEC.items():
    data = open(os.path.join(BD, fn), "rb").read()
    for fi in range(n):
        base = fi * w * h * 2
        grid = [False] * (w * h)          # True == 键色
        for i in range(w * h):
            v = data[base + i * 2] | (data[base + i * 2 + 1] << 8)
            grid[i] = (v == KEY)
        total = sum(grid)
        if total == 0:
            continue
        # 从四边对键色像素泛洪
        seen = bytearray(w * h)
        dq = deque()
        for x in range(w):
            for y in (0, h - 1):
                if grid[y * w + x] and not seen[y * w + x]:
                    seen[y * w + x] = 1; dq.append((x, y))
        for y in range(h):
            for x in (0, w - 1):
                if grid[y * w + x] and not seen[y * w + x]:
                    seen[y * w + x] = 1; dq.append((x, y))
        while dq:
            x, y = dq.popleft()
            for nx, ny in ((x + 1, y), (x - 1, y), (x, y + 1), (x, y - 1)):
                if 0 <= nx < w and 0 <= ny < h and grid[ny * w + nx] and not seen[ny * w + nx]:
                    seen[ny * w + nx] = 1; dq.append((nx, ny))
        holes = [i for i in range(w * h) if grid[i] and not seen[i]]
        status = "OK " if not holes else "FAIL"
        if holes:
            ok = False
            pts = ", ".join(f"({i%w},{i//w})" for i in holes[:6])
            print(f"{status} {name} f{fi}: 键色 {total} px, 内部孤立键色(会打孔) {len(holes)} px @ {pts}")
        else:
            print(f"{status} {name} f{fi}: 键色 {total} px, 全部连通边框（无孔洞风险）")

print("\n结果:", "ALL PASS —— 键控安全" if ok else "FAIL —— 存在内部键色像素，键控会打孔")
sys.exit(0 if ok else 1)
