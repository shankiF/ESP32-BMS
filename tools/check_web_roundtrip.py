"""离线仿真「保存配置 → 重启三次 → 重新进入配置模式 → 页面回填」全流程。

检查目标：用户保存过设置，重启三次再次进入配置模式时，页面必须自动带出已保存的值。

⚠ 本脚本的重点是抓「读了却没用」这类静默失败 ——
   例如 `fill($('c0'),COLORS,c.metric_color[i])` 里 fill() 若忘了写 sel.value，
   字段确实被"读取"了，但界面上回落到第一项。只按"有没有引用 c.xxx"判断会漏掉。
"""
import json
import re
import os

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
C = open(os.path.join(ROOT, 'components', 'web_interface', 'web_interface.c'),
         encoding='utf-8').read()
H = open(os.path.join(ROOT, 'components', 'web_interface', 'www', 'index.html'),
         encoding='utf-8').read()
N = open(os.path.join(ROOT, 'components', 'nvs_config', 'nvs_config.c'),
         encoding='utf-8').read()
NH = open(os.path.join(ROOT, 'components', 'nvs_config', 'include',
                       'nvs_config.h'), encoding='utf-8').read()

OK = True


def chk(cond, msg):
    global OK
    print(('  OK   ' if cond else '  FAIL ') + msg)
    if not cond:
        OK = False


def sect(t):
    print('\n' + t)


# ---------------- 1. 固件默认值 ----------------
sect('1) 固件默认值（cfg_defaults）')
dm = re.search(r'static void cfg_defaults\(app_config_t \*c\)(.*?)\n\}', N, re.S).group(1)
defaults = dict(re.findall(r'c->(\w+)\s*=\s*([^;]+);', dm))
for k in ('bms_type', 'bottom_display', 'card_bg_color', 'scr_bg_color'):
    print('   %-16s = %s' % (k, defaults.get(k, '?').strip()))
enum = dict((n, int(v)) for n, v in re.findall(r'(UI_COLOR_\w+)\s*=\s*(\d+)', NH))
print('   UI_CARD_COLOR_DEFAULT -> %s (NAVY)' % enum.get('UI_COLOR_CARD_NAVY'))
print('   UI_BG_COLOR_DEFAULT   -> %s (VOID)' % enum.get('UI_COLOR_CARD_VOID'))

# ---------------- 2. NVS 键 ----------------
sect('2) NVS 键名一致性')
kmap = dict(re.findall(r'#define\s+(K_\w+)\s+"(\w+)"', N))
pairs = re.findall(r'(?:rd_u8|rd_u16|nvs_set_u8|nvs_set_u16|nvs_set_str|'
                   r'nvs_set_blob)\(h,\s*(K_\w+),\s*s_cfg\.(\w+)', N)
f2k = {}
for k, f in pairs:
    f2k.setdefault(f, k)
for f in ('card_bg_color', 'scr_bg_color'):
    k = f2k.get(f)
    chk(k is not None, '%-16s -> %s ("%s")' % (f, k, kmap.get(k, '?')))

# ---------------- 3. save() 提交字段 ----------------
sect('3) 网页 save() 提交 与 固件 config_from_json 接受')
sm = re.search(r'async function save\(restartToo\)\{(.*?)\n\}', H, re.S).group(1)
fe_save = re.findall(r'^\s*(\w+):', sm, re.M)
fm = re.search(r'static const char \*config_from_json\(const char \*body\)(.*?)\n\}',
               C, re.S).group(1)
fw_take = set(re.findall(r'num_get\(j,\s*"(\w+)"', fm))
fw_take |= set(re.findall(r'cJSON_GetObjectItem\(j,\s*"(\w+)"', fm))
chk(not [f for f in fe_save if f not in fw_take],
    'save() 的 %d 个字段固件全部接受' % len(fe_save))

# ---------------- 4. load() 是否真的把值写进控件 ----------------
sect('4) load() 回填有效性（关键：读了必须真的赋值）')

lm = re.search(r'async function load\(\)\{(.*?)\n\}', H, re.S).group(1)

# 4a. 辅助函数 fill() / fillBg() 是否都写了 value
fill_impl = re.search(r'function fill\([^)]*\)\{(.*?)\n\}', H, re.S).group(1)
chk('sel.value' in fill_impl, 'fill() 内部写入了 sel.value（否则选项回落第一项）')
fillbg_impl = re.search(r'function fillBg\([^)]*\)\{(.*?)\n\}', H, re.S).group(1)
chk('s.value' in fillbg_impl, 'fillBg() 内部写入了 s.value')
# option 必须先于 value 赋值
chk(fill_impl.index('innerHTML') < fill_impl.index('sel.value'),
    'fill() 顺序正确：先 innerHTML 再 value')
