"""校验「通道诊断」链路：固件采集 → JSON 输出 → 网页显示 三层是否贯通。

起因（2026-09-22）：朋友的极空板子 `AC:33:44:1E:D4:28` 连不上，截图显示
「数据通道已自动锁定 0xff12」但通知 0 条。排查发现是**跨服务兜底**把通知通道
锁到了 0xFF10 服务的 0xFF12（写却在 0xFFE0 服务的 FFE1），应答根本回不来，
而诊断页却报"已自动锁定"，属于**假阳性**。

⚠ 更早还埋了个雷：`ntf_cand_props` 在 web 端被写死成 0x10(NOTIFY)，
所以截图里 0xFF12 显示成"(通知)"，它真实的「写无响应」位被盖掉了。

本脚本确保：
  1. 新增的诊断字段在 头文件 / 赋值 / JSON / 网页 四处都齐全（少一处就是断链）
  2. 网页不再把候选属性写死
  3. 跨服务错配会独立报错（不会退化成笼统的"没返回数据"）
  4. 刷新率取证（v2.15：遥测帧率/间隔/通知速率/帧类型构成）四处齐全，
     而且**只出现在 setter 里**——取证字段不能变成第二条控制回路
"""
import os
import re

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def rd(*p):
    return open(os.path.join(ROOT, *p), encoding='utf-8').read()


COMM = rd('components', 'bms_comm', 'bms_comm.c')
HDR = rd('components', 'bms_comm', 'include', 'bms_comm.h')
WEB = rd('components', 'web_interface', 'web_interface.c')
HTML = rd('components', 'web_interface', 'www', 'index.html')

# 剥掉注释再搜 —— 说明块里会正常提到这些名字，直接 grep 会误报
def strip_c(s):
    s = re.sub(r'/\*.*?\*/', '', s, flags=re.S)
    return re.sub(r'//[^\n]*', '', s)

COMM_C, HDR_C, WEB_C = strip_c(COMM), strip_c(HDR), strip_c(WEB)
JK = rd('components', 'bms_comm', 'bms_jk.c')
JK_C = strip_c(JK)

OK = True


def chk(cond, msg):
    global OK
    print(('  OK   ' if cond else '  FAIL ') + msg)
    if not cond:
        OK = False


def sect(t):
    print('\n' + t)


# ---------------- 1. 头文件字段齐全 ----------------
sect('1) bms_diag_t 新增诊断字段')
FIELDS = {
    'ntf_cccd_missing': '声明了通知却没 CCCD 的特征数',
    'ntf_cross_svc':    '通知与写是否跨服务（高危）',
    'ntf_cand_svc':     '各候选所属服务 UUID',
    'ntf_cand_props':   '各候选真实属性',
    'write_svc_uuid':   '写通道所属服务 UUID',
    'ntf_generic_used': '是否走了通用回退扫描',
}
for f, desc in FIELDS.items():
    chk(re.search(r'\b%s\b' % f, HDR_C) is not None, '%-18s %s' % (f, desc))

# ---------------- 2. 固件里真的被赋值 ----------------
sect('2) 固件侧赋值（不是只声明了摆设）')
for f in FIELDS:
    # 允许 s_diag.xxx = / s_diag.xxx[i] = / memset(s_diag.xxx
    n = len(re.findall(r's_diag\.%s\s*(?:\[[^\]]*\])?\s*=' % f, COMM_C))
    n += len(re.findall(r'memset\(s_diag\.%s' % f, COMM_C))
    chk(n > 0, '%-18s 赋值处数 = %d' % (f, n))

# 复位：新一次连接必须清零，否则上一轮的错配状态会残留下来误报
# ⚠ 注释锚点必须搜**原始**源码 COMM，不是剥过注释的 COMM_C ——
#   "新一次连接"这几个字本身就在注释里，剥完就找不到了。
sect('3) 连接开始时复位（防上一轮状态残留）')
reset_blk = re.search(r'新一次连接(.*?)(?=\n\s*/\*)', COMM, re.S)
if reset_blk:
    body = reset_blk.group(1)
    for f in ('ntf_cccd_missing', 'ntf_cross_svc', 'ntf_generic_used', 'write_svc_uuid'):
        chk(f in body, '%-18s 已在连接开始时清零' % f)
    chk('ntf_cand_svc' in body, '%-18s 已在连接开始时清零' % 'ntf_cand_svc[]')
