"""校验 JK「读写通道」链路（2026-09-22 读写分离 → FFE1 单通道；2026-09-28 收紧为 FFE1-only + 链路活性解耦）。

起因：朋友可连固件（ESP32-C3）**反汇编**推翻了同一天早些时候的结论。
  旧结论（错）：「写通道 = 0xFF12，通知 = 0xFFE1，二者不同」。
  真  相：
    · 朋友固件 chr 回调 @0x4201C4F2 只比较 `UUID == 0xFFE1`；
      `props&0x0C → 写句柄`（@0x4201C590）、`props&0x10 → 通知句柄`（@0x4201C5AE）；
      镜像里**没有任何 FF11/FF12/FFE2 的 UUID 比较**。
    · dsc 回调在 ENOENT（没 CCCD）时 @0x4201C5C2 **不放弃**，盲写 CCCD 到 N+1 照样订阅。
    · 参考固件确实调用 ble_gap_update_params（@0x4201CA62, itvl 30~45ms, supv 4s）——
      「稳定固件不改连接参数」这个早先假设也是错的。
    → JK 真实通道 = **FFE1 单通道读写**；0xFF10 服务下的 FF11/FF12 是模块管理通道
      （自推 `fc aa 06` 杂音），命令写进去 WNR 静默成功但 BMS 收不到 → 解析 0 帧。

本脚本静态锁定修复，防止回归：
  1. 候选收集**不得**按 UUID 过滤（收服务内全部可写/可通知特征）
  2. JK 优先级表**只允许 0xFFE1**（管理通道 FF11/FF12 绝不出现在表里）
  3. 写/通知 UUID 允许不同
  4. 缺 CCCD **不得 continue**（必须盲写 N+1 并保留候选）
  5. 订阅写失败也不得丢弃候选
  6. 探测阶段必须能按"没收到数据帧"轮换写通道（WNR 静默黑洞的唯一解法）
  7. 退化选择不得再按"通知条数"（管理通道噪声最多，必然选错）
  8. 单通道属性不许写死成 NOTIFY(0x10)
  9. profile 路径只订阅**选中的那一个**通知特征（多路订阅会把管理通道杂音灌进组帧缓冲）
 10. bms_gatt_write 不再跨句柄轮换（运行期换通道 = 往黑洞里灌）；
     写类型**默认**仍是 WNR 优先，但允许协议层在"完全没有数据帧"时改判成带回执的 WRITE
     （2026-09-28 重读反汇编：@0x4201C1E8 是用 RAM 标志在两个写函数之间分叉，
      "必须只用 WNR"是过度推断）
 11. 链路活性（P0-3）：解析超时不再自断，只看链路静默 LINK_SILENCE_MS
 12. 发射功率（P0-1）：档位 0..15、默认 15=+20dBm、固件表与网页 TX_LVL 一致、设完读回
 13. JK 组帧缓冲 / 内容优先解析（v2.11：现场"帧头命中、CRC 全过、解析 0 帧"）
 14. 命令节拍（v2.12 实测：板子每收一条 BLE 命令蜂鸣一声 → 连接后不许周期问；
     v2.13：连接期探测在唯一候选时也不许再发，一条连接**只许**一条 0x96）
"""
import os
import re

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def rd(*p):
    return open(os.path.join(ROOT, *p), encoding='utf-8').read()


COMM = rd('components', 'bms_comm', 'bms_comm.c')
HDR = rd('components', 'bms_comm', 'include', 'bms_comm.h')
JK = rd('components', 'bms_comm', 'bms_jk.c')
ANT = rd('components', 'bms_comm', 'bms_ant.c')
JBD = rd('components', 'bms_comm', 'bms_jbd.c')
NVS_H = rd('components', 'nvs_config', 'include', 'nvs_config.h')
NVS_C = rd('components', 'nvs_config', 'nvs_config.c')
MAIN = rd('main', 'main.c')
WWW = rd('components', 'web_interface', 'www', 'index.html')


def strip_c(s):
    s = re.sub(r'/\*.*?\*/', '', s, flags=re.S)
    return re.sub(r'//[^\n]*', '', s)


C = strip_c(COMM)

OK = True


def chk(cond, msg):
    global OK
    print(('  OK   ' if cond else '  FAIL ') + msg)
    if not cond:
        OK = False


def sect(t):
    print('\n' + t)


