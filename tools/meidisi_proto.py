#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
meidisi_proto.py — 美蒂斯电动车控制器 BLE 协议参考实现

来源：逆向「美蒂斯控制器」微信小程序（PC 微信缓存 wxapkg 解密解包）得到，
非官方文档；字段偏移/单位均照抄小程序 JS，仅供参考与验证。

## 帧格式（异步串口式，BLE 上空口透传）
    请求： 3F 3F | code(1B) | module(1B) | len(2B,大端) | data | CRC16(2B,大端) | 3E 3E
    响应： 同上，但 code = 请求 code + 0x80
    CRC  ：CRC-16/CCITT-FALSE（init 0xFFFF, poly 0x1021, 不反转、不异或）
    len  ：data 的**字节数**

## 主要命令
    read  = 0x01（module=0x00），data = 一串「参数 ID」，逐个要
    write = 0x02
    升级  = 0x21/0x23/0x24 ...

## read 响应 data 布局
    重复的三元组： [paramID(1B)] [dataLen(1B)] [data(dataLen, 大端)]
    （paramID == 0x73 时 data 当十六进制字符串用，其余按大端整数）

## 实时状态字段（首页每秒轮询这 13 个 ID）
    70/71/72 故障位  · 73 状态(hex) · 79 转把电压(V,×0.02)
    80 相电流(A,÷16) · 81 母线电压(V,×0.5) · 7D 电机转速(RPM)
    7F 档位 · 7E 母线电流(A,÷16) · 7C 控制器温度(℃,−50) · 7A 电机温度(℃,−50)
    6F 故障位
