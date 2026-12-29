# RodakOS

[English](docs/en/README.md)

RodakOS 是面向 ESP32 系列开发板的 ESP-IDF 固件。默认旗舰目标为 RYMCU BigSmart（ESP32-S3，320×240 触控 Phone OS）。同一仓库利用两阶段编译期裁剪，同时在 ESP32、ESP32-C3 与 ESP32-S3 上构建 4 MiB 无屏及紧凑屏 AIoT 节点。固件基于 ESP-IDF 6.0.2、LVGL 9.3 与 Espressif Board Manager 构建。

## 选择构建目标

| 设备形态 | 板型或声明式产品 | Stage A 模块 | OTA 分区布局 |
| --- | --- | --- | --- |
| 通用传感节点 | `rymcu_esp32_devkitc`、`rymcu_esp32c3_devkitm_1`、`rymcu_esp32s3_devkitc_1` | `iot_kit` | 4 MiB Direct A/B |
| Octal PSRAM 传感节点 | [`esp32s3_devkitc_psram_node`](products/esp32s3_devkitc_psram_node/product.json) | `iot_kit` | 4 MiB Direct A/B |
| 128×64 OLED 与按键节点 | [`esp32_oled_button_node`](products/esp32_oled_button_node/product.json) | `iot_kit` | 4 MiB Direct A/B |
| 240×240 环境显示节点 | [`env_display_node`](products/env_display_node/product.json) | `iot_kit`、`ui` | 4 MiB Direct A/B |
| 320×240 触控整机 | `rymcu_bigsmart` | 完整 Phone OS、语音、相机与多媒体 | 16 MiB SD + Recovery |

先在 `board.json` 或 `product.json` 中选择 Stage A 模块（共 12 项：`iot_kit`、`storage`、`usb_msc`、`jpeg_alloc`、`ui`、`appearance`、`motion`、`audio`、`voice`、`camera`、`rtc`、`apps`），再在 Kconfig（Stage B）中裁剪驱动、字库与内置应用。例如，[环境显示产品](products/env_display_node/product.json) 仅启用 LVGL 与传感器，不编译桌面外壳、姿态服务与外观包，其 [用户默认配置](products/env_display_node/sdkconfig.defaults.user) 关闭了 CJK 中文字库。各目标体积与待测硬件门禁见 [路线图](docs/roadmap.md)。

[OLED 按键产品](products/esp32_oled_button_node/product.json) 采用 1 KiB 帧缓冲直接驱动 SSD1306，无需挂载 LVGL。接线方式、按键事件与遥测上报见 [自定义外设手册](site/content/zh/docs/3.hardware/2.custom-peripherals.md)。你也可以使用本地零依赖 Web 工作台 [RodakOS Studio](tools/configurator/README.md)（`rodakos_studio.ps1`）可视化完成模组选型、2D/3D 引脚冲突定位、草稿恢复、两阶段裁剪与一键编译刷写。

## 核心能力

