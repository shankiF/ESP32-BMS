# -*- coding: utf-8 -*-
"""预览开机动画 bin（RGB565 裸帧）→ PNG，用于离线核对抠图/裁边效果

用法：python tools/preview_boot_anim.py <name> [name2 ...]
      name ∈ panda | moto | rabbit | julie
"""
import io, os, sys
try:
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
except Exception:
    sys.stdout = io.TextIOWrapper(sys.stdout.buffer, encoding="utf-8", errors="replace")
from PIL import Image

ROOT = r"D:\SourceCode\ESP-BMS"
OUT = os.path.join(ROOT, "analysis", "tmp", "bootprev")

SPEC = {
    # name : (bin, w, h, frames)
    "panda":  ("boot_anim_panda.bin",  88, 88, 12),
    "moto":   ("boot_anim_moto.bin",   186, 23, 10),
    "rabbit": ("boot_anim_rabbit.bin", 88, 88, 3),
    "julie":  ("boot_anim_julie.bin",  186, 23, 10),
}
# ⚠ 必须与固件 ui_scr_bg() 默认值（LCD_COLOR_CARD_VOID 0x00A5）一致，
#   否则预览里动画 tile 会与屏幕底色出现色差方块（2026-09-22 踩过）。
SCR_BG_565 = 0x00A5
SCR_BG = (((SCR_BG_565 >> 11) & 0x1F) * 255 // 31,
          ((SCR_BG_565 >> 5) & 0x3F) * 255 // 63,
          (SCR_BG_565 & 0x1F) * 255 // 31)          # (0, 20, 41) = #00142C ≈


def load(name):
    """解码 bin → 每帧 RGB 图。键色像素置为透明（模拟固件 lcd_draw_img565_key），
    返回 RGBA 列表；调用方贴到 SCR_BG 上即得到与实机一致的效果。"""
    fn, w, h, n = SPEC[name]
    p = os.path.join(ROOT, "components", "lcd_display", fn)
    raw = open(p, "rb").read()
    assert len(raw) == w * h * 2 * n, f"{name}: 大小不符 {len(raw)} != {w*h*2*n}"
    imgs = []
    for i in range(n):
        buf = raw[i * w * h * 2:(i + 1) * w * h * 2]
        im = Image.new("RGBA", (w, h), (0, 0, 0, 0))
        px = im.load()
        for y in range(h):
            for x in range(w):
                o = (y * w + x) * 2
                v = buf[o] | (buf[o + 1] << 8)
                if v == SCR_BG_565:
                    continue                     # 键控：露出底色
                r = (v >> 11) & 0x1F
                g = (v >> 5) & 0x3F
                b = v & 0x1F
                px[x, y] = (r * 255 // 31, g * 255 // 63, b * 255 // 31, 255)
        imgs.append(im)
    return imgs


def contact_sheet(name, scale=3):
    """把各帧拼成一张（横排），再放大，便于肉眼看抠图边缘"""
    imgs = load(name)
    w, h = imgs[0].size
    sheet = Image.new("RGBA", (w * len(imgs), h), SCR_BG + (255,))
    for i, im in enumerate(imgs):
        sheet.alpha_composite(im, (i * w, 0))
    return sheet.convert("RGB").resize((sheet.width * scale, sheet.height * scale), Image.NEAREST)


if __name__ == "__main__":
    os.makedirs(OUT, exist_ok=True)
    names = sys.argv[1:] or list(SPEC)
    for n in names:
        if n not in SPEC:
            print("跳过未知:", n)
            continue
        sc = 3 if SPEC[n][1] < 200 else 2
        sheet = contact_sheet(n, sc)
        p = os.path.join(OUT, f"{n}.png")
        sheet.save(p)
        print(f"{n}: {sheet.size} -> {p}")
