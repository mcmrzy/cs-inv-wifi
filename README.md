# CS Inv WiFi · 逆变器面板、通信固件与配套工具

辰烁科技逆变器的 ESP32 固件与生产、调试工具。先看控制板的连接方式。通过 Modbus 访问逆变器主控的屏幕使用 **[统一面板](esp32_modbus_panel/README.md)**，ESP32 直接连接 DSP 的板卡使用 **[直连控制器](esp32_direct/README.md)**，由 ARM 转发数据的 L10 通信模块使用 **[L10 工程](esp32c3_l10_idf/)**。

[屏幕使用说明](esp32_modbus_panel/docs/逆变器屏幕使用说明.html) · [出厂与售后工作台](esp32_direct/tools/README_WEB.md) · [Windows 逆变器助手](tools/csergy_inverter_pc/README.md) · [Home Assistant 接入](esp32_modbus_panel/docs/modbus-0.6.75-ha.md)

## 当前源码版本

| 工程 | 版本 | 版本来源 |
| --- | --- | --- |
| ESP32-C3 统一面板，4 MB | `0.6.76-modbus-unified` | [面板 CMake 配置](esp32_modbus_panel/CMakeLists.txt)，使用默认 PowerShell 构建脚本 |
| Modbus 标准版面板 | `0.6.21-modbus-full` | 同一工程，构建时指定 `-Standard` |
| ESP32-C3 直连控制器 | `0.6.41-battery-config` | [version.txt](esp32_direct/version.txt) |
| Windows 逆变器助手 | `0.5.0+6` | [pubspec.yaml](tools/csergy_inverter_pc/pubspec.yaml) |

表中版本对应本分支源码。设备实际版本请在升级重启后读回，在线工作台版本取决于服务器部署情况。

## 选择工程

| 目录 | 用途 |
| --- | --- |
| [esp32_modbus_panel/](esp32_modbus_panel/README.md) | Modbus 逆变器屏幕、机型识别、参数设置、BMS 网关、告警及离线补传 |
| [esp32_direct/](esp32_direct/README.md) | ESP32-C3 直接连接 DSP、BMS、屏幕与按键，整合联网、本地控制和维护功能 |
| [esp32_3ku_simulator/](esp32_3ku_simulator/README.md) | 用独立 ESP32-C3 模拟 3KU 从站，测试正常读取和拆分读取 |
| `esp32c3_l10_idf/` | L10 通信模块 ESP-IDF 工程，通过 ARM 中转连接逆变器 |
| `esp32c3_idf/`、`esp32c2_idf/` | 其他 C3/C2 通信模块工程，使用各自的配置和分区表 |
| `esp32c2_test/` | C2 测试工程 |
| `src/`、`platformio.ini` | 早期 Arduino / PlatformIO 通信模块工程 |
| [simulator_platform/](simulator_platform/README.md) | Web 设备认领、遥测与 MQTT 控制模拟平台 |
| `tools/` | 串口模拟器、协议测试、扫码绑定及其他辅助工具 |
| `docs/` | 通信协议、接口说明与设计资料 |

## 构建统一面板

以下命令从 Windows PowerShell 执行。请保留完整仓库目录，面板会引用 `esp32_direct` 的共享组件、`tools` 中的生成脚本和 `keys` 中的 OTA 验签公钥。已检出本分支时，直接在仓库根目录运行构建脚本。

```powershell
git clone --branch codex/passive-buzzer-sound-effects https://github.com/mcmrzy/cs-inv-wifi.git
Set-Location cs-inv-wifi
.\esp32_modbus_panel\build.ps1
```

脚本使用 ESP-IDF 5.5.4。首次构建前，请按本机安装位置核对 [build.ps1](esp32_modbus_panel/build.ps1) 中的 IDF、Python 和工具链路径。默认构建会配置统一版的网关、显示和串口选项，完成后检查 OTA 分区余量。

| 目标 | 从仓库根目录执行 | 应用镜像所在目录 |
| --- | --- | --- |
| 统一版 | `.\esp32_modbus_panel\build.ps1` | `esp32_modbus_panel/build_bms_gateway_release/` |
| 标准版 | `.\esp32_modbus_panel\build.ps1 -Standard` | `esp32_modbus_panel/build_full/` |