- **Phone OS 外壳**：静态应用注册表、单一生命周期宿主、统一导航，以及挂载在当前应用上方的 Shell 锁屏与控制中心。
- **Home 桌面**：在 `home/layout` 中持久化带版本号的精确 ID 布局，支持文件夹与单次受保护保存的整理模式。桌面最多支持 8 个常规页加 1 个只读 `All Apps` 页，仅当前页及左右相邻页保留 LVGL 控件实例。详见 [Home 桌面布局设计](docs/home-layout-design.md)。
- **内置应用**：Home、Settings、Photos、Camera、Clock、Calendar、Files、Gyro、System、Music、Recorder、Assistant、Smart、Wake（Wake-on-LAN）、Themes 与 Messages。Messages 提供消息中心及待办完成与延后操作（见 [AIoT 契约 §7.6](docs/rodak-aiot-contract-v1.md)）。Stage A 模块缺席或 Stage B 关闭 `CONFIG_RODAKOS_APP_*` 时会自动剔除对应应用。
- **硬件服务按需开启**：覆盖 LCD、背光、GT911 缓存轮询触控、WiFi、带路径租约的 SD 卡、启动早期 USB MSC 模式、音频播放与录音、GC0308 摄像头、QMI8658 姿态（由 `motion` 特性控制）、RGB 灯效与电池监测。高开销外设一律按需打开，不在开机时常驻占用。
- **模块化 AIoT 节点**：声明式 `products/<product>/product.json` 产品与 4 MiB `rymcu/ESP32-Open` 开发板在 `app_main` 栈上经 `AppActorLoop` 驱动 `UserApp` 回调，不额外分配后台任务栈。可选 `rodakos_iot_kit` 提供热插拔 `AHT20`/`SHT3x` 温湿度传感器、带 `GpioRelayDriver` 的 `ActuatorHub`、`SSD1306` OLED 驱动与 `HeadlessStatusLed`。详见 [Architecture V2 蓝图](docs/architecture-v2-blueprint.md) 与 [模块化 AIoT 设计](docs/modular-aiot-design.md)。
- **IO10 硬件按键**：单击切换控制中心，双击打开 Smart，长按锁屏；写入 NVS 的自定义按键绑定可覆盖默认行为。
- **实时语音与本地唤醒**：内置 MultiNet 本地唤醒（命令串 `ni hao da ke`）、双频段唤醒回声消除（Wake AEC）、会话 ADC 动态余量归一化、音量上限仲裁、自动增益控制与唤醒提示音。唤醒后经绑定证书的 WSS 建立 `rodak-realtime-voice/v1` 会话，支持全双工 AEC 与打断（barge-in）、独立播放任务、纯播报模式（`voice.announce`）、本地停止时区分打断与正常结束并关闭实时会话、回复字幕、顶部轮次进度条及版本化语音身份。固件端不注册 MCP 工具，音量与灯光由服务端下发关联 MQTT 效果控制。详见 [语音助手](docs/voice-assistant.md) 与 [语音 AEC 集成](docs/voice-aec-integration.md)。
- **Rodak 设备云协同**：支持 MQTT 配网与同信任根凭据刷新、设备影子与遥测、带关联 ID 的音量与灯光效果、绑定原连接生命周期的命令回执，以及经 MQTT 信令协商的摄像头或屏幕共享 WebRTC 会话。详见 [Rodak AIoT v1 契约](docs/rodak-aiot-contract-v1.md)。
- **可信服务端发现**：服务端身份将 HTTPS、MQTTS 与 WSS 绑定到稳定的 `.local` 主机名。可通过 USB 串口写入信任根，也可在无 USB 场景下结合屏幕显示的 6 位配对码（SRP6a）完成局域网首次接入。固件在提升任何 DNS-SD 候选路由前先完成双向或服务端认证，并注册 `rodakos-xxxxxx` mDNS 与 DHCP 主机名。详见 [可信服务端发现](docs/trusted-server-discovery.md) 与 [无 USB 局域网首次接入](docs/lan-onboarding-design.md)。
- **双架构 OTA**：BigSmart 采用不可变 Recovery、独立 `ota_state` 日志分区、SD 卡暂存至单一 13.3125 MiB `ota_0` 槽位、单任务 RSA-2048 清单与离线生产签名（见 [MQTT 与 SD Recovery OTA](docs/mqtt-ota-sd-recovery.md)）。4/8/16 MiB AIoT 开发板与声明式产品采用 Direct A/B 双槽 OTA（`ota_0`/`ota_1`，`partitions_4m_ab.csv`、`partitions_8m_ab.csv`、`partitions_16m_ab.csv`，`rodakos-ota-v2`）。
- **签名外观包**：支持从 SD 卡安装带发布者确认与下次启动试运行保护的开机 Logo、壁纸与主题签名包。详见 [外观定制](docs/appearance-customization.md)。

当前生产发布结论仍为 **NO_GO**。未闭环门禁包括生产签名根密钥替换、真实断电验证、8 小时稳定性烤机及剩余真机物理核验。当前进度见 [路线图](docs/roadmap.md)，带日期的真机验证记录保存在 [OTA 发布就绪记录](docs/ota-release-readiness.md)。

## 硬件与基础框架

