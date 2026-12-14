# -*- coding: utf-8 -*-
"""UI 预览仿真：解析 lcd_font_data.c 的点阵数组，
按 ui_layout.c / ui_main.c 相同的布局常量渲染主界面预览 PNG。

目的：烧录前验证 (1) 字体点阵渲染正确 (2) 文字宽度不溢出卡片 (3) 布局比例。
"""
import io, os, re, sys
sys.stdout = io.TextIOWrapper(sys.stdout.buffer, encoding='utf-8', errors='replace')
from PIL import Image, ImageDraw

ROOT = r"D:\SourceCode\ESP-BMS"
SRC = os.path.join(ROOT, "components", "lcd_display", "lcd_font_data.c")

# ---------- 解析字体 C 数组 ----------
def parse_arrays(text):
    arrs = {}
    # 数组定义
    for m in re.finditer(r'const uint8_t (\w+)\[(\d+)\]\[(\d+)\] = \{(.*?)\n\};', text, re.S):
        name, rows, cols, body = m.group(1), int(m.group(2)), int(m.group(3)), m.group(4)
        vals = [int(x, 16) for x in re.findall(r'0x([0-9A-Fa-f]{2})', body)]
        assert len(vals) == rows * cols, f"{name}: {len(vals)} != {rows*cols}"
        arrs[name] = [[vals[r*cols:(r+1)*cols] for r in range(rows)], rows, cols]
    # 字符表
    for m in re.finditer(r'const char (\w+)\[\] = "(.*?)";', text):
        arrs[m.group(1)] = m.group(2)
    return arrs

with io.open(SRC, encoding='utf-8') as f:
    text = f.read()
A = parse_arrays(text)

ASCII = "".join(chr(c) for c in range(32, 127))
NUM_CHARS = A['font_num_chars']
BIG_CHARS = A['font_big_chars']
CN_CHARS = A['font_cn_chars']

# 可视高度可用命令行覆盖：python sim_ui.py 240
_arg = sys.argv[1] if len(sys.argv) > 1 else ""
H = int(_arg) if _arg.isdigit() else 170
W = 320
# 配置模式"误入保护"倒计时秒数：**从 nvs_config.h 读默认值**，别在这儿抄一份（抄了就会漂）。
# 2026-10-27 起这一档可在设置页选（60 / 300 / 常驻），预览按出厂默认画。
try:
    with io.open(os.path.join(ROOT, "components", "nvs_config", "include", "nvs_config.h"),
                 encoding='utf-8') as f:
        _nv = f.read()
    CFG_COUNTDOWN_S = int(re.search(r'#define\s+CFG_IDLE_REBOOT_DEFAULT\s+(\d+)', _nv).group(1))
except Exception as e:
    print("警告: 读不到 CFG_IDLE_REBOOT_DEFAULT，倒计时预览按 60 秒画：", e)
    CFG_COUNTDOWN_S = 60
# 预览画的是第几秒：命令行**第 2 个**参数（第 1 个是可视高度，别混）
CD_SECS = int(sys.argv[2]) if len(sys.argv) > 2 and sys.argv[2].isdigit() else 41
if CD_SECS > CFG_COUNTDOWN_S: CD_SECS = CFG_COUNTDOWN_S
COL = {
    # 底色两档，与固件 nvs_config 的 card_bg_color / scr_bg_color 对应。
    #   方块内（数值下面）= UI_COLOR_CARD_NAVY  #15416E
    #   方块外（屏幕底色）= UI_COLOR_CARD_VOID  #00142C
    # ⚠ 两档**必须不同**，否则圆角方块会整片融进背景（用户已反馈过）。
    # 这里填的是 RGB565 **解码后**的值（固件 0x120D -> (16,64,104)），
    # 不是原始 #15416E —— 模拟器要还原屏上真实观感，否则颜色会偏亮骗过眼睛。
    'BG':    (0, 20, 40),      # scr_bg  = LCD_COLOR_CARD_VOID 0x00A5 解码
    'PANEL': (16, 64, 104),    # card_bg = LCD_COLOR_CARD_NAVY 0x120D 解码
    'WHITE': (255, 255, 255),
    'GRAY':  (123, 143, 159),
    'YELLOW':(247, 255, 96),   # #F7FF60 参考图"电压"行
    'GREEN': (80, 254, 0),     # #50FE00 参考图"电流"行
    'RED':   (248, 0, 0),
    'ROSE':  (255, 118, 118),  # #FF7676 参考图"功率"行
    'CYAN':  (112, 254, 207),  # #70FECF 参考图"剩余里程"行
    'BLUE':  (0, 120, 255),
    'PINK':  (255, 0, 255),
}