# ---------------- 1. 候选收集不再按 UUID 过滤 ----------------
sect('1) 候选收集：服务内全部可写/可通知特征（不按 UUID 过滤）')
chk(re.search(r'if \(u == s_prof\.chr_notify\b', C) is None,
    'disc_chr_cb 不再用 `u == s_prof.chr_notify` 过滤')
chk(re.search(r'if \(u == s_prof\.chr_write\b', C) is None,
    'disc_chr_cb 不再用 `u == s_prof.chr_write` 过滤')
chk('BLE_GATT_CHR_PROP_NOTIFY' in C and 'BLE_GATT_CHR_PROP_WRITE_NO_RSP' in C,
    '按属性判断（NOTIFY / WRITE_NO_RSP）')
chk(re.search(r'cand_ntf\[s_n_ntf\]\.uuid\s*=', C) is not None, '通知候选记录真实 uuid')
chk(re.search(r'cand_wr\[s_n_wr\]\.uuid\s*=', C) is not None, '写候选记录真实 uuid')

# ---------------- 2. JK 优先级表：只允许 FFE1 ----------------
sect('2) JK 写/通知优先级表 = FFE1-only（管理通道绝不出现在表里）')
def pref_items(name):
    m = re.search(name + r'\[[^\]]*\]\s*=\s*\{([^}]*)\}', C)
    if not m:
        return None
    return [x.strip() for x in m.group(1).split(',') if x.strip()]

BAD_MGMT = ('0xFF11', '0xFF12', '0xFFE2', '0xFFE3')
for nm in ('JK_WR_PREF', 'JK_NT_PREF'):
    items = pref_items(nm)
    chk(items is not None, '%s 存在（文件作用域，两处复用同一份）' % nm)
    if items:
        chk(items == ['0xFFE1'],
            '%s 只允许 {0xFFE1}（朋友固件反汇编：镜像里没有 FF11/FF12/FFE2 的 UUID 比较），实际 %s'
            % (nm, items))
        chk(not any(x in BAD_MGMT for x in items),
            '%s 里没有管理通道 UUID（0xFF10 服务写进去 = WNR 静默黑洞）' % nm)
items = pref_items('WR_PREF_JBD')
chk(items is not None and items[0] == '0xFF02', 'JBD 有独立写优先级（FF02 优先），实际 %s' % items)
chk(len(re.findall(r'JK_WR_PREF\[k\]|JK_WR_PREF_N', C)) >= 1, '写优先级表被真正使用')
chk(len(re.findall(r'JK_NT_PREF\[k\]|JK_NT_PREF_N', C)) >= 1, '通知优先级表被真正使用')
chk(re.search(r'WR_PREF_JK\[\]\s*=', C) is None,
    '已删除与 JK_WR_PREF 重复的本地 WR_PREF_JK（避免两处走偏）')

# ---------------- 2b. profile 路径只订阅选中的通知特征 ----------------
sect('2b) profile 路径单路订阅（多路订阅会把 `fc aa 06`/`AT\\r\\n` 灌进组帧缓冲）')
gd = re.search(r'static esp_err_t gatt_discover\(.*?\n\}', C, re.S)
chk(gd is not None, '定位到 gatt_discover')
if gd:
    body = gd.group(0)
    chk(re.search(r'if \(s_cand_ntf\[i\]\.handle != s_disc\.notify_handle\) continue;', body) is not None,
        '订阅循环先过滤成"只订选中的那个"')
    chk('pass == 1' not in body, 'gatt_discover 里不再有"两遍全量订阅"')
    chk('s_disc.notify_props  = BLE_GATT_CHR_PROP_NOTIFY' not in body,
        '没有把通知属性写死成 NOTIFY')
gg = re.search(r'static esp_err_t gatt_discover_generic\(.*?\n\}', C, re.S)
chk(gg is not None and 'pass == 1' in gg.group(0),
    '通用回退扫描仍保留两遍多路订阅（FFE1 缺失的板子兜底）')

# ---------------- 3. 写/通知 UUID 允许不同 ----------------
sect('3) 写 UUID 与通知 UUID 允许不同（兼容读写分离板）')
chk('write_uuid' in C and 'notify_uuid' in C, 's_disc 区分 write_uuid / notify_uuid')
chk(re.search(r'if \(!s_disc\.write_handle && s_n_wr\)', C) is not None,
    '写候选兜底用 s_cand_wr[0]（不再是 FFE1 专属）')

