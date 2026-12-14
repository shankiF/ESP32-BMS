# -*- coding: utf-8 -*-
"""开机动画生成：GIF → RGB565 帧序列（裸二进制，EMBED_FILES 嵌入固件）

输出：
  components/lcd_display/boot_anim_panda.bin  熊猫骑车 88×88 × 12 帧（100ms/帧）
  components/lcd_display/boot_anim_moto.bin   小摩托文字 186×23 × 10 帧（裁黑边放大，240ms/帧）
  components/lcd_display/boot_anim_rabbit.bin 小兔子 88×88 × 3 帧（白底轮廓法抠图）
  components/lcd_display/boot_anim_julie.bin  julie 摩托文字（彩底抠图 + 裁边放大）
  components/lcd_display/include/boot_anim.h  尺寸/帧数常量
"""
import io, os, sys, math
sys.stdout = io.TextIOWrapper(sys.stdout.buffer, encoding='utf-8', errors='replace')
from collections import deque
from PIL import Image, ImageSequence, ImageFilter

ROOT = r"D:\SourceCode\ESP-BMS"
OUT_DIR = os.path.join(ROOT, "components", "lcd_display")
OUTH = os.path.join(OUT_DIR, "include", "boot_anim.h")

BAYER = [[0, 8, 2, 10], [12, 4, 14, 6], [3, 11, 1, 9], [15, 7, 13, 5]]

def quant(v, bits, t):
    lv = (1 << bits) - 1
    x = v / 255.0 * lv
    f = int(x)
    if f < lv and (x - f) > t:
        f += 1
    return min(f, lv)

def to565(img, x, y):
    p = img.getpixel((x, y))
    r, g, b = p[0], p[1], p[2]
    t = BAYER[y % 4][x % 4] / 16.0
    return (quant(r, 5, t) << 11) | (quant(g, 6, t) << 5) | quant(b, 5, t)

def extract_frames(path, bg, solo=False):
    """GIF → 合成后的 RGB 帧列表

    solo=False：标准累积合成（处理局部帧/透明，浏览器同款行为，适合渐变/残影类动画）
    solo=True ：每帧独立合成——适用于"贴纸式"GIF（disposal 未指定但每帧都是完整画面，
                带透明背景，累积合成会导致前后帧叠影，如熊猫骑车）"""
    im = Image.open(path)
    frames, canvas = [], Image.new("RGBA", im.size, (0, 0, 0, 0))
    for fr in ImageSequence.Iterator(im):
        rgba = fr.convert("RGBA")
        if solo:
            canvas = Image.new("RGBA", im.size, (0, 0, 0, 0))
        else:
            disposal = fr.info.get("disposal", 0)
            if frames and disposal in (2, 3):
                canvas = Image.new("RGBA", im.size, (0, 0, 0, 0))
        canvas.alpha_composite(rgba)
        flat = Image.new("RGBA", im.size, bg + (255,))
        flat.alpha_composite(canvas)
        frames.append(flat)
    return frames

def luma_alpha(frame, bg):
    """霓虹发光字（黑底实色图）→ 以亮度为 alpha 合成到指定底色：
       纯黑背景变透明（露出屏幕深蓝底），亮字/辉光按亮度保留，边缘自然过渡"""
    w, h = frame.size
    out = Image.new("RGB", (w, h))
    sp, op = frame.load(), out.load()
    for y in range(h):
        for x in range(w):
            p = sp[x, y]
            r, g, b = p[0], p[1], p[2]
            luma = 0.299 * r + 0.587 * g + 0.114 * b
            a = min(1.0, luma * 2.6 / 255.0)          # 黑→0，亮字→1，辉光渐变
            op[x, y] = (int(bg[0] + (r - bg[0]) * a),
                        int(bg[1] + (g - bg[1]) * a),
                        int(bg[2] + (b - bg[2]) * a))
    return out

def ink_bbox(frames, thr=45):
    """跨帧墨迹并集范围（霓虹字黑底 → 亮度阈值），用于裁掉四周黑边"""
    W, H = frames[0].size
    x0, y0, x1, y1 = W, H, 0, 0
    for f in frames:
        g = f.convert('L').point(lambda v: 255 if v > thr else 0)
        bb = g.getbbox()
        if bb:
            x0, y0 = min(x0, bb[0]), min(y0, bb[1])
            x1, y1 = max(x1, bb[2]), max(y1, bb[3])
    return (x0, y0, x1, y1)

