# -*- coding: utf-8 -*-
"""扫描源码/网页里所有中文字符，与字库 font_cn_chars 比对，列出缺字。

缺字会在屏幕上被 lcd_text_cn / lcd_text_cn24 画成**实心方块**（乱码方块）。

★ 这是个**门禁**（上屏缺字 → 退出码 1），不再只打印。
  以前它把网页文案和日志串一起算进"缺字"，噪音几百个 → 永远非零 → 没人看它，
  真正的缺字（bms_comm 的状态文本会被 ui_main.c 直接画到屏上）反而被淹没。
  现在只对"可能上屏"的串判成败：
    · 目录限定 SCREEN_SOURCES
    · 同一文件里的 ESP_LOGx(...) 调用整段剔除（日志走串口，不上屏）
    · 注释里的中文剔除
  其余缺字只在最后提示，不影响退出码。

⚠ 两个曾经踩过的坑：
  1) `f.startswith('components/lcd_display/')` —— Windows 的 glob 返回**反斜杠**路径，
     于是一个都没匹配上，门禁恒报"0 缺字"、假装全绿。下面统一成正斜杠。
  2) 收录范围会随代码漂移 → 有 DRIFT_WATCH 反向校验：一旦屏侧代码引用了范围外的
     文本获取函数，直接失败并提示把该目录加进 SCREEN_SOURCES。

用法: PYTHONIOENCODING=utf-8 python tools/check_cn_coverage.py
"""
import io, os, re, sys, glob

sys.stdout = io.TextIOWrapper(sys.stdout.buffer, encoding='utf-8', errors='replace')
ROOT = r"D:\SourceCode\ESP-BMS"
os.chdir(ROOT)

src = io.open('components/lcd_display/lcd_font_data.c', encoding='utf-8').read()
m = re.search(r'const char font_cn_chars\[\] = "(.*?)";', src, re.S)
if not m:
    print('找不到 font_cn_chars，字库文件结构变了 → 先修脚本')
    raise SystemExit(2)
cn_chars = m.group(1)
cover = set(cn_chars)
print(f'字库收录中文字数: {len(cn_chars)}')

STR_RE = re.compile(r'"((?:[^"\\]|\\.)*)"')
LOG_RE = re.compile(r'ESP_LOG[A-Z]\s*\(')

# 可能上屏的目录。bms_comm 必须在内：ui_main.c 用 bms_comm_get_state_text() 画连接状态。
# ctrl_comm 暂不在内（有反证）：屏侧只画 s_ctrl.gear_str，而它只可能是
#   "P/R/A/C/H/F" 或十进制数字（ctrl_comm.h:33、meidisi_gear_str、snprintf("%u")），
#   ctrl_comm_get_state_text() / apt_run_status() / apt_fault_name() 都只进串口日志和网页。
#   → 由 DRIFT_WATCH 兜住：若哪天把这些文本画上屏，本脚本会失败并要求扩范围。
SCREEN_SOURCES = ('main/', 'components/lcd_display/', 'components/bms_comm/',
                  'components/range_est/', 'components/nvs_config/')

# 文本获取函数 → 提供方目录（用于范围漂移校验）
DRIFT_WATCH = {
    'ctrl_comm_get_state_text': 'components/ctrl_comm/',
    'apt_run_status': 'components/ctrl_comm/',
    'apt_fault_name': 'components/ctrl_comm/',
}


def log_spans(body):
    """ESP_LOGx(...) 调用的字符区间（括号配平，跳过字符串/字符常量里的括号）。"""
    spans = []
    n = len(body)
    for mo in LOG_RE.finditer(body):
        j = body.index('(', mo.start())
        depth, in_str, in_chr = 0, False, False
        while j < n:
            c = body[j]
            if in_str:
                if c == '\\':
                    j += 1
                elif c == '"':
                    in_str = False
            elif in_chr:
                if c == '\\':
                    j += 1
                elif c == "'":
                    in_chr = False
            elif c == '"':
                in_str = True
            elif c == "'":
                in_chr = True
            elif c == '(':
                depth += 1
            elif c == ')':
                depth -= 1
                if depth == 0:
                    break
            j += 1
        spans.append((mo.start(), j + 1))
    return spans


def in_spans(pos, spans):
    for a, b in spans:
        if a <= pos < b:
            return True
    return False


def strip_noise(t, is_c):
    if not is_c:
        return t
    t = re.sub(r'/\*.*?\*/', '', t, flags=re.S)
    return re.sub(r'//[^\n]*', '', t)


files = []
for pat in ('main/*.c', 'main/*.h', 'components/*/*.c', 'components/*/*.h',
            'components/*/include/*.h', 'components/*/www/*.html', 'components/*/www/*.js'):
    files += [f.replace('\\', '/') for f in glob.glob(pat)]
files = sorted(set(files))

used = {}        # ch -> 出现过的所有文件（含日志/网页）
on_screen = {}   # ch -> 可能上屏的源文件
bodies = {}
for f in files:
    try:
        t = io.open(f, encoding='utf-8').read()
    except Exception:
        continue
    is_c = f.endswith(('.c', '.h'))
    body = strip_noise(t, is_c)
    if f.startswith(SCREEN_SOURCES):
        bodies[f] = body
    spans = log_spans(body) if is_c else []
    screen_file = is_c and f.startswith(SCREEN_SOURCES)
    for mo in STR_RE.finditer(body):
        is_log = screen_file and in_spans(mo.start(), spans)
        for ch in mo.group(1):
            if ord(ch) <= 0x2E7F:
                continue
            used.setdefault(ch, set()).add(f)
            if screen_file and not is_log:
                on_screen.setdefault(ch, set()).add(f)

# ---- 范围漂移校验：屏侧代码引用了范围外的文本函数 → 门禁失效，必须扩范围 ----
drift = []
for fname, body in bodies.items():
    for getter, prov in DRIFT_WATCH.items():
        if getter + '(' in body and prov not in SCREEN_SOURCES:
            drift.append(f'  {fname} 调用了 {getter}()，但 {prov} 不在 SCREEN_SOURCES → '
                         f'该目录的中文现在会上屏，请把它加进 SCREEN_SOURCES 并补字库')

missing = sorted(set(on_screen) - cover)
other_missing = sorted((set(used) - cover) - set(on_screen))
print()
if missing:
    print('=== 可能上屏但字库缺失（屏幕会显示实心方块） ===')
    for ch in missing:
        print(f'  {ch}  U+{ord(ch):04X}   <- {", ".join(sorted(on_screen[ch]))}')
else:
    print('=== 无缺字 ===')
if drift:
    print()
    print('=== 收录范围过期（缺字检查本身不可信） ===')
    for d in sorted(set(drift)):
        print(d)
print()
print(f'上屏候选字数: {len(on_screen)}   上屏缺字数: {len(missing)}')
unused = sorted(cover - set(used))
if unused:
    print(f'字库中未被任何源码引用: {" ".join(unused)}')
if other_missing:
    print(f'（另有 {len(other_missing)} 个字只出现在网页/日志里，不上屏 → 不计入门禁）')

raise SystemExit(1 if (missing or drift) else 0)