# ---------------- 4. 缺 CCCD 不得放弃候选（盲写 N+1） ----------------
sect('4) 缺 CCCD → 盲写 N+1 并保留候选（朋友固件 @0x4201C5C2）')
blind = re.findall(r'cccd\s*=\s*\(uint16_t\)\(([^)]*)\)\s*;', C)
chk(len(blind) >= 2, '两处订阅循环都做了 CCCD 盲写（实际 %d 处）' % len(blind))
for b in blind:
    chk(b.strip().endswith('+ 1') or b.strip().endswith('+1'),
        '  盲写目标 = %s（应为 val_handle + 1）' % b.strip())
chk(len(re.findall(r'blind sub', C)) >= 2, '两处都有 "blind sub" 日志可追溯')

def block_after(src, open_idx):
    depth = 0
    for k in range(open_idx, len(src)):
        if src[k] == '{':
            depth += 1
        elif src[k] == '}':
            depth -= 1
            if depth == 0:
                return src[open_idx:k + 1]
    return ''


blocks, pos = [], 0
while True:
    m2 = re.search(r'gatt_find_cccd_h\(', C[pos:])
    if not m2:
        break
    abs_i = pos + m2.start()
    o = C.find('{', abs_i)
    post = C[abs_i:abs_i + 240]               # 只取「调用点」，排除函数定义本身
    if '!= ESP_OK' in post:
        blocks.append(block_after(C, o))
    pos = abs_i + 1
blocks = [b for b in blocks if b]
chk(len(blocks) >= 2, '定位到 %d 处 CCCD 失败分支' % len(blocks))
for b in blocks:
    chk('continue' not in b, '  CCCD 失败分支里没有 `continue`（不再放弃候选）')
    chk('+ 1' in b or '+1' in b, '  CCCD 失败分支里有 N+1 盲写')

# ---------------- 5. 订阅写失败也不丢弃候选 ----------------
sect('5) 订阅写失败也要登记候选（板子不校验 CCCD 照样推通知）')
sub = re.findall(r'if \(gatt_subscribe_cccd\([^)]*\) != ESP_OK\) \{(.*?)\n\s*\}', C, re.S)
chk(len(sub) >= 2, '两处订阅循环都处理了 subscribe 失败（实际 %d 处）' % len(sub))
for s_ in sub:
    chk('continue' not in s_, '  subscribe 失败分支里没有 `continue`')

# ---------------- 6. 探测阶段轮换写通道 ----------------
sect('6) 探测阶段按"没数据帧"轮换写通道（WNR 静默黑洞的唯一解法）')
chk('gatt_write_cand_list' in C, '存在写候选收集函数 gatt_write_cand_list')
chk('gatt_use_write_handle' in C, '存在写通道切换函数 gatt_use_write_handle')
chk(re.search(r'#define PROBE_WAIT_MS\s+\d+', C) is not None, '定义 PROBE_WAIT_MS（每通道等待窗口）')
chk(re.search(r'for \(uint8_t w = 0; (w < n_wl && !locked|!locked && w < n_wl); w\+\+\)', C) is not None,
    '探测主循环按写候选逐个尝试（v2.13 起条件写成 !locked && w < n_wl，因为 solo 已锁定要整轮跳过）')
chk(re.search(r'gatt_use_write_handle\(wl\[w\]\)', C) is not None,
    '每轮先切换写通道再发查询')
chk(re.search(r's_valid_ntf_handle\s*=\s*0;', C) is not None,
    '每轮清零粘住标记 s_valid_ntf_handle（只认本轮发查询后回来的帧）')
chk(re.search(r'probe:[^\n]*next write chan', C) is not None, '换通道有日志')
# 候选列表只来自优先级表：不得再把"服务内其它可写特征"兜底塞进来
wcl = re.search(r'static uint8_t gatt_write_cand_list\(.*?\n\}', C, re.S)
chk(wcl is not None, '定位到 gatt_write_cand_list')
if wcl:
    body = wcl.group(0)
    chk(re.search(r'for \(uint8_t k = 0; k < pref_n', body) is not None,
        '候选只按优先级表 pref[] 收集')
    chk(re.search(r'for \(uint8_t i = 0; i < s_n_wr; i\+\+\) \{\s*\n?\s*(if|out)\[', body) is None
        and body.count('s_n_wr') <= 3,
        '没有"把其余可写特征全部兜底加进来"的尾循环')