def white_mask_key(frame, bg, warm_thr=4, d_thr=10.0, g_thr=8.0,
                   min_blob=150, close_r=3, grow=1):
    """白底卡通主体（**主体本身就是白色**）→ 抠掉白底、完整保留白毛。

    ⚠ 这个 GIF 是坑中坑，前三版方案都失败（记录在此，别再走回头路）：
       1. **纯颜色阈值**（离背景白远→保留）：兔子自己的白毛与背景白**同色**，
          亮部整片被当背景挖空 → 头/耳朵出现黑洞、脸黑一半。
       2. **从四边按颜色泛洪**：白背景与白毛在抗锯齿边缘**连通**，泛洪直接泄进
          兔子内部（实测吃掉了左耳 + 左脸 + 左臂），同样是"脸黑一半"。
          —— 实测证据：`y=100` 行背景 254 → 毛发 231 只有 **19 级**缓变、**无边界**。
          **按"亮度/到白色的距离"区分必然失败**。
       3. **单纯轮廓法**（`conf=max(颜色偏离, 梯度)` 二值化 + 闭运算 + 填洞）：
          初见成效，但**仍缺耳朵尖/右臂/右身** —— 因为白毛最亮处既无颜色偏离
          也无梯度，`conf` 只有 0.06~0.18，落在阈值以下 → 轮廓被啃出缺口。
          实测（frame0 `y=60`）右耳外侧 `conf` 序列 `0.15 0.18 0.10 0.06 0.06 …`

    ✅ 定案方案（**混合特征 + 连通域去噪**）：
       **关键发现**：背景是**中性白**（`R-B ∈ {0,1,2}`），而兔子是白毛但**偏暖**
       （米白/奶白，`R-B = 15~27`）。`R-B` 直方图**强烈双峰**，中间 `R-B=3,4` 是
       近空谷 —— 这条特征**与亮度解耦**，恰好覆盖"亮但暖"的失效区。
       1. `raw = (R-B >= warm_thr) | (距背景色欧氏距离 >= d_thr) | (梯度 >= g_thr)`
          —— 暖色偏/颜色偏离/描边三路取并集（暖色覆盖亮白毛，距离覆盖蓝衣阴影，梯度覆盖描边）；
       2. **连通域滤镜**：丢小于 `min_blob` 的碎块 → 除掉背景里的 JPEG 噪点白斑；
       3. **闭运算** `close_r` 连断口 → **孔洞填充**（四边泛洪标记外部，其余填实心）
          → 身体成整块实心，**内部白毛天然保留**；
       4. **膨胀** `grow` px 外扩，包住毛发柔软的抗锯齿边。

    随后：掩膜内 → alpha=1（原样保留，白毛不透明）；掩膜外 → alpha=0（露屏幕深蓝底）。

    **返回 `(RGB 图, 掩膜)`** —— 掩膜外像素在 `emit_bin` 里要**跳过抖动直接写屏幕底色**，
    否则 `to565()` 的 Bayer 抖动会给纯色背景排出棋盘格 → 实拍看到"兔子周围一圈暗色方块"。
    """
    w, h = frame.size
    rgb = frame.convert("RGB")
    sp = rgb.load()

    # 背景基准色：四角均值（该 GIF 四角一致，均接近纯白）
    corners = [sp[0, 0], sp[w - 1, 0], sp[0, h - 1], sp[w - 1, h - 1]]
    br = sum(c[0] for c in corners) / 4.0
    bgc = sum(c[1] for c in corners) / 4.0
    bb = sum(c[2] for c in corners) / 4.0

    luma = rgb.convert("L").load()

    # ---- 1. 三路混合特征（并集）----
    raw = bytearray(w * h)
    for y in range(h):
        for x in range(w):
            r, g, b = sp[x, y]
            warm = (r - b) >= warm_thr                      # 暖色偏 R-B（背景中性白≈0）
            d = ((r - br) ** 2 + (g - bgc) ** 2 + (b - bb) ** 2) ** 0.5
            far = d >= d_thr                                # 明显偏离背景白
            if 0 < x < w - 1 and 0 < y < h - 1:
                gm = math.hypot(luma[x + 1, y] - luma[x - 1, y],
                                luma[x, y + 1] - luma[x, y - 1])
            else:
                gm = 0.0
            raw[y * w + x] = 1 if (warm or far or gm >= g_thr) else 0

    # ---- 2. 连通域标记，丢弃小碎块（背景 JPEG 噪点）----
    label = [-1] * (w * h)
    sizes = []
    nlab = 0
    for i in range(w * h):
        if raw[i] and label[i] < 0:
            comp = []
            dq = deque([i])
            label[i] = nlab
            while dq:
                p = dq.popleft()
                comp.append(p)
                px, py = p % w, p // w
                for nx, ny in ((px + 1, py), (px - 1, py), (px, py + 1), (px, py - 1)):
                    if 0 <= nx < w and 0 <= ny < h:
                        q = ny * w + nx
                        if raw[q] and label[q] < 0:
                            label[q] = nlab
                            dq.append(q)
            sizes.append(len(comp))
            nlab += 1
    keep = set(i for i, s in enumerate(sizes) if s >= min_blob)
    if not keep and sizes:
        keep = {max(range(len(sizes)), key=lambda i: sizes[i])}   # 全被滤掉时保最大的

    mask = Image.new("L", (w, h))
    mp = mask.load()
    for y in range(h):
        for x in range(w):
            mp[x, y] = 255 if (raw[y * w + x] and label[y * w + x] in keep) else 0

    # ---- 3. 闭运算 + 孔洞填充 ----
    if close_r > 0:
        k = close_r * 2 + 1
        mask = mask.filter(ImageFilter.MaxFilter(k)).filter(ImageFilter.MinFilter(k))
    mkp = mask.load()
    seen = bytearray(w * h)
    dq = deque()
    for x in range(w):
        for y in (0, h - 1):
            if mkp[x, y] == 0 and not seen[y * w + x]:
                seen[y * w + x] = 1
                dq.append((x, y))
    for y in range(h):
        for x in (0, w - 1):
            if mkp[x, y] == 0 and not seen[y * w + x]:
                seen[y * w + x] = 1
                dq.append((x, y))
    while dq:
        x, y = dq.popleft()
        for nx, ny in ((x + 1, y), (x - 1, y), (x, y + 1), (x, y - 1)):
            if 0 <= nx < w and 0 <= ny < h and mkp[nx, ny] == 0 and not seen[ny * w + nx]:
                seen[ny * w + nx] = 1
                dq.append((nx, ny))
    filled = Image.new("L", (w, h))
    fp = filled.load()
    for y in range(h):
        for x in range(w):
            fp[x, y] = 0 if seen[y * w + x] else 255
    if grow > 0:
        filled = filled.filter(ImageFilter.MaxFilter(grow * 2 + 1))   # 外扩包住毛发边缘

    # ---- 4. 上屏：掩膜内保留原色，掩膜外换屏幕底色 ----
    # ---- 4. 上屏：掩膜内保留原色，掩膜外换屏幕底色 ----
    # 返回 (RGB 图, 掩膜)：掩膜外像素必须**跳过抖动**写死屏幕底色，
    # 否则 to565 的 Bayer 抖动会在纯色背景上排出棋盘格 → 实拍可见"暗色方块"。
    out = Image.new("RGB", (w, h))
    op = out.load()
    fmp = filled.load()
    for y in range(h):
        for x in range(w):
            r, g, b = sp[x, y]
            a = 1.0 if fmp[x, y] >= 128 else 0.0
            op[x, y] = (int(bg[0] + (r - bg[0]) * a),
                        int(bg[1] + (g - bg[1]) * a),
                        int(bg[2] + (b - bg[2]) * a))
    return out, filled

