# -*- coding: utf-8 -*-
"""从固件里按"日志格式"聚集出应用自己的日志串，并按主题分类打印。

ESP-IDF 的 ESP_LOGx 把格式串放在 .rodata，形如 "E (%lu) %s: xxx" 或裸格式串。
这里把固件里**不像库文件**的短字符串归为"应用日志"，便于逆向对比。
"""
import io, os, re, sys
sys.stdout = io.TextIOWrapper(sys.stdout.buffer, encoding="utf-8", errors="replace")

p = sys.argv[1]
d = open(p, "rb").read()


def extract_strings(data, minlen=3, maxlen=200):
    out, cur = [], bytearray()
    for b in data:
        if 0x20 <= b < 0x7F or b >= 0x80:
            cur.append(b)
        else:
            if minlen <= len(cur) <= maxlen:
                s = cur.decode("utf-8", "replace")
                if s.isascii() or all(c.isprintable() for c in s):
                    out.append(s)
            cur = bytearray()
    return out


strs = extract_strings(d)
# 去重保序
seen, uniq = set(), []
for s in strs:
    if s not in seen:
        seen.add(s)
        uniq.append(s)

# 过滤：排除 HTML/CSS/JS、库符号、纯 hex、路径
def is_app(s):
    if len(s) < 3 or len(s) > 120:
        return False
    if any(k in s for k in ("<!doctype", "<html", "</", "http://", "https://",
                            "IDF/components", ".c:", "0x%", "sizeof", "==")):
        return False
    if re.fullmatch(r"[0-9A-Fa-f:.\-_/ ]+", s):
        return False
    if s.startswith(("/", ".", "(")):
        return False
    return True


app = [s for s in uniq if is_app(s)]

THEMES = [
    ("连接/扫描", r"connect|scan|disc|rssi|advert|peer|target|find|Found|lost|lost "),
    ("GATT/服务/特征", r"FFE|FF0|svc|SVC|chr|CHAR|handle|CCCD|token|subscri|notify|indicate|MTU"),
    ("超时/重试", r"timeout|TIMEOUT|retry|Retry|retry|delay|wait|Wait|fail|Fail|error|Error"),
    ("JK 协议", r"jk|JK|55 ?AA|AA ?55|EB ?90|frame|Frame|parse|Parse|crc|CRC|checksum"),
    ("鉴权/授权", r"auth|Auth|licen|password|Password|record|locked"),
    ("数据/刷新", r"poll|refresh|update|Update|tick|period|interval|\bHz\b"),
]

print("=" * 72)
print(f"固件应用字符串分析：{os.path.basename(p)}")
print(f"总字符串 {len(uniq)}，疑似应用串 {len(app)}")
print("=" * 72)
for name, pat in THEMES:
    rx = re.compile(pat)
    hits = [s for s in app if rx.search(s)]
    print(f"\n########## {name}（{len(hits)}） ##########")
    for s in hits[:80]:
        print("  " + s)