img = Image.new('RGB', (W, H), COL['BG'])
d = ImageDraw.Draw(img)

def px(x, y, col):
    if 0 <= x < W and 0 <= y < H:
        img.putpixel((x, y), col)

def glyph(x, y, bits, gw, gh, stride, col):
    for row in range(gh):
        line = bits[row*stride:(row+1)*stride]
        for c in range(gw):
            if line[c >> 3] & (0x80 >> (c & 7)):
                px(x + c, y + row, col)
    return gw

def draw_text(x, y, s, col):     # ASCII 8x16
    cx = x
    for ch in s:
        glyph(cx, y, A['font_ascii_8x16'][0][ASCII.index(ch)], 8, 16, 1, col)
        cx += 8
    return cx - x

def draw_text_cn(x, y, s, col):  # 中文16x16 + ASCII 混排（° 用专用字形，与 lcd_text_cn 一致）
    cx = x
    i = 0
    while i < len(s):
        if s[i] == '°':
            glyph(cx, y, A['font_deg_8x16'][0][0], 8, 16, 1, col)
            cx += 8; i += 1
        elif ord(s[i]) < 0x80:
            glyph(cx, y, A['font_ascii_8x16'][0][ASCII.index(s[i])], 8, 16, 1, col)
            cx += 8; i += 1
        else:
            ch = s[i]
            glyph(cx, y, A['font_cn_16x16'][0][CN_CHARS.index(ch)], 16, 16, 2, col)
            cx += 16; i += 1
    return cx - x

def draw_text_cn24(x, y, s, col):  # 中文24x24 + ASCII 12x24 混排
    cx = x
    i = 0
    while i < len(s):
        if ord(s[i]) < 0x80 and s[i] in ASCII:
            glyph(cx, y, A['font_ascii_12x24'][0][ASCII.index(s[i])], 12, 24, 2, col)
            cx += 12
        else:
            glyph(cx, y, A['font_cn_24x24'][0][CN_CHARS.index(s[i])], 24, 24, 3, col)
            cx += 24
        i += 1
    return cx - x

def draw_num(x, y, s, col):      # 16x32
    cx = x
    for ch in s:
        if ch in NUM_CHARS:
            glyph(cx, y, A['font_num_16x32'][0][NUM_CHARS.index(ch)], 16, 32, 2, col)
        cx += 16
    return cx - x

def draw_big(x, y, s, col):      # 48x88
    cx = x
    for ch in s:
        if ch in BIG_CHARS:
            glyph(cx, y, A['font_big_48x88'][0][BIG_CHARS.index(ch)], 48, 88, 6, col)
        cx += 48
    return cx - x

def draw_text_mid(x, y, s, col):  # 温度文字 10x16（° 用同格专用字形）
    cx = x
    for ch in s:
        if ch == '°':
            glyph(cx, y, A['font_deg_temp_10x16'][0][0], 10, 16, 2, col)
        elif ch in ASCII:
            glyph(cx, y, A['font_temp_10x16'][0][ASCII.index(ch)], 10, 16, 2, col)
        cx += 10
    return cx - x