def chroma_key(frame, bg, bg_hue_ref):
    """彩底实色字（julie 摩托：背景色逐帧循环 紫/绿/黑/蓝…）→ 抠掉整片纯色背景。

    与 `luma_alpha` 的区别：这里背景**不是黑的**，且**逐帧变色**，
    所以每一帧都要用它自己的"四角采样色"作为背景参考色，
    按与参考色的**欧氏距离**判背景（阈值内→透明），远离参考色→保留。"""
    w, h = frame.size
    r0, g0, b0 = bg_hue_ref
    out = Image.new("RGB", (w, h))
    sp, op = frame.load(), out.load()
    for y in range(h):
        for x in range(w):
            r, g, b = sp[x, y]
            d = ((r - r0) ** 2 + (g - g0) ** 2 + (b - b0) ** 2) ** 0.5
            if d <= 40:
                a = 0.0
            elif d >= 110:
                a = 1.0
            else:
                a = (d - 40) / 70.0              # 40..110 线性过渡，保住描边
            op[x, y] = (int(bg[0] + (r - bg[0]) * a),
                        int(bg[1] + (g - bg[1]) * a),
                        int(bg[2] + (b - bg[2]) * a))
    return out

def _fix_interior_key(frame_bytes, w, h, key565):
    """键控安全修补：素材**内部**不应有恰好等于键色的像素，否则固件键控会打孔。
    从四边对键色像素泛洪 → 与边框连通的是真背景（保留键色，固件跳过）；
    内部孤立的键色像素把蓝色通道 LSB 翻转（±1/31 级，肉眼不可见）避开键色。"""
    px = [frame_bytes[i * 2] | (frame_bytes[i * 2 + 1] << 8) for i in range(w * h)]
    is_key = [v == key565 for v in px]
    if not any(is_key):
        return frame_bytes
    seen = bytearray(w * h)
    dq = deque()
    for x in range(w):
        for y in (0, h - 1):
            if is_key[y * w + x] and not seen[y * w + x]:
                seen[y * w + x] = 1; dq.append((x, y))
    for y in range(h):
        for x in (0, w - 1):
            if is_key[y * w + x] and not seen[y * w + x]:
                seen[y * w + x] = 1; dq.append((x, y))
    while dq:
        x, y = dq.popleft()
        for nx, ny in ((x + 1, y), (x - 1, y), (x, y + 1), (x, y - 1)):
            if 0 <= nx < w and 0 <= ny < h and is_key[ny * w + nx] and not seen[ny * w + nx]:
                seen[ny * w + nx] = 1; dq.append((nx, ny))
    out = bytearray(frame_bytes)
    fixed = 0
    for i in range(w * h):
        if is_key[i] and not seen[i]:          # 内部孤立键色 → 翻转蓝 LSB 避开
            v = px[i] ^ 1
            out[i * 2] = v & 0xFF
            out[i * 2 + 1] = (v >> 8) & 0xFF
            fixed += 1
    if fixed:
        print(f"    键控修补: {fixed} 个内部键色像素 → 蓝 LSB 翻转（防打孔）")
    return bytes(out)


