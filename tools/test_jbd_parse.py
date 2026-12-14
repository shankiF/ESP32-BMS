# -*- coding: utf-8 -*-
"""JBD 协议解析离线校验（与 components/bms_comm/bms_jbd.c 逻辑一致）

用官方《Smart BMS protocol V4》文档中的示例帧 + 构造的单体帧验证：
  1. 帧边界 = 4(DD cmd status len) + len + 3(chk16 + 0x77)
  2. chk16 = 0x10000 - (status + len + Σdata)
  3. 各字段偏移与缩放
用法：python tools/test_jbd_parse.py
"""
import io, sys

sys.stdout = io.TextIOWrapper(sys.stdout.buffer, encoding='utf-8', errors='replace')


def chk16(f: bytes, dlen: int) -> int:
    s = f[2] + f[3]
    for i in range(dlen):
        s += f[4 + i]
    return (0x10000 - s) & 0xFFFF


def u16(p, off):
    return (p[off] << 8) | p[off + 1]


def parse_basic(df):
    v = u16(df, 0) * 0.01
    i = ((u16(df, 2) - 0x10000) if u16(df, 2) & 0x8000 else u16(df, 2)) * 0.01
    remain = u16(df, 4) * 0.01
    full = u16(df, 6) * 0.01
    cycles = u16(df, 8)
    soc = df[19]
    cells = df[21]
    ntc = df[22]
    temps = [u16(df, 23 + 2 * k) / 10.0 - 273.1 for k in range(ntc)]
    return dict(V=v, I=i, remain_Ah=remain, full_Ah=full, cycles=cycles,
                soc=soc, cells=cells, ntc=ntc, temps=[round(t, 1) for t in temps])


def parse_cells(df):
    n = len(df) // 2
    return [u16(df, 2 * k) for k in range(n)]


def run(name, frame_hex, expect_len=None):
    f = bytes.fromhex(frame_hex.replace(' ', ''))
    dlen = f[3]
    total = 4 + dlen + 3
    ok_len = (len(f) == total) and (f[0] == 0xDD) and (f[-1] == 0x77)
    calc = chk16(f, dlen)
    got = (f[4 + dlen] << 8) | f[4 + dlen + 1]
    print(f'--- {name} ---')
    print(f'帧长={len(f)} 期望={total} 帧结构={"OK" if ok_len else "FAIL"}  '
          f'chk calc=0x{calc:04X} got=0x{got:04X} {"OK" if calc == got else "FAIL"}')
    assert ok_len and calc == got, f'{name} 帧校验失败'
    if expect_len:
        assert len(f) == expect_len
    return f, f[4:4 + dlen]


# 1) 官方文档 V4 示例：读取基本信息响应（DD 03 00 1B ...）
f, d = run('基本信息(官方文档示例)',
           'DD 03 00 1B 17 00 00 00 02 D0 03 E8 00 00 20 78 00 00 00 00 00 00 '
           '10 48 03 0F 02 0B 76 0B 82 FB FF 77')
info = parse_basic(d)
print(info)
assert abs(info['V'] - 58.88) < 1e-6, info
assert abs(info['remain_Ah'] - 7.20) < 1e-6, info
assert abs(info['full_Ah'] - 10.00) < 1e-6, info
assert info['soc'] == 72 and info['cells'] == 15 and info['ntc'] == 2, info
assert info['temps'] == [20.3, 21.5], info

# 2) 构造：单体电压帧（4 串）
cells_mv = [3821, 3823, 3820, 3819]
data = b''.join(v.to_bytes(2, 'big') for v in cells_mv)
body = bytes([0xDD, 0x04, 0x00, len(data)]) + data
chk = chk16(body + b'\x00\x00\x77', len(data))
frame = body + chk.to_bytes(2, 'big') + b'\x77'
f2, d2 = run('单体电压(构造)', frame.hex())
got_cells = parse_cells(d2)
print('单体 mV:', got_cells)
assert got_cells == cells_mv

# 3) 构造：放电电流（负号）
data = bytearray(23 + 2)
data[0:2] = (5888).to_bytes(2, 'big')
data[2:4] = (-1250 & 0xFFFF).to_bytes(2, 'big')
data[4:6] = (720).to_bytes(2, 'big')
data[6:8] = (1000).to_bytes(2, 'big')
data[19] = 72
data[21] = 15
data[22] = 2
data[23:25] = (2981).to_bytes(2, 'big')
data[25:27] = (2993).to_bytes(2, 'big')
body = bytes([0xDD, 0x03, 0x00, len(data)]) + bytes(data)
chk = chk16(body + b'\x00\x00\x77', len(data))
f3, d3 = run('放电电流(构造)', (body + chk.to_bytes(2, 'big') + b'\x77').hex())
inf3 = parse_basic(d3)
print(inf3)
assert abs(inf3['I'] + 12.50) < 1e-6, inf3
assert inf3['temps'][0] == 25.0, inf3

print('\n全部通过：帧结构/校验和/字段解析与 JBD V4 协议一致')
