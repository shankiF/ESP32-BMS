#!/bin/bash
# ESP-BMS 固件编译脚本（ESP-IDF v6.0.2，手动工具环境）
set -u

export IDF_PATH="D:/esp-idf-env/v6.0.2/esp-idf"
export IDF_TOOLS_PATH="C:/Espressif"
export IDF_TARGET="esp32c3"

PY="/c/Espressif/tools/python/v6.0.2/venv/Scripts/python.exe"
export PATH="/c/Espressif/tools/python/v6.0.2/venv/Scripts:\
/c/Espressif/tools/cmake/4.0.3/bin:\
/c/Espressif/tools/ninja/1.12.1:\
/c/Espressif/tools/ccache/4.12.1:\
/c/Espressif/tools/riscv32-esp-elf/esp-15.2.0_20251204/riscv32-esp-elf/bin:\
$PATH"

cd "/d/SourceCode/ESP-BMS" || exit 1

if [ "${1:-}" = "clean" ]; then
    "$PY" "$IDF_PATH/tools/idf.py" fullclean || exit 1
fi

if [ ! -f build/sdkconfig ]; then
    "$PY" "$IDF_PATH/tools/idf.py" set-target esp32c3 || exit 1
fi

"$PY" "$IDF_PATH/tools/idf.py" build 2>&1
exit $?
