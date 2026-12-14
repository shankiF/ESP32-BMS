# -*- coding: utf-8 -*-
"""生成 LCD 点阵字体 C 数组。

字库清单
--------
font_ascii_8x16   95 个 ASCII 8×16    单位字母/小字（Arial Narrow）
font_deg_8x16     1 个 °  8×16        温度专用度符号（手动绘制，与数字间隙可控）
font_ascii_12x24  95 个 ASCII 12×24   大字界面（配置模式）用（Arial Narrow）
font_num_16x32    25 个 16×32         数值数字（Bahnschrift）
font_big_48x88    12 个 48×88         SOC 大数字（Arial Bold）
font_cn_16x16     中文字库 16×16      微软雅黑（fit 模式）
font_cn_24x24     中文字库 24×24      微软雅黑（fit 模式）

中排（温度卡 + 安时卡）专用 —— 完全照《电池界面功能说明》左侧比例
--------------------------------------------------------------------
font_mid_16x22    25 个 16×22         安时数字（Bahnschrift，墨高 22，步进 16）
font_frac_12x18   25 个 12×18         安时小数位数字（墨高 14 = 整数位的 0.636，参考图如此）
font_temp_10x16   95 个 ASCII 10×16   温度两行文字（Arial Narrow，墨高 13，步进 10）
font_ah_7x16      95 个 ASCII 7×16    Ah 小字（Arial，墨高 7，步进 7 —— 参考图 pitch 7.2）
font_deg_temp_10x16                   ° 度符号（与温度文字同格）

渲染要点（血泪规则）
--------------------
1. 格子宽 = 字符推进量（lcd_num 走 16、lcd_text 走 8）：
   **墨宽必须 < 格宽**，否则相邻字符重叠（表现为"糊/粘连"）。
   所以用 `max_ink_w` 限定墨宽上限，超宽时等比缩小。
2. 墨高用 target_ink_h 精确控制，而不是放大到填满格子：
   - 数字 16×32 → 墨高 18（参考图 16.2px，卡片高 26.8px）
   - 单位 8×16  → 墨高 11（约为数字的 60%，太小会糊）
3. 阈值取 110（4× 超采样后 LANCZOS 缩放），比原来的 60 更干净，
   边缘不发毛；同时不会像 160 那样把细笔画吃掉。
"""
import os, sys, io
sys.stdout = io.TextIOWrapper(sys.stdout.buffer, encoding='utf-8', errors='replace')
from PIL import Image, ImageDraw, ImageFont

FONT_DIR = r"C:\Windows\Fonts"
ROOT     = r"D:\SourceCode\ESP-BMS"
OUT      = os.path.join(ROOT, "components", "lcd_display", "lcd_font_data.c")
OUTH     = os.path.join(ROOT, "components", "lcd_display", "include", "lcd_font_data.h")

S = 8            # 超采样倍数（越大边缘越精确、越慢）
THRESH = 110     # 二值化阈值

# 标点/符号：高度天然小于字母，不能按 ink_h 放大（否则圆点被撑成实心块）
PUNCT = set(".,:-+")

# 小数点专用目标尺寸（设备px）：参考图实测 温度 3.2×3.2 / 安时 3.5×2.5。
# 按 ink_h 走会把小圆点撑成实心块，按"只收缩"走又会缩成 1×1 看不见 —— 
# 所以给小数点单独一条路径：**指定目标墨高**，只放大到该尺寸为止。
DOT_H = {          # 字库名 -> 小数点的目标墨高（设备px）
    "font_temp_10x16":  3,
    "font_mid_16x22":   3,
    "font_num_16x32":   4,
}


def load(name, size, index=0):
    return ImageFont.truetype(os.path.join(FONT_DIR, name), size, index=index)


def digit_bottom(font, w, h, ink_h):
    """量出该字库数字 '0' 缩放后的墨迹底行（含），供小数点对齐用。

    为什么不能再用字号推算：`cap = 0.72*size` 这种经验式只对 10×16 凑巧成立，
    16×22 的 Bahnschrift 就会算出偏上 2px 的点（曾踩，见 baseline_check 报 -2）。
    直接量 '0' 的真实落点最稳，跟着 ink_h 一起变。
    """
    _, _, nh0 = render_char(font, "0", w, h, ink_h=ink_h)
    # 复算 '0' 的 oy：无 ink_h 分支时走 valign="center"
    return (h - nh0) // 2 + nh0 - 1


