# ESP32-BMS — 电动车 BMS / 控制器仪表显示屏

基于 **ESP32-C3** + **ST7789 TFT 彩屏**的电动车仪表盘固件，通过 BLE 同时连接**保护板（BMS）**和**控制器**，实时显示电压、电流、功率、电量、温度、续航里程等数据，并提供 Web 配置页面。

## 功能特性

- **多协议 BMS**：支持 JK / JBD / ANT 等常见保护板（BLE 连接，自动识别帧头）
- **控制器支持**：美蒂斯、APT 两种控制器协议，采集转速/温度/电流并换算车速
- **动态续航估算**：根据实时功率与剩余电量学习 km/Wh，动态修正里程
- **温度健康监测**：自动识别未安装的温度传感器并跳过轮播
- **TFT 彩屏 UI**：320×240（3.2 寸）/ 320×170（1.9 寸）横屏，开机动画、功率条、速度表、告警
- **Web 配置模式**：10 秒内连续重启 3 次进入配置模式，开启 `CAR-BMS` 热点 + 强制门户，可配置 BMS 类型/MAC、控制器类型/MAC、屏幕参数、轮胎尺寸、电量/功率满量程等
- **NVS 配置持久化**：所有参数掉电保存，逐字段校验、缺键回落默认值

## 硬件

| 项目 | 说明 |
|------|------|
| 主控 | ESP32-C3-WROOM-02-N4（RISC-V，WiFi + BLE 5.0） |
| 屏幕 | ST7789 SPI TFT，240×320 分辨率（横屏使用） |
| 连接 | BMS BLE + 控制器 BLE（双连接） |
| 分区 | NVS 24K @0x9000 / PHY 4K / factory app 3MB @0x10000 |

## 编译与烧录

需要 **ESP-IDF v5.x/v6**（项目在 v6.0.2 验证过）。

```bash
idf.py set-target esp32c3
idf.py menuconfig          # 可选：调整Flash、串口等
idf.py build
idf.py -p COM口 flash monitor
```

> 在 Windows Git Bash 下 `idf.py` 可能提示 MSys/Mingw 不支持，请用 ESP-IDF 官方命令行环境（ESP-IDF PowerShell / CMD）。

## 进入配置模式

1. 设备上电后，**10 秒内连续重启 3 次**（断电再上电）
2. 手机/电脑连接 WiFi 热点 **`CAR-BMS`**
3. 浏览器打开强制门户（通常是 `192.168.4.1`），即可配置 BMS、控制器、屏幕等参数
4. 配置保存后自动重启进入正常模式

正常模式下若已配置设备，**60 秒内无 Web 访问**会自动退出配置模式。

## 目录结构

```
├── main/                  # 主程序：启动流程、模式切换、UI 循环
├── components/
│   ├── bms_comm/          # BMS BLE 通信与多协议解析（JK/JBD/ANT）
│   ├── ctrl_comm/         # 控制器 BLE 通信（美蒂斯/APT）
│   ├── range_est/         # 动态续航估算
│   ├── temp_health/       # 温度传感器健康检测
│   ├── lcd_display/       # LCD 驱动、字体、图形、开机动画
│   ├── nvs_config/        # 配置存取与默认值
│   └── web_interface/     # Web 配置服务与 API
├── managed_components/    # IDF 组件管理器依赖（espressif/cjson）
├── tools/                 # 开发/校验脚本
├── partitions.csv         # 分区表
├── sdkconfig(defaults)    # 编译配置
└── release/               # 发布固件（见下）
```

## 固件

`release/` 目录提供最新发布固件：

| 文件 | 说明 |
|------|------|
| `car_bms_display_v2.38_merged.bin` | **完整合并固件**，烧录到 `0x0`（含 bootloader / 分区表 / app） |
| `car_bms_display_v2.38_app_0x10000.bin` | 仅 app 固件，烧录到 `0x10000`（升级用，保留 NVS 配置） |

烧录命令示例：

```bash
# 完整刷机（会清除配置）
esptool.py -p COM口 write_flash 0x0 release/car_bms_display_v2.38_merged.bin

# 仅升级固件（保留配置）
esptool.py -p COM口 write_flash 0x10000 release/car_bms_display_v2.38_app_0x10000.bin
```

## 许可

仅供个人学习与 DIY 使用。