**烧录前先核对镜像类型。** 两个目录中的 `cs_inv_modbus_full.bin` 都是应用镜像，不能写到地址 `0x0`。整片 Flash 镜像会覆盖设备身份和用户配置。维护已有设备时，请先核对[分区表](esp32_modbus_panel/partitions.csv)和[备份范围](esp32_modbus_panel/docs/panel-backup.md)。

### 面板联调与使用

- **屏幕与按键**　下载后用浏览器打开[操作手册](esp32_modbus_panel/docs/逆变器屏幕使用说明.html)或[深浅主题预览](esp32_modbus_panel/docs/panel-ui-baseline.html)。预览使用 320 × 240 主机渲染画面和模拟数据。
- **电池通信**　先确认面板读到的电池协议，再核对网关向逆变器提供的派能 RS485 应答，最后查看逆变器读回状态。参见 [BMS 接线与设置](esp32_modbus_panel/docs/modbus-0.6.58-bms.md)。
- **并机诊断**　参见 [6KU 并机概览](esp32_modbus_panel/docs/modbus-0.6.59-parallel.md)和[站号搜索](esp32_modbus_panel/docs/modbus-0.6.63-deep-scan.md)。
- **主控远程升级**　[0.6.76 联调说明](esp32_modbus_panel/docs/modbus-0.6.76-cvte.md)列出适用机型、版本填写方式和升级后回读步骤。文中的镜像大小和 SHA-256 仅对应当次联调包。自行构建时请单独校验产物。
- **Home Assistant**　在「辅助设置 → Home Assistant」开启只读服务，将[配置模板](esp32_modbus_panel/docs/home-assistant-30s.yaml)中的地址改成面板 IP。模板每 30 秒读取 10 项数据，服务默认关闭，仅用于可信局域网。

## 直连控制器能力

- **DSP/BMS 通信**：独立 UART 任务负责 DSP 遥测、配置同步及 BMS 数据采集；BMS 默认使用现有 BBJ `0x7C` 协议。
- **屏幕与按键**：ST7789 320×240 界面、中英文显示、状态与参数菜单、升级状态及 LCD 诊断。
- **网络与本地连接**：Wi-Fi、BLE 配网与本地控制、MQTT 上报、离线缓存和网络重连。
- **电池设置**：LCD、BLE、MQTT 共用整组电池配置校验、修订号和持久化流程，支持铅酸与锂电配置。
- **升级与维护**：ESP 自升级、DSP/BMS 直连升级路径、Device/Factory/Production 配置及 USB 工厂身份工具。

参数回执中的 `saved` / `submitted` 表示 ESP 已保存或已提交同步；DSP 实际采用需要独立回读证据。升级下载完成、编译通过和实机验收也分别记录，不互相替代。具体支持范围见[直连工程说明](esp32_direct/README.md)。

## 构建直连控制器

使用 ESP-IDF 5.5.4，加载开发环境后从仓库根目录执行。

```powershell
Set-Location esp32_direct

# 首次配置，按实际硬件和连接环境调整并保存
idf.py menuconfig

# 编译
idf.py build
```

工程通过 CMake 指定 ESP32-C3，默认配置来自 `sdkconfig.defaults`，分区布局见 `partitions.csv`。默认配置包含首次运行时永久关闭 UART ROM 日志的 eFuse 设置；运行固件前请阅读[引脚与启动配置说明](esp32_direct/docs/ESP32C3_PINOUT.md)。