- **RYMCU BigSmart**：ESP32-S3、16 MiB Flash、8 MiB Octal PSRAM、320×240 ST7789 LCD、GT911 触控、PCA9557 IO 扩展、ES8311/ES7210 音频编解码器、GC0308 DVP 摄像头、WS2812 RGB 灯与 LEDC 背光。
- **`rymcu/ESP32-Open` 开发板与声明式产品**：`rymcu_esp32_devkitc`（ESP32）、`rymcu_esp32c3_devkitm_1`（ESP32-C3）、`rymcu_esp32s3_devkitc_1`（ESP32-S3），以及声明式产品 `env_display_node`（ST7789 + AHT20/SHT3x）、`esp32_oled_button_node`（SSD1306 + 按键）与 `esp32s3_devkitc_psram_node`。参见 [HAL 板级定义](components/rodakos_hal_boards/README.md)。
- **基础工具链与框架**：ESP-IDF 6.0.2（锁定配套 Xtensa 与 RISC-V GCC 工具链）、LVGL 9.3、`esp_lvgl_port` 2.8、Espressif Board Manager 与 `rodakos_hal_boards`。

## 构建与刷写

每个终端会话先激活一次仓库本地的 ESP-IDF 6.0.2 环境。构建、打包与刷写脚本会拒绝其他 IDF 版本，无需修改全局 PowerShell 配置文件。完整流程见 [固件构建与刷写指南](docs/firmware-download.md)。

```powershell
# 切换板型前先保存根目录 sdkconfig 的本地改动；默认 BigSmart 冷启动构建会清理整个 build/ 目录。

# 激活 ESP-IDF（默认优先选择已安装的 6.0.2，-List 可列出本机全部版本）
. .\activate_idf.ps1
. .\activate_idf.ps1 -Version v6.0.2

# 可选：启动本地可视化裁剪、3D 引脚预览与一键编译刷写工作台（RodakOS Studio）
.\rodakos_studio.ps1

# 首次构建、切换板型或清理生成代码后构建（默认板型：rymcu_bigsmart）
.\build_rodakos.ps1

# 构建 4 MiB Direct A/B 无屏 AIoT 开发板固件（传入 -Isolated 输出至 build/<board>/）
.\build_rodakos.ps1 -Board rymcu_esp32_devkitc -Isolated
.\build_rodakos.ps1 -Board rymcu_esp32c3_devkitm_1 -Isolated
.\build_rodakos.ps1 -Board rymcu_esp32s3_devkitc_1 -Isolated

# 构建声明式产品（默认隔离输出至 build/<product>/）
.\build_rodakos.ps1 -Product env_display_node
.\build_rodakos.ps1 -Product esp32_oled_button_node
.\build_rodakos.ps1 -Product esp32s3_devkitc_psram_node

# BigSmart ota_0 主应用日常增量编译
idf.py build

# 统一保留 NVS 增量刷写（同时支持 BigSmart Recovery 布局与 Direct A/B 开发板/产品）
.\flash_rodakos.ps1 -Port COM3 -Product env_display_node -Mode PreserveNvs

# 构建主镜像 + Recovery 并生成开发签名包
.\build_ota_bundle.ps1 -SigningKeyPath C:\secure\ota-private.pem `
  -VerificationKeyPath C:\secure\ota-public.pem `
  -SigningTaskNo <rodak-task> -SigningVersion <compiled-version>

# 生产模式：私钥保留在离线签名机，仅用公钥打包并导出待签请求
.\build_ota_bundle.ps1 -VerificationKeyPath C:\secure\ota-public.pem `
  -SigningTaskNo <rodak-task> -SigningVersion <compiled-version> -OfflineSigning

# 刷新已部署 Recovery 布局的 BigSmart 设备（保留 NVS 与 OTA 日志）
.\flash_and_test.ps1 -Port COM3 -NoMonitor