chk(fillbg_impl.index('innerHTML') < fillbg_impl.index('s.value'),
    'fillBg() 顺序正确：先 innerHTML 再 value')

# 4b. 逐个 select：靠 JS 填选项的，必须通过 fill/fillBg 传入值
sels = re.findall(r'<select id="(\w+)"', H)
static = {}
for m in re.finditer(r'<select id="(\w+)"[^>]*>(.*?)</select>', H, re.S):
    static[m.group(1)] = len(re.findall(r'<option', m.group(2)))


def split_args(s):
    """按顶层逗号切分实参，忽略括号内的逗号。"""
    out, cur, d = [], '', 0
    for ch in s:
        if ch in '([{':
            d += 1
        elif ch in ')]}':
            d -= 1
        if ch == ',' and d == 0:
            out.append(cur.strip())
            cur = ''
        else:
            cur += ch
    out.append(cur.strip())
    return out


def scrape_fill_calls(js):
    """抓取所有 fill(...)/fillBg(...) 调用的实参列表（支持嵌套括号与模板串）。

    ⚠ 不要用 `[^)]+` 这类正则匹配 —— fill($('m'+i),METRICS,c.metric[i]) 里
    第一实参自带括号，正则会提前截断；'c1' 这种纯字面量也会被漏掉。
    返回 [(func, [arg0, arg1, arg2]), ...]，arg 可能是动态表达式。"""
    calls = []
    for m in re.finditer(r'\bfill(Bg)?\s*\(', js):
        func = 'fillBg' if m.group(1) else 'fill'
        i, d = m.end(), 1
        while i < len(js) and d:
            if js[i] == '(':
                d += 1
            elif js[i] == ')':
                d -= 1
            i += 1
        calls.append((func, split_args(js[m.end():i - 1])))
    return calls


CALLS = scrape_fill_calls(lm)


def targets_of(arg, arg2=''):
    """把「目标选择器」实参还原成它可能命中的元素 id。
    $('x')      -> {x}
    $('m'+i)    -> 前缀 m，只认「前缀+数字」的 id（m0/m1），
                   ⚠ 不能用 el.startswith('m') 泛匹配 —— 那样 'm0' 会去抢
                   metric 循环的值，而 'c' 前缀还会篡改 c1/c2（曾踩）
    'x'         -> {x}
    ⚠ 另一个坑：fillBg('card_bg','card_bg_sw',...) 的第二实参 'card_bg_sw'
      也 startswith('card_bg')，所以纯字面量必须用**精确相等**判断。"""
    arg = arg.strip()
    m = re.match(r"^\$\('([\w]*)'\s*\+\s*[\w.]+\)$", arg)
    if m:                                     # $('m'+i) —— 拼接式
        return ('PREFIX', m.group(1))
    m = re.match(r"^\$\('(\w+)'\)$", arg)
    if m:
        return ('EXACT', m.group(1))
    m = re.match(r"^'(\w+)'$", arg)
    if m:
        return ('EXACT', m.group(1))
    return ('UNKNOWN', arg)


# 建立 id -> 回填值表达式 的映射
# 优先级：精确 id > 循环前缀 > 字面量兜底。用两阶段写入 + setdefault 保证不被改写。
exact, pref = {}, {}
for func, args in CALLS:
    if len(args) < 2:
        continue
    kind, key = targets_of(args[0], args[1])
    val = args[2] if len(args) >= 3 else None
    if kind == 'EXACT':
        exact.setdefault(key, val)
    elif kind == 'PREFIX':
        pref.setdefault(key, val)
    else:
        for a in args:
            if re.match(r"^'?\w+'?$", a):
                exact.setdefault(a.strip().strip("'"), val)

refill = {}
for el in sels:
    if el in exact:                                     # 1) 精确命中
        refill[el] = exact[el]
        continue
    for p, v in pref.items():                           # 2) 前缀+数字，如 m0/m1
        if el.startswith(p) and el[len(p):].isdigit():
            refill[el] = v
            break

