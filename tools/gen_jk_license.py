# -*- coding: utf-8 -*-
"""JK/CAR-BMS 授权码生成器（v1.1正式版协议）

算法来源：对 v1.1正式版.bin 逆向并用**两组真实 (设备码, 授权码) 实测校验通过**
（见 analysis/v1.1授权码算法逆向.md）。

    HMAC = HMAC-SHA256(key="C3BMS-Core1366-DisplayKey",
                       msg="CAR-BMS-DISPLAY-V1|<设备码>|PERM")
    授权码 = Crockford Base32(HMAC 摘要位流的前 12 个 5-bit 组)
    显示   = XXXX-XXXX-XXXX

用法：
    python gen_jk_license.py 2B1A-7526-368099      # 命令行
    python gen_jk_license.py --selftest            # 自检（用两组真值验证算法）
    python gen_jk_license.py                       # 打开图形界面
"""
import hashlib
import hmac
import re
import sys

KEY = b"C3BMS-Core1366-DisplayKey"
SALT_PREFIX = "CAR-BMS-DISPLAY-V1"
SALT_SUFFIX = "PERM"
# Crockford Base32：去掉了容易混淆的 I / L / O / U
B32 = "0123456789ABCDEFGHJKMNPQRSTVWXYZ"

# 实测真值（用于自检，别删）
KNOWN = [
    ("2B1A-7526-368099", "67RF-ZQN1-T77D"),
    ("E918-3F3B-784528", "213S-Z6NM-P4B5"),
]


def normalize_devcode(s):
    """设备码归一化：去掉分隔符、转大写，还原成 XXXX-XXXX-NNNNNN。"""
    raw = re.sub(r'[^0-9A-Fa-f]', '', (s or '').strip()).upper()
    if len(raw) != 14:
        raise ValueError("设备码应为 8 位十六进制 + 6 位数字（如 2B1A-7526-368099），"
                         "当前有效字符 %d 个" % len(raw))
    if not re.fullmatch(r'[0-9A-F]{8}[0-9]{6}', raw):
        raise ValueError("设备码格式不对：前 8 位应是 0-9/A-F，后 6 位应是数字")
    return '%s-%s-%s' % (raw[0:4], raw[4:8], raw[8:14])


def base32_from_digest(d, n=12):
    """从摘要的位流开头取 n 个 5-bit 组 → Crockford Base32。
    对应固件里的 base32_encode() @0x4200fca8：
        bit = 5*i; k = bit>>3; off = bit&7
        v = (d[k]<<16) | (d[k+1]<<8) | d[k+2]
        out[i] = B32[(v >> (19 - off)) & 31]
    """
    val = int.from_bytes(d, 'big')
    total = len(d) * 8
    out = []
    for i in range(n):
        pos = 5 * i
        if pos + 5 > total:
            break
        out.append(B32[(val >> (total - pos - 5)) & 0x1F])
    return ''.join(out)


def license_from_devcode(devcode):
    """设备码 → 授权码（XXXX-XXXX-XXXX）"""
    dev = normalize_devcode(devcode)
    msg = ('%s|%s|%s' % (SALT_PREFIX, dev, SALT_SUFFIX)).encode()
    d = hmac.new(KEY, msg, hashlib.sha256).digest()
    lic = base32_from_digest(d)
    return '%s-%s-%s' % (lic[0:4], lic[4:8], lic[8:12]), dev


def selftest():
    ok = True
    print('算法自检（两组真值来自实机）')
    for dev, want in KNOWN:
        got, norm = license_from_devcode(dev)
        good = (got == want)
        ok &= good
        print('  %s  期望 %s  实算 %s  %s'
              % (norm, want, got, 'OK' if good else 'FAIL'))
    print('结果：%s' % ('全部通过 ✓' if ok else '不一致 ✗ —— 算法或常量有问题'))
    return ok


def main_cli():
    if len(sys.argv) < 2:
        return None
    if sys.argv[1] in ('--selftest', '-t'):
        return 0 if selftest() else 1
    dev = ' '.join(sys.argv[1:])
    try:
        lic, norm = license_from_devcode(dev)
    except ValueError as e:
        print('输入有误：%s' % e)
        return 2
    print('设备码：%s' % norm)
    print('授权码：%s' % lic)
    return 0


def main_gui():
    import tkinter as tk
    from tkinter import messagebox

    root = tk.Tk()
    root.title('JK 授权码生成器  (CAR-BMS v1.1)')
    root.resizable(False, False)

    tk.Label(root, text='设备码（屏幕或网页诊断页上显示的 XXXX-XXXX-NNNNNN）').grid(
        row=0, column=0, columnspan=2, sticky='w', padx=12, pady=(12, 4))
    ent = tk.Entry(root, width=30, font=('Consolas', 13))
    ent.grid(row=1, column=0, columnspan=2, padx=12, sticky='we')

    tk.Label(root, text='授权码').grid(row=2, column=0, columnspan=2,
                                       sticky='w', padx=12, pady=(12, 4))
    out = tk.Entry(root, width=30, font=('Consolas', 16, 'bold'),
                   fg='#0a7a2f', readonlybackground='white')
    out.grid(row=3, column=0, columnspan=2, padx=12, sticky='we')
    out.configure(state='readonly')

    def gen(_event=None):
        try:
            lic, norm = license_from_devcode(ent.get())
        except ValueError as e:
            messagebox.showerror('输入有误', str(e))
            return
        ent.delete(0, 'end')
        ent.insert(0, norm)
        out.configure(state='normal')
        out.delete(0, 'end')
        out.insert(0, lic)
        out.configure(state='readonly')

    def copy():
        v = out.get()
        if v:
            root.clipboard_clear()
            root.clipboard_append(v)
            messagebox.showinfo('已复制', '授权码已复制到剪贴板：\n' + v)

    def test():
        messagebox.showinfo('自检', '两组实机真值均通过 ✓' if selftest()
                            else '自检未通过 ✗')

    tk.Button(root, text='生成授权码', command=gen, width=14).grid(
        row=4, column=0, padx=12, pady=12, sticky='w')
    tk.Button(root, text='复制', command=copy, width=8).grid(
        row=4, column=1, padx=(0, 12), pady=12, sticky='e')
    tk.Button(root, text='算法自检', command=test).grid(
        row=5, column=0, columnspan=2, padx=12, pady=(0, 12), sticky='we')

    ent.bind('<Return>', gen)
    ent.focus_set()
    root.mainloop()
    return 0


if __name__ == '__main__':
    r = main_cli()
    if r is not None:
        sys.exit(r)
    sys.exit(main_gui())