# 首次迁移至 Recovery 布局（擦除整片设备状态）
.\flash_and_test.ps1 -Port COM3 -Erase -NoMonitor
```

- **严禁在 BigSmart 上直接运行根目录 `idf.py flash` 或 `idf.py app-flash`**：这两条命令会把主镜像写入容量较小的 `factory`（Recovery）槽位。常规 BigSmart OTA 仅上传 `build/rodakos.bin`。
- 不传 `-Erase` 时，`flash_and_test.ps1` 与 `flash_rodakos.ps1` 会先核对设备端分区表和不可变 Recovery 摘要，再仅刷写 `otadata` 与 `ota_0`，并校验启动交接日志。
- 离线生产签名、签名回填与回读核验步骤见 [生产签名流程](docs/production-signing.md)。
- Board Manager 生成的 `components/gen_bmgr_codes/` 不纳入版本控制。`generate_board_config.ps1` 负责运行板级代码生成（含 `-Amend` 叠加 `board_amend.yaml`）、规范化路径并重配工程。
- `dependencies.lock` 是默认 BigSmart 构建的唯一权威依赖锁文件，隔离构建目标在 `build/<target>/dependencies.lock` 下维护各自锁文件。各组件在 `idf_component.yml` 中显式锁定托管包版本，并由 `tools/check_dependency_pins.py` 校验。
- CMake 构建期间会从 `cmake/` 与 `patches/` 向托管组件（编解码器、MQTT、cJSON、WebSocket、LVGL/LodePNG、摄像头/DVP、AES DMA 与屏幕 JPEG 分配器）注入经审阅的补丁覆盖层；一旦上游源码与预期哈希不符即刻中止构建。详见 [依赖与补丁维护](docs/dependency-maintenance.md)。

## BigSmart 模拟器

使用 Node.js 24 与 pnpm 12 安装站点依赖后运行 `pnpm --dir site dev`，打开 `/simulator/` 即可在 V6 三维装配体上直接交互 16 款真实 LVGL 应用、拆解内部零件并导出 30 fps Blender 屏幕轨道。站点自带已验证的 WebAssembly 构建产物；改动界面后重建模块、重放手势记录或更新三维模型的步骤见 [模拟器文档](tools/simulator/README.md)。

## 宿主机测试

宿主机测试独立于固件交叉编译，在 WSL 或 Linux 下运行。单跑一个测试套件：

```powershell
wsl -d Debian -- bash -lc '
  cmake -S /mnt/d/workspace/rodakos/tests/app_model \
        -B ~/.cache/rodakos-app-model -G Ninja -DCMAKE_BUILD_TYPE=Debug &&
  cmake --build ~/.cache/rodakos-app-model &&
  ctest --test-dir ~/.cache/rodakos-app-model --output-on-failure
'
```

全量发布回归以 ASan/UBSan、泄漏检查、原生 cJSON TSan、`ruff` 与 Python 单元测试运行全部套件，需提供经审阅的 ESP-IDF 6.0.2 源码树路径：

```bash
export RODAKOS_IDF_PATH=/path/to/esp-idf-v6.0.2
bash tools/run_release_host_checks.sh "$HOME/.cache/rodakos-release"
```

每个 `tests/<suite>/README.md` 均注明该套件编译的真实生产源文件与未覆盖边界。依赖项与 CI 流水线说明见 [宿主机 CI](docs/host-ci.md)。PC 端桌面图标字形对比工具见 [桌面图标预览工具](tools/icon_preview/README.md)。

## 仓库目录结构

```text
main/
├── main.cc                    # BigSmart 入口（rodak::Run）与无屏板回退入口
├── headless_runtime.{h,cc}    # 无屏开发板包装层，委托至 RunStandardProduct
├── standard_product_runtime.* # Tier 1 Standard 产品运行时与 CompactDisplaySession
└── CMakeLists.txt             # 产品/板型入口装配与 generate_product_compose 钩子

products/
├── esp32_oled_button_node/    # ESP32-DevKitC + I2C SSD1306 OLED + GPIO 按键产品
├── env_display_node/          # 4 MiB 紧凑屏 ST7789 + AHT20/SHT3x 混合产品
└── esp32s3_devkitc_psram_node/ # 无屏 ESP32-S3 Octal PSRAM 产品

recovery/                      # 不可变 Recovery（factory 分区）应用

components/                    # 始终参与发现的必选核心与 HAL 基础组件
├── rodakos_core/              # 阶段运行器、平台辅助、WiFi、时间、灯效与电池监测
├── rodakos_cloud/             # UnifiedMqtt、配网、服务端信任、OTA 与 UserApp 运行时
├── rodak_ota_state/           # OTA 状态日志、签名格式与发布测试故障注入点
├── rodakos_hal_boards/        # 四款板型定义（board.json、YAML 与 BigSmart PCA9557）
├── esp_board_manager/         # Espressif Board Manager 组件
├── cmake_utilities/           # CMake 辅助工具组件
├── json/                      # 兼容 ESP-SR 的 IDF 5 `json` 组件转发包装
└── gen_bmgr_codes/            # 构建期生成的板级代码（Git 忽略）