def draw_num_mid(x, y, s, col):   # 安时数字 16x22
    cx = x
    for ch in s:
        if ch in NUM_CHARS:
            glyph(cx, y, A['font_mid_16x22'][0][NUM_CHARS.index(ch)], 16, 22, 2, col)
        cx += 16
    return cx - x

def draw_num_frac(x, y, s, col):  # 小数位数字 12x18（墨高 14），基线对齐整数位
    cx = x
    gy = y + 5                      # 整数位墨底 y+20，小数位格内墨底行 15
    for ch in s:
        if ch in NUM_CHARS:
            glyph(cx, gy, A['font_frac_12x18'][0][NUM_CHARS.index(ch)], 12, 18, 2, col)
        cx += 12
    return cx - x

def draw_text_ah(x, y, s, col):   # Ah 小字 7x16（墨高 7，步进 7）
    cx = x
    for ch in s:
        if ch in ASCII:
            glyph(cx, y, A['font_ah_7x16'][0][ASCII.index(ch)], 7, 16, 1, col)
        cx += 7
    return cx - x

def draw_text24(x, y, s, col):   # 中文 24x24 + ASCII 12x24 混排（与 lcd_text_cn24 一致）
    cx = x
    i = 0
    while i < len(s):
        if ord(s[i]) < 0x80:
            glyph(cx, y, A['font_ascii_12x24'][0][ASCII.index(s[i])], 12, 24, 2, col)
            cx += 12; i += 1
        else:
            glyph(cx, y, A['font_cn_24x24'][0][CN_CHARS.index(s[i])], 24, 24, 3, col)
            cx += 24; i += 1
    return cx - x

def cn_w(s):
    return sum(8 if ord(c) < 0x80 else 16 for c in s)

def fill_rect(x, y, w, h, col):
    for yy in range(max(0, y), min(H, y + h)):
        for xx in range(max(0, x), min(W, x + w)):
            img.putpixel((xx, yy), col)

# ---------- 布局常量（与 ui_layout.c 一致，纵向自适应） ----------
MARGIN, COL_GAP, ROW_GAP = 4, 8, 4
LEFT_W = 152
TOP_Y = 4
MID_H, BOT_H = 40, 20
BOT_Y = H - MARGIN - BOT_H
MID_Y = BOT_Y - ROW_GAP - MID_H
TOP_H = MID_Y - ROW_GAP - TOP_Y
TEMP_W = 64
AH_W = LEFT_W - TEMP_W - 4
SIDE_W = 74
METRIC_ROW_GAP = 3
METRIC_ROW_H = (TOP_H - 2 * METRIC_ROW_GAP) // 3
PBAR_THICK = 16
right_x = MARGIN + LEFT_W + COL_GAP
right_w = W - right_x - MARGIN

# ---------- 模拟数据 ----------
SOC = 98
metrics = [("电压", "66.65V", 'YELLOW'), ("电流", "-121A", 'GREEN'), ("功率", "7998W", 'ROSE')]
bottom = ("剩余里程", "150KM", 'CYAN')
pwr, pwr_max = -7998, 10000.0      # 放电 7998W / 功率上限 10kW
cell_max, cell_min = 3.345, 3.318

def rrect(x, y, w, h, r, col):
    d.rounded_rectangle([x, y, x + w - 1, y + h - 1], radius=r, fill=col)

def draw_value(x_right, y, val, col):
    """数字 16x32 + 单位字母 8x16（与 ui_main.c draw_value 一致），右对齐；
    数字与单位间留 NUM_UNIT_GAP=4px（用户反馈太贴近）"""
    u = 0
    while u < len(val) and not val[u].isalpha():
        u += 1
    nw, uw = u*16, (len(val)-u)*8
    x = x_right - nw - uw - 4
    if u: draw_num(x, y, val[:u], col)
    if u < len(val): draw_text(x + nw + 4, y + 16, val[u:], col)
    return nw + uw + 4

