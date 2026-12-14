# -*- coding: utf-8 -*-
"""idf.py 包装器：去除 MSYSTEM（Git Bash 下 idf.py 只警告不执行），
手动注入 IDF 工具环境后通过 runpy 调用 idf.py 主入口。

用法（必须用 venv python 运行）：
    python tools/idf_run.py set-target esp32c3
    python tools/idf_run.py build
    python tools/idf_run.py fullclean
"""
import os, sys, runpy

IDF_PATH = r'D:\esp-idf-env\v6.0.2\esp-idf'
IDF_TOOLS = r'C:\Espressif'
VENV_SCRIPTS = r'C:\Espressif\tools\python\v6.0.2\venv\Scripts'

for v in ('MSYSTEM', 'MSYSTEM_CARCH', 'MSYSTEM_CHOST', 'MSYSTEM_PREFIX'):
    os.environ.pop(v, None)

os.environ['IDF_PATH'] = IDF_PATH
os.environ['IDF_TOOLS_PATH'] = IDF_TOOLS
os.environ['IDF_TARGET'] = 'esp32c3'
os.environ['ESP_IDF_VERSION'] = '6.0.2'
# idf.py 按 IDF 约定寻找 python env（IDF_TOOLS_PATH\python_env\...），
# 我们的 venv 是 EIM 约定路径，显式指定
os.environ['IDF_PYTHON_ENV_PATH'] = r'C:\Espressif\tools\python\v6.0.2\venv'

tools_path = ';'.join([
    VENV_SCRIPTS,
    r'C:\Espressif\tools\cmake\4.0.3\bin',
    r'C:\Espressif\tools\ninja\1.12.1',
    r'C:\Espressif\tools\ccache\4.12.1',
    r'C:\Espressif\tools\riscv32-esp-elf\esp-15.2.0_20251204\riscv32-esp-elf\bin',
    r'C:\Espressif\tools\idf-exe\1.0.3',
])
os.environ['PATH'] = tools_path + ';' + os.environ.get('PATH', '')

sys.path.insert(0, os.path.join(IDF_PATH, 'tools'))
sys.argv = ['idf.py'] + sys.argv[1:]
runpy.run_path(os.path.join(IDF_PATH, 'tools', 'idf.py'), run_name='__main__')