else:
    chk(False, '未找到"新一次连接"复位块')

# ---------------- 4. JSON 输出 ----------------
sect('4) /api/diag JSON 输出')
JSON_KEYS = {
    'cccd_miss':    'ntf_cccd_missing  → cccd_miss',
    'cross_svc':    'ntf_cross_svc     → cross_svc',
    'generic_used': 'ntf_generic_used  → generic_used',
    'write_svc':    'write_svc_uuid    → write_svc',
    'ntf_cand_svc': 'ntf_cand_svc[]    → ntf_cand_svc',
    'ntf_cand_props': 'ntf_cand_props[] → ntf_cand_props',
}
for k, desc in JSON_KEYS.items():
    chk(('"%s"' % k) in WEB_C, '%-16s %s' % (k, desc))

# 关键回归：候选属性不能再写死 0x10
sect('5) 候选属性必须透传真值（曾经的静默 bug）')
hard = re.findall(r'cJSON_CreateNumber\(0x10\)', WEB_C)
chk(not hard, 'web 端不再出现写死的 cJSON_CreateNumber(0x10)（候选属性透传真值）')
chk('d.ntf_cand_props[i]' in WEB_C, '候选属性取自 d.ntf_cand_props[i]')
# 服务 UUID 也要透传
chk('d.ntf_cand_svc[i]' in WEB_C, '候选服务取自 d.ntf_cand_svc[i]')
chk(re.search(r's_diag\.ntf_cand_props\[i\]\s*=', COMM_C) is not None,
    '固件把候选属性写进 s_diag.ntf_cand_props[]')
chk(re.search(r's_diag\.ntf_cand_svc\[i\]\s*=', COMM_C) is not None,
    '固件把候选服务写进 s_diag.ntf_cand_svc[]')

# ---------------- 6. 跨服务独立报错 ----------------
sect('6) 跨服务错配独立报错（不退化成笼统"没数据"）')
chk('BMS_TEST_ERR_XSVC' in HDR_C, '头文件定义 BMS_TEST_ERR_XSVC')
chk(re.search(r'BMS_TEST_ERR_XSVC\s*=\s*8', HDR_C) is not None, '枚举值 = 8')
chk('s_diag.ntf_cross_svc' in COMM_C, '固件读取 ntf_cross_svc 做分支')
chk(re.search(r'else if \(s_diag\.ntf_cross_svc\)', COMM_C) is not None,
    '判定顺序：先判跨服务，再退到 NODATA')
chk('cross_svc' in HTML, '网页读取 cross_svc')
chk('不在同一服务' in HTML, '网页有可读的中文告警')
chk('cccd_miss' in HTML, '网页展示 cccd_miss（没 CCCD 的特征数）')
chk('generic_used' in HTML, '网页展示 generic_used（走了通用回退）')

# ---------------- 7. 候选所属服务真的被记录 ----------------
sect('7) 订阅时记录候选所属服务')
# profile 路径与 generic 路径都应写 svc_uuid
# 注：2026-09-22 起 profile 路径的"两轮 pass"合并为单循环，赋值处由 3 降为 2
n_svc = len(re.findall(r's_ntf_cand\[s_ntf_cand_n\]\.svc_uuid\s*=', COMM_C))
chk(n_svc >= 2, '候选 svc_uuid 赋值处 = %d（profile 一处 + generic 一处，应 >=2）' % n_svc)
chk(re.search(r'\.svc_uuid\s*=\s*prof->svc', COMM_C) is not None,
    'profile 路径填 prof->svc')
chk(re.search(r'\.svc_uuid\s*=\s*s_chr_list\[i\]\.svc_uuid', COMM_C) is not None,
    'generic 路径填 chr 所属服务')

# ---------------- 8. 刷新率取证字段四处齐全（v2.15） ----------------
sect('8) 刷新率取证：头文件 / 赋值 / JSON / 网页 四处贯通')
RATE = {
    'telem_fps_x100': '遥测帧率 ×100',
    'telem_avg_ms':   '相邻帧平均间隔',
    'telem_min_ms':   '最短间隔',
    'telem_max_ms':   '最长间隔',
    'ntf_rate_x10':   '通知速率 ×10',
}
for f, desc in RATE.items():
    chk(re.search(r'\b%s\b' % f, HDR_C) is not None, '%-16s %s（头文件）' % (f, desc))
    chk(re.search(r's_diag\.%s\s*=' % f, COMM_C) is not None, '%-16s 固件有赋值' % f)
    chk(('"%s"' % f) in WEB_C, '%-16s JSON 输出' % f)
    chk(('d.%s' % f) in HTML, '%-16s 网页展示' % f)