def emit_bin(path, gif_path, w, h, bg, step=1, key='none', crop=None, solo=False):
    """key: 'none' 原样 / 'luma' 黑底亮字 / 'white' 白底贴纸(混合特征掩膜) / 'chroma' 彩底循环

    ⚠ `key='white'` 时掩膜外像素**写死屏幕底色、跳过抖动**：
      `to565()` 的 Bayer 抖动会让纯色背景出现棋盘格，实拍就是"兔子周围一圈暗方块"。
    """
    rgb_bg = tuple(bg[:3])
    bg565 = ((rgb_bg[0] >> 3) << 11) | ((rgb_bg[1] >> 2) << 5) | (rgb_bg[2] >> 3)
    frames = extract_frames(gif_path, rgb_bg, solo=solo)
    picked = frames[::step]
    if crop:
        picked = [f.crop(crop) for f in picked]
    data = bytearray()
    for f in picked:
        f = f.resize((w, h), Image.LANCZOS).convert("RGB")
        mask = None
        if key == 'luma':
            src = luma_alpha(f, rgb_bg)
        elif key == 'white':
            src, mask = white_mask_key(f, rgb_bg)
        elif key == 'chroma':
            # 用当前帧「左上角」采样色作为背景参考（背景是整片纯色）
            ref = f.convert("RGB").getpixel((0, 0))
            src = chroma_key(f, rgb_bg, ref)
        else:
            src = f.convert("RGB")
        fdata = bytearray()
        if mask is not None:                       # 掩膜外 → 精确底色，不抖动
            mp = mask.load()
            for y in range(h):
                for x in range(w):
                    v = bg565 if mp[x, y] < 128 else to565(src, x, y)
                    fdata += v.to_bytes(2, "little")
        else:
            for y in range(h):
                for x in range(w):
                    v = to565(src, x, y)
                    fdata += v.to_bytes(2, "little")
        # 键控安全：内部孤立键色像素挪开（固件 lcd_draw_img565_key 按 bg565 键控）
        data += _fix_interior_key(bytes(fdata), w, h, bg565)
    with open(path, "wb") as fp:
        fp.write(data)
    print(f"{os.path.basename(path)}: {len(picked)} 帧 {w}x{h} = {len(data)} bytes (key={key})")
    return len(picked)

