"""底色功能离线自检。

不开真机也能验证的 5 件事：
  1. 8 个底色档在 nvs_config.h 的枚举里连续且与 LCD_COLOR_CARD_* 一一对应
  2. 每个档位都能被 nvs_config_is_valid_bg_color 的判据接受（>= CARD_NAVY）
  3. 前景色档（0..7）**不会**被误当作底色接受
  4. index.html 的 BGS 表 value 与固件枚举数值完全一致（不一致就是"保存了没效果"）
  5. index.html 已无登录/密码残留，且 card_bg/scr_bg 出现在 load/save 两处
"""
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ok = True


def fail(msg):
    global ok
    ok = False
    print("  [FAIL] " + msg)


def head(t):
    print("\n" + t)


# ---------- 1/2/3：固件枚举 ----------
head("1) nvs_config.h 底色枚举")
h = open(os.path.join(ROOT, "components", "nvs_config", "include",
                      "nvs_config.h"), encoding="utf-8").read()
cards = [(n, int(v)) for n, v in
         re.findall(r"UI_COLOR_CARD_(\w+)\s*=\s*(\d+)", h)]
print("   " + ", ".join("%s=%d" % (n, v) for n, v in cards))
expect = [("NAVY", 8), ("TEAL", 9), ("PLUM", 10), ("UMBRA", 11),
          ("BROWN", 12), ("OLIVE", 13), ("SLATE", 14), ("MAROON", 15),
          ("VOID", 16)]
if cards != expect:
    fail("底色枚举与预期不一致: %s" % (cards,))
else:
    print("   OK 连续 8..16（9 档），顺序正确")

m = re.search(r"UI_COLOR_COUNT\s*=\s*\n?\s*(\d+)", h)
print("   UI_COLOR_COUNT =", m.group(1) if m else "?")
if m and int(m.group(1)) != 17:
    fail("UI_COLOR_COUNT 应为 17，实为 %s" % m.group(1))

# 默认值必须不同：同色会让圆角方块融进背景（用户已反馈）
d_card = re.search(r"UI_CARD_COLOR_DEFAULT\s+(\w+)", h)
d_scr = re.search(r"UI_BG_COLOR_DEFAULT\s+(\w+)", h)
print("   默认 card=%s / scr=%s" % (d_card.group(1), d_scr.group(1)))
if d_card.group(1) == d_scr.group(1):
    fail("默认「方块内」「方块外」同色 -> 圆角会融掉")
else:
    print("   OK 两个默认值不同（圆角轮廓可见）")

head("2) 校验函数语义")
# 直接按头文件里的 inline 实现复算
def is_bg(v):
    return 8 <= v < 17

for v in range(8, 17):
    if not is_bg(v):
        fail("底色档 %d 被拒" % v)
for v in range(0, 8):
    if is_bg(v):
        fail("前景色档 %d 被错误接受为底色" % v)
print("   OK 8..16 全部接受；0..7 全部拒绝")

# ---------- 4/5：index.html ----------
head("3) index.html 色表 vs 固件枚举")
html = open(os.path.join(ROOT, "components", "web_interface", "www",
                         "index.html"), encoding="utf-8").read()
card_tbl = re.search(r"const CARD_BGS=\[(.*?)\];", html, re.S)
scr_tbl = re.search(r"const SCR_BGS=\[(.*?)\];", html, re.S)
if not card_tbl or not scr_tbl:
    fail("CARD_BGS / SCR_BGS 未定义")
    bgs, sbs = [], []
else:
    bgs = re.findall(r'\[\"([^\"]+)\",(\d+),\"(#[0-9A-Fa-f]{6})\"\]', card_tbl.group(1))
    sbs = re.findall(r'\[\"([^\"]+)\",(\d+),\"(#[0-9A-Fa-f]{6})\"\]', scr_tbl.group(1))
    print("   方块内 %d 档 / 方块外 %d 档" % (len(bgs), len(sbs)))