METRIC_ICON = {"电压": 'V', "电流": 'A', "功率": 'W', "里程": 'R'}

# ---------- 开机动画预览（熊猫 + 小摩托，取第 1 帧，与 ui_draw_boot_anim 布局一致） ----------
if len(sys.argv) > 1 and sys.argv[1] == 'bootanim':
    def load_frames(path, w, h):
        raw = open(path, 'rb').read()
        n = len(raw) // (w * h * 2)
        out = []
        for fi in range(n):
            fr = Image.new('RGB', (w, h))
            off = fi * w * h * 2
            for yy in range(h):
                for xx in range(w):
                    v = int.from_bytes(raw[off + (yy*w+xx)*2: off + (yy*w+xx)*2 + 2], 'little')
                    fr.putpixel((xx, yy), (((v >> 11) & 0x1F) * 255 // 31,
                                           ((v >> 5) & 0x3F) * 255 // 63,
                                           (v & 0x1F) * 255 // 31))
            out.append(fr)
        return out
    hdr = {}
    for line in open(os.path.join(ROOT, "components", "lcd_display", "include", "boot_anim.h")):
        p = line.split()
        if len(p) >= 3 and p[0] == "#define" and p[2].isdigit():
            hdr[p[1]] = int(p[2])
    pf = load_frames(os.path.join(ROOT, "components", "lcd_display", "boot_anim_panda.bin"),
                     hdr["BOOT_PANDA_W"], hdr["BOOT_PANDA_H"])
    mf = load_frames(os.path.join(ROOT, "components", "lcd_display", "boot_anim_moto.bin"),
                     hdr["BOOT_MOTO_W"], hdr["BOOT_MOTO_H"])
    cy = H // 2
    img.paste(pf[0], (hdr["BOOT_PANDA_X"], cy - hdr["BOOT_PANDA_H"] // 2))
    img.paste(mf[0], (hdr["BOOT_MOTO_X"], cy - hdr["BOOT_MOTO_H"] // 2))
    out = os.path.join(ROOT, "analysis", "sim_ui_bootanim.png")
    img.save(out)
    print("已生成:", out)
    raise SystemExit(0)

# ---------- 开机品牌页（与 ui_main.c ui_draw_splash 一致：整块「图+间隙+文字」水平居中） ----------
if len(sys.argv) > 1 and sys.argv[1] in ('splash', 'selftest'):
    SIZE = 80
    cat = Image.open(os.path.join(ROOT, "tools", "assets", "splash_cat.png")).convert("RGBA")
    cat.thumbnail((SIZE, SIZE), Image.LANCZOS)
    cv = Image.new("RGBA", (SIZE, SIZE), (6, 16, 29, 255))
    cv.paste(cat, ((SIZE - cat.width) // 2, (SIZE - cat.height) // 2), cat)
    cy = H // 2
    l1, l2 = "靠北出品", "必属好嘢"
    BLOCK_W = SIZE + 12 + len(l1)*24            # 188
    img_x = (W - BLOCK_W)//2                    # 66，左右边距各 66
    img_y = cy - SIZE//2
    img.paste(cv.convert("RGB"), (img_x, img_y))
    x1 = img_x + SIZE + 12                      # 文字紧贴图右，块内不再二次居中
    draw_text_cn24(x1, cy - 30, l1, COL['CYAN'])
    draw_text_cn24(x1, cy + 4,  l2, COL['YELLOW'])
    out = os.path.join(ROOT, "analysis", "sim_ui_splash.png")
    img.save(out)
    print("已生成:", out)
    raise SystemExit(0)

# ---------- SOC 大卡片（48×88 大数字填满，% 右下角，100% 不显示 %） ----------
rrect(MARGIN, TOP_Y, LEFT_W, TOP_H, 6, COL['PANEL'])
col = COL['GREEN']
digits = str(SOC)
show_pct = SOC < 100
total_w = len(digits)*48 + (18 if show_pct else 0)
x = MARGIN + (LEFT_W - total_w)//2
dy = TOP_Y + (TOP_H - 88)//2
draw_big(x, dy, digits, col)
if show_pct:
    draw_num(x + len(digits)*48 + 2, dy + 88 - 32 - 4, "%", col)

# ---------- 温度/压差卡 + 独立安时卡（并排，中区 h=40，照参考图左侧比例） ----------
tx, tw = MARGIN, TEMP_W
rrect(tx, MID_Y, tw, MID_H, 6, COL['PANEL'])
_row_h = MID_H // 2                       # 40/2 = 20
_ty1 = MID_Y + (_row_h - 16) // 2
_ty2 = MID_Y + _row_h + (_row_h - 16) // 2
draw_text_mid(tx + 2, _ty1, "35.8°C", COL['GREEN'])
draw_text_mid(tx + 2, _ty2, "30 mV", COL['GREEN'])

ax, aw = MARGIN + TEMP_W + 4, AH_W
rrect(ax, MID_Y, aw, MID_H, 6, COL['PANEL'])
v = "54.8"
# 与固件一致：整数部分（含小数点）16x22，小数位 12x18 小一号（参考图比值 0.636）
# 整簇**右对齐**：Ah 右缘 = 小数位右缘 = 卡片右内缘 - PAD_R
ints, frac = (v[:v.index('.') + 1], v[v.index('.') + 1:]) if '.' in v else (v, "")
PAD_R = 3
nw = len(ints) * 16 + len(frac) * 12
nx = ax + aw - PAD_R - nw
if nx < ax + 2:
    nx = ax + 2
ny = MID_Y + (MID_H - 22) // 2
ex = draw_num_mid(nx, ny, ints, COL['WHITE'])
fx, fw = nx + ex, 0
if frac:
    fw = draw_num_frac(fx, ny, frac, COL['WHITE'])
ah_x = (fx + fw if fw > 0 else ax + aw - PAD_R) - 14    # "Ah" 字宽 2x7
draw_text_ah(ah_x, MID_Y + 2, "Ah", COL['WHITE'])
if nw + PAD_R + 2 > aw:
    print("警告: 安时卡溢出 %d > %d" % (nw + PAD_R + 2, aw))
if ah_x < ax + 2:
    print("警告: Ah 超出卡片左缘 %d < %d" % (ah_x, ax + 2))

# ---------- 三行数据卡片（圆角 + 圆圈图标） ----------
for i, (label, val, c) in enumerate(metrics):
    rx, ry = right_x, MARGIN + i*(METRIC_ROW_H + METRIC_ROW_GAP)
    rrect(rx, ry, right_w, METRIC_ROW_H, 6, COL['PANEL'])
    # 圆圈图标
    icx, icy = rx + 14, ry + METRIC_ROW_H//2
    d.ellipse([icx-10, icy-10, icx+10, icy+10], outline=COL[c])
    draw_text(icx - 4, icy - 8, METRIC_ICON.get(label, 'V'), COL[c])
    draw_text_cn(rx + 27, ry + (METRIC_ROW_H - 16)//2, label, COL[c])
    u = 0
    while u < len(val) and not val[u].isalpha(): u += 1
    vw = u*16 + (len(val)-u)*8
    if 27 + cn_w(label) + vw + 3 > right_w:
        print(f"警告: 卡片{i} [{label} {val}] 溢出 > {right_w}")
    draw_value(rx + right_w - 3, ry + (METRIC_ROW_H - 32)//2, val, COL[c])

# ---------- 底部宽卡片（剩余里程：无图标四字标签；其余同数据卡风格） ----------
bx, by, bw, bh = right_x, MID_Y, right_w, MID_H
rrect(bx, by, bw, bh, 6, COL['PANEL'])
label, val, cname = bottom
if label == "剩余里程":
    draw_text_cn(bx + 4, by + (bh - 16)//2, label, COL[cname])
    draw_value(bx + bw - 2, by, val, COL[cname])
else:
    icx, icy = bx + 14, by + bh//2
    d.ellipse([icx-10, icy-10, icx+10, icy+10], outline=COL[cname])
    draw_text(icx - 4, icy - 8, METRIC_ICON.get(label, 'V'), COL[cname])
    draw_text_cn(bx + 27, by + (bh - 16)//2, label, COL[cname])
    draw_value(bx + bw - 3, by, val, COL[cname])

# ---------- 功率条（单向左→右充填 + 全程暗色渐变底轨，与 ui_main.c 一致） ----------
def gradient(t):
    """t=0 绿 → 0.5 黄 → 1 红（与 ui_main.c pbar_gradient 一致）"""
    t = max(0.0, min(1.0, t))
    if t < 0.5:
        k = t*2
        return (int(k*255), int(254 - k*34), int(54*(1-k)))
    k = (t - 0.5)*2
    return (255, int(220 - k*175), int(40*(1-k)))

def dim(col):
    return tuple(v*36//100 for v in col)

bar_x, bar_w = MARGIN, LEFT_W
bar_y = BOT_Y + (BOT_H - PBAR_THICK)//2
rrect(bar_x, bar_y, bar_w, PBAR_THICK, 6, COL['PANEL'])
iw = bar_w - 4
for i in range(iw):
    fill_rect(bar_x + 2 + i, bar_y + 2, 1, PBAR_THICK - 4, dim(gradient(i/(iw-1))))
pct = min(abs(pwr)/pwr_max, 1.0)
fill_w = int(pct*iw + 0.5)
for i in range(fill_w):
    fill_rect(bar_x + 2 + i, bar_y + 2, 1, PBAR_THICK - 4, gradient(i/(iw-1)))

# ---------- MAX / MIN 单体电压圆角卡（圆圈图标 H/L + 数值） ----------
def cell_card(x, y, w, h, icon, volt, cname):
    rrect(x, y, w, h, 6, COL['PANEL'])
    icx, icy = x + 12, y + h//2
    d.ellipse([icx-8, icy-8, icx+8, icy+8], outline=COL[cname])
    draw_text(icx - 4, icy - 8, icon, COL[cname])
    s = f"{volt:.3f}"
    ty2 = y + (h - 16)//2
    draw_text(x + 22, ty2, s, COL[cname])
    draw_text(x + 22 + len(s)*8, ty2, "V", COL['GRAY'])
    if 22 + len(s)*8 + 8 > w - 2:
        print(f"警告: {'MAX' if icon=='H' else 'MIN'} 卡溢出 ({22+len(s)*8+8} > {w-2})")

cell_card(right_x, BOT_Y, SIDE_W, BOT_H, 'H', cell_max, 'BLUE')
cell_card(right_x + SIDE_W + 4, BOT_Y, right_w - SIDE_W - 4, BOT_H, 'L', cell_min, 'RED')

out = os.path.join(ROOT, "analysis", "sim_ui_main.png")
img.save(out)
print("已生成:", out)

# ---------- 连接中 / 配置模式 预览 ----------
def preview_screen(kind, path):
    im = Image.new('RGB', (W, H), COL['BG'])
    global img, d
    img, d = im, ImageDraw.Draw(im)
    if kind == 'connecting':
        s = "连接电池中..."
        draw_text_cn((W - cn_w(s))//2, 80, s, COL['WHITE'])
        s2 = "BLE Connecting"
        draw_text((W - len(s2)*8)//2, 104, s2, COL['GRAY'])
    else:
        # 配置模式：左大字文案 + 右二维码（与 ui_draw_config_mode 一致）
        # 解析 qrcode_data.c 的位图
        qr_n, qr_stride, qr_bits = 0, 0, []
        try:
            with io.open(os.path.join(ROOT, "components", "lcd_display",
                                      "qrcode_data.c"), encoding='utf-8') as f:
                qtext = f.read()
            m = re.search(r'qr_bitmap\[(\d+)\]\[(\d+)\] = \{(.*?)\n\};', qtext, re.S)
            qr_n, qr_stride = int(m.group(1)), int(m.group(2))
            vals = [int(x, 16) for x in re.findall(r'0x([0-9A-Fa-f]{2})', m.group(3))]
            qr_bits = [vals[r*qr_stride:(r+1)*qr_stride] for r in range(qr_n)]
        except Exception as e:
            print("警告: 二维码数据解析失败", e)

        qs = 4
        qw = qr_n * qs
        qx = W - qw - 8
        qy = max(6, (H - qw)//2 - 6)
        fill_rect(qx, qy, qw, qw, (255, 255, 255))
        for r in range(qr_n):
            for c in range(qr_n):
                if qr_bits and qr_bits[r][c >> 3] & (0x80 >> (c & 7)):
                    fill_rect(qx + c*qs, qy + r*qs, qs, qs, (0, 0, 0))

        tall = H >= 200
        # 版面与固件 ui_draw_config_mode **完全一致**（用户要求不动原版面）
        title_h, gap = 24, 14
        lh = 34 if tall else 28
        n_lines = 5 if tall else 4
        lx = 8
        ly = max(6, (H - (title_h + gap + n_lines * lh)) // 2)
        draw_text24(lx, ly, "WIFI配置模式", COL['GREEN'])
        ly += title_h + gap
        draw_text24(lx, ly, "打开手机WIFI", COL['WHITE'])
        ly += lh
        draw_text24(lx, ly, "连接CAR-BMS", COL['WHITE'])
        ly += lh
        draw_text24(lx, ly, "打开浏览器", COL['WHITE'])
        ly += lh
        draw_text24(lx, ly, "扫码二维码", COL['WHITE'])
        if tall:
            ly += lh
            draw_text24(lx, ly, "192.168.4.1", COL['CYAN'])

        # 倒计时圆环：与 ui_main.c 的 cfg_ring_geom / cfg_draw_ring 同一套算式
        import math
        PI2 = 2 * math.pi
        text_right = 8 + (11 * 12 if tall else 5 * 24)   # 240 屏最宽行是 IP（11×12），不是 CJK 行
        gapw = qx - text_right
        rr = max(8, min(22, gapw // 2 - 4))
        rcx = text_right + gapw // 2
        rcy = H - 40
        if rcy + rr > H - 2: rcy = H - 2 - rr
        if rcy - rr < 2:     rcy = rr + 2
        swept = (CFG_COUNTDOWN_S - CD_SECS) / float(CFG_COUNTDOWN_S) * PI2
        lin, lout = (2 * rr - 1) ** 2, (2 * rr + 1) ** 2
        for dy in range(-rr - 1, rr + 2):
            for dx in range(-rr - 1, rr + 2):
                t4 = 4 * (dx * dx + dy * dy)
                if t4 < lin or t4 > lout:
                    continue
                ang = math.atan2(dx, -dy)
                if ang < 0:
                    ang += PI2
                if ang <= swept:
                    col = COL['WHITE'] if ang > swept - 0.35 else COL['YELLOW']
                else:
                    col = COL['GRAY']
                fill_rect(rcx + dx, rcy + dy, 1, 1, col)
        nb = "%d" % CD_SECS
        draw_text(rcx - len(nb) * 4, rcy - 8, nb, COL['WHITE'])

    im.save(path)
    print("已生成:", path)

preview_screen('connecting', os.path.join(ROOT, "analysis", "sim_ui_connecting.png"))
preview_screen('config', os.path.join(ROOT, "analysis", "sim_ui_config.png"))
