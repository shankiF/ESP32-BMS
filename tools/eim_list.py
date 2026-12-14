# -*- coding: utf-8 -*-
"""分析 EIM 页面的数据源，找出安装器直链"""
import io, sys, re
sys.stdout = io.TextIOWrapper(sys.stdout.buffer, encoding='utf-8', errors='replace')
import urllib.request

html = urllib.request.urlopen('https://dl.espressif.com/dl/eim/', timeout=20).read().decode('utf-8', 'replace')

# 找所有 fetch/xhr 的 URL
for m in re.finditer(r'(?:fetch|axios\.get|\.get|\.open)\s*\(\s*[\"\`]([^\"\`]+)[\"\`]', html):
    print('FETCH:', m.group(1))

# 找 json 文件引用
for m in re.finditer(r'[\"\`]([^\"\`]*\.json)[\"\`]', html):
    print('JSON:', m.group(1))

# 找 github release 链接模式
for m in re.finditer(r'https://[^\s\"\`<>]*github[^\s\"\`<>]*', html):
    print('GH:', m.group(0)[:150])
