# JkLicenseGen — JK / CAR-BMS 授权码生成器（WPF）

按设备码算出 v1.1 正式版的 12 位授权码。**算法已用两组实机真值校验通过**，不是猜的。

## 算法

```
digest = HMAC_SHA256(
             key = "C3BMS-Core1366-DisplayKey",
             msg = "CAR-BMS-DISPLAY-V1|<设备码>|PERM")        ← 设备码保留横线
授权码 = Crockford Base32(摘要位流的前 12 个 5-bit 组)
显示   = XXXX-XXXX-XXXX
```

常量与取位方式全部来自对 `v1.1正式版.bin` 的反汇编（见 `analysis/v1.1授权码算法逆向.md`）：
- 密钥/盐在固件里是混淆存放的，解混淆函数 `0x4200fb2e`：`dst[i] = src[i] ^ ((base + step*i) & 0xFF)`
- Base32 编码对应固件 `base32_encode()` @`0x4200fca8`，字母表 `0123456789ABCDEFGHJKMNPQRSTVWXYZ`（无 I/L/O/U）

**校验真值**（程序启动会自动跑自检，对不上会直接报错）：

| 设备码 | 授权码 |
|---|---|
| `2B1A-7526-368099` | `67RF-ZQN1-T77D` |
| `E918-3F3B-784528` | `213S-Z6NM-P4B5` |

## 编译

解决方案文件给了两个，挑你 VS 认的那个打开：

- `JkLicenseGen.slnx` —— 新式 XML 方案文件（VS 2026 / 新版默认）
- `JkLicenseGen.sln` —— 传统方案文件（老版本 VS / `dotnet build` 都认）

命令行（不需要方案文件也能编）：

```bat
dotnet build tools\JkLicenseGen\JkLicenseGen.csproj -c Release
```

产物在 `tools\JkLicenseGen\bin\Release\net48\JkLicenseGen.exe`（单文件，可直接拷走）。

> 目标框架是 **net48**（.NET Framework 4.8，Win10/11 自带，生成的 exe 拷到别的电脑不用装运行时）。
> 想改用 .NET 6/8：把 csproj 里的 `<TargetFramework>net48</TargetFramework>` 改成
> `net6.0-windows` / `net8.0-windows` 即可，其余不用动——但需要装对应 SDK。

## 用法

1. 在设备的**配置页/诊断页**上看到设备码（形如 `2B1A-7526-368099`）
2. 粘进输入框（横线、空格、大小写都无所谓，程序会自动归一化），回车或点「生成授权码」
3. 点「复制」，回到设备页面填进授权码框

- 输入不合法（长度不是 14、前 8 位不是十六进制、后 6 位不是数字）会在下方红字提示
- 「算法自检」按钮会当场用上面两组真值验证，用来确认常量没被人改坏

## 文件

| 文件 | 说明 |
|---|---|
| `LicenseAlgorithm.cs` | 算法本体（归一化 / HMAC / Base32 / 自检），与 UI 无关，可单独复用 |
| `MainWindow.xaml(.cs)` | 界面 |
| `App.xaml.cs` | 启动时自检 |
| `JkLicenseGen.csproj` | 工程文件（net48 + WPF） |

命令行对照实现（Python，已验证）：`tools/gen_jk_license.py`

> ⚠ 本项目重构版 `car_bms_display` 已移除授权功能，此工具仅供还原/救急原版设备使用。
