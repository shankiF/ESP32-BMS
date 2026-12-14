# -*- coding: utf-8 -*-
"""JK04（老版本 JK，硬件 ≤3.0 / 软件 3.x）解析离线校验。

用途：老款 JK 板的单体电压是 **IEEE754 浮点**（JK02 是 u16 mV），
两边的帧长(300)与 CRC(前 299 字节累加和)完全一样 —— 所以 JK04 板会
"收到帧头、CRC 也过、但整帧解析失败 → 0 上报"。本脚本用一份真实样本帧
钉死 JK04 的字段布局，防止以后改坏。

样本来源：ESPHome jk_bms_ble 组件 decode_jk04_cell_info_() 里的实测帧
（JK-B2A16S 16 串，帧尾 CRC 0x13）。本机离线可跑，不联网。

刷机后若诊断页出现「JK04（老版本 JK）协议：已解析 N 帧」，与此脚本结果同量级即正常。
"""
import struct

# 真实样本帧（300 字节，JK04 type=0x02 电芯帧）
FRAME_HEX = (
    "55AAEB90024BC06156401FAA5640FF915640FF9156401FAA5640FF915640FF91"
    "5640FF9156401FAA5640FF915640FF915640FF915640FF9156401FAA5640E079"
    "5640E07956400000000000000000000000000000000000000000000000000000"
    "0000000000007C1D233E1BEB083E56CE143E4D9B153EE0DBCD3D7233CD3D9488"
    "013E5E1EEA3DE517CD3DE3BBD73DF544D23DBE7C013E27B6003EDAB5FC3D6B51"
    "F83DA293F33D0000000000000000000000000000000000000000000000000000"
    "000000000000000000000395564000BE903B00000000FFFF0000010000010000"
    "00000000000000000066A0D24A40000000000000000000000000000000000000"
    "0000000001010000000000000000000000000000000000000000000000005396"
    "1C0000000000004822400013"
)

f = bytes.fromhex(FRAME_HEX)
ok = True


def chk(cond, msg):
    global ok
    print(("  OK   " if cond else "  FAIL ") + msg)
    if not cond:
        ok = False


def u32(o):
    return struct.unpack("<I", f[o:o + 4])[0]


def f32(o):
    return struct.unpack("<f", f[o:o + 4])[0]


print("[1] 帧长与帧头")
chk(len(f) == 300, "帧长 300（与 JK02 相同，所以帧长不能用来区分两代协议）")
chk(f[0:4] == bytes([0x55, 0xAA, 0xEB, 0x90]), "帧头 55 AA EB 90")
chk(f[4] == 0x02, "帧类型 0x02（电芯帧）")

print("\n[2] CRC：前 299 字节累加和 == f[299]（与 JK02 同一算法）")
chk(sum(f[:299]) & 0xFF == f[299], "CRC 一致 (calc %02X == %02X)" % (sum(f[:299]) & 0xFF, f[299]))

print("\n[3] 单体电压：偏移 6 + 4×i 的 IEEE754 浮点（JK02 是 u16 mV）")
cells = [f32(6 + 4 * i) for i in range(24)]
valid = [v for v in cells if 0.5 < v < 5.0]
chk(all(3.34 < v < 3.36 for v in valid), "有效单体都在 3.34~3.36V（浮点解出来才合理）")
chk(len(valid) == 16, "有效串数 16（后 8 串为 0）→ 实测 %d" % len(valid))
# 若误按 JK02 的 u16 mV 解读，第一串会变成 0x61C0 = 25024mV ≈ 25V，明显不合理
chk((f[6] | (f[7] << 8)) > 20000,
    "反证：按 u16 mV 解读首串=%dmV≈25V（单体不可能，故 JK02 解析必然失败）" % (f[6] | (f[7] << 8)))

print("\n[4] 内阻：偏移 102 + 4×i 的浮点（Ω）")
res = [f32(102 + 4 * i) for i in range(16)]
chk(all(0.05 < r < 1.0 for r in res), "前 16 串内阻都在 0.05~1.0Ω → 实测 %.3f~%.3f" % (min(res), max(res)))

print("\n[5] 汇总字段")
total = sum(valid)
avg_from_frame = f32(202)
delta_from_frame = f32(206)
chk(abs(total - 53.64) < 0.1, "总电压 = 各串之和 ≈ 53.64V → 实测 %.2fV" % total)
chk(abs(avg_from_frame - sum(valid) / len(valid)) < 0.01,
    "偏移 202 平均电压 %.3fV 与自算一致（202 确为平均值）" % avg_from_frame)
chk(abs(delta_from_frame - (max(valid) - min(valid))) < 0.01,
    "偏移 206 压差 %.4fV 与自算一致（206 确为压差）" % delta_from_frame)
chk(f[220] == 0x00, "偏移 220 均衡动作 = 0（关）")
chk(abs(f32(222)) < 0.01, "偏移 222 均衡电流 = 0A")
chk(1000 < u32(286) < 10 ** 8, "偏移 286 运行时间 %d s（≈%.1f 天）" % (u32(286), u32(286) / 86400))

print("\n[6] 与固件 jk_parse_jk04() 的校验口径一致")
chk(len(valid) >= 4, "有效串数 >= 4（固件最小门槛）")
chk(5.0 < total < 120.0, "总电压 5~120V（固件合理性区间）→ 实测 %.2fV" % total)

print("\n[7] ⚠ JK04 没有公开偏移的字段（固件留空/估算，别当成 bug）")
print("      电流 / SOC / 温度 / 容量：ESPHome 与 Rust jk_bms 两份实现都没有解出偏移")
print("      → 固件里 SOC 用平均单体电压粗估，待拿到真实帧尾部（诊断页 frame_tail）再挖")

print("\n" + "=" * 54)
print("全部通过 ✓" if ok else "存在失败项 ✗")
raise SystemExit(0 if ok else 1)