sect('5) 每个 <select> 的回填路径')
print('   共抓到 %d 个 fill/fillBg 调用' % len(CALLS))
# 扫描结果选择框：**不是配置项**，选项由 renderScan() 按扫描结果动态生成
# （配置页首屏还没有设备可选），所以不走 load() 的 fill 回填。
# 单独断言它的填充路径：重建 innerHTML 后必须回写 sel.value 保留当前选择。
DYNAMIC_PICKERS = ('scan_sel', 'ctrl_scan_sel')
# ⚠ 这两个选择框在 load() 之外填充（renderScan 按扫描结果生成），所以断言要在**整页**范围内找，
#   不能在 load() 体（lm）里找 —— 否则永远 FAIL。
rsm = re.search(r'function renderScan\([^)]*\)\{(.*?)\n\}', H, re.S)
_rs = rsm.group(1) if rsm else ''
_picker_ok = ('renderScan' in H
              and re.search(r'sel\.innerHTML\s*=', _rs) is not None
              and re.search(r'sel\.value\s*=', _rs) is not None)
# 辅助选择框：**不是配置项**（不写进 NVS），选项由页面 JS 表生成，选完只填别的输入框。
# tire_size + tire_spec = 两级轮胎规格 → 轮径标定；断言它的数据与联动路径。
AUX_PICKERS = ('tire_size', 'tire_spec')


def od_calc(name):
    """按标准算法算外径 mm：公制 W/A-R、英制 W-R、电动自行车 R×W。"""
    s = name.replace('×', 'x')
    m = re.match(r'^(\d+(?:\.\d+)?)-(\d+)$', s)          # 3.50-10（英制，扁平比≈100%）
    if m:
        w, r = float(m.group(1)), int(m.group(2))
        return int((r + 2 * w) * 25.4 + 0.5)
    m = re.match(r'^(\d+)/(\d+)-(\d+)$', s)              # 90/90-13（公制）
    if m:
        w, a, r = int(m.group(1)), int(m.group(2)), int(m.group(3))
        return int(r * 25.4 + 2 * w * a / 100.0 + 0.5)
    m = re.match(r'^(\d+)x(\d+(?:\.\d+)?)$', s)          # 14x2.50（电动自行车写法）
    if m:
        r, w = int(m.group(1)), float(m.group(2))
        return int((r + 2 * w) * 25.4 + 0.5)
    return None


tire_blk = re.search(r'const TIRES\s*=\s*\{(.*?)\n\};', H, re.S)
tire_groups = {}
if tire_blk:
    body = tire_blk.group(1)
    # 按"组起点"切片，别用 .*?\]\] 收尾 —— 那样会把每组最后一行的 ']' 当 terminator 吃掉
    keys = [(m.start(), m.group(1)) for m in re.finditer(r"'(\d+)'\s*:\s*\[", body)]
    for i, (pos, g) in enumerate(keys):
        seg = body[pos:keys[i + 1][0] if i + 1 < len(keys) else len(body)]
        tire_groups[g] = re.findall(r"\['([^']+)',(\d+)\]", seg)
all_rows = [(g, nm, int(v)) for g in tire_groups for nm, v in tire_groups[g]]
chk(tire_blk is not None and len(tire_groups) == 4,
    'TIRES 分 4 组（10/12/13/14 寸）   实际=%s' % sorted(tire_groups))
chk([len(tire_groups.get(g, [])) for g in ('10', '12', '13', '14')] == [14, 16, 9, 13],
    '各组条目数 = 14 / 16 / 9 / 13   实际=%s'
    % {g: len(tire_groups.get(g, [])) for g in sorted(tire_groups)})
bad = [(g, nm, v, od_calc(nm)) for g, nm, v in all_rows if od_calc(nm) != v]
chk(not bad, '每条外径都等于按标准算法复算的值（10/12 寸实测表同样必须自洽）  不符=%s'
    % (bad[:4] if bad else '无'))
chk([v for g, nm, v in all_rows if nm == '3.50-10'] == [432],
    '外径是范围值时取最小（3.50-10 表里 432–437 → 432）')
tmm = [v for _, _, v in all_rows]
chk(bool(tmm) and min(tmm) >= 100 and max(tmm) <= 2000,
    '所有外径都落在 #wheel_mm 的 min/max(100..2000) 内   min=%s max=%s'
    % (min(tmm) if tmm else '-', max(tmm) if tmm else '-'))
chk('function buildSpec' in H and "onchange=\"pickSize" in H and "onchange=\"pickTire" in H,
    '两级联动：#tire_size 选尺寸 → buildSpec() 只列该组 → #tire_spec 填轮径')