# ---------------- 6b. 合法帧必须"粘住"，不能被杂音覆盖 ----------------
sect('6b) 合法帧粘性标记（管理通道 `fc aa 06` 高频杂音会覆盖 ntf_raw）')
chk('s_valid_ntf_handle' in C, '存在粘性标记 s_valid_ntf_handle')
hit = re.search(r'static void gatt_on_notify_hit\(.*?\n\}', C, re.S)
chk(hit is not None, '定位到 gatt_on_notify_hit')
if hit:
    chk('s_valid_ntf_handle = attr_handle' in hit.group(0),
        '通知回调里把"像数据帧"的来源句柄粘住')
    chk('frame_looks_like_data' in hit.group(0), '用 frame_looks_like_data 判定（而非只看最后一条）')
chk(re.search(r'uint16_t h = s_valid_ntf_handle;', C) is not None,
    '探测等待循环读的是粘性标记（不再采样会被覆盖的 ntf_raw）')

# ---------------- 7. 退化选择不得再按"通知条数" ----------------
sect('7) 退化选择按候选偏好顺序（不再按 hits —— 管理通道噪声最多）')
chk('s_ntf_hits[i] > 0' not in C, '不再出现 `s_ntf_hits[i] > 0` 的退化选择')
chk(re.search(r"if \(s_ntf_cand\[i\]\.uuid == 0xFFE1\) \{ best", C) is not None,
    '退化时优先选 0xFFE1')
chk(re.search(r'gatt_use_write_handle\(wl\[0\]\)', C) is not None,
    '退化时写通道回到优先级最高的那个')

# ---------------- 8. 单通道属性不许写死 NOTIFY ----------------
sect('8) 单通道属性不得写死成 0x10')
chk(re.search(r'props\s*=\s*s_disc\.notify_props', C) is not None,
    '单通道板取 notify_props 真实属性')
chk(re.search(r'locked_props\s*=\s*s_ntf_cand\[i\]\.props', C) is not None,
    '探测锁定后回带候选真实属性')
hard = re.findall(r's_disc\.notify_props\s*=\s*BLE_GATT_CHR_PROP_NOTIFY\s*;', C)
chk(len(hard) == 0, '不存在 `notify_props = BLE_GATT_CHR_PROP_NOTIFY;` 写死（实际 %d 处）' % len(hard))

# ---------------- 9. bms_gatt_write：默认 WNR 优先 + WR 改判开关 ----------------
sect('9) bms_gatt_write：默认 WNR 优先、可改判 WR，且不跨句柄轮换')
w = re.search(r'esp_err_t bms_gatt_write\(.*?\n\}', C, re.S)
chk(w is not None, '定位到 bms_gatt_write')
if w:
    body = w.group(0)
    i_wr1 = body.find('ble_gattc_write_flat')
    i_wnr = body.find('ble_gattc_write_no_rsp_flat')
    i_wr2 = body.find('ble_gattc_write_flat', i_wnr)
    chk(0 < i_wr1 < i_wnr < i_wr2,
        '分支顺序 = [改判后的 WR 首选] → WNR → [默认 WR 兜底]（%d < %d < %d）'
        % (i_wr1, i_wnr, i_wr2))
    chk(re.search(r'wr_first\s*=\s*s_wr_prefer_rsp\s*&&\s*\(props & BLE_GATT_CHR_PROP_WRITE\)',
                  body) is not None,
        'WR 首选分支受 s_wr_prefer_rsp 开关控制 ⇒ **默认仍是 WNR 优先**')
    chk(re.search(r'if \(!ok && \(props & BLE_GATT_CHR_PROP_WRITE_NO_RSP\)\)', body) is not None,
        'WNR 有属性位判断')
    chk(re.search(r'if \(!ok && !wr_first && \(props & BLE_GATT_CHR_PROP_WRITE\)\)', body) is not None,
        'WR 兜底仍在（改判不会绕掉失败兜底）')
    chk('s_diag.write_fail++' in body, '写失败仍计入诊断计数')
chk(re.search(r'static volatile bool\s+s_wr_prefer_rsp;', C) is not None,
    's_wr_prefer_rsp 开关存在')
