#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
run_host_selftest.py — 用 PC 上的 MSVC 跑 components/ 里的**真** C 自检

为什么要有这个：
  range_est / APT / 美蒂斯三套黄金向量原先只在**设备开机时**跑一次，不刷机就没人知道
  它红没红 —— APT 自检就因此连续多个版本一直是失败的（响应帧少个长度字节），
  而所有离线校验脚本都是绿的：它们镜像的是协议，不是这段 C 代码。
  本脚本把真代码编成主机可执行文件跑一遍，改完算法/协议当场就能验。

用法（无需 IDF；只要装了 VS2022）：
    PYTHONIOENCODING=utf-8 python tools/run_host_selftest.py

⚠ 只编译这三类**纯逻辑**文件（range_est.c / apt_proto.c / meidisi_proto.c）；
  带 FreeRTOS / NimBLE 依赖的文件不在范围内（esp_log.h 用 tools/host_selftest/ 里的替身）。
"""
import os
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

SRCS = [
    os.path.join('tools', 'host_selftest', 'host_main.c'),
    os.path.join('components', 'range_est', 'range_est.c'),
    os.path.join('components', 'ctrl_comm', 'apt_proto.c'),
    os.path.join('components', 'ctrl_comm', 'meidisi_proto.c'),
    os.path.join('components', 'temp_health', 'temp_health.c'),
]
INCS = [
    os.path.join('tools', 'host_selftest'),            # esp_log.h 替身
    os.path.join('components', 'range_est', 'include'),
    os.path.join('components', 'ctrl_comm', 'include'),
    os.path.join('components', 'temp_health', 'include'),
]

VSVARS_CANDIDATES = [
    r"C:\Program Files\Microsoft Visual Studio\2022\Professional\VC\Auxiliary\Build\vcvars64.bat",
    r"C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat",
    r"C:\Program Files\Microsoft Visual Studio\2022\Enterprise\VC\Auxiliary\Build\vcvars64.bat",
    r"C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat",
]


def find_vcvars():
    for p in VSVARS_CANDIDATES:
        if os.path.exists(p):
            return p
    vswhere = r"C:\Program Files (x86)\Microsoft Visual Studio\Installer\vswhere.exe"
    if os.path.exists(vswhere):
        out = subprocess.run([vswhere, '-latest', '-property', 'installationPath'],
                             capture_output=True, text=True).stdout.strip().splitlines()
        for d in out:
            p = os.path.join(d, 'VC', 'Auxiliary', 'Build', 'vcvars64.bat')
            if os.path.exists(p):
                return p
    return None


def main():
    vcvars = find_vcvars()
    if not vcvars:
        print("找不到 vcvars64.bat（VS2022 未装或路径不在预期列表里）→ 本脚本跳过")
        return 0                       # 环境缺失不算代码失败，别把门禁变成假红

    work = tempfile.mkdtemp(prefix='bms_host_selftest_')
    exe = os.path.join(work, 'host_selftest.exe')
    bat = os.path.join(work, 'build.bat')
    args = ' '.join('/I"%s"' % os.path.join(ROOT, i) for i in INCS)
    files = ' '.join('"%s"' % os.path.join(ROOT, s) for s in SRCS)
    with open(bat, 'w', encoding='utf-8') as f:
        f.write('@echo off\r\n'
                'call "%s" >nul 2>&1\r\n'
                'cd /d "%s"\r\n'
                'cl /nologo /std:c17 /utf-8 /W3 %s %s /Fe:"%s"\r\n'
                'echo CL_EXIT=%%ERRORLEVEL%%\r\n'
                % (vcvars, work, args, files, exe))

    # cl 的诊断走系统 ANSI 代码页（中文 Windows 是 GBK），别按 UTF-8 解，否则全是乱码
    r = subprocess.run(['cmd', '/c', bat], capture_output=True, text=True,
                       encoding='locale', errors='replace')
    out = (r.stdout or '') + (r.stderr or '')
    if 'CL_EXIT=0' not in out or not os.path.exists(exe):
        print("=== 主机编译失败 ===")
        print(out.strip())
        return 1
    # 编译信息里只留 warning，方便发现格式串问题
    for line in out.splitlines():
        if 'warning' in line.lower() or 'error' in line.lower():
            print("  [cl] " + line.strip())

    run = subprocess.run([exe], capture_output=True, text=True,
                         encoding='utf-8', errors='replace', cwd=work)
    sys.stdout.write(run.stdout)
    if run.stderr.strip():
        sys.stdout.write(run.stderr)
    print("=" * 50)
    print("主机自检全部通过" if run.returncode == 0
          else "主机自检有失败项（exit=%d）" % run.returncode)
    return run.returncode


if __name__ == '__main__':
    raise SystemExit(main())