chk('tireSync()' in lm, 'load() 里调 tireSync()（按已保存轮径对齐两级，不覆盖输入框）')
chk(re.search(r"function tireSync[\s\S]{0,400}?\$\('tire_spec'\)\.value\s*=", H) is not None,
    'tireSync() 会回写 tire_spec（表外值 → 回落"自定义"）')
# ⚠ 项目踩过的坑：DOM 桩没有 select.options，遍历它会崩 —— 辅助选择框一律遍历数据表
chk(re.search(r"function (tireSync|tireFind|pickTire|pickSize|buildSpec)[\s\S]{0,400}?\.options\b", H) is None,
    '轮胎联动函数没有遍历 select.options（sim 桩会崩）')

for el in sels:
    n = static.get(el, 0)
    val = refill.get(el)
    # 也允许直接 $('x').value= 赋值（静态 option 的下拉框常这么写）
    direct = re.search(r"\$\('%s'\)\.value\s*=" % el, lm)
    if el in DYNAMIC_PICKERS:
        chk(_picker_ok,
            '#%-12s 扫描结果选择框：由 renderScan() 动态填充并回写 value=%s'
            % (el, 'Y' if _picker_ok else 'N'))
    elif el in AUX_PICKERS:
        chk(True, '#%-12s 辅助选择框（不入库）：数据/联动路径见上面 TIRES 各项' % el)
    elif val is not None:
        chk(val.strip() not in ('', 'undefined'),
            '#%-12s 静态 %-2d option, 回填=%s  ← %s'
            % (el, n, 'Y' if val else 'N', val.strip()[:38]))
    elif direct:
        chk(True, '#%-12s 静态 %-2d option, 回填=Y  ← $(\'%s\').value=' % (el, n, el))
    else:
        chk(False, '#%-12s 静态 %d option, 未见任何回填 —— 会回落第一项' % (el, n))

# ---------------- 6. 其它表单控件（input/checkbox）也要回填 ----------------
sect('6) 非 <select> 控件的回填（input/checkbox）')
inputs = re.findall(r'<(?:input|textarea)[^>]*\sid="(\w+)"', H)
miss = []
for el in inputs:
    if el.endswith('_v'):          # 只读显示元素（如 lcd_bright_v 的数值文本）
        continue
    if el in sels:
        continue
    direct = re.search(r"\$\('%s'\)\.(?:value|checked)\s*=" % el, lm)
    if not direct:
        miss.append(el)
chk(not miss, '全部 %d 个 input 控件都有回填语句%s'
    % (len(inputs), ('' if not miss else ' —— 漏了: ' + ','.join(miss))))
for el in inputs:
    if el.endswith('_v') or el in sels:
        continue
    print('   #%-14s 回填=%s' % (el, 'Y' if not el in miss else 'N'))

# ---------------- 6b. 扫描列表的名称过滤 ----------------
# 用户报"填了名称过滤，扫描照样带出一堆无关名字"。根因不是匹配写错，而是**整条列表路径
# 压根没读过滤词**（固件 bms_scanner_on_disc 不读、/api/scan 全量回传、renderScan 全量渲染），
# 而页面文案早就写着"只影响扫描列表显示谁"。这类"字段读得到、就是没人用"静态最容易漏，
# 所以这里钉住三件：渲染真的筛、输入框真的接了重筛、两张卡各自筛各自的。
sect('6b) 扫描列表按名称过滤（页面文案承诺过的事，代码必须真做）')
chk(rsm is not None and 'nameFilterOf(key)' in _rs and 'shown' in _rs,
    'renderScan() 按当前卡的过滤词筛过再渲染（不是 items 直接进 innerHTML）')
chk(_rs.index('const f=nameFilterOf') < _rs.index('sel.innerHTML='),
    '筛在渲染之前：先算 shown 再重建 innerHTML')
chk(re.search(r'function nameFilterOf[\s\S]{0,200}?\$\(\'ctrl_name\'\)[\s\S]{0,80}\$\(\'ble_name\'\)', H) is not None,
    '控制器卡筛 #ctrl_name、BMS 卡筛 #ble_name（两张卡共用一份后端列表，各筛各的）')
chk(re.search(r"toLowerCase\(\)\.includes\(", H) is not None,
    '匹配规则 = 子串 + 大小写不敏感（与固件 bms_comm.c 的 strcasestr 同一条，'
    '否则"列表里筛得出"和"这台连得上"会不一致）')
