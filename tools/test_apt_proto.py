#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
test_apt_proto.py — APT 控制器协议（apt_proto.c）离线校验

校验点：
  1) C 里的两张 256 字节校验表 与 原小程序（wxapkg）里的**逐字节一致**
  2) 状态请求帧 == A8 02 01 24 01 1F 3E 4F
  3) 读控制器信息帧 == A8 02 01 22 0A 2A 95 8A
  4) 状态响应按字段表切分正确（转速/电压/电流/双温度/档位/故障）
  5) 帧**形状**与组帧器：响应比请求多一个长度字节 f[5]，总长 = 8 + f[5]；
     校验和只诊断不阻断；伪头能重同步；逐字节分片可拼帧
  6) C 侧 apt_selftest() 的源码里确实覆盖了 5)（防两边漂移）

★ 2026-10-09：5) 就是用来抓 apt_selftest() 里"拿 apt_build() 合成响应"那个错的 ——
  那个写法让自检**从来没通过过**（解帧必失败），但因为只影响开机一行日志，没人发现。
  美蒂斯没这个问题：meidisi_build() 自己写 dataLen。

用法（GBK 终端须带编码）：
    PYTHONIOENCODING=utf-8 python tools/test_apt_proto.py
"""
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
C_SRC = os.path.join(ROOT, "components", "ctrl_comm", "apt_proto.c")
WXAPKG = os.path.join(ROOT, "tmp", "wxmp_out", "wx9e8686e1b223cb6f", "dec.wxapkg")

FAIL = []


def chk(name, cond, extra=""):
    print(("  OK   " if cond else "  FAIL ") + name + ("" if cond else "   " + extra))
    if not cond:
        FAIL.append(name)


def tables_from_c():
    t = open(C_SRC, encoding="utf-8").read()

    def grab(name):
        m = re.search(re.escape(name) + r"\[256\]\s*=\s*\{(.*?)\};", t, re.S)
        return [int(x) for x in re.findall(r"\d+", m.group(1))]
    return grab("k_csum_r"), grab("k_csum_t")


def tables_from_wxapkg():
    if not os.path.exists(WXAPKG):
        return None
    b = open(WXAPKG, "rb").read()
    il = int.from_bytes(b[5:9], "big")
    bl = int.from_bytes(b[9:13], "big")
    t = b[14 + il:14 + il + bl].decode("utf-8", "replace")
    m = re.search(r"var r=(\[[0-9,\s]+\]),t=(\[[0-9,\s]+\]);function e\(", t)
    if not m:
        return None
    return ([int(x) for x in re.findall(r"\d+", m.group(1))],
            [int(x) for x in re.findall(r"\d+", m.group(2))])


R, T = tables_from_c()
print("=== 1) 校验表 ===")
chk("C 里两张表都是 256 字节", len(R) == 256 and len(T) == 256,
    "len r=%d t=%d" % (len(R), len(T)))

orig = tables_from_wxapkg()
if orig is None:
    print("  SKIP 原小程序包不在（tmp 被清），跳过逐字节比对")
else:
    oR, oT = orig
    chk("k_csum_r 与原小程序逐字节一致", oR == R)
    chk("k_csum_t 与原小程序逐字节一致", oT == T)


def csum(payload):
    s = sum(payload) & 0xFFFF
    lo = s & 0xFF
    return [T[lo], R[(255 - lo) & 0xFF]]


def frame(cmd, sub, data):
    payload = [0x02, 0x01, cmd, sub] + list(data)
    return [0xA8] + payload + csum(payload)


print("\n=== 2) 请求帧黄金向量 ===")
f = frame(0x24, 0x01, [0x1F])
chk("状态请求 = A8 02 01 24 01 1F 3E 4F",
    f == [0xA8, 0x02, 0x01, 0x24, 0x01, 0x1F, 0x3E, 0x4F],
    "实际=" + " ".join("%02X" % x for x in f))
f2 = frame(0x22, 0x0A, [0x2A])
chk("读信息   = A8 02 01 22 0A 2A 95 8A",
    f2 == [0xA8, 0x02, 0x01, 0x22, 0x0A, 0x2A, 0x95, 0x8A],
    "实际=" + " ".join("%02X" % x for x in f2))


print("\n=== 3) 状态响应解析（字段表） ===")


def parse_status(d):
    def s16(o):
        v = d[o] | (d[o + 1] << 8)
        return v - 65536 if v >= 32768 else v

    def u16(o):
        return d[o] | (d[o + 1] << 8)
    return {
        "电压": s16(0) / 10.0,
        "母线电流": s16(2) / 10.0,
        "转速": s16(4),
        "电控温度": d[6] - 55,
        "电机温度": d[7] - 55,
        "相线峰值电流": u16(8) / 10.0,
        "油门电压": u16(10) / 100.0,
        "档位": d[12] & 0x0F,
        "运行状态": (d[12] >> 4) & 0x0F,
        "控制器状态": u16(13),
        "故障信息": u16(15),
    }


d = bytearray(31)
d[0], d[1] = 0x58, 0x02          # 600 → 60.0V
d[2], d[3] = 0x64, 0x00          # 100 → 10.0A
d[4], d[5] = 0xB0, 0x04          # 1200 rpm
d[6] = 55 + 35                   # 35℃
d[7] = 55 + 42                   # 42℃
d[8], d[9] = 0x2C, 0x01          # 300 → 30.0A
d[10], d[11] = 0x84, 0x03        # 900 → 9.00V
d[12] = 0x32                     # 高nibble 3=运行, 低nibble 2
d[13], d[14] = 0x02, 0x00        # 状态位1
d[15], d[16] = 0x21, 0x00        # 故障位0+位5
v = parse_status(d)
chk("电压 60.0V", abs(v["电压"] - 60.0) < 1e-6, str(v["电压"]))
chk("母线电流 10.0A", abs(v["母线电流"] - 10.0) < 1e-6, str(v["母线电流"]))
chk("转速 1200 RPM", v["转速"] == 1200, str(v["转速"]))
chk("电控温度 35℃（−55）", v["电控温度"] == 35, str(v["电控温度"]))
chk("电机温度 42℃（−55）", v["电机温度"] == 42, str(v["电机温度"]))
chk("相线峰值电流 30.0A", abs(v["相线峰值电流"] - 30.0) < 1e-6)
chk("油门电压 9.00V", abs(v["油门电压"] - 9.0) < 1e-6)
chk("档位=2（低 nibble）", v["档位"] == 2)
chk("运行状态=3(运行)（高 nibble）", v["运行状态"] == 3)
chk("故障位=0x0021", v["故障信息"] == 0x21)

# 负转速（反转）：s16
d2 = bytearray(d)
d2[4], d2[5] = 0x00, 0xF8        # 0xF800 = -2048
chk("负转速解析为 -2048（反转）", parse_status(d2)["转速"] == -2048)

print("\n=== 4) 帧形状与组帧器（镜像 apt_build / apt_parse / apt_framer_feed）===")

OVERHEAD = 8          # APT_FRAME_OVERHEAD：A8 + 02 01 cmd sub len + csum(2)
DATA_MAX = 64         # APT_DATA_MAX


def build_request(cmd, sub, data):
    """镜像 apt_build()：A8 | 02 01 cmd sub <data...> | csum —— **不写长度字节**。
       请求帧里 f[5] 那个位置由调用方自己放（状态请求放 0x1F=要读的字节数）。"""
    payload = [0x02, 0x01, cmd, sub] + list(data)
    return [0xA8] + payload + csum(payload)


def build_response(cmd, sub, data):
    """响应形状：A8 | 02 01 cmd sub <len> <data[len]> | csum，len 在 f[5]。
       ★ 2026-10-09 的坑就在把响应直接交给 apt_build()（无 len 字段）：
         data[0] 被组帧器当成长度 → 帧长算错 → 自检从来没绿过。"""
    assert len(data) <= DATA_MAX
    return build_request(cmd, sub, [len(data)] + list(data))


chk("请求帧形状：f[5] 不是长度（状态请求 0x1F=要读字节数）",
    build_request(0x24, 0x01, [0x1F]) == [0xA8, 0x02, 0x01, 0x24, 0x01, 0x1F, 0x3E, 0x4F])


def parse(fr_):
    """镜像 apt_parse()：返回 (cmd, sub, data) 或 None"""
    if len(fr_) < OVERHEAD: return None
    if fr_[0] != 0xA8 or fr_[1] != 0x02 or fr_[2] != 0x01: return None
    ln = fr_[5]
    if ln > DATA_MAX: return None
    if OVERHEAD + ln != len(fr_): return None
    return fr_[3], fr_[4], fr_[6:6 + ln]


resp = build_response(0x24, 0x01, d)
chk("响应总长 = 8 + f[5]", len(resp) == OVERHEAD + resp[5], "%d/%d" % (len(resp), resp[5]))
p = parse(resp)
chk("响应可被 apt_parse 解出（cmd/sub/payload）",
    p is not None and p[0] == 0x24 and p[1] == 0x01 and len(p[2]) == 31)
chk("★ 用请求形状伪造响应会被拒（锁住这次踩的坑）",
    parse(build_request(0x24, 0x01, list(d))) is None)


def framer_feed(chunks):
    """镜像 apt_framer_feed()：返回 (帧列表, csum_err)。校验和**只诊断、不阻断**。"""
    buf, frames, err = [], [], 0
    for ch in chunks:
        buf += list(ch)
        pos = 0
        while True:
            while pos < len(buf) and buf[pos] != 0xA8:
                pos += 1
            if len(buf) - pos < OVERHEAD:
                break
            if buf[pos + 1] != 0x02 or buf[pos + 2] != 0x01:
                pos += 1
                continue
            ln = buf[pos + 5]
            if ln > DATA_MAX:
                pos += 1
                continue
            total = OVERHEAD + ln
            if len(buf) - pos < total:
                break
            one = buf[pos:pos + total]
            want = csum(one[1:total - 2])
            if want[0] != one[total - 2] or want[1] != one[total - 1]:
                err += 1
            frames.append(one)
            pos += total
        buf = buf[pos:]
    return frames, err


f1, e1 = framer_feed([resp])
chk("正常响应：出 1 帧、校验和 0 错", len(f1) == 1 and e1 == 0, "%d 帧 err=%d" % (len(f1), e1))
bad = list(resp); bad[-1] ^= 0xFF
f2, e2 = framer_feed([bad])
chk("★ 校验和坏仍交付帧（只计数不阻断）", len(f2) == 1 and e2 == 1, "%d 帧 err=%d" % (len(f2), e2))
f3, e3 = framer_feed([[0xA8, 0x3F, 0x3F, 0x11, 0x22], resp])
chk("伪头后能重同步到真帧", len(f3) == 1 and f3[0] == resp, "%d 帧" % len(f3))
f4, e4 = framer_feed([[b] for b in resp])
chk("逐字节分片也能拼出整帧", len(f4) == 1 and f4[0] == resp, "%d 帧" % len(f4))
f5, e5 = framer_feed([resp[:10]])
chk("半帧不回调（等更多字节）", len(f5) == 0)
f6, e6 = framer_feed([resp, resp])
chk("背靠背两帧各自出帧", len(f6) == 2 and f6[0] == f6[1] == resp)

print("\n=== 5) C 侧自检与这里同步（防漂移）===")
csrc = open(C_SRC, encoding="utf-8").read()
chk("C 的自检验证的是**响应形状**（带长度字节），不是请求形状",
    "resp_data[0] = (uint8_t)sizeof(data);" in csrc
    and "if (n != APT_FRAME_OVERHEAD + sizeof(data)) return false;" in csrc)
chk("C 的自检覆盖'校验和只诊断'与'伪头重同步'",
    "fr.csum_err != 1" in csrc and "noisy" in csrc and "capn != 1" in csrc)

print("\n" + "=" * 50)
print("全部通过" if not FAIL else ("%d 项失败" % len(FAIL)))
sys.exit(1 if FAIL else 0)