sw = re.search(r'void bms_comm_write_prefer_rsp\(bool on\)\s*\{(.*?)\n\}', C, re.S)
chk(sw is not None, '定位到 bms_comm_write_prefer_rsp()')
if sw:
    chk('if (s_wr_prefer_rsp == on) return;' in sw.group(1), '改判幂等（不重复刷日志）')
    chk('query write type' in sw.group(1), '改判有日志（现场能看出用的哪种写类型）')
chk('bms_comm_write_prefer_rsp(false)' in C, '每次新连接复位改判（结论不跨连接带）')
chk('void bms_comm_write_prefer_rsp(bool on);' in HDR, 'bms_comm.h 导出该开关')
chk('uint32_t bms_comm_report_count(void);' in HDR, 'bms_comm.h 导出上报计数（协议层据此判"有没有进展"）')
chk('uint16_t order[MAX_CHR_CAND]' not in C, '不再有候选顺序表 order[]（已取消跨句柄轮换）')
chk(re.search(r'n_tried\s*<', C) is None, '不再有 n_tried 轮换计数')
chk('WR switch' not in C, '不再有 "WR switch" 换通道日志（通道选错该在连接阶段解决）')

# ---------------- 10. 常量 ----------------
sect('10) 常量')
m = re.search(r'#define MAX_CHR_CAND\s+(\d+)', C)
chk(m is not None and int(m.group(1)) >= 6,
    'MAX_CHR_CAND >= 6（实测板有 5 个特征）')
chk(re.search(r'#define JK_WR_PREF_N', C) is not None, 'JK_WR_PREF_N 定义存在（供两处复用）')

# ---------------- 11. 链路活性与解析解耦（P0-3） ----------------
sect('11) 链路活性（P0-3）：解析超时不再自断，只看链路静默')
m = re.search(r'#define LINK_SILENCE_MS\s+(\d+)', C)
chk(m is not None and int(m.group(1)) >= 30000,
    'LINK_SILENCE_MS 存在且 >= 30s（真死链由监督超时 520 先报），实际 %s'
    % (m.group(1) if m else None))
chk('DATA_GRACE_MS' not in C.replace('/* DATA_GRACE_MS 已删除', ''),
    'DATA_GRACE_MS 已从代码里删除（"数据超时+宽限→断开"是自伤式断链的源头）')
chk(re.search(r'uint32_t act = \(s_last_ntf_ms > s_last_frame_ms\)', C) is not None,
    '活性 = 最近一次通知 / 最近一次校验通过帧，取较新')
chk('bms_comm_rx_activity' in HDR, '头文件导出 bms_comm_rx_activity()')
for name, src in (('bms_jk.c', JK), ('bms_ant.c', ANT), ('bms_jbd.c', JBD)):
    chk('bms_comm_rx_activity()' in src, '%s 在校验通过后上报链路活性' % name)
stall = C[C.find('DATA STALL'):]
chk('conn_terminate' not in stall[:400], '数据中断分支不动链路（只换状态文本）')
chk('if (bms_comm_get_type() != BMS_TYPE_JK) proto_poll_now();' in C,
    '★ 数据中断处 JK **不再补发**：发命令的唯一出口是 bms_jk_poll 的上报冻结看门狗'
    '（极空每收一条命令蜂鸣一声，两处都发=重复命令）。ANT/JBD 必须周期问才回，保持原样')
chk('LINK SILENT' in C, '只有链路静默分支才主动断开')
chk('（链路正常）' in C, '数据中断时状态文本明示链路仍好')
chk(re.search(r'bool online = \(st == BMS_STATE_ONLINE\);', MAIN) is not None,
    'main.c：连接态不再与 data.online 相与（界面靠 online 标志自己刷 "--"）')

# ---------------- 12. 发射功率档位（P0-1） ----------------
sect('12) 发射功率（P0-1）：档位是索引，C3 最大 15 = +20dBm')
chk(re.search(r'#define BLE_TX_POWER_MAX\s+(\d+)', NVS_H) is not None,
    'BLE_TX_POWER_MAX 定义存在')
m = re.search(r'#define BLE_TX_POWER_MAX\s+(\d+)', NVS_H)
chk(m is not None and int(m.group(1)) == 15,
    'BLE_TX_POWER_MAX = 15（旧代码误当 11 = "20dBm"，实际只到 +9dBm），实际 %s'
    % (m.group(1) if m else None))
