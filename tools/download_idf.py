# -*- coding: utf-8 -*-
"""下载 ESP-IDF v6.0.2 Windows 完整离线包（3.3GB），支持断点续传，输出进度日志"""
import io, sys, os, time, urllib.request

sys.stdout = io.TextIOWrapper(sys.stdout.buffer, encoding='utf-8', errors='replace')

URL = 'https://dl.espressif.com/dl/eim/archive_v6.0.2_windows-x64.zst'
DST = r'D:\esp-tools\archive_v6.0.2_windows-x64.zst'
TOTAL = 3313790885

def fmt(b): return f'{b/2**30:.2f}GB'

part = DST + '.part'
downloaded = 0
if os.path.exists(part):
    downloaded = os.path.getsize(part)
print(f'resume from {fmt(downloaded)}', flush=True)

t0 = time.time()
while downloaded < TOTAL:
    req = urllib.request.Request(URL)
    req.add_header('Range', f'bytes={downloaded}-')
    try:
        r = urllib.request.urlopen(req, timeout=60)
        with open(part, 'ab') as f:
            while True:
                chunk = r.read(1 << 20)
                if not chunk:
                    break
                f.write(chunk)
                downloaded += len(chunk)
                if downloaded % (100 << 20) < (1 << 20):  # 每约100MB打一行
                    speed = downloaded / max(time.time() - t0, 1) / 2**20
                    print(f'{fmt(downloaded)}/{fmt(TOTAL)}  {speed:.1f}MB/s', flush=True)
    except Exception as e:
        print(f'retry after error: {e}', flush=True)
        time.sleep(3)
        if os.path.exists(part):
            downloaded = os.path.getsize(part)

if downloaded >= TOTAL:
    os.replace(part, DST)
    print(f'DONE {fmt(os.path.getsize(DST))} in {time.time()-t0:.0f}s', flush=True)