chk(len(re.findall(r'oninput="scanRefilter\(\'(bms|ctrl)\'\)"', H)) == 2,
    '两个过滤词输入框都接了 scanRefilter：改词当场重筛，不用重扫')
chk('k.items=sorted' in _rs and 'shown' in _rs and 'k.items=shown' not in _rs,
    '★ 存的是全量 items、只渲染筛后的 shown（pickSel 要按 MAC 回查类型，只存筛后的会填错类型）')
chk(re.search(r'function scanRefilter[\s\S]{0,200}?if\(k\.items\.length\)', H) is not None,
    '没扫过时 scanRefilter 不渲染（否则首屏占位文案会被换成"已发现 0 个"）')
chk('，名称含「' in _rs and 'sorted.length' in _rs and 'shown.length' in _rs,
    '状态行同时报"发现 N 个"和"筛出 M 个"：只报一个数，用户就会把筛掉当成扫不到')
chk('(过滤词没命中任何设备)' in H,
    '筛空时的占位话说清是过滤词没命中（不是"附近没设备"）')
chk(re.search(r'function ctrlNameAuto\(\)\{[\s\S]{0,400}?scanRefilter\(\'ctrl\'\)', H) is not None,
    '选美蒂斯带出 MDS 后立刻重筛 —— 页面那句"列表立刻清爽"现在是真话')
chk('只筛「扫描」列表显示哪些设备，不影响连接' in H,
    'BMS 卡的「名称过滤」写清作用范围（此前只写长度限制，用户自然以为它管扫描）')

# ---------------- 7. 端到端数值验证 ----------------
sect('7) 端到端数值验证（保存非默认值 → 应原样回填）')
saved = {'card_bg': 10, 'scr_bg': 16, 'soc_r_pct': 15, 'lcd_bright': 60,
         'bms_type': 2, 'bottom_d': 2, 'bcolor': 5, 'pwr_max_w': 3000,
         'soc_ch': 5}
tm = re.search(r'static cJSON \*config_to_json\(void\)(.*?)\n\}', C, re.S).group(1)
api_out = set(re.findall(r'cJSON_Add\w+ToObject\(j,\s*"(\w+)"', tm))
api_out |= set(re.findall(r'cJSON_AddItemToObject\(j,\s*"(\w+)"', tm))
fe_read = set(re.findall(r'\bc\.(\w+)', lm))
for k, v in saved.items():
    chk(k in api_out and k in fe_read,
        '%-12s 保存=%-6s API=%s 回填=%s' %
        (k, v, 'Y' if k in api_out else 'N', 'Y' if k in fe_read else 'N'))

# ---------------- 8. 亮度：单位与默认值三处一致 ----------------
sect('8) 亮度显示百分比 + 默认 100% 的三处一致')
nc = open(os.path.join(ROOT, 'components', 'nvs_config', 'nvs_config.c'),
          encoding='utf-8').read()
chk('cfg_defaults 出厂默认 = 100' in nc or 'c->screen_brightness = 100;' in nc,
    'nvs_config.c 出厂默认亮度 = 100（原 80 用户反馈偏暗）')
chk("id=\"lcd_bright_v\">100%</span>" in H, '页面静态占位就是 100%（带单位、与新默认一致）')
chk(re.search(r"\$\('lcd_bright_v'\)\.textContent=\(c\.lcd_bright\?\?100\)\+'%'", H) is not None,
    "load() 兜底也是 100 且写 '%'（缺字段时不会显示成裸 80）")
chk("this.value+'%'" in H, '拖动滑杆时数字跟着带 %')
# 一次性迁移：不能"见 80 就改 100"，否则用户手动设的 80% 每次开机被顶掉
chk('#define K_BRI100' in nc
    and re.search(r'nvs_get_u8\(h, K_BRI100, &bri_migrated\)', nc) is not None
    and 'nvs_set_u8(h, K_BRI100, 1)' in nc,
    '80→100 是一次性迁移（有标记键），不是每次开机都改')

print('\n' + '=' * 54)
print('全部通过 ✓' if OK else '有失败项 ✗')
print("""
⚠ 本脚本只做**静态**检查（有没有赋值语句）。
   「读了却没真的写进控件」这类 bug 它是看不出来的（fill() 最初就是这种）——
   动态验证请跑： node tools/sim_web_refill.js
   它会用真实 DOM 桩执行 index.html 的 load()，逐项比对回填结果。""")
raise SystemExit(0 if OK else 1)