def render_char(font, ch, w, h, ink_h=None, max_ink_w=None, fit=False,
                valign="center", ox_extra=0, dot_h=None, base=None):
    """渲染单字符为 w×h 1bpp 位图（行主序，每行 (w+7)//8 字节，MSB 在左）。

    ink_h     目标墨迹高度（None = 按 fit 规则自动）
    max_ink_w 墨迹宽度上限（默认 w，即不得触边）
    fit       True：按 bbox 等比放大填满格子（中文方块字用）
    dot_h     小数点专用目标墨高（设备px）。None = 该字符按普通标点处理。
              参考图的小数点有 3px 见方，既不能按 ink_h 撑成实心块，
              也不能只收缩到 1×1（都会与参考图不符）。
    base      该字库数字的墨迹底行（含）。小数点据此贴基线，None 时回退字号经验式。
    """
    # 画布给足余量，避免大字号溢出被裁
    canvas_w = max(w * S, font.size) + 64
    canvas_h = h * S + 64
    img = Image.new("L", (canvas_w, canvas_h), 0)
    d = ImageDraw.Draw(img)
    d.fontmode = "1"
    d.text((16, 16), ch, font=font, fill=255)
    bbox = img.getbbox()
    if not bbox:
        return [0] * ((w + 7) // 8 * h), 0, 0
    crop = img.crop(bbox)

    if fit:
        # 中文：按 bbox 等比缩放填满格子（留 1px 边距）
        scale = min((w - 1) / crop.width, (h - 1) / crop.height)
    elif ch == "." and dot_h:
        # 小数点：放大到指定墨高（参考图有 3px 见方），再受墨宽上限约束。
        # 注意用 max() 兜底：若原字形已经比目标大，就不要再放大。
        scale = max(dot_h / crop.height, 1.0 / S)
        lim = (max_ink_w if max_ink_w is not None else (w - 1))
        if crop.width * scale > lim:
            scale = lim / crop.width
    elif ch in PUNCT:
        # 标点（. , : - +）：高度本来就小，**不能**按 ink_h 放大，
        # 否则一个小圆点会被撑成实心方块（曾踩）。
        # 只做"墨宽不超格"的等比收缩，保持与字体原始比例。
        scale = 1.0 / S
        lim = (max_ink_w if max_ink_w is not None else (w - 1))
        if crop.width * scale > lim:
            scale = lim / crop.width
    else:
        # 目标墨高 → 反推缩放
        if ink_h:
            scale = ink_h / crop.height
        else:
            scale = 1.0 / S
        nw = crop.width * scale
        lim = (max_ink_w if max_ink_w is not None else (w - 1))
        if nw > lim:                       # 墨宽超上限 → 等比整体缩小
            scale *= lim / nw
        if crop.height * scale > h - 1:    # 墨高溢出 → 再收
            scale *= (h - 1) / (crop.height * scale)

    nw = max(1, round(crop.width * scale))
    nh = max(1, round(crop.height * scale))
    # ★ 压宽保高（2026-10-08）—— **只对大写字母**：
    #   宽字母（M/W…）宽超限被**等比**缩小时高度跟着缩且没有补回，
    #   12x24 的 M 只剩 14 行（C/K 16、S 17），用户实拍 "CAR-BMS 的 M 明显比 BS 小一号"。
    #   ink_h 的语义是"墨高精确控制" → 大写压宽后把高度**非等比**竖直拉伸回 ink_h，
    #   ⚠ 宽度保持压宽后的值（不能跟着 scale 回去，否则超 max_ink_w 触邻字）；
    #   ⚠ 只限大写：小写有 x 高、标点/引号天然矮，拉到满高会严重变形（踩过：m 12 行、" 11 行）。
    if ink_h and ch.isupper() and nh < ink_h <= h - 1:
        nh = ink_h
    crop = crop.resize((nw, nh), Image.LANCZOS)

    canvas = Image.new("L", (w, h), 0)
    ox = (w - nw) // 2 + ox_extra
    if ch == ".":
        # 小数点贴基线：底行与数字 '0' 的底行齐平（参考图即如此）。
        # base 由 emit_array 用 digit_bottom() 量好后传入；量不到才退回字号经验式。
        if base is not None:
            oy = base + 1 - nh
        else:
            cap = 0.72 * font.size / S
            oy = max(0, round((h + cap) / 2.0) - nh)
    elif valign == "baseline":
        # 底对齐（单位字母与数字底部对齐用）
        oy = h - nh - max(1, round(h * 0.10))
    else:
        oy = (h - nh) // 2
        if ch in "gjpqy,;":
            oy += 1
    ox = max(0, min(w - nw, ox))
    oy = max(0, min(h - nh, oy))
    canvas.paste(crop, (ox, oy))

    px = canvas.load()
    stride = (w + 7) // 8
    data = []
    for y in range(h):
        for xb in range(stride):
            byte = 0
            for b in range(8):
                x = xb * 8 + b
                if x < w and px[x, y] >= THRESH:
                    byte |= 0x80 >> b
            data.append(byte)
    return data, nw, nh


def ink_size(data, w, h):
    """返回位图的墨迹宽高（用于自检）。"""
    stride = (w + 7) // 8
    xs = [x for y in range(h) for x in range(w) if data[y * stride + (x >> 3)] & (0x80 >> (x & 7))]
    ys = [y for y in range(h) for x in range(w) if data[y * stride + (x >> 3)] & (0x80 >> (x & 7))]
    if not xs:
        return 0, 0
    return max(xs) - min(xs) + 1, max(ys) - min(ys) + 1


# ---------------------------------------------------------------------------
# 手绘覆盖：某些字形在**窄格子里无论怎么缩放都会糊**，只能手工画点阵。
#   font_ascii_12x24 的 'W'：Arial Narrow 的 W 天生宽，被迫压到 ≤11px 墨宽后，
#   4 条斜笔在中段粘成一坨（实测下半部只剩两坨、"看不出是 W"），且比同排 H 矮一截。
#   → 手绘：12×24 格、墨迹 11×20（与 H 等宽等高）、4 条 1px 斜笔清晰分离。
#   ⚠ 不能靠"加宽"救：格宽 = 字符推进量，墨宽必须 < 格宽，加宽会让相邻字符重叠。
# ---------------------------------------------------------------------------
GLYPH_OVERRIDE = {}


def _draw_w_12x24(w=12, h=24):
    """手绘 W：顶点 x=0/5/10，底点 x=2.5/7.5，1px 斜笔。
    ⚠ 高度必须 = ink_h(17)（y3..19，与其他大写同基线）：
      v1 曾画成 20 行（y3..22），比邻居大写高出一截，用户实拍"WIFI 的 W 不匀称"。"""
    px = set()

    def seg(x0, y0, x1, y1):
        n = max(abs(x1 - x0), abs(y1 - y0), 1)
        for i in range(n + 1):
            t = i / n
            px.add((round(x0 + (x1 - x0) * t), round(y0 + (y1 - y0) * t)))

    seg(0.0, 3, 2.5, 19)      # 外左：左上 → 下
    seg(2.5, 19, 5.0, 3)      # 左下 → 中上
    seg(5.0, 3, 7.5, 19)      # 中上 → 下
    seg(7.5, 19, 10.0, 3)     # 右下 → 右上

    stride = (w + 7) // 8
    data = []
    for y in range(h):
        for xb in range(stride):
            byte = 0
            for b in range(8):
                x = xb * 8 + b
                if x < w and (x, y) in px:
                    byte |= 0x80 >> b
            data.append(byte)
    return data


GLYPH_OVERRIDE[("font_ascii_12x24", "W")] = _draw_w_12x24()


def _draw_w_8x16():
    """手绘 8×16 W：Arial Narrow 缩到 7px 宽时斜笔糊成一团（Ⓦ 图标里尤其明显）。
    ⚠ 高度必须 = ink_h(11)（y2..12，与 H 同基线）——v1 只有 10 行，比 H 矮 1 行。"""
    rows = [
        "........",
        "........",
        "#..#..#.",
        "#..#..#.",
        "#..#..#.",
        "#..#..#.",
        "#.#.#.#.",
        "#.#.#.#.",
        ".##..##.",
        ".##..##.",
        ".##..##.",
        ".##..##.",
        "..#..#..",
        "........",
        "........",
        "........",
    ]
    return [sum(1 << (7 - x) for x in range(8) if rows[y][x] == "#")
            for y in range(16)]


GLYPH_OVERRIDE[("font_ascii_8x16", "W")] = _draw_w_8x16()


def emit_array(f, name, chars, w, h, font, ink_h=None, max_ink_w=None,
               fit=False, valign="center", report=True):
    stride = (w + 7) // 8
    dot_h = DOT_H.get(name)          # 小数点目标墨高（该字库专属，见 DOT_H）
    # 小数点贴基线用：先量本字库数字 '0' 的墨迹底行，再让点对齐到同一行。
    base = digit_bottom(font, w, h, ink_h) if (dot_h and "." in chars) else None
    f.write(f"const uint8_t {name}[{len(chars)}][{stride*h}] = {{\n")
    bad = []
    for ch in chars:
        data, nw, nh = render_char(font, ch, w, h, ink_h=ink_h,
                                   max_ink_w=max_ink_w, fit=fit, valign=valign,
                                   dot_h=dot_h, base=base)
        if (name, ch) in GLYPH_OVERRIDE:          # 手绘覆盖（见上）
            data = GLYPH_OVERRIDE[(name, ch)]
        iw, ih = ink_size(data, w, h)
        lim = max_ink_w if max_ink_w is not None else w - 1
        if ch != " " and (iw == 0 or iw > lim or ih > h - 1):
            bad.append((ch, iw, ih))
        f.write("    {" + ",".join(f"0x{b:02X}" for b in data) + "}, /* " +
                (ch if ord(ch) < 128 else f"U+{ord(ch):04X}") + " */\n")
    f.write("};\n\n")
    if report and bad:
        for ch, iw, ih in bad:
            print(f"  ⚠ {name}[{ch!r}] 墨 {iw}×{ih} 越界（上限 {lim}×{h-1}）")
    return stride * h


def emit_deg(f, name, w, h, r=2.0):
    """手绘 ° 度符号：靠右上的小圆环，与左侧数字/右侧 C 都留出明确间隙。

    位置：圆环贴格子右缘、靠上。
    因为 lcd_text_cn 每字符固定推进 8px，把环放在格子右半部分，
    "7"(墨迹居中在 0..7 内偏左) 与 "°" 之间天然有空隙，
    "°" 与下一个格子里的 "C" 之间也有空隙 —— 不再粘连。

    r 圆环半径：8×16 单位字用 2.0；中排大温度字用 3.0（跟着字变大）。
    """
    canvas = [[0] * w for _ in range(h)]
    cx, cy = w - 2.5 - (r - 2.0), 2.5 + (r - 2.0)   # 圆心靠右上，随半径微调
    for y in range(h):
        for x in range(w):
            dist = ((x - cx) ** 2 + (y - cy) ** 2) ** 0.5
            if r - 0.85 <= dist <= r + 0.45:
                canvas[y][x] = 1
    stride = (w + 7) // 8
    data = []
    for y in range(h):
        for xb in range(stride):
            byte = 0
            for b in range(8):
                x = xb * 8 + b
                if x < w and canvas[y][x]:
                    byte |= 0x80 >> b
            data.append(byte)
    f.write(f"const uint8_t {name}[1][{stride*h}] = {{\n")
    f.write("    {" + ",".join(f"0x{b:02X}" for b in data) + "}, /* U+00B0 */\n")
    f.write("};\n\n")
    return data


# ---- 字符集 ----
ASCII95 = "".join(chr(c) for c in range(32, 127))

# 数值字库：数字 + 单位字母 + 符号。注意不要收录字母表全量，
# 保持数组紧凑（16×32 每字 64 字节，25 字 = 1600B）
NUM_CHARS = "0123456789%.-+:kWAhVLKMH "
BIG_CHARS = "0123456789%."

# 中文字库：必须覆盖所有会上屏的字符串！
# 扫描工具：python tools/check_cn_coverage.py
CN_CHARS = (
    # 主界面指标标签
    "电压流功率最低高平均里程剩余"
    # 状态提示（连接中/搜索/超时/重试/结束/测试）
    "连接电池中搜索保护板已读取数据超时重试结束测试未配置"
    # 【补 2026-10-09】链路状态文本（bms_comm.c 的 get_state_text 会直接上屏）：
    #   "链路无响应，重连..." / "数据中断 Ns（链路正常）" / "控制器无响应，显示电池数据" /
    #   "已连接，读取数据..."。这些字以前**不在字库里** → 屏幕画成实心方块，
    #   而 check_cn_coverage.py 只打印不失败，所以"校验全绿"把它整条漏过去了。
    "链路无响应断正常时电"
    # （2026-10-09 曾为"无人访问 N 秒后自动重启"那条文案补过 6 个汉字，
    #   2026-10-10 倒计时改成**圆环 + 数字**（用户要求不动原版面）→ 那 6 字已撤回。
    #   注意：本块里别把那几个字连写，check_boot_anim.py 会按 CN_CHARS 块查它们。）
    # 待机引导
    "连续重启次进入配置模式"
    # 配置模式界面
    "打手机网页浏览器扫码二维码地址软件版本"
    # 其它
    "默认沿参数包含识别失败错误清除写入保存成功启动扫描初始化"
    # 标点（状态文本里的逗号）、以及日志兜底字
    "，。、：（）/开用"
    # 开机品牌页
    "靠北出品必属好嘢"
)
# 去重且保持稳定顺序
_seen = set()
CN_CHARS = "".join(c for c in CN_CHARS if not (c in _seen or _seen.add(c)))

os.makedirs(os.path.dirname(OUT), exist_ok=True)
os.makedirs(os.path.dirname(OUTH), exist_ok=True)

# ---- 字体 ----
# 数字用 Bahnschrift：与参考图《电池界面功能说明》最接近，笔画匀称不糊
F_NUM   = load("bahnschrift.ttf", 18 * S)     # 16×32 数值
F_BIG   = load("arialbd.ttf",     64 * S)     # 48×88 SOC 大数字
# 单位字母用 Arial Narrow：窄体在 8px 格里放得下 V/A/M/W，不糊
F_LET   = load("ARIALN.TTF",      12 * S)     # 8×16 单位字母
F_LET24 = load("ARIALN.TTF",      18 * S)     # 12×24 大字界面
# 中文用微软雅黑（fit 模式按 bbox 放大，字号只需保证分辨率）
F_CN    = load("msyh.ttc",         12 * S)
F_CN24  = load("msyh.ttc",         24 * S)

# 中排专用（参考图左侧：温度卡两行大字 + 安时卡大数字）
# 实测：安时数字墨高 21.7 设备px、步进 15.6 -> 16×22 格子（墨宽上限 15）
F_MID   = load("bahnschrift.ttf",  22 * S)     # 16×22 安时数字
# 实测：温度数字墨高 13.6 设备px、步进 9.7 -> 10×16 格子（墨宽上限 9）
# 宽高比：参考图 8.8/13.6 = 0.647，Arial 0.655 几乎完全吻合（Narrow 只有 0.523，太窄）
F_TEMP  = load("arial.ttf",        16 * S)     # 10×16 温度文字
# Ah 小字：参考图实测（规格卡，卡高61 -> 本卡40 比例 0.656）
#   A 宽 9 -> 5.9、h 宽 7 -> 4.6、总宽 18 -> 11.8、pitch 11 -> 7.2、墨高 11 -> 7.2
# 所以要用 **7×16 格（pitch 7）**，且墨宽要够 —— Arial Narrow 只给 5px 宽的 A，太瘦显得稀疏；
# 改用普通 Arial（宽高比 0.655，与参考一致），墨宽上限 6 把字母撑开。
F_AH    = load("arial.ttf",        13 * S)     # 7×16 Ah 小字

print("生成字库：")
with io.open(OUT, "w", encoding="utf-8") as f:
    f.write('/* 自动生成：tools/gen_fonts.py — 请勿手改 */\n')
    f.write('#include "lcd_font_data.h"\n\n')
    emit_array(f, "font_ascii_8x16",  ASCII95, 8,  16, F_LET,
               ink_h=11, max_ink_w=7)
    emit_deg(f,   "font_deg_8x16",   8,  16)
    emit_array(f, "font_num_16x32",   NUM_CHARS, 16, 32, F_NUM,
               ink_h=18, max_ink_w=15)
    emit_array(f, "font_big_48x88",   BIG_CHARS, 48, 88, F_BIG,
               ink_h=64, max_ink_w=45)
    emit_array(f, "font_cn_16x16",    CN_CHARS, 16, 16, F_CN, fit=True)
    emit_array(f, "font_ascii_12x24", ASCII95, 12, 24, F_LET24,
               ink_h=17, max_ink_w=11)
    emit_array(f, "font_cn_24x24",    CN_CHARS, 24, 24, F_CN24, fit=True)

    # --- 中排（温度卡 + 安时卡），照参考图左侧比例 ---
    # 安时数字：16×22 格、墨高 22、步进 16 -> "54.8" 四字符 = 64px（卡宽 84，居中）
    emit_array(f, "font_mid_16x22",   NUM_CHARS, 16, 22, F_MID,
               ink_h=22, max_ink_w=15)
    # 温度两行文字：10×16 格、墨高 13、步进 10 -> "35.8°C" 6 字符 = 60px（卡宽 64）
    emit_array(f, "font_temp_10x16",  ASCII95, 10, 16, F_TEMP,
               ink_h=13, max_ink_w=9)
    # Ah 小字：墨高 7、格宽 7（pitch 与参考图一致 7.2），墨宽上限 6 让字母撑开
    emit_array(f, "font_ah_7x16",     ASCII95, 7, 16, F_AH,
               ink_h=7, max_ink_w=6)
    # 小数位数字（"54.8" 里那个 8）：参考图规格卡实测——
    #   整数位墨高 33、小数位墨高 21 -> 比值 0.636，明显小一号。
    # 所以**不能**复用 font_mid_16x22，必须单独出一个 12×18 小数字库
    #   （墨高 14 ≈ 22 × 0.636，步进 12 便于贴在小数点右侧、底部与整数位齐平）。
    emit_array(f, "font_frac_12x18",  NUM_CHARS, 12, 18, F_MID,
               ink_h=14, max_ink_w=11)
    # 中排 ° 度符号：10×16 格子，圆环靠右上
    emit_deg(f,   "font_deg_temp_10x16", 10, 16, r=3.0)

    f.write(f'const char font_num_chars[] = "{NUM_CHARS}";\n')
    f.write(f'const char font_big_chars[] = "{BIG_CHARS}";\n')
    f.write('const char font_cn_chars[] = "' + CN_CHARS + '";\n')

with io.open(OUTH, "w", encoding="utf-8") as f:
    f.write("/* 自动生成：tools/gen_fonts.py — 请勿手改 */\n#pragma once\n\n#include <stdint.h>\n\n")
    f.write("extern const uint8_t font_ascii_8x16[95][16];\n")
    f.write("extern const uint8_t font_deg_8x16[1][16];\n")
    f.write(f"extern const uint8_t font_num_16x32[{len(NUM_CHARS)}][64];\n")
    f.write(f"extern const uint8_t font_big_48x88[{len(BIG_CHARS)}][528];\n")
    f.write(f"extern const uint8_t font_cn_16x16[{len(CN_CHARS)}][32];\n")
    f.write("extern const uint8_t font_ascii_12x24[95][48];\n")
    f.write(f"extern const uint8_t font_cn_24x24[{len(CN_CHARS)}][72];\n")
    # 中排（温度卡 + 安时卡）—— 第二维 = (格宽+7)//8 * 格高，由代码算出，勿手写
    f.write("extern const uint8_t font_mid_16x22"
            f"[{len(NUM_CHARS)}][{(16+7)//8*22}];\n")
    f.write(f"extern const uint8_t font_temp_10x16[95][{(10+7)//8*16}];\n")
    f.write("extern const uint8_t font_ah_7x16[95][16];\n")
    f.write("extern const uint8_t font_frac_12x18"
            f"[{len(NUM_CHARS)}][{(12+7)//8*18}];\n")
    f.write(f"extern const uint8_t font_deg_temp_10x16[1][{(10+7)//8*16}];\n")
    f.write("extern const char font_num_chars[];\n")
    f.write("extern const char font_big_chars[];\n")
    f.write("extern const char font_cn_chars[];\n")

print(f"OK: ASCII95={len(ASCII95)} num={len(NUM_CHARS)} big={len(BIG_CHARS)} cn={len(CN_CHARS)}")