m = re.search(r'#define BLE_TX_POWER_DEFAULT\s+(\d+)', NVS_H)
chk(m is not None and int(m.group(1)) == 15, '默认拉满 = 15（-24..+20dBm 的上限）')
dbm = None
m = re.search(r'static const int8_t dbm\[\]\s*=\s*\{([^}]*)\}', C)
chk(m is not None, '固件里有 esp_power_level_t → dBm 对照表')
if m:
    dbm = [int(x) for x in re.findall(r'-?\d+', m.group(1))]
    chk(len(dbm) == 16, '对照表 16 项（索引 0..15），实际 %d 项' % len(dbm))
    chk(dbm[11] == 9 and dbm[15] == 20,
        '索引 11 = +9dBm、索引 15 = +20dBm（旧表把 11 标成 20 是错的）')
wm = re.search(r'const TX_LVL\s*=\s*\{([^}]*)\}', WWW)
chk(wm is not None, '网页里有 TX_LVL 对照表')
if wm and dbm:
    pairs = re.findall(r'(\d+)\s*:\s*(-?\d+)', wm.group(1))
    web = {int(k): int(v) for k, v in pairs}
    chk(len(web) == 16, '网页 TX_LVL 16 项，实际 %d' % len(web))
    chk(all(web.get(i) == dbm[i] for i in range(16)),
        '网页 TX_LVL 与固件 dbm[] 逐项一致（不一致就会显示错误功率）')
opts = re.findall(r'<option value="(\d+)"', WWW[WWW.find('id="ble_txp"'):WWW.find('</select>', WWW.find('id="ble_txp"'))])
chk(len(opts) == 16, '发射功率下拉 16 档（15 → 0），实际 %d' % len(opts))
chk(opts[:1] == ['15'] and '最大' in WWW[WWW.find('<option value="15">'):WWW.find('<option value="15">') + 40],
    '默认项 = 档位 15 且标注"最大"')
chk('esp_ble_tx_power_get' in C, '设完必须读回（预编译库会静默截断超范围档位）')
chk('BLE TX power req=' in C, '读回结果进日志（诊断页可查）')
chk('ble_txp2' in NVS_C and 'ble_txp' in NVS_C, 'NVS 用新 key ble_txp2（旧 ble_txp 仅迁移）')
chk(re.search(r'old_lvl \+ 4', NVS_C) is not None,
    '迁移：旧档 +4（旧标签表漏了最低四档），越界则回默认')

# ---------------- 13. JK 组帧缓冲 / 内容优先 / 命令节拍（v2.11 修复批 + v2.12 蜂鸣订正） ----------------
sect('13) JK 组帧缓冲 + 内容优先解析 + 命令节拍（"帧头命中、CRC 全过、解析 0 帧" & "每秒一响"）')
m = re.search(r'#define JK_FRAME_LEN\s+(\d+)', JK)
chk(m is not None and int(m.group(1)) == 300, 'JK 帧长 300')
m = re.search(r'#define JK_RX_BUF_SIZE\s+([A-Z0-9_*+\s()\.]+)', JK)
chk(m is not None, 'JK_RX_BUF_SIZE 是表达式（跟着帧长走，不是抄来的魔数）')
if m:
    chk('2 * JK_FRAME_LEN + 256' in m.group(1),
        '缓冲 = 2×300+256 = 856B（MTU 256 → 单条通知最大 253B，残留 299B 时必然要 552B+；'
        '旧值 420 会溢出后**整缓冲清零**、把下一帧帧头一起扔）')
ovf = re.search(r'if \(s_rx_len \+ len > JK_RX_BUF_SIZE\) \{(.*?)\n    \}', JK, re.S)
chk(ovf is not None, '定位到溢出分支')
if ovf:
    chk('s_rx_len = 0;' not in ovf.group(1),
        '溢出分支不得整缓冲清零（改成往前丢一半 + 靠帧头重新同步）')
    chk('memmove' in ovf.group(1), '溢出分支保留 memmove 重同步')
    chk('RX overflow' in ovf.group(1), '溢出有可追溯日志')

# 13b. 内容优先：type 字节不是准入条件
chk(re.search(r'if \(type == 0x02\)', JK) is not None, 'type==0x02 仍走原有严格解析')
chk('jk_parse_frame(s_rx, &d) || jk_parse_jk04(s_rx, &d)' in JK,
    '非 0x02 帧也按内容试解（保留的兜底；注意 23:30 已证实那两块合法帧其实是 01/03 设置/设备信息帧）')