"""
import math

READ = 0x01
WRITE = 0x02

# 首页 realMap 的 ID 集合（对象字面量顺序）
_STATE_IDS_LITERAL = ["73", "7D", "7F", "81", "7E", "79", "80", "7C", "7A", "6F", "70", "71", "72"]


def js_object_keys_order(ids):
    """复刻 JS 的 Object.keys 顺序：整型键升序在前，其余按插入序。"""
    ints = sorted([k for k in ids if k.isdigit()], key=int)
    strs = [k for k in ids if not k.isdigit()]
    return ints + strs


STATE_IDS = js_object_keys_order(_STATE_IDS_LITERAL)   # ['70','71','72','73','79','80','81','7D','7F','7E','7C','7A','6F']


def crc16_ccitt_false(data: bytes) -> int:
    crc = 0xFFFF
    for byte in data:
        crc ^= byte << 8
        for _ in range(8):
            if crc & 0x8000:
                crc = ((crc << 1) ^ 0x1021) & 0xFFFF
            else:
                crc = (crc << 1) & 0xFFFF
    return crc & 0xFFFF


def build_frame(code: int, module: int, data: bytes) -> bytes:
    body = b"\x3f\x3f" + bytes([code, module]) + len(data).to_bytes(2, "big") + data
    return body + crc16_ccitt_false(body).to_bytes(2, "big") + b"\x3e\x3e"


def build_read(param_ids) -> bytes:
    """读命令：param_ids 可为 bytes 或 int 列表。"""
    if isinstance(param_ids, (bytes, bytearray)):
        data = bytes(param_ids)
    else:
        data = bytes(param_ids)
    return build_frame(READ, 0x00, data)


def build_state_read() -> bytes:
    return build_read(bytes(int(x, 16) for x in STATE_IDS))


def check_frame(frame: bytes) -> bool:
    if len(frame) < 6 or frame[:2] != b"\x3f\x3f" or frame[-2:] != b"\x3e\x3e":
        return False
    return crc16_ccitt_false(frame[:-4]) == int.from_bytes(frame[-4:-2], "big")


def parse_frame(frame: bytes):
    """返回 (code, module, data)。"""
    if not check_frame(frame):
        raise ValueError("CRC/帧格式错误: %s" % frame.hex().upper())
    code, module = frame[2], frame[3]
    length = int.from_bytes(frame[4:6], "big")
    return code, module, frame[6:6 + length]


def parse_values(data: bytes) -> dict:
    """解析 read 响应 data → {paramID: int(或 0x73 的 hex 字符串)}"""
    out, i = {}, 0
    while i + 2 <= len(data):
        pid, ln = data[i], data[i + 1]
        val = data[i + 2:i + 2 + ln]
        out[pid] = val.hex().upper() if pid == 0x73 else int.from_bytes(val, "big")
        i += 2 + ln
    return out


# ---- 单位换算（照抄小程序 JS）----
def derive(v: dict, wheel_mm: float = 420.0, max_rpm: int = 3000, max_speed: int = 200) -> dict:
    rpm = v.get(0x7D, 0)
    gear_raw = v.get(0x7F)
    gear_map = {0: "P", 10: "R", 9: "A", 8: "C", 7: "H", 6: "F"}
    return {
        "rpm": rpm,
        "speed_kmh": round(wheel_mm / 1e6 * math.pi * rpm * 60),          # (wheel/1e6)*pi*rpm*60
        "gear": gear_map.get(gear_raw, gear_raw),
        "v_bus": round(0.5 * v.get(0x81, 0), 1),                          # 母线电压 V
        "i_bus": round(v.get(0x7E, 0) / 16, 1),                           # 母线电流 A
        "power_w": round(0.5 * v.get(0x81, 0) * v.get(0x7E, 0) / 16),     # 功率 W
        "v_throttle": round(0.02 * v.get(0x79, 0), 2),                    # 转把电压 V
        "i_phase": round(v.get(0x80, 0) / 16, 1),                         # 相电流 A
        "t_ctrl": v.get(0x7C, 50) - 50,                                   # 控制器温度 ℃
        "t_motor": v.get(0x7A, 50) - 50,                                  # 电机温度 ℃
    }


FAULT_BITS = {
    0x6F: ["参数超范围故障", "数据效验错误位", "电流传感器零点故障", "MOS开路", "MOS短路", "电机开路", "电机短路", "硬件过流故障"],
    0x70: ["软件过流故障", "堵转故障", "过压故障", "欠压故障", "控制器温度传感器故障", "控制器过温", "转把故障", ""],
    0x71: ["霍尔端口状态故障", "霍尔连续状态故障", "霍尔电源故障", "油门电源故障", "电机过温故障", "电机温度传感器故障", "B+开路故障", "CAN通信故障"],
    0x72: ["485通信故障", "", "", "转把电压过低", "转把电压过高", "刹车输入故障", "", ""],
}


def faults(v: dict):
    out = []
    for pid, names in FAULT_BITS.items():
        bits = v.get(pid, 0)
        for b, nm in enumerate(names):
            if nm and (bits >> b) & 1:
                out.append(nm)
    return out


def _selftest():
    # 1) 状态轮询帧（与小程序实算一致）
    f = build_state_read()
    expect = "3F3F0100000D707172737980817D7F7E7C7A6F62F53E3E"
    assert f.hex().upper() == expect, (f.hex().upper(), expect)
    # 2) 连接后读设备信息/参数帧
    f2 = build_read(bytes([0x01, 0x02, 0x03, 0x6B, 0x6C, 0x62, 0x66, 0x44, 0x1B]))
    assert f2.hex().upper() == "3F3F010000090102036B6C6266441B2FDE3E3E", f2.hex().upper()

    # 3) 构造一条响应并回解：rpm=3000(0x0BB8), 档位=0x06, 母线电压=0x026C(620→310.0V? 取小点), 电流=0x00A0(160→10A)
    payload = bytes([
        0x7D, 0x02, 0x0B, 0xB8,
        0x7F, 0x01, 0x06,
        0x81, 0x02, 0x01, 0x8A,   # 394*0.5 = 197.0V? 取 0x01 8A = 394
        0x7E, 0x01, 0xA0,         # 160/16 = 10.0A
    ])
    resp = build_frame(READ + 0x80, 0x00, payload)
    code, module, data = parse_frame(resp)
    v = parse_values(data)
    d = derive(v)
    assert code == 0x81 and v[0x7D] == 3000 and v[0x7F] == 6, (code, v)
    assert d["speed_kmh"] == round(420 / 1e6 * math.pi * 3000 * 60), d
    assert abs(d["i_bus"] - 10.0) < 1e-6, d
    assert d["gear"] == "F", d
    print("selftest OK")
    print("  状态轮询帧:", f.hex().upper())
    print("  解析示例  :", d)


if __name__ == "__main__":
    _selftest()
