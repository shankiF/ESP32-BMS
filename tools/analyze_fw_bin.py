# -*- coding: utf-8 -*-
"""分析 ESP32 固件 .bin：解析 app 描述符 + 提取字符串（无 strings 命令时的替代）

用法：python tools/analyze_fw_bin.py <firmware.bin> [--grep 关键字]
"""
import io, os, re, sys
sys.stdout = io.TextIOWrapper(sys.stdout.buffer, encoding="utf-8", errors="replace")

# ESP-IDF esp_app_desc_t
# image header(24B) + 首个 segment header(8B) → 正常在 0x20
# ⚠ 但**实测朋友的固件 app_desc 在 0x10**：因为其镜像只有 3 个段、
#   且 app_desc 位于首个段的起始（段头里的地址字段布局随 chip 而变化）。
#   这里改为**扫描 magic_word 0xABCD5432**定位，最稳。
def find_desc_off(d):
    """ESP-IDF app_desc.magic_word == 0xABCD5432（小端字节 32 54 CD AB）"""
    pat = b"\x32\x54\xcd\xab"
    i = d.find(pat)
    return i if i >= 0 else 0x20

FIELDS = [
    ("magic_word",    4, "I"),
    ("secure_version", 4, "I"),
    ("reserv1",        8, None),
    ("version",       32, None),
    ("project_name",  32, None),
    ("time",          16, None),
    ("date",          16, None),
    ("idf_ver",       32, None),
    ("app_elf_sha256", 32, None),
]


def parse_desc(d):
    off = find_desc_off(d)
    out = {"_offset": hex(off)}
    for name, size, _ in FIELDS:
        raw = d[off:off + size]
        off += size
        if name in ("magic_word", "secure_version", "reserv1"):
            out[name] = raw.hex()
        else:
            out[name] = raw.rstrip(b"\x00").decode("utf-8", "replace")
    return out


def extract_strings(d, minlen=4):
    """提取常见字符串（可打印 ASCII + UTF-8 中文），按出现顺序去重"""
    out = []
    cur = bytearray()
    i = 0
    while i < len(d):
        b = d[i]
        if 0x20 <= b < 0x7F or b >= 0x80:      # 可打印或高位（UTF-8）
            cur.append(b)
            i += 1
        else:
            if len(cur) >= minlen:
                s = cur.decode("utf-8", "replace")
                if sum(1 for c in s if c.isprintable()) >= len(s) * 0.85:
                    out.append(s)
            cur = bytearray()
            i += 1
    if len(cur) >= minlen:
        out.append(cur.decode("utf-8", "replace"))
    return out


if __name__ == "__main__":
    if len(sys.argv) < 2:
        print(__doc__)
        sys.exit(1)
    path = sys.argv[1]
    grep = None
    if "--grep" in sys.argv:
        grep = sys.argv[sys.argv.index("--grep") + 1]

    d = open(path, "rb").read()
    print("=" * 70)
    print("固件:", os.path.basename(path), f"({len(d)} bytes)")
    print("=" * 70)
    desc = parse_desc(d)
    print("\n[应用描述符 esp_app_desc_t]")
    for k, v in desc.items():
        print(f"  {k:16s} = {v!r}")

    strs = extract_strings(d)
    if grep:
        pat = re.compile(grep, re.I)
        hits = [s for s in strs if pat.search(s)]
        print(f"\n[字符串匹配 {grep!r}] 命中 {len(hits)} 条")
        for s in hits[:200]:
            print("  " + s)
    else:
        print(f"\n[字符串总数] {len(strs)}")
        print("  用 --grep 关键字 过滤，例如 --grep bluetooth / --grep FF00")