chk('parsed as telemetry' in JK, '非 0x02 帧解析成功要留日志（现场证据）')
chk('bms_comm_report(&d)' in JK and JK.count('bms_comm_report(&d)') == 1,
    '上报只有一处出口（parsed 标志统一上报，不会漏/重复）')
chk(JK.count('jk_parse_layout') >= 2,
    '两种布局都保留合理性校验（内容优先不会把无关帧误报成数据）')

# 13c. 命令节拍：连接期握手 0x97→0x96，之后只有"上报冻结"才重放（v2.12~v2.14 两轮实测订正）
poll = re.search(r'void bms_jk_poll\(void\)\s*\{(.*?)\n\}', JK, re.S)
chk(poll is not None, '定位到 bms_jk_poll')
if poll:
    pb = poll.group(1)
    chk('30000' not in pb,
        '★ 已删除"每 30s 刷新 0x97"（它与 0x96 挤在同一个 tick 会被串口桥并包）')
    chk('s_last_query_ms' not in pb and '>= 1000' not in pb,
        '★ 没有任何"到点就发"的周期查询 —— 实测这块板每收到一条 BLE 命令蜂鸣一声，'
        '1s 一问 = 一直叫（v2.11 的现场反馈）')
    flow = re.search(r'if \(rep != s_last_reports\) \{(.*?)\}', pb, re.S)
    chk(flow is not None and 'return;' in flow.group(1),
        '上报计数在动 → 直接 return，一条命令都不发（syssi 组件同一策略：收到帧后彻底停发）')
    chk('jk_send_init_pair();' in pb,
        '冻结补发 = **重放整条握手**（0x97→0x96），不是单发 0x96：'
        '23:30 日志实证单发 0x96 只换回 01/03 帧，永远问不出 0x02')
    chk('JK_REVIVE_MS' in pb, '唯一的补发触发条件是"冻结满 JK_REVIVE_MS"')
    chk(re.search(r'#define JK_REVIVE_MS\s+(\d+)', JK).group(1) == '5000',
        'JK_REVIVE_MS = 5000（界面 25s 才刷 "--"，5s 补发不会让数据变陈旧）')
    chk('bms_comm_write_prefer_rsp(true)' in pb,
        '第 2 档改判带回执的 WRITE —— WNR 换不到数据时的唯一未排除解释')
    chk('bms_comm_report_count()' in pb, '用上报计数判断进展，而不是自己猜时间')
pair = re.search(r'static void jk_send_init_pair\(void\)\s*\{(.*?)\n\}', JK, re.S)
chk(pair is not None, '握手抽成 jk_send_init_pair()（连接 / 补发 / 测试 / 探测共用一份，不会走偏）')
if pair:
    qb = pair.group(1)
    chk(re.findall(r'jk_send_cmd\(JK_CMD_(CELL_INFO|DEV_INFO)\)', qb) == ['DEV_INFO', 'CELL_INFO'],
        '★ 顺序固定 0x97(Init dev) → 0x96(Init data)，与参考固件反汇编一致')
    chk('vTaskDelay' in qb, '两条命令之间留间隔（零间隔有被串口桥并成一个包的风险）')
chk(JK.count('jk_send_cmd(JK_CMD_') == 2,
    '全文件只有握手函数里那 2 处直接发命令，其余地方一律调 jk_send_init_pair()')
conn = re.search(r'esp_err_t bms_jk_on_connect\(uint16_t conn_handle\)\s*\{(.*?)\n\}', JK, re.S)
chk(conn is not None and 'jk_send_init_pair();' in conn.group(1)
    and 'jk_send_cmd(' not in conn.group(1),
    '连接期走握手（v2.12 我曾删掉 0x97 想省一声蜂鸣 → 这块板 16.5s 才出数据、还响 3 声，已回退）')
now_fn = re.search(r'void bms_jk_poll_now\(void\)\s*\{(.*?)\n\}', JK, re.S)
chk(now_fn is not None and 'jk_send_init_pair();' in now_fn.group(1)
    and 's_no_report_ms = esp_timer_get_time()' in now_fn.group(1),
    'poll_now（测试/探测路径）同样重放握手，并重新计时避免下个 tick 再发一次')
chk('s_last_cmd_ms = esp_timer_get_time()' in JK and 'TELEM #%u type=%02X +%lldms after cmd %02X' in JK,
    '★ 因果取证日志：哪条命令之后才开始出遥测，下一轮日志直接给答案')
