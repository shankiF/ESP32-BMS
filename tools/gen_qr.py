# -*- coding: utf-8 -*-
"""生成配置页二维码 C 数组：内容固定为 http://192.168.4.1（SoftAP 默认网关）。

输出 components/lcd_display/qrcode_data.c 与 include/qrcode_data.h。
位图含 2 模块静区（border），总尺寸 QR_SIZE×QR_SIZE，行主序、MSB=最左模块。
依赖：pip install segno
"""
import io, os, sys
sys.stdout = io.TextIOWrapper(sys.stdout.buffer, encoding='utf-8', errors='replace')
# 优先用 venv 里的 segno；否则用 tools/_vendor 内置副本（离线可用）
try:
    import segno
except ImportError:
    sys.path.insert(0, os.path.join(os.path.dirname(__file__), "_vendor", "segno_pkg"))
    import segno

OUT = r"D:\SourceCode\ESP-BMS\components\lcd_display\qrcode_data.c"
OUTH = r"D:\SourceCode\ESP-BMS\components\lcd_display\include\qrcode_data.h"

TEXT = "http://192.168.4.1"
BORDER = 2

qr = segno.make(TEXT, error='m')
n = qr.version * 4 + 17 + BORDER * 2          # 符号矩阵 + 静区

def cell(r, c):
    """(r,c) 含静区的模块坐标 → 是否为黑"""
    rr, cc = r - BORDER, c - BORDER
    if rr < 0 or cc < 0 or rr >= n - 2 * BORDER or cc >= n - 2 * BORDER:
        return False
    return qr.matrix[rr][cc] == 1

rows = []
for r in range(n):
    row = []
    for b in range((n + 7) // 8):
        byte = 0
        for k in range(8):
            c = b * 8 + k
            if c < n and cell(r, c):
                byte |= 0x80 >> k
        row.append(byte)
    rows.append(row)

with io.open(OUT, "w", encoding="utf-8") as f:
    f.write("/* 自动生成：tools/gen_qr.py — 内容 %s，请勿手改 */\n" % TEXT)
    f.write('#include "qrcode_data.h"\n\n')
    f.write("const uint8_t qr_bitmap[%d][%d] = {\n" % (n, (n + 7) // 8))
    for row in rows:
        f.write("    {" + ",".join("0x%02X" % b for b in row) + "},\n")
    f.write("};\n")

with io.open(OUTH, "w", encoding="utf-8") as f:
    f.write("/* 自动生成：tools/gen_qr.py — 请勿手改 */\n#pragma once\n\n#include <stdint.h>\n\n")
    f.write("#define QR_SIZE %d\n" % n)
    f.write("extern const uint8_t qr_bitmap[QR_SIZE][%d];\n" % ((n + 7) // 8))

print("OK: QR %dx%d (v%d, ecc M) for %s" % (n, n, qr.version, TEXT))