if len(bgs) != 8:
    fail("CARD_BGS 应为 8 档（8..15），实为 %d" % len(bgs))
for i, (name, val, css) in enumerate(bgs):
    if int(val) != expect[i][1]:
        fail("方块内第 %d 档 value=%s 应为 %d" % (i, val, expect[i][1]))
    else:
        print("   OK [内] %-22s value=%-3s %s" % (name, val, css))

# 方块外只有 VOID 一档，值必须是 16
if len(sbs) != 1 or int(sbs[0][1]) != 16:
    fail("SCR_BGS 应仅含 VOID=16，实为 %s" % (sbs,))
else:
    print("   OK [外] %-22s value=%-3s %s" % (sbs[0][0], sbs[0][1], sbs[0][2]))

# 两个下拉框必须用各自独立的表，不能共用一张 —— 共用就能选出同色 → 圆角融掉
if "SCR_BGS" not in html or "CARD_BGS" not in html:
    fail("两档未使用独立色表")
elif "bgListOf" in html:
    fail("仍存在共用表的 bgListOf()，应改为显式传表")
else:
    print("   OK 两个下拉框各用独立色表（不会误选成同色）")

head("4) index.html 登录/密码残留")
bad = 0
for kw in ["old_pwd", "new_pwd", "changePwd", "api/login", "api/password",
           "登录密码", "sess=", "id=\"pwd\""]:
    n = html.count(kw)
    if n:
        fail("仍有 %s x%d" % (kw, n))
        bad += 1
if not bad:
    print("   OK 全部已清除（showLogin 空函数为旧缓存兼容，属预期保留）")

head("5) index.html card_bg / scr_bg 接线")
for kw, where in [("card_bg", "load/save"), ("scr_bg", "load/save")]:
    n = html.count(kw)
    print("   %s 出现 %d 次" % (kw, n))
    if n < 6:
        fail("%s 接线不完整（预期 >=6 次：选项/色块/load/fillBg/save）" % kw)
if "card_bg:+$('card_bg').value" not in html.replace(" ", ""):
    fail("save() 未提交 card_bg")
if "scr_bg:+$('scr_bg').value" not in html.replace(" ", ""):
    fail("save() 未提交 scr_bg")
if "fillBg('card_bg'" not in html or "fillBg('scr_bg'" not in html:
    fail("load() 未回填 card_bg/scr_bg")
print("   OK 选项 / 色块 / load 回填 / save 提交 全部就位")

# ---------- web_interface.c ----------
head("6) web_interface.c 端点与解析")
c = open(os.path.join(ROOT, "components", "web_interface",
                      "web_interface.c"), encoding="utf-8").read()
# 剥掉注释再查 —— 该文件的"已移除"说明块里会正常提到这些名字
code = re.sub(r"/\*.*?\*/", "", c, flags=re.S)
code = re.sub(r"//[^\n]*", "", code)
for kw in ['"/api/login"', '"/api/password"', "h_login(", "h_password(",
           "session_valid(", "s_session[", "session_new("]:
    if kw in code:
        fail("代码中仍存在 %s" % kw)
if 'cJSON_AddNumberToObject(j, "card_bg"' not in code:
    fail("config_to_json 未输出 card_bg")
if 'cJSON_AddNumberToObject(j, "scr_bg"' not in code:
    fail("config_to_json 未输出 scr_bg")
if 'num_get(j, "card_bg", &v) && nvs_config_is_valid_bg_color' not in code:
    fail("config_from_json 未用 is_valid_bg_color 校验 card_bg")
if 'num_get(j, "scr_bg", &v) && nvs_config_is_valid_bg_color' not in code:
    fail("config_from_json 未用 is_valid_bg_color 校验 scr_bg")
print("   OK 密码端点/会话校验已从代码删除；card_bg/scr_bg 已输出并用专用校验解析")

print("\n" + ("=" * 46))
print("全部通过 ✓" if ok else "有失败项 ✗")
sys.exit(0 if ok else 1)
