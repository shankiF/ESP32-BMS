#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""sync_release_source.py — 把当前源码同步进 release/source（发布基线）

结构照旧：只同步 5 个目录 + 4 个顶层文件，**不带** build/ tmp/ release/ .workbuddy/ 等。
默认只报告差异；加 --apply 才真写。删除也传播（基线里多出来的文件会被删），
但先打印清单，避免悄悄丢掉东西。
"""
import argparse
import filecmp
import os
import shutil
import sys

sys.stdout.reconfigure(encoding='utf-8', errors='replace')
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DST = os.path.join(ROOT, 'release', 'source')

DIRS = ['main', 'components', 'tools', 'analysis', 'managed_components']
FILES = ['CMakeLists.txt', 'dependencies.lock', 'partitions.csv', 'sdkconfig.defaults']


def walk(base, rel):
    out = set()
    for dn, dns, fns in os.walk(os.path.join(base, rel)):
        # build/__pycache__/.git 是老规矩；obj|bin 是 2026-10-27 加的：
        # JkLicenseGen（C# 授权工具）的 MSBuild 中间产物里**写着工程绝对路径**，
        # VS 一发现基线里也有 .csproj 就会对它做一次 design-time restore，
        # 把 release/source 那份的 obj/ 改写成"指向基线自己"→ 同步永远达不到 0/0/0，
        # 还会往发布基线里塞一份带基线路径的缓存。这些是编译垃圾，不进基线。
        dns[:] = [x for x in dns if x not in ('build', '__pycache__', '.git', 'obj', 'bin')]
        for f in fns:
            p = os.path.relpath(os.path.join(dn, f), base).replace('\\', '/')
            out.add(p)
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--apply', action='store_true', help='真的写入（默认只报告）')
    a = ap.parse_args()

    add, upd, dele = [], [], []
    for rel in DIRS:
        src_dir = os.path.join(ROOT, rel)
        dst_dir = os.path.join(DST, rel)
        if not os.path.isdir(src_dir):
            print('跳过（工作树里没有）:', rel)
            continue
        src_f = walk(ROOT, rel)
        dst_f = walk(DST, rel) if os.path.isdir(dst_dir) else set()
        add += sorted(src_f - dst_f)
        dele += sorted(dst_f - src_f)
        for p in sorted(src_f & dst_f):
            if not filecmp.cmp(os.path.join(ROOT, p), os.path.join(DST, p), shallow=False):
                upd.append(p)
    for rel in FILES:
        s, d = os.path.join(ROOT, rel), os.path.join(DST, rel)
        if not os.path.exists(s):
            continue
        if not os.path.exists(d):
            add.append(rel)
        elif not filecmp.cmp(s, d, shallow=False):
            upd.append(rel)

    print('新增 %d / 更新 %d / 删除 %d' % (len(add), len(upd), len(dele)))
    for tag, lst in (('A', add), ('M', upd), ('D', dele)):
        for p in lst:
            print('  %s %s' % (tag, p))
    if not a.apply:
        print('\n（只是报告，没写任何东西；加 --apply 才同步）')
        return 0
    if not (add or upd or dele):
        print('已经是最新的，无需同步')
        return 0

    for p in add + upd:
        d = os.path.join(DST, p)
        os.makedirs(os.path.dirname(d), exist_ok=True)
        shutil.copy2(os.path.join(ROOT, p), d)
    for p in dele:
        os.remove(os.path.join(DST, p))
    for rel in DIRS:                      # 清掉空的遗留目录
        d = os.path.join(DST, rel)
        for dn, dns, fns in os.walk(d, topdown=False):
            if not fns and not dns and dn != d:
                os.rmdir(dn)
    print('\n已写入 release/source')
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
