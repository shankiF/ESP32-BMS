# -*- coding: utf-8 -*-
"""在 bash(MSYSTEM 注入) 环境下调用 idf_tools.py export，先移除 MSYSTEM 变量"""
import os, sys, runpy

os.environ.pop('MSYSTEM', None)
os.environ.pop('MSYSTEM_CARCH', None)
os.environ.pop('MSYSTEM_CHOST', None)
os.environ.pop('MSYSTEM_PREFIX', None)
os.environ['IDF_PATH'] = r'D:\esp-idf-env\v6.0.2\esp-idf'
os.environ['IDF_TOOLS_PATH'] = r'C:\Espressif'
sys.path.insert(0, os.path.join(os.environ['IDF_PATH'], 'tools'))
sys.argv = ['idf_tools.py', 'export']
runpy.run_path(os.path.join(os.environ['IDF_PATH'], 'tools', 'idf_tools.py'), run_name='__main__')
