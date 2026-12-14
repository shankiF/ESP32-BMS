# -*- coding: utf-8 -*-
"""装机预览：把某个开机画面按 320×170 的真实布局合成一张图（含左右两张元素）

用法：python tools/preview_boot_screen.py rabbit | moto
"""
import io, os, sys
try:
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
except Exception:
    sys.stdout = io.TextIOWrapper(sys.stdout.buffer, encoding="utf-8", errors="replace")
from PIL import Image
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from preview_boot_anim import load, SCR_BG

ROOT = r"D:\SourceCode\ESP-BMS"
OUT = os.path.join(ROOT, "analysis", "tmp", "bootprev")
W, H = 320, 170


def compose(kind, t):
    scr = Image.new("RGBA", (W, H), SCR_BG + (255,))
    if kind == "moto":
        pf = load("panda")[t % 12]
        mf = load("moto")[t % 10]
        scr.alpha_composite(pf, (32, H // 2 - pf.height // 2))
        scr.alpha_composite(mf, (126, H // 2 - mf.height // 2))
    elif kind == "rabbit":
        rf = load("rabbit")[t % 3]
        jf = load("julie")[t % 10]
        scr.alpha_composite(rf, (32, H // 2 - rf.height // 2))
        scr.alpha_composite(jf, (320 - jf.width - 8, H // 2 - jf.height // 2))
    return scr.convert("RGB")


if __name__ == "__main__":
    os.makedirs(OUT, exist_ok=True)
    for kind in (sys.argv[1:] or ["moto", "rabbit"]):
        frames = [compose(kind, t) for t in range(0, 10)]
        sheet = Image.new("RGB", (W, H * len(frames) + 4 * (len(frames) - 1)), (0, 0, 0))
        for i, f in enumerate(frames):
            sheet.paste(f, (0, i * (H + 4)))
        p = os.path.join(OUT, f"screen_{kind}.png")
        sheet.resize((sheet.width * 2, sheet.height * 2), Image.NEAREST).save(p)
        print(f"{kind} -> {p}")
