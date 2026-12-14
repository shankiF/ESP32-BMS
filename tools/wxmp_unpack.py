#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
wxmp_unpack.py — PC 微信小程序包（V1MMWX 加密）解密 + 解包

用途：从本机微信客户端缓存里还原小程序的 JS 源码，用于分析它和设备之间的 BLE 协议。

V1MMWX 解密算法（公开，安全社区已有研究）：
    key = PBKDF2-HMAC-SHA1(password=appid, salt="saltiest", iters=1000, dklen=32)
    iv  = b"the iv: 16 bytes"
    文件 = b"V1MMWX" + AES-256-CBC(原始前 1024 字节) + XOR(其余字节, key=appid[-2])
说明：这里的 appid 是**小程序 id**（即缓存目录名，形如 wxXXXXXXXX，字母数字各半），
     不是使用者的微信账号 id。

解包格式（big-endian，解出的明文以 0xBE 开头）：
    u8  0xBE          # offset 0
    u32 info1         # offset 1
    u32 indexLen      # offset 5  （索引区长度，自 offset 14 起算）
    u32 bodyLen       # offset 9  （数据区长度）
    u8  0xED          # offset 13 lastMark
    u32 fileCount     # offset 14
    fileCount × [ u32 nameLen; name(nameLen); u32 offset; u32 size ]   # offset 相对数据区起点
    数据区            # 起点 = 14 + indexLen（= 解析完所有表项后的位置）

用法：
    python wxmp_unpack.py decrypt <pkg.wxapkg> <appid> <out.wxapkg>
    python wxmp_unpack.py unpack  <pkg.wxapkg> <out_dir>
    python wxmp_unpack.py all <packages_root> <out_dir>   # 批量：解密+解包所有 appid
"""
import os
import sys
import struct
import hashlib
from Crypto.Cipher import AES  # pycryptodome

V1MMWX = b"V1MMWX"
SALT = b"saltiest"
IV = b"the iv: 16 bytes"


def decrypt(in_file: str, appid: str, out_file: str) -> bytes:
    raw = open(in_file, "rb").read()
    if raw[:6] != V1MMWX:
        # 已经是明文包，直接返回
        open(out_file, "wb").write(raw)
        return raw
    enc = raw[6:]
    key = hashlib.pbkdf2_hmac("sha1", appid.encode("ascii"), SALT, 1000, 32)
    head = AES.new(key, AES.MODE_CBC, IV).decrypt(enc[:1024])
    xor_key = ord(appid[-2]) if len(appid) > 2 else 0x66
    rest = bytes(b ^ xor_key for b in enc[1024:])
    out = head + rest
    open(out_file, "wb").write(out)
    return out


def _u32(buf: bytes, off: int) -> int:
    return struct.unpack_from(">I", buf, off)[0]


def unpack(dec_file: str, out_dir: str) -> int:
    """返回解出的文件数；明文必须是 0xBE 开头。"""
    buf = open(dec_file, "rb").read()
    if not buf or buf[0] != 0xBE:
        raise ValueError("不是有效的明文 wxapkg（首字节应为 0xBE，实际 0x%02X）"
                         % (buf[0] if buf else 0))
    index_len = _u32(buf, 5)
    file_count = _u32(buf, 14)
    p = 18
    entries = []
    for _ in range(file_count):
        name_len = _u32(buf, p); p += 4
        name = buf[p:p + name_len].decode("utf-8", "replace"); p += name_len
        foff = _u32(buf, p); p += 4
        fsize = _u32(buf, p); p += 4
        entries.append((name, foff, fsize))
    data_start = p
    if data_start != 14 + index_len:
        # 以解析结果为准（不同版本 header 字段口径略有差异）
        print("  [warn] data_start=%d, 14+indexLen=%d" % (data_start, 14 + index_len))
    n = 0
    for name, foff, fsize in entries:
        content = buf[data_start + foff: data_start + foff + fsize]
        rel = name.lstrip("/")
        dst = os.path.join(out_dir, rel.replace("/", os.sep))
        os.makedirs(os.path.dirname(dst) or out_dir, exist_ok=True)
        with open(dst, "wb") as f:
            f.write(content)
        n += 1
    return n


def process_dir(appid_dir: str, out_root: str) -> dict:
    appid = os.path.basename(appid_dir.rstrip("/\\"))
    got = {}
    for ver in sorted(os.listdir(appid_dir)):
        pdir = os.path.join(appid_dir, ver)
        if not os.path.isdir(pdir):
            continue
        for fn in os.listdir(pdir):
            if not fn.lower().endswith(".wxapkg"):
                continue
            src = os.path.join(pdir, fn)
            out_wx = os.path.join(out_root, appid, ver, fn)
            os.makedirs(os.path.dirname(out_wx), exist_ok=True)
            try:
                dec = decrypt(src, appid, out_wx)
                if dec[:6] != V1MMWX and dec and dec[0] == 0xBE:
                    dst = os.path.join(out_root, appid, ver, fn + ".d")
                    cnt = unpack(out_wx, dst)
                    got[f"{ver}/{fn}"] = cnt
            except Exception as e:
                print("  [!] %s/%s: %s" % (appid, ver, e))
    return got


def main():
    if len(sys.argv) < 2:
        print(__doc__); return
    cmd = sys.argv[1]
    if cmd == "decrypt":
        decrypt(sys.argv[2], sys.argv[3], sys.argv[4])
        print("ok ->", sys.argv[4])
    elif cmd == "unpack":
        print("files:", unpack(sys.argv[2], sys.argv[3]))
    elif cmd == "all":
        root, out = sys.argv[2], sys.argv[3]
        for appid in sorted(os.listdir(root)):
            d = os.path.join(root, appid)
            if not os.path.isdir(d):
                continue
            got = process_dir(d, out)
            if got:
                print("%s -> %s" % (appid, got))
    else:
        print(__doc__)


if __name__ == "__main__":
    main()