PANDA_W, PANDA_H, PANDA_STEP = 88, 88, 1
# 小摩托：源 GIF 800×200 四周大量黑边，实际文字仅约 462×51。
# 裁掉黑边后放大到熊猫右侧可用宽度（屏宽 320：熊猫 32..120，间隙 6 → 文字 126..312）
MOTO_W, MOTO_STEP, MOTO_PAD = 186, 3, 4
# ⚠ 动画内嵌底色必须 = 固件**实际清屏色**，否则 tile 周围会出现一圈可见的暗色方块。
# 历史教训：这里曾写 LCD_COLOR_BG(0x0083 #06101D)，但 2026-09-22 底色可配改版后
# 默认清屏色是 scr_bg → LCD_COLOR_CARD_VOID(0x00A5 #00142C)，蓝色通道差 17，
# 实拍/预览都能看到 tile 方块。改 scr_bg 默认值时**必须同步这里**。
# 固件侧 lcd_draw_boot_anim() 同时按 LCD_COLOR_CARD_VOID 键控跳过，双保险。
SCR_BG_565 = 0x00A5                                   # LCD_COLOR_CARD_VOID
BG = (((SCR_BG_565 >> 11) & 0x1F) * 255 // 31,      # -> (0, 20, 41)
      ((SCR_BG_565 >> 5) & 0x3F) * 255 // 63,
      (SCR_BG_565 & 0x1F) * 255 // 31)

# 熊猫骑车：88×88，全部 12 帧，背景=屏幕底色；贴纸式 GIF，每帧独立合成（否则前后帧叠影）
panda_n = emit_bin(os.path.join(OUT_DIR, "boot_anim_panda.bin"),
                   os.path.join(ROOT, "tools", "assets", "panda.gif"),
                   PANDA_W, PANDA_H, BG, step=PANDA_STEP, solo=True)

# 小摩托文字：先取帧并按墨迹并集裁黑边（留 PAD 辉光过渡），等比放大到 MOTO_W 宽
_moto_frames = extract_frames(os.path.join(ROOT, "tools", "assets", "moto.gif"), BG)[::MOTO_STEP]
_bx0, _by0, _bx1, _by1 = ink_bbox(_moto_frames)
_crop = (max(0, _bx0 - MOTO_PAD), max(0, _by0 - MOTO_PAD),
         min(_moto_frames[0].width, _bx1 + MOTO_PAD), min(_moto_frames[0].height, _by1 + MOTO_PAD))
_cw, _ch = _crop[2] - _crop[0], _crop[3] - _crop[1]
MOTO_H = max(1, round(MOTO_W * _ch / _cw))
print(f"moto 墨迹并集 bbox=({_bx0},{_by0})-({_bx1},{_by1}) 裁剪={_crop} ({_cw}x{_ch}) → {MOTO_W}x{MOTO_H}")
# 亮度抠图去黑底，露出屏幕深蓝底
moto_n = emit_bin(os.path.join(OUT_DIR, "boot_anim_moto.bin"),
                  os.path.join(ROOT, "tools", "assets", "moto.gif"),
                  MOTO_W, MOTO_H, BG, step=MOTO_STEP, key='luma', crop=_crop)

MOTO_X = 126    # 320 - 186 - 8 右边距；与熊猫(32+88=120)间隙 6

# ---------- 小兔子（新增）：左侧卡通兔 + 右侧 julie 摩托彩字 ----------
# 兔子源图 240×240 白底，共 3 帧；贴纸式（每帧完整画面）→ solo=True
RABBIT_W, RABBIT_H, RABBIT_STEP = 88, 88, 1
rabbit_n = emit_bin(os.path.join(OUT_DIR, "boot_anim_rabbit.bin"),
                    os.path.join(ROOT, "tools", "assets", "rabbit.gif"),
                    RABBIT_W, RABBIT_H, BG, step=RABBIT_STEP, key='white', solo=True)

# julie 摩托彩字：1035×266 白/彩底循环，先裁墨迹边，再按欧氏距离抠背景
JULIE_W, JULIE_STEP, JULIE_PAD = 186, 4, 2
_julie_frames = extract_frames(os.path.join(ROOT, "tools", "assets", "julie_moped.gif"), BG)
# julie 的"墨迹"= 与左上角背景色不同的像素（背景逐帧变色，不能只按亮度）
def _nonbg_bbox(frames, tol=40, ref_frame=20):
    f0 = frames[min(ref_frame, len(frames) - 1)].convert("RGB")
    r0, g0, b0 = f0.getpixel((0, 0))
    W, H = f0.size
    x0, y0, x1, y1 = W, H, 0, 0
    for f in frames:
        rgb = f.convert("RGB")
        for y in range(H):
            for x in range(W):
                r, g, b = rgb.getpixel((x, y))
                if ((r - r0) ** 2 + (g - g0) ** 2 + (b - b0) ** 2) ** 0.5 > tol:
                    x0, y0 = min(x0, x), min(y0, y)
                    x1, y1 = max(x1, x + 1), max(y1, y + 1)
    return (x0, y0, x1, y1)

_jb = _nonbg_bbox(_julie_frames)
_jcrop = (max(0, _jb[0] - JULIE_PAD), max(0, _jb[1] - JULIE_PAD),
          min(_julie_frames[0].width, _jb[2] + JULIE_PAD),
          min(_julie_frames[0].height, _jb[3] + JULIE_PAD))
_jcw, _jch = _jcrop[2] - _jcrop[0], _jcrop[3] - _jcrop[1]
JULIE_H = max(1, round(JULIE_W * _jch / _jcw))
print(f"julie 非背景 bbox=({_jb[0]},{_jb[1]})-({_jb[2]},{_jb[3]}) 裁剪={_jcrop} ({_jcw}x{_jch}) → {JULIE_W}x{JULIE_H}")
julie_n = emit_bin(os.path.join(OUT_DIR, "boot_anim_julie.bin"),
                   os.path.join(ROOT, "tools", "assets", "julie_moped.gif"),
                   JULIE_W, JULIE_H, BG, step=JULIE_STEP, key='chroma', crop=_jcrop)

JULIE_X = 320 - JULIE_W - 8    # 右边距 8，与兔子(32+88=120)间隙 6
RABBIT_X = 32                  # 与熊猫同 x，保持三种动画的左列对齐

with io.open(OUTH, "w", encoding="utf-8") as f:
    f.write("/* 自动生成：tools/gen_boot_anim.py — 请勿手改 */\n#pragma once\n\n#include <stdint.h>\n\n")
    f.write(f"#define BOOT_PANDA_W      {PANDA_W}\n")
    f.write(f"#define BOOT_PANDA_H      {PANDA_H}\n")
    f.write(f"#define BOOT_PANDA_FRAMES {panda_n}\n")
    f.write(f"#define BOOT_MOTO_W       {MOTO_W}\n")
    f.write(f"#define BOOT_MOTO_H       {MOTO_H}\n")
    f.write(f"#define BOOT_MOTO_FRAMES  {moto_n}\n")
    f.write(f"#define BOOT_RABBIT_W       {RABBIT_W}\n")
    f.write(f"#define BOOT_RABBIT_H       {RABBIT_H}\n")
    f.write(f"#define BOOT_RABBIT_FRAMES  {rabbit_n}\n")
    f.write(f"#define BOOT_JULIE_W        {JULIE_W}\n")
    f.write(f"#define BOOT_JULIE_H        {JULIE_H}\n")
    f.write(f"#define BOOT_JULIE_FRAMES   {julie_n}\n")
    f.write("/* 屏幕布局：左列 x=32（三张动画共用），右侧文字 x=126 / %d */\n" % JULIE_X)
    f.write("/* 开机画面选择（NVS boot_anim）：0=关闭(品牌页) 1=小摩托 2=小兔子 */\n")
    f.write("#define BOOT_ANIM_OFF     0\n")
    f.write("#define BOOT_ANIM_MOTO    1\n")
    f.write("#define BOOT_ANIM_RABBIT  2\n\n")
    f.write(f"#define BOOT_PANDA_X      32\n")
    f.write(f"#define BOOT_MOTO_X      {MOTO_X}\n")
    f.write(f"#define BOOT_RABBIT_X    {RABBIT_X}\n")
    f.write(f"#define BOOT_JULIE_X     {JULIE_X}\n\n")
    f.write("const uint16_t *boot_panda_frame(int f);\n")
    f.write("const uint16_t *boot_moto_frame(int f);\n")
    f.write("const uint16_t *boot_rabbit_frame(int f);\n")
    f.write("const uint16_t *boot_julie_frame(int f);\n")

print("OK")