Windows 本机也可使用 `esp32_direct/build.ps1` 构建不同配置；脚本内的 ESP-IDF、Python 和工具链路径需要与本机安装位置一致。初始化配置、构建产物和维护流程见[构建说明](esp32_direct/README.md#构建)。

## 其他工程构建

L10 的 ESP-IDF 工程需在自己的目录内配置和构建。从仓库根目录执行：

```powershell
cd esp32c3_l10_idf
idf.py menuconfig
idf.py build
```

各工程的 GPIO、协议、版本和分区布局独立，配置不能直接混用。早期 Arduino 工程在仓库根目录使用 PlatformIO：

```powershell
pio run -e esp32-c3-devkitm-1
```

## 工具与文档

| 入口 | 内容 |
| --- | --- |
| [出厂与售后工作台](esp32_direct/tools/README_WEB.md) | 识别设备、读取芯片 MAC、生产工单、SN 台账与写入复核 |
| [工厂 Web 部署](esp32_direct/deploy/factory-web/README.md) | 服务配置、部署与维护 |
| [Windows 逆变器助手](tools/csergy_inverter_pc/README.md) | USB 连接、状态与告警、参数读取与修改 |
| [直连工厂工具](esp32_direct/tools/README.md) | 身份写入与复核、分段烧录、升级和测试流程 |
| [工厂工具 GUI](esp32_direct/tools/README_GUI.md) | 图形界面及打包说明 |
| [电池配置](esp32_direct/docs/BATTERY_CONFIG_20261020.md) | 电池类型、成组提交、NVS 兼容与同步边界 |
| [BLE 本地控制](esp32_direct/docs/BLE_P0_20261019.md) | 信息读取、分帧、会话协商与保存级回执 |
| [远程控制](esp32_direct/docs/REMOTE_CONTROL_P0_20261020.md) | 任务幂等、期限和命令阶段 |
| [DSP/BMS 协议依据](esp32_direct/docs/TARGET_PROTOCOL_EVIDENCE.md) | 目标协议与升级证据 |
| [L10 MQTT 协议](docs/CS-L10-6K2_MQTT_上报协议设计_V2.1.md) | L10 上报协议设计；其他工程需结合实际实现核对 |
| [ARM 串口协议](docs/ARM_ESP32_UART_Protocol.md) | ARM 中转架构的串口帧协议 |
| [BLE 配网协议](docs/BLE_Provisioning_Protocol.md) | 配网接口说明 |
| [扫码绑定工具](tools/web/README.md) | Web 绑定工具入口 |

历史设计和验证记录包含各自日期、版本及构建哈希，不代表当前源码已经通过同样的设备验收。首次烧录、分区迁移和已有设备维护应使用对应工具流程；完整 Flash 镜像会覆盖设备身份和用户配置，应用 OTA 不更新分区表。

## 配置与验证

Wi-Fi、MQTT 和身份设置按所选工程配置。管理员密码、连接凭据、私钥和逐台工单保存在本地，不应写入 README 或提交到仓库。`esp32_direct` 的生成配置、构建目录、临时文件和发布目录由 `.gitignore` 排除。

在仓库根目录按需运行以下测试。面板测试使用 Node.js、MinGW GCC、Python 和 ESP-IDF，请先核对[测试脚本](esp32_modbus_panel/tests/run_host_tests.ps1)中的工具路径。[云端告警契约测试](esp32_modbus_panel/tests/alarm_cloud_contract_test.py)还要用到 Go 和另一个仓库中的 `business-api/internal/handler` 源码，运行前请核对本地路径。

```powershell
# 首次运行面板测试前，在 ESP-IDF 环境生成测试所需的 sdkconfig.full
Push-Location esp32_modbus_panel
idf.py -B build_full -D SDKCONFIG=sdkconfig.full -D PANEL_BMS_GATEWAY=OFF reconfigure
Pop-Location

# 面板协议、界面、存储、OTA 与共享组件
.\esp32_modbus_panel\tests\run_host_tests.ps1

# 工厂工作台
$env:PYTHONPATH = "esp32_direct/tools;tools"
python -m unittest discover -s esp32_direct/tests -p "factory_web*_test.py"

# Windows 上位机，需要 Flutter SDK
Set-Location tools/csergy_inverter_pc
flutter pub get
flutter test
```

直连工程的测试入口和依赖见[验证说明](esp32_direct/README.md#验证)。主机测试与固件构建之后，仍需分别验证真实 DSP/BMS、屏幕、BLE/MQTT 和断电恢复。

## 版权

Copyright © 辰烁科技。第三方组件及字体遵循各自目录中的许可说明。