chk('jk_frame_kind' in JK and 'settings' in JK and 'device-info' in JK,
    '帧类型给出可读名字（01=设置帧 02=遥测 03=设备信息），现场日志不必再靠猜')
chk('s_last_devinfo_ms' not in JK, '旧的 30s 设备信息计时器已彻底移除')

# 13d. 通道取证：帧头出现在未锁定句柄要有日志（不改变行为）
chk('data-frame header on UNLOCKED handle' in C,
    '帧头来自未锁定句柄时打日志（验证"数据在另一个特征"这条假设）')

# 13e. 连接期只许一条命令：探测在"唯一候选"时不得再发查询
chk('const bool solo = (s_ntf_cand_n == 1 && n_wl == 1' in C,
    '★ 唯一候选（JK profile 只订阅 FFE1、写=通知同句柄）时走 solo 捷径')
solo_blk = re.search(r'if \(solo\) \{(.*?)\n    \}', C, re.S)
chk(solo_blk is not None and 'proto_poll_now' not in solo_blk.group(1),
    'solo 分支里**不发查询**（否则连接期发两条 0x96 = 白响两声，实测极空每收一条命令叫一声）')
chk(re.search(r'for \(uint8_t w = 0; !locked && w < n_wl; w\+\+\)', C) is not None,
    '探测循环被 !locked 挡住：solo 已锁定就整轮跳过（连最多 PROBE_WAIT_MS 的等待也省了）')
chk('lock by construction, no probe command' in C,
    'solo 锁定要留日志（它不是"帧内容验过"的锁定，取证时得能区分）')

# 13f. 建链耗时（v2.13：现场"连得很慢"）
tm = re.search(r'#define CONN_TIMEOUT_MS\s+(\d+)', C)
chk(tm is not None and int(tm.group(1)) <= 8000,
    '建链请求超时 <=8s（旧值 15000：对端不可连时是全额罚时，罚完才回扫描重来）')
chk('ble_gap_connect(s_own_addr_type, &addr, 15000' not in C,
    '两处 ble_gap_connect 都用 CONN_TIMEOUT_MS，没有残留的 15s 魔数')
chk('FIRST DATA after' in C, '第一帧延迟进日志（"慢在哪一段"必须能量化）')

print('\n' + '=' * 54)
print('全部通过 ✓' if OK else '有失败项 ✗')
print("""
说明：本脚本锁定 JK 通道选择 + 链路活性 + 发射功率的静态结构。
  刷机实测期望（AC:33:44:1E:D4:28 / EC:8F:72:08:83:9E 都适用）：
    BLE TX power req=15 ... readback=15 (20 dBm)
    pick: W 0xFFE1 h0x.. N 0xFFE1 h0x..
    probe: DATA channel = NFFE1 h0x.. / WFFE1 h0x..
    → 解析帧数 > 0，且不再每 ~25s 出现 reason 534 自断
  v2.11 起，若仍然 0 帧，日志一定会说出原因（不再是"静默 0 帧"）：
    chunk #n len L buf B            → 通知碎片大小 / 缓冲累积（组帧是否被打断）
    NO HEADER in nB                 → 攒够 300B 却没有帧头
    FRAME type XX ...               → 帧合法但 type 不是 0x02（并带前 16 字节）
    FRAME type XX parsed as telemetry → 内容优先生效：这板的遥测帧确实不叫 0x02
    Parse failed                    → 是 0x02 帧但布局对不上（挖 frame_tail）
    no report 5s -> resend 0x96 / still no report 5s -> send 0x97 / -> queries with response
                                    → 只有"上报冻结"才补发（正常运行应该一条都不出现；
                                      出现一次就叫一声蜂鸣，连续出现说明主控没在自动推）
                                    第 3 档之后诊断页 write_fail 若开始涨 = WR 不被支持
    data-frame header on UNLOCKED handle h0x.. → 数据其实在另一个通知特征上
  v2.12 起蜂鸣判据（实测：主控每收一条 BLE 命令响一声，1s 周期查询=一直响）：
    连接后应当**只响一声**（on_connect 只发一条 0x96），之后完全安静；
    若仍然每秒一响 → 上报计数根本没动过，看门狗每 5s 补发（那是 5s 一响，不是一秒一响）""")
raise SystemExit(0 if OK else 1)