rodakos_modules/               # Stage A 可选特性模块（在 project() 前按需挂载）
├── rodakos_iot_kit/           # SensorHub（AHT20/SHT3x）、ActuatorHub（Relay）、SSD1306、状态灯
├── rodakos_storage/           # FileService、路径租约、SD OTA 暂存与 WebFileSystemService
├── rodakos_usb_msc/           # 启动早期 TinyUSB 大容量存储门禁
├── rodakos_jpeg_alloc/        # 共享 JPEG 分配器链接垫片与 JpegEncodeGate
├── rodakos_ui/                # LVGL 封装、PhoneShell、InputRouter、显示/外观/QMI8658 姿态
├── rodakos_fonts/             # 字库子集（中文字形、Ionicons 图标与 EDIX 启动标志）
├── rodak_appearance/          # 签名外观包解析与策略校验
├── rodakos_audio/             # 编解码器适配、AudioOutputService、音乐播放与录音
├── rodakos_voice/             # MultiNet 唤醒、双频段 Wake AEC/AGC、VoiceAssistantService、实时 WSS
├── rodakos_camera/            # GC0308 相机服务与配网二维码扫描
├── quirc/                     # 配网二维码解码库
├── rodakos_rtc/               # 相机与屏幕共享 WebRTC 对端服务
├── esp_peer/                  # 带 RodakOS 修复的本地 WebRTC 对端库
├── rodakos_apps/              # 按 Stage A/B 裁剪的内置 Phone OS 应用
└── rodakos_release_diag/      # 仅在 RODAKOS_RELEASE_TESTS=ON 时编译的发布诊断模块

