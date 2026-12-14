#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""check_boot_anim.py —— 开机画面（小摩托/小兔子）链路一致性校验

背景（2026-09-22）：新增「小兔子」开机画面时，`boot_anim` 从**布尔复选框**升级为
**三选枚举**（0=品牌页 1=小摩托 2=小兔子）。这类"值域扩张"最容易漏改某处，
一旦漏了就是静默失效（选了没反应 / 或永远显示第一种）。

本脚本校验整条链路一致：
    boot_anim.h(BOOT_ANIM_*) → nvs_config(校验范围/默认值) → main.c(分支)
    → ui_main.c(按类型选帧) → web_interface(JSON 透传/解析范围) → index.html(下拉)
再校验两侧的**资源/尺寸常量互相吻合**（bin 文件大小 == W*H*2*帧数）。
"""
import io, os, re, sys
sys.stdout = io.TextIOWrapper(sys.stdout.buffer, encoding="utf-8", errors="replace")

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
fail, warn = [], []


def rd(rel):
    p = os.path.join(ROOT, rel)
    if not os.path.exists(p):
        fail.append(f"文件不存在：{rel}")
        return ""
    with open(p, encoding="utf-8", errors="replace") as f:
        return f.read()


def strip_c(s):
    s = re.sub(r'/\*.*?\*/', '', s, flags=re.S)
    return re.sub(r'//[^\n]*', '', s)


print("=" * 68)
print("开机画面链路一致性校验")
print("=" * 68)

h = rd("components/lcd_display/include/boot_anim.h")
nvs_h = rd("components/nvs_config/include/nvs_config.h")
nvs_c = rd("components/nvs_config/nvs_config.c")
main_c = rd("main/main.c")
ui_c = rd("components/lcd_display/ui_main.c")
banc = strip_c(rd("components/lcd_display/boot_anim.c"))
cmake = rd("components/lcd_display/CMakeLists.txt")
web = strip_c(rd("components/web_interface/web_interface.c"))
html = rd("components/web_interface/www/index.html")

# ---------------- 1. 常量定义 ----------------
print("\n[1] BOOT_ANIM_* 常量")
consts = {}
for name in ("BOOT_ANIM_OFF", "BOOT_ANIM_MOTO", "BOOT_ANIM_RABBIT"):
    m = re.search(r'#define\s+' + name + r'\s+(\d+)', h)
    if not m:
        fail.append(f"boot_anim.h 缺少 {name}")
    else:
        consts[name] = int(m.group(1))
if consts:
    vals = sorted(consts.values())
    if vals != [0, 1, 2]:
        fail.append(f"BOOT_ANIM_* 取值应为 0/1/2，实际 {consts}")
    else:
        print(f"    OK  OFF={consts['BOOT_ANIM_OFF']} MOTO={consts['BOOT_ANIM_MOTO']} "
              f"RABBIT={consts['BOOT_ANIM_RABBIT']}")

# ---------------- 2. NVS 校验范围 + 默认值 ----------------
print("\n[2] nvs_config：校验范围与默认值")
m = re.search(r'boot_anim\s*<=\s*(\d+)', nvs_c)
if not m:
    fail.append("nvs_config.c 未找到 boot_anim 的上界校验")
elif int(m.group(1)) < 2:
    fail.append(f"nvs_config.c 校验上界 ={m.group(1)}，放不进 BOOT_ANIM_RABBIT(2)")
else:
    print(f"    OK  校验上界 <= {m.group(1)}（容得下 小兔子=2）")

m = re.search(r'c->boot_anim\s*=\s*(\d+)', nvs_c)
if not m:
    warn.append("nvs_config.c 未显式设置 boot_anim 默认值")
elif int(m.group(1)) != 0:
    fail.append(f"默认值 ={m.group(1)}，应为 0（品牌页）—— 用户要求默认不勾")
else:
    print("    OK  默认 = 0（品牌页，符合'默认不勾'要求）")

if "boot_anim" not in nvs_h:
    fail.append("nvs_config.h 缺少 boot_anim 字段")

# ---------------- 3. main.c 分支 ----------------
print("\n[3] main.c 分流")
mc = strip_c(main_c)
if "BOOT_ANIM_OFF" not in mc:
    fail.append("main.c 未用 BOOT_ANIM_OFF 判断（应 != OFF 才播动画）")
elif not re.search(r'boot_anim\s*!=\s*BOOT_ANIM_OFF', mc):
    fail.append("main.c 的 boot_anim 判定不是 '!= BOOT_ANIM_OFF'（可能漏了类型）")
else:
    print("    OK  main.c: boot_anim != BOOT_ANIM_OFF → ui_draw_boot_anim()")
if "BOOT_ANIM_RABBIT" not in mc:
    warn.append("main.c 日志未区分 rabbit/moto（仅影响可读性）")
else:
    print("    OK  main.c 日志区分 rabbit/moto")

# ---------------- 4. ui_main.c 按类型选帧 ----------------
print("\n[4] ui_main.c 按类型选帧")
uc = strip_c(ui_c)
need_ui = [
    ("BOOT_ANIM_RABBIT", "未识别小兔子类型"),
    ("boot_rabbit_frame", "未使用兔子帧访问器"),
    ("boot_julie_frame", "未使用 julie 文字帧访问器"),
    ("BOOT_RABBIT_X", "未用 BOOT_RABBIT_X 定位兔子"),
    ("BOOT_JULIE_X", "未用 BOOT_JULIE_X 定位 julie 文字"),
]
for pat, msg in need_ui:
    if pat not in uc:
        fail.append(f"ui_main.c {msg}（缺 {pat}）")
    else:
        print(f"    OK  ui_main.c 含 {pat}")
# 两种动画都要在同一个函数里，且仍走分带渲染
if "lcd_band_begin" not in uc:
    fail.append("ui_main.c 开机动画未走分带渲染（可能丢了 lcd_band_begin）")

# ---------------- 5. 帧访问器与资源 ----------------
print("\n[5] 帧访问器 ↔ 嵌入资源 ↔ 文件实际大小")
for anim in ("panda", "moto", "rabbit", "julie"):
    fn = f"boot_{anim}_frame"
    if fn not in banc:
        fail.append(f"boot_anim.c 缺少 {fn}()")
        continue
    sym = f'_binary_boot_anim_{anim}_bin_start'
    if sym not in banc:
        fail.append(f"boot_anim.c 缺少 {sym} 符号声明")
    if f"boot_anim_{anim}.bin" not in cmake:
        fail.append(f"CMakeLists.txt 未 EMBED boot_anim_{anim}.bin")
    # 尺寸常量
    up = anim.upper()
    mw = re.search(r'#define\s+BOOT_' + up + r'_W\s+(\d+)', h)
    mh = re.search(r'#define\s+BOOT_' + up + r'_H\s+(\d+)', h)
    mn = re.search(r'#define\s+BOOT_' + up + r'_FRAMES\s+(\d+)', h)
    if not (mw and mh and mn):
        fail.append(f"boot_anim.h 缺少 BOOT_{up}_W/H/FRAMES")
        continue
    w, hh, n = int(mw.group(1)), int(mh.group(1)), int(mn.group(1))
    p = os.path.join(ROOT, "components", "lcd_display", f"boot_anim_{anim}.bin")
    if not os.path.exists(p):
        fail.append(f"缺少数据文件 boot_anim_{anim}.bin（需先跑 tools/gen_boot_anim.py）")
        continue
    sz = os.path.getsize(p)
    want = w * hh * 2 * n
    if sz != want:
        fail.append(f"{anim}.bin 大小 {sz} != {w}*{hh}*2*{n}={want}")
    else:
        print(f"    OK  {anim}: {w}x{hh} x{n} 帧 = {sz} bytes（文件一致）")

# ---------------- 6. 顶层接口声明 ----------------
print("\n[6] 头文件接口声明")
for fn in ("boot_rabbit_frame", "boot_julie_frame"):
    if fn not in h:
        fail.append(f"boot_anim.h 未声明 {fn}()")
    else:
        print(f"    OK  boot_anim.h 声明 {fn}()")
_ldh = rd("components/lcd_display/include/lcd_display.h")
if "BOOT_ANIM_RABBIT" not in _ldh and "小兔子" not in _ldh:
    warn.append("lcd_display.h 的 ui_draw_boot_anim 注释未提到小兔子")

# ---------------- 7. Web 侧 ----------------
print("\n[7] Web 配置链路")
m = re.search(r'num_get\(j,\s*"boot_anim",\s*&v\)\s*&&\s*v\s*>=\s*0\s*&&\s*v\s*<=\s*(\d+)', web)
if not m:
    fail.append('web_interface.c 的 boot_anim 解析不是 0..2 范围（可能还是 `v ? 1 : 0`）')
elif int(m.group(1)) < 2:
    fail.append(f"web_interface.c 只接受 <= {m.group(1)}，选不了小兔子")
else:
    print(f"    OK  web_interface.c 接受 0..{m.group(1)}")
if 'cJSON_AddNumberToObject(j, "boot_anim"' not in web:
    fail.append("web_interface.c 未在 config_to_json 输出 boot_anim")

if 'id="boot_anim"' not in html:
    fail.append("index.html 缺少 boot_anim 控件")
else:
    blk = re.search(r'<select[^>]*id="boot_anim"[^>]*>([\s\S]*?)</select>', html)
    if not blk:
        fail.append("index.html 的 boot_anim 不是 <select>（三选应用下拉）")
    else:
        opts = dict(re.findall(r'<option value="(\d+)">([^<]*)</option>', blk.group(1)))
        if set(opts.keys()) != {"0", "1", "2"}:
            fail.append(f"index.html 下拉 option 应为 0/1/2，实际 {sorted(opts)}")
        else:
            print(f"    OK  下拉 0={opts['0']} 1={opts['1']} 2={opts['2']}")
        if "兔" not in blk.group(1):
            fail.append("index.html 下拉里没有『小兔子』选项")
if "'boot_anim').value=c.boot_anim" not in html and "boot_anim').value=c.boot_anim" not in html:
    if "$('boot_anim').value" not in html:
        fail.append("index.html load() 未回填 boot_anim")
    else:
        print("    OK  index.html load() 回填 boot_anim")
else:
    print("    OK  index.html load() 回填 boot_anim")
if "boot_anim:+$('boot_anim').value" not in html:
    fail.append("index.html save() 未按数值提交 boot_anim（可能还是 .checked?1:0）")
else:
    print("    OK  index.html save() 提交 boot_anim 数值")

# ---------------- 8. 键控安全（bin 内键色像素必须全部连通边框） ----------------
print("\n[8] 键控安全（lcd_draw_img565_key 不会打孔）")
m = re.search(r'#define\s+LCD_COLOR_CARD_VOID\s+0x([0-9A-Fa-f]{4})', _ldh)
if not m:
    fail.append("lcd_display.h 缺少 LCD_COLOR_CARD_VOID（键控色）")
else:
    key565 = int(m.group(1), 16)
    from collections import deque
    all_ok = True
    for anim in ("panda", "moto", "rabbit", "julie"):
        p = os.path.join(ROOT, "components", "lcd_display", f"boot_anim_{anim}.bin")
        if not os.path.exists(p):
            continue
        raw = open(p, "rb").read()
        mw = re.search(r'#define\s+BOOT_' + anim.upper() + r'_W\s+(\d+)', h)
        mh = re.search(r'#define\s+BOOT_' + anim.upper() + r'_H\s+(\d+)', h)
        mn = re.search(r'#define\s+BOOT_' + anim.upper() + r'_FRAMES\s+(\d+)', h)
        w, hh, n = int(mw.group(1)), int(mh.group(1)), int(mn.group(1))
        for fi in range(n):
            base = fi * w * hh * 2
            grid = [(raw[base + i * 2] | (raw[base + i * 2 + 1] << 8)) == key565
                    for i in range(w * hh)]
            if not any(grid):
                continue
            seen = bytearray(w * hh)
            dq = deque()
            for x in range(w):
                for y in (0, hh - 1):
                    if grid[y * w + x] and not seen[y * w + x]:
                        seen[y * w + x] = 1; dq.append((x, y))
            for y in range(hh):
                for x in (0, w - 1):
                    if grid[y * w + x] and not seen[y * w + x]:
                        seen[y * w + x] = 1; dq.append((x, y))
            while dq:
                x, y = dq.popleft()
                for nx, ny in ((x + 1, y), (x - 1, y), (x, y + 1), (x, y - 1)):
                    if 0 <= nx < w and 0 <= ny < hh and grid[ny * w + nx] and not seen[ny * w + nx]:
                        seen[ny * w + nx] = 1; dq.append((nx, ny))
            holes = sum(1 for i in range(w * hh) if grid[i] and not seen[i])
            if holes:
                all_ok = False
                fail.append(f"{anim} f{fi}: {holes} 个键色像素孤立于素材内部 → 键控会打孔"
                            f"（重跑 tools/gen_boot_anim.py 自动修补）")
    if all_ok:
        print(f"    OK  四个动画所有帧的键色像素(0x{key565:04X})均连通边框，键控无孔洞")

# ---------------- 9. 开机画面与蓝牙的**先后顺序**（可打断开机画面的前提） ----------------
print("\n[9] 开机画面 / 蓝牙启动顺序（连上就立刻进主界面）")
# ⚠ 必须只在 app_main 体内比位置：bms_comm_init() 的**首次**出现在 enter_config_mode()
#   （它定义在 app_main 之前），整文件 find() 会永远得出"init 在画面之前"的假结论
#   —— 探针实测过，那样这条门禁是空的。
am = re.search(r'void app_main\(void\)\s*\{(.*?)\Z', mc, re.S)
body = am.group(1) if am else ''
i_init = body.find("bms_comm_start()")      # 只有正常模式会 start
i_anim = body.find("ui_draw_boot_anim(")
i_splash = body.find("ui_draw_splash(")
if not am or i_init < 0 or i_anim < 0 or i_splash < 0:
    fail.append("app_main 体内找不到 bms_comm_start()/画面调用 → 顺序检查无从下手")
elif i_init < i_anim and i_init < i_splash:
    print("    OK  正常模式：先 bms_comm_init/start，再放开机画面（画面期间能连上）")
else:
    fail.append("app_main 里蓝牙仍在开机画面**之后**才起 → 动画那 1.5~5s 射频没开，"
                "画面永远等不到'已连上'（本次要修的正是这个）")
if mc.count("bms_comm_init()") == 2:
    print("    OK  bms_comm_init() 恰好两条互斥路径各一次（正常模式 / 配置模式）")
else:
    fail.append(f"bms_comm_init() 出现 {mc.count('bms_comm_init()')} 次 —— "
                "它不幂等（重复调会再跑 nimble_port_init），必须正常/配置各一次且互斥")
if "if (normal_mode)" in mc and "ui_boot_abort_cb done_cb" in mc:
    print("    OK  画面调用带 abort 回调（配置模式传 NULL，不提前打断）")
else:
    fail.append("main.c 没按 normal_mode 分流 / 没给画面传 abort 回调")
if "BMS_STATE_ONLINE" in mc and "boot_already_connected" in mc:
    print("    OK  打断判据 = BMS_STATE_ONLINE（与 ui_task_fn 切主界面同口径，不会闪连接屏）")
else:
    fail.append("打断判据缺失或不是 BMS_STATE_ONLINE → 画面停了主界面还没数据")
if "pdMS_TO_TICKS(2500)" not in mc:
    print("    OK  品牌页不再死等 2500ms（改为画面内部可打断的停留）")
else:
    fail.append("main.c 仍有 vTaskDelay(2500) 死等")
n_abort = len(re.findall(r"abort_cb && abort_cb\(\)\) break", uc))
if "STEP_MS  = 75" in uc and "TOTAL_MS = 1500" in uc and n_abort >= 2:
    print("    OK  动画 20 帧×75ms≈1.5s（原 25×100=2.5s），动画与品牌页两处都能提前退出")
else:
    fail.append(f"画面时长/可打断没到位（STEP_MS=75、TOTAL_MS=1500、abort 检查 {n_abort} 处）")

# ---------------- 10. 配置模式"误入保护"：30s 无人访问 → 圆环倒计时 + 重启 ----------------
def chk(cond, name, extra=''):
    """本脚本原本用 fail.append() + 手写 print，新段落条目多，包一层保持同样输出风格。
       参数顺序按 (cond, name, extra) —— 与 check_web_roundtrip.py 一致。"""
    if cond:
        print("    OK  " + name)
    else:
        msg = name + (('   ' + extra) if extra else '')
        fail.append(msg)
        print("    ✗  " + msg)


print("\n[10] 配置模式：误入保护（时长可设 60s / 5min / 常驻）+ AP 一定起得来")
wd = rd("components/web_interface/web_interface.c")
wdh = rd("components/web_interface/include/web_interface.h")
ldr = rd("components/lcd_display/lcd_draw.c")
ldh = rd("components/lcd_display/include/lcd_display.h")
nvh = rd("components/nvs_config/include/nvs_config.h")
nvc = rd("components/nvs_config/nvs_config.c")
idx = rd("components/web_interface/www/index.html")
gf = rd("tools/gen_fonts.py")

n_hit = len(re.findall(r'\bweb_note_hit\(\)', wd))
chk(n_hit >= 5, 'HTTP 命中在页面/配置/保存/诊断/控制器诊断处打点', '实际 %d 处' % n_hit)
chk('bool web_interface_has_visit(void)' in wd and 'bool web_interface_has_visit(void);' in wdh,
    'has_visit() 有实现也有导出')
chk('bool web_interface_ap_has_client(void)' in wd and 'esp_wifi_ap_get_sta_list' in wd
    and 'bool web_interface_ap_has_client(void);' in wdh,
    '★ 判据必须有"AP 已关联客户端"这条：只看 HTTP 会在用户刚连上热点时就把设备重启掉（v2.32 踩过）')
chk('void lcd_pixel(int x, int y, uint16_t color)' in ldr and 'void lcd_pixel(' in ldh,
    '驱动导出 lcd_pixel（圆环按角度逐点画，矩形/整圆表达不了）')
if am:
    chk('enter_config_mode(!not_configured)' in mc,
        '★ 只有"已配置"设备才有误入保护；未配置设备没有正常模式可回 → 会 60s 一次无限重启')
    em = re.search(r'static void enter_config_mode\(bool accidental_guard\)\s*\{(.*?)\n\}', mc, re.S)
    chk(em is not None, 'enter_config_mode(bool) 找得到（下面几条只在它的函数体里搜）')
    emb = em.group(1) if em else ''
    chk('ui_config_countdown(-1' in emb, '有人访问过 → 传 -1 把圆环擦掉')
    chk('if (!config_mode_in_use())' in emb and 'esp_restart()' in emb,
        '到点重启前再问一次（中途有人进页面/连上 AP 就不重启）')
    chk('web_interface_has_visit() || web_interface_ap_has_client()' in mc,
        '"有人在用" = 访问过网页 或 已连上 AP')
    i_ws = emb.find('web_config_start();')
    i_ble = emb.find('bms_comm_init();')
    i_gd = emb.find('if (idle_s > 0)')     # 守卫循环的入口（时长可设，见下面几条）
    chk(0 <= i_ws and 0 <= i_ble and i_ws < i_ble and 0 <= i_gd and i_ws < i_gd,
        '★ AP 先于 BLE、也先于守卫：蓝牙栈出任何问题都不该挡住 Wi-Fi')
    chk('ESP_ERROR_CHECK(bms_comm_init' not in emb and 'ESP_ERROR_CHECK(ctrl_comm_init' not in emb,
        '★ 配置模式的 BLE 初始化失败只记日志（abort() 重启的表现就是"搜不到 CAR-BMS"）。'
        '正常模式那两处仍用 ESP_ERROR_CHECK：那里没有 AP 要保，且 bms_comm_init 不幂等')
    m_win = re.search(r'#define\s+BOOT_WINDOW_MS\s+(\d+)', mc)
    m_cd = re.search(r'#define\s+CFG_IDLE_REBOOT_DEFAULT\s+(\d+)', nvh)
    chk(m_cd is not None and m_cd.group(1) == '60',
        '★ 出厂默认仍是 60 秒（默认值只有一份，在 nvs_config.h）',
        '实际 %s' % (m_cd.group(1) if m_cd else '没有这个宏'))
    chk('#define CFG_IDLE_REBOOT_S' not in mc,
        'main.c 里没有第二个 60 的副本（有两份就会"改一处漏一处"）')
    chk('cfg_idle_reboot_s' in emb and 'idle_s > 0' in emb,
        '倒计时读 cfg->cfg_idle_reboot_s；选「常驻」= 0 时整段跳过')
    chk(bool(m_win) and bool(m_cd) and int(m_win.group(1)) < int(m_cd.group(1)) * 1000,
        '重启计数清零窗口(%sms) < 默认倒计时(%ss) → 自动重启后落到正常模式，不会循环'
        % (m_win.group(1) if m_win else '?', m_cd.group(1) if m_cd else '?'))
    # 三档选项本身：网页 ↔ 固件 ↔ 校验，三处都得齐
    chk(all(x in nvh for x in ('CFG_IDLE_REBOOT_DEFAULT', 'CFG_IDLE_REBOOT_LONG',
                               'CFG_IDLE_REBOOT_NEVER')),
        '三档常量在 nvs_config.h 一处定义（60 / 300 / 0）')
    chk(re.search(r'v == CFG_IDLE_REBOOT_DEFAULT \|\| v == CFG_IDLE_REBOOT_LONG', nvc) is not None,
        '★ 校验只认这三档：不收任意秒数，手写 POST 塞 1 秒会让设备每次进配置页 1 秒后重启')
    chk('FIX(cfg_idle_reboot_s' in nvc and 'nvs_set_u16(h, K_CFG_IRD' in nvc
        and 'rd_u16(h, K_CFG_IRD' in nvc,
        '新字段走完整的读/校验/自愈/写四步（漏任何一步都会表现为"存了但重启后变回去"）')
    chk('cJSON_AddNumberToObject(j, "cfg_ird"' in wd and 'num_get(j, "cfg_ird"' in wd,
        'JSON 进出都有这一项')
    chk('<option value="60">60 秒</option>' in idx and '<option value="300">5 分钟</option>' in idx
        and '<option value="0">常驻不重启</option>' in idx,
        '网页三项与固件三档一一对应')
    chk("cfg_ird:+$('cfg_ird').value" in idx and "$('cfg_ird').value=c.cfg_ird??60" in idx,
        '保存发出去、载入回填得上（默认 60）')
chk('void ui_config_countdown(int secs, int total_s)' in uc and 'void ui_config_countdown(int secs, int total_s);' in ldh,
    '倒计时总秒数由调用方传入（不在两个模块里各抄一份宏）')
chk('if (by > y1 || by + bh <= y0) continue;' in uc,
    '只重画圆环压到的渲染带（二维码/其余文字一个像素都不碰 → 不闪）')
chk('const int gap     = 14;' in uc and 'const int lh      = tall ? 34 : 28;' in uc,
    '★ 原版面（gap 14 / 行距 28·34）保持不动：倒计时是圆环，不挤压行距')
chk('atan2f' in uc and 'LCD_COLOR_GRAY' in uc and 'swept - 0.35f' in uc,
    '环 = 暗灰轨道 + 黄色扫过 + 末端亮白（旋转感）')
chk('UI_CFG_CD_H' not in uc and 'UI_CFG_CD_H' not in ldh,
    '旧的"底部预留倒计时条"方案没有残留')
chk('static esp_err_t wifi_err_ok(esp_err_t e)' in wd,
    'AP 步骤容忍 ESP_ERR_INVALID_STATE：第二次 create 不该 abort() 掉整台设备')
for call in ('esp_netif_init()', 'esp_event_loop_create_default()', 'esp_wifi_init(&cfg)',
             'esp_wifi_start()'):
    chk('wifi_err_ok(%s)' % call in wd, 'AP 关键步骤已容忍"已经建过": %s' % call)
chk('ESP_ERROR_CHECK(esp_wifi' not in wd and 'ESP_ERROR_CHECK(esp_event_loop' not in wd
    and 'ESP_ERROR_CHECK(esp_netif' not in wd,
    'Wi-Fi 起 AP 的路径上没有 ESP_ERROR_CHECK（任何一步失败都走日志+返回）')
cn_block = re.search(r'CN_CHARS\s*=\s*\((.*?)\n\)', gf, re.S)
chk(cn_block is not None and '人后秒自访问' not in cn_block.group(1),
    '圆环只印数字 → 那 6 个汉字不需要进 CN_CHARS（注释里提到不算，只看字表本体）')

# ---------------- 结论 ----------------
print("\n" + "=" * 68)
if warn:
    print("警告：")
    for x in warn:
        print("  ! " + x)
if fail:
    print("失败：")
    for x in fail:
        print("  ✗ " + x)
    print("\n结果：FAIL")
    sys.exit(1)
print("结果：ALL PASS —— 开机画面链路一致")
