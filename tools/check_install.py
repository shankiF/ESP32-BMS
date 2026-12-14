# -*- coding: utf-8 -*-
"""检测 EIM 安装活动：目录增长 + 关键路径状态"""
import io, sys, time, os, glob
sys.stdout = io.TextIOWrapper(sys.stdout.buffer, encoding='utf-8', errors='replace')

def dsize(p):
    t = 0; n = 0
    for root, dirs, files in os.walk(p):
        for f in files:
            try: t += os.path.getsize(os.path.join(root, f)); n += 1
            except OSError: pass
    return n, t

paths = [r'D:\esp-idf-env', r'C:\Espressif\tools\python',
         r'C:\Users\shanki.f\AppData\Local\Temp\.tmpO9qQHR']
a = []
for p in paths:
    if os.path.exists(p):
        n, t = dsize(p)
        a.append(t)
        print(f'{p}: {n} 个文件, {t/2**20:.0f}MB')
    else:
        a.append(0)
        print(f'{p}: 不存在')

time.sleep(15)
grow = 0
for i, p in enumerate(paths):
    if os.path.exists(p):
        _, t = dsize(p)
        grow += t - a[i]
print(f'15秒增长: {grow/2**20:.1f}MB')

# EIM 安装的 python 位置
for pat in [r'C:\Espressif\**\python.exe', r'C:\Users\shanki.f\scoop\**\python.exe',
            r'D:\esp-tools\**\python.exe']:
    hits = [p for p in glob.glob(pat, recursive=True)]
    if hits:
        print('python 发现:', hits[:3])
        break