third_party/cjson/             # 供宿主机测试与外观模块直接编译的内置 cJSON 源码
cmake/, patches/               # 构建期校验并注入托管组件的补丁覆盖层
tools/                         # Studio 工作台、图标预览、OTA 签名、代码生成与串口工具
tests/                         # 宿主机测试套件（每目录一套独立工程）
docs/                          # 中文核心文档与 docs/en/ 英文镜像文档
site/                          # Nuxt 中英双语文档与协议实验室静态站点
```

## 硬件配置

板级定义位于 `components/rodakos_hal_boards/boards/rymcu/<board>/`。以 `rymcu_bigsmart` 为例：

- `board.json`：板型元数据、默认 Stage A 特性列表、分区表与默认配置链。
- `board_devices.yaml`：LCD、触控、音频编解码器、SD 卡、摄像头、按键与 RGB 灯设备声明。
- `board_peripherals.yaml`：GPIO、I2C、SPI、SDMMC、ADC、DVP 及 LEDC/RMT 引脚映射。
- `board_info.yaml` 与 `sdkconfig.defaults.board`：板型身份与编译默认项。
- `setup_device.c`：板级初始化钩子（含摄像头 `DVP_EN` 电源复位时序）。
- `components/rodakos_hal_boards/boards/rymcu/rymcu_bigsmart/components/esp_io_expander_pca9557/`：板载 PCA9557 IO 扩展芯片本地驱动。

BigSmart 是默认完整 Phone OS 板型（`16 MiB` Flash，`partitions_16m.csv`，SD + Recovery OTA）。三款无屏 AIoT 开发板（`rymcu_esp32_devkitc`、`rymcu_esp32c3_devkitm_1`、`rymcu_esp32s3_devkitc_1`）默认采用 `4 MiB` Direct A/B 分区（`partitions_4m_ab.csv`，Studio 另支持 `partitions_8m_ab.csv` 与 `partitions_16m_ab.csv`），支持 UART0（`CH343P`）或 USB 配网、WS2812 状态灯及 `AHT20`/`SHT3x` I2C 温湿度上报。`products/` 目录收录了三款声明式示例产品，详见 [模块化 AIoT 设计](docs/modular-aiot-design.md)。硬件原理图存放在 `images/`，开源 3D 参数化外壳（`build123d`、STL/STEP 与装配说明）发布于 [BigSmart-Open（`enclosure/v6_parametric`）](https://github.com/rymcu/BigSmart-Open/tree/main/enclosure/v6_parametric)。

BigSmart 使用 `partitions_16m.csv`，将 OTA 载荷暂存在 SD 卡上，片内 Flash 仅保留不可变 Recovery 与单一大容量主应用槽位：

```csv
# Name,    Type, SubType, Offset,   Size,     Flags
nvs,       data, nvs,     0x9000,   0x6000,
otadata,   data, ota,     0xf000,   0x2000,
phy_init,  data, phy,     0x11000,  0x1000,
ota_state, data, nvs,     0x12000,  0x6000,
recovery,  app,  factory, 0x20000,  0x280000,
app,       app,  ota_0,   0x2a0000, 0xd50000,
coredump,  data, coredump,0xff0000, 0x10000,
```

分区大小必须使用精确十六进制字节值，简写 `1M` 或 `15M` 会引发容量越界错误。

## 文档导航

核心架构与工程指南：

- [系统架构](docs/architecture.md)：分层边界、硬件服务与应用模型
- [Architecture V2 蓝图](docs/architecture-v2-blueprint.md)：两阶段裁剪、模块 DAG 与 Stage A/B 失败关闭门禁
- [模块化 AIoT 设计](docs/modular-aiot-design.md)：4 MiB 开发板、Direct A/B OTA 与 `UserApp` 声明式产品
- [固件构建与刷写](docs/firmware-download.md)、[RodakOS Studio 工作台](tools/configurator/README.md) 与 [故障排查](TROUBLESHOOTING.md)
- [路线图](docs/roadmap.md)：当前基线与待闭环事项
- [OTA 发布就绪记录](docs/ota-release-readiness.md)：发布门禁与带日期的设备实测证据

协议契约与子系统设计：

- [Rodak AIoT v1 契约](docs/rodak-aiot-contract-v1.md)，配套 [MQTT 命令语义](docs/mqtt-command-semantics.md)、[AIoT 实现说明](docs/aiot-implementation-notes.md) 与 [机器可读 Schema](contracts/rodak-aiot/v1/README.md)
- [Rodak 实时语音 v1 契约](docs/rodak-realtime-voice-contract-v1.md) 与 [机器可读 Schema](contracts/rodak-realtime-voice/v1/README.md)
- [MQTT 与 SD Recovery OTA](docs/mqtt-ota-sd-recovery.md) 与 [生产签名](docs/production-signing.md)
- [串口配网](docs/serial-provisioning.md)、[可信服务端与局域网发现](docs/trusted-server-discovery.md)、[无 USB 局域网首次接入](docs/lan-onboarding-design.md)、[二维码配网载荷格式](docs/qr-provisioning.md) 与 [MQTT 凭据刷新](docs/mqtt-credential-refresh.md)
- [Home 布局与文件夹设计](docs/home-layout-design.md)、[图标视觉更新](docs/icon-visual-refresh.md)、[桌面图标预览工具](tools/icon_preview/README.md)、[外观定制](docs/appearance-customization.md)、[主题商店设计](docs/theme-store-design.md)、[智能家居控制应用设计](docs/smart-home-design.md) 与 [OpenOS 对比分析](docs/openos-comparison.md)
- [依赖与补丁维护](docs/dependency-maintenance.md) 与 [HAL 板级定义](components/rodakos_hal_boards/README.md)

特性边界与持续集成：

- 语音：[语音助手](docs/voice-assistant.md)、[AEC 与打断集成](docs/voice-aec-integration.md)、[语音身份与唤醒词](docs/voice-identity-wake-word.md)、[唤醒词评测](docs/voice-wake-evaluation.md) 与 [语音任务回收](docs/voice-task-retirement.md)
- MQTT 关联效果：[音量效果](docs/mqtt-volume-effects.md) 与 [灯光效果](docs/mqtt-light-effects.md)
- 媒体与存储：[音乐播放](docs/music-playback.md)、[相册与文件浏览](docs/media-browsing.md) 与 [媒体保存边界](docs/media-save.md)
- 视频与任务生命周期：[WebRTC 对端集成](docs/esp-peer-integration.md)、[相机释放诊断](docs/camera-teardown-diagnostics.md) 与 [任务回收与导航](docs/task-retirement.md)
- 外观真机证据：[外观硬件验证](docs/appearance-verification.md)
- CI 与站点：[宿主机 CI](docs/host-ci.md)、[固件构建 CI](docs/firmware-ci.md) 与 [文档站点说明](site/README.md)
- 归档与协作规范：[历史归档计划](docs/archive/README.md) 与 [代理工程规范](AGENTS.md)

每条带日期的硬件记录均标明实测包摘要；新增实测证据请写入对应特性文档，不直接堆叠在本 README 中。

## 致谢

硬件抽象层基于 Espressif Board Manager 与 `components/rodakos_hal_boards` 构建。图形界面使用 `rodakos_modules/rodakos_fonts` 维护的中文字形子集与 Ionicons UI 图标集（MIT 许可证）。