chk(re.search(r's_diag\.frame_kind\[[^\]]*\]\+\+', COMM_C) is not None,
    'frame_kind[] 按类型计数（数组用 ++，不走 = 那条正则，单独查）')
for k in ('frame_01', 'frame_02', 'frame_03', 'frame_x'):
    chk(('"%s"' % k) in WEB_C, '%-16s JSON 输出' % k)
    chk(('d.%s' % k) in HTML, '%-16s 网页展示' % k)
chk('bms_comm_report_rate' in HDR_C and 'bms_comm_count_frame_type' in HDR_C,
    '协议层发布统计的接口在头文件导出（不导出就是摆设）')
chk('void bms_comm_report_rate' in COMM_C and 'void bms_comm_count_frame_type' in COMM_C,
    '两个接口都有实现')
# 只测量：这些字段绝不能参与任何判定（否则"取证"变成第二条控制回路）
for f in RATE:
    chk(COMM_C.count('s_diag.%s' % f) <= 2,
        '%-16s 只在 setter 里出现（没有被别处当判据）' % f)
chk('JK_RATE_WINDOW_MS' in JK_C, '协议层按固定窗口结算速率（不是每帧刷）')
chk(re.search(r's_rate_win_ms = 0;', JK_C) is not None,
    '新连接把统计窗口清零（否则上一轮连接的速率会残留）')

# ---------------- 9. 动态续航取证（v2.24，range_est 侧的字段，不在 bms_diag_t 里） ----------------
sect('9) 动态续航取证：算法状态必须能在现场看到（否则"续航看着不对"无从下手）')
RG = rd('components', 'range_est', 'range_est.c')
RG_H = rd('components', 'range_est', 'include', 'range_est.h')
UI = rd('components', 'lcd_display', 'ui_main.c')
for k, why in (('range_cond', '当时判定成哪个工况（停车？回收？滑行？）'),
               ('range_kf_x10000', '学到的续航率 km/Wh'),
               ('range_valid', '到底学到没有'),
               ('range_warm_left', '还差几个**新帧**样本才生效'),
               ('range_drop_over', '被 v>v_max 挡掉的帧数（挡真实高速=门限设错）'),
               ('range_drop_band', '被合理性带挡掉的样本数（挡假续航）'),
               ('range_capped', '动态值是不是被静态系数续航压住')):
    chk(('"%s"' % k) in WEB_C, '%-18s JSON 输出' % k)
    chk(('d.%s' % k) in HTML, '%-18s 网页展示（%s）' % (k, why))
chk('range_est_cond()' in WEB_C and 'range_est_rate()' in WEB_C and 'range_est_valid()' in WEB_C,
    'JSON 真的在调 range_est 的 getter（不是填了个死常量）')
chk('range_est_get_diag(&rd)' in WEB_C, '取证计数走 range_est_get_diag（不是硬编码 0）')
chk('RANGE_COND' in HTML and "'放电行驶(学习中)'" in HTML,
    '网页有工况中文名（含"学习中"提示：k 还没稳定时读数本来就不该信）')
for fn in ('range_est_cond', 'range_est_rate', 'range_est_valid',
           'range_est_get_diag', 'range_est_cond_name'):
    chk(re.search(r'\b%s\b' % fn, RG) is not None and re.search(r'\b%s\b' % fn, RG_H) is not None,
        '%-18s 有实现也有导出' % fn)
chk('range_est' in open(os.path.join(ROOT, 'components', 'web_interface',
                                    'CMakeLists.txt'), encoding='utf-8').read(),
    'web_interface 依赖 range_est（只 include 不 require 会编不过）')
chk('dyn_range_km' in UI and UI.count('dyn_range_km(') >= 4,
    'UI 的动态续航只有一个出口（脏判定与渲染共用，杜绝"两处表达式不一致"）')

print('\n' + '=' * 54)
print('全部通过 ✓' if OK else '有失败项 ✗')
print("""
说明：本脚本只查「诊断链路是否贯通」。
  真正的行为验证仍需刷机实测 —— 期望在错配板子上看到：
    结果 8（通道错配）+ 通知候选行带「⚠跨服务」标记。""")
raise SystemExit(0 if OK else 1)
