# RodakOS 模块化 AIoT 与多开发板架构设计

[English](en/modular-aiot-design.md)

本文定义 RodakOS 如何从 16 MiB Flash / 8 MiB PSRAM 的 ESP32-S3 RYMCU BigSmart（`phone-os`）平滑下探至 4 MiB Flash、无 PSRAM 的 Xtensa 与 RISC-V ESP32 AIoT 节点。所有目标板共享同一套 Board Manager 硬件抽象层（`components/rodakos_hal_boards/`）与同一套设备云协议契约（[Rodak AIoT v1](rodak-aiot-contract-v1.md)），并保证 BigSmart 默认行为与二进制布局零回归。

## 1. 设计目标与防回归约束

1. **同一固件仓库，两类运行时形态**：
   - **`phone-os`**（`rymcu_bigsmart` 默认形态）：完整的 LVGL 320x240 桌面外壳、16 款内置应用、SD 卡存储、不可变出厂 Recovery（`partitions_16m.csv`）、MultiNet 本地唤醒 + Opus 实时语音，以及 GC0308 摄像头与屏幕 WebRTC 对等流。
   - **`headless-aiot` 与 `hybrid-aiot`**（`rymcu_esp32_devkitc`、`rymcu_esp32c3_devkitm_1`、`rymcu_esp32s3_devkitc_1` 及声明式 `products/<product>/product.json` 产品）：统一收敛至 `main/standard_product_runtime.h` 与 `main/standard_product_runtime.cc` 中的 `rodak::RunStandardProduct(...)`（含 `CompactDisplaySession`），`main/headless_runtime.h` 与 `main/headless_runtime.cc` 中的 `RunHeadlessRodakOs()` 直接委托该入口执行。裁剪后产物可装入 4 MiB Flash 的 1,856 KiB A/B OTA 槽位，且**零 PSRAM 依赖**。
2. **BigSmart 默认配置不变性**：
   - 不带参数执行 `.\generate_board_config.ps1`、`.\build_rodakos.ps1`、`.\build_ota_bundle.ps1` 与 `tools/ota_security.py` 时，默认仍指向 `rymcu_bigsmart`、`productKey = rymcu-bigsmart`、`targetSlot = ota_0`、`partitions_16m.csv`、`sdkconfig.defaults`、`usb_serial_jtag`，并保持字节级一致的 BigSmart MQTT `shadow/report` 载荷（未显式声明时省略 `capabilities`）。
3. **Board Manager 硬件抽象与两阶段裁剪纪律**：
   - 每块开发板均位于 `components/rodakos_hal_boards/boards/rymcu/<board>/`，包含 `board.json`、`board_info.yaml`、`board_peripherals.yaml`、`board_devices.yaml` 与 `sdkconfig.defaults.board`（以及可选的产品级 `-a/--amend` `board_amend.yaml`）。严禁新增并行的手写 `main/board/` 目录（该目录不存在）。可选模块统一存放在 `rodakos_modules/`，在 `project()` 之前注入 `EXTRA_COMPONENT_DIRS`（Stage A），模块内部叶子驱动则由 Kconfig 开关裁剪（Stage B），详见 [架构 V2 蓝图](architecture-v2-blueprint.md)。

```mermaid
flowchart TD
  subgraph HAL["components/rodakos_hal_boards + esp_board_manager"]
    BS["rymcu_bigsmart (ESP32-S3, 16MB+8MB PSRAM)"]
    E32["rymcu_esp32_devkitc (ESP32-WROOM-32, 4MB, no PSRAM)"]
    EC3["rymcu_esp32c3_devkitm_1 (ESP32-C3-MINI-1, 4MB, no PSRAM)"]
    ES3["rymcu_esp32s3_devkitc_1 (ESP32-S3-DevKitC-1, 4MB+, optional PSRAM)"]
  end
  subgraph Core["Mandatory System Core (components/rodakos_core + rodakos_cloud)"]
    PLAT["rodakos_platform.h + board_identity.h + rodak::Run"]
    PROV["SerialConsoleTransport (UART0 CH343P / USB Serial-JTAG) + LanOnboardingService"]
    CLOUD["DeviceCloudConfigService + UnifiedMqttService + AppActorLoop/UserApp"]
    OTA_SD["SD + Factory Recovery OTA (rodakos_storage -> ota_0)"]
    OTA_AB["Direct A/B Flash OTA (ota_ab: ota_0 <-> ota_1)"]
  end
  subgraph Profiles["Opt-In Modules (rodakos_modules/*) & Product Layer (products/*)"]
    PHONE["PhoneSystem + rodakos_ui + rodakos_voice + rodakos_camera/rtc"]
    KIT["StandardProductRuntime + rodakos_iot_kit (SensorHub, ActuatorHub, StatusLed)"]
  end
  BS --> PLAT
  E32 --> PLAT
  EC3 --> PLAT
  ES3 --> PLAT
  PLAT --> PROV --> CLOUD
  BS --> OTA_SD --> PHONE
  E32 & EC3 & ES3 --> OTA_AB --> KIT
```

## 2. 模块化特性裁剪矩阵（`FEAT_*`）

编译期特性开关将重型 UI 与多媒体子系统同常驻 AIoT 控制面彻底隔离，使 4 MiB 无 PSRAM 目标仅链接实际启用的组件与补丁叠加层。

| 特性宏 | 子系统与服务 | `phone-os`（`rymcu_bigsmart`） | `headless-aiot`（4 MiB 基线） | 说明与资源开销 |
| --- | --- | :---: | :---: | --- |
| `FEAT_AIOT_CORE` | NVS、WiFi STA、SNTP、mDNS/DNS-SD 可信发现、`DeviceCloudConfigService`、`UnifiedMqttService`、`LanOnboardingService` | ON | ON | 核心设备身份、证书锁定的 HTTPS/MQTTS、Shadow、遥测与 `ping`。Stage B `CONFIG_RODAKOS_CLOUD_LAN_ONBOARDING`（默认 `y`）可在无需局域网首配的产品中剔除该通道。 |
| `FEAT_SERIAL_PROVISIONING` | `SerialProvisioningService` + `SerialConsoleTransport`（`RODAK_PROVISION_V1`） | ON（`usb_serial_jtag`） | ON（`UART0` / 双口） | 4 KiB 接收环形缓冲与 `8,192 B` 任务栈（PR #96），支持 `server_trust:1` 与 `binding_nonce` HMAC 证明。Stage B `CONFIG_RODAKOS_CLOUD_SERIAL_PROVISIONING`（默认 `y`）可剔除 `serial_console_transport.cc`。 |
| `FEAT_BOARD_RGB_LIGHT` | `LightService`（`ws2812` RMT）+ 关联回执 MQTT `light.patch`（`HeadlessStatusLed` 受 `CONFIG_RODAKOS_IOT_STATUS_LED` 控制） | ON（`GPIO43`） | ON（`HeadlessStatusLed`） | 无屏设备联网并完成绑定后自动清除状态灯覆盖层，将 LED 控制权交还给用户 `light.patch`。 |
| `FEAT_BOARD_BUTTON` | Board Manager `button`（`DiscoverBoardButtons`） | ON（`IO10` + `ButtonBindingService`） | ON（`boot_button`） | 无屏模式下单击触发即时传感器采样与上报，长按 5 秒触发恢复出厂设置。 |
| `FEAT_SENSOR_TEMP_HUMIDITY` | `rodakos_modules/rodakos_iot_kit/`（`TempHumidityI2cSensor`、`SensorHubService`、`ActuatorHub`、`GpioRelayDriver`、Stage B `CONFIG_RODAKOS_IOT_DRIVER_*`、`CONFIG_RODAKOS_IOT_ACTUATOR_HUB`） | 可选 | ON | 4 KiB 内部 SRAM 工作栈，支持自动探测与热插拔重探、预锁存继电器 GPIO 及脉冲/防抖冷却保护。当 `AHT20` 与 `SHT3X` 均为 `n` 时省略 `SensorHubService`；当 `ACTUATOR_HUB=n` 时省略 `ActuatorHub`。 |
| `FEAT_OTA_SD_RECOVERY` | SD 卡暂存候选镜像 + `ota_state` 日志 + 不可变出厂 `recovery` -> `ota_0`（`rodakos_storage`，Stage B `CONFIG_RODAKOS_STORAGE_OTA_SD_RECOVERY`） | ON | OFF | 依赖 SD 卡与 16 MiB 分区表（`partitions_16m.csv`）。 |
| `FEAT_OTA_DIRECT_AB` | `RODAKOS_OTA_DIRECT_AB`：流式 HTTP(S) -> 备用槽 `ota_0`/`ota_1` + `ota_ab` NVS（`rodakos_cloud`） | OFF | ON | 写入前校验 RSA-2048 签名，切换引导前校验 SHA-256，配合 ESP-IDF Bootloader 自动回滚；同时支持 `partitions_8m_ab.csv` 与 `partitions_16m_ab.csv`。 |
| `FEAT_BATTERY_ADC` | `BatteryMonitor`（分压采样 + 充电状态检测 ADC，Stage B `CONFIG_RODAKOS_BATTERY_ADC`） | ON | 可选（默认省略） | 支持曲线拟合（S3/C3）与线性拟合（ESP32），未启用时不输出电池遥测。标准运行时仅在 `headless-aiot` 或 `hybrid-aiot` 通过 `battery=true` 全量校验后注入该实例（见下文）。 |
| `FEAT_UI_LVGL` | 跨 `esp32`/`esp32c3`/`esp32s3` 的 `rodakos_modules/rodakos_ui` + `rodakos_apps` + `rodakos_fonts`（Stage B `CONFIG_RODAKOS_UI_CJK_FONT`、`LUNAR_FONT`、`BOOT_LOGO_FONT`、`ICON_FONT`、`LARGE_ICON_FONT` 及 14 项 `CONFIG_RODAKOS_APP_*` 叶子开关） | ON | OFF（`hybrid-aiot` 为 ON） | 无屏目标跳过全部 LVGL 与字库占用；紧凑型混合屏可经 Stage B 关闭 1.2 MiB 中文字库、农历/开机字库与 20 px/30 px 图标字库。除常驻的 Home 与 Settings 外，其余 14 款应用均可独立裁剪。 |
| `FEAT_SD_STORAGE` | `rodakos_modules/rodakos_storage`（`FileService`、路径租约、`CONFIG_RODAKOS_STORAGE_WEB_FILES` 控制的 `WebFileSystemService`） | ON | OFF（经 `sd_storage` 选配） | 无屏节点默认不挂载 SD 存储，可按需声明 `sd_storage=true`（`storage`）开启。 |
| `FEAT_USB_MSC` | `rodakos_modules/rodakos_usb_msc`（`usb_msc_mode.cc` TinyUSB 启动门禁） | ON | OFF | 依赖 `esp32s3` 原生 USB OTG 与 SD 卡存储。 |
| `FEAT_AUDIO_CODEC` | `rodakos_modules/rodakos_audio`（`ES8311`/`ES7210`、`AudioOutputService`、`AudioService`、Stage B `CONFIG_RODAKOS_AUDIO_MUSIC_PLAYER` 与 `RECORDER`） | ON | OFF（经 `audio_output` 选配） | 未选 `audio` 时跳过 `esp_codec_dev` 与内置 `minimp3`；`esp32s3` 标准产品可通过 `audio_output=true` 注入 `AudioOutputService` 与 `AudioService`。 |
| `FEAT_VOICE_ASSISTANT` | `rodakos_modules/rodakos_voice`（`VoiceAssistantService`、`rodak-realtime-voice/v1`、Stage B `CONFIG_RODAKOS_VOICE_LOCAL_WAKE`、`WAKE_AEC` 与 `DIAGNOSTICS`） | ON | OFF | `VOICE_LOCAL_WAKE=n` 可移除约 2.10 MiB 的 `srmodels.bin` MultiNet 模型包并保留云端/按键/播报会话；`WAKE_AEC=n` 额外移除 `wake_echo_filter.cc` 与 `esp-dsp`；关闭 `voice` 则整块移除该模块及 `realtime_voice_only.cc`。 |
| `FEAT_CAMERA_WEBRTC` | `rodakos_modules/rodakos_camera`（Stage B `SETUP_QR`、`CALIBRATION`，已与 `audio` 解耦）+ `rodakos_rtc` + `rodakos_jpeg_alloc` | ON | OFF | 未启用时跳过 DVP、LodePNG、屏幕 JPEG 分配器及 S3 AES-DMA 补丁叠加层。 |
| `FEAT_MOTION_IMU` | `MotionService` + `QMI8658` I2C 适配器（位于 `rodakos_ui`，由 Stage A `motion` 特性控制） | ON | OFF（经 `motion_sensor` 选配） | 在 BigSmart 上支撑 `GyroApp`，在标准产品中可通过 `motion_sensor=true` 暴露给 `UserApp`。 |
| `FEAT_APPEARANCE` | `AppearanceService`（`rodakos_modules/rodak_appearance`，Stage A `appearance` 特性，仅限支持 PSRAM 的芯片） | ON | OFF | 关联 LVGL 开机动画、主屏壁纸与主题应用。 |
| `FEAT_INBOX` | `InboxService`（位于 `components/rodakos_cloud`，由 `apps` + `CONFIG_RODAKOS_APP_MESSAGES` 联合门控） | ON | OFF | 关联 `MessagesApp`、主屏未读红点与锁屏计数提示。 |

### 声明式产品特性、能力项与电池接入边界

上表 `FEAT_*` 按逻辑子系统归纳职责。声明式产品在 `product.json` 的 Stage A `features` 列表中勾选模块，并由 `tools/generate_product_compose.py` 校验配方。`main/CMakeLists.txt` 在 CMake 配置期运行该生成器，任何非法清单都会在编译源码前直接触发 `FATAL_ERROR` 中止配置。完整特性清单、前置依赖与负例配方详见 [架构 V2 蓝图](architecture-v2-blueprint.md)，产品侧执行以下约束：

- `features` **必须**为非空的已知 Stage A 特性列表。生成器按规范拓扑顺序排序并逐项检查前置依赖（`apps`/`appearance`/`motion` -> `ui`、`usb_msc` -> `storage`、`voice` -> `audio`、`camera` -> `jpeg_alloc`，以及 `rtc` 的传输通道规则）。
- 根 `CMakeLists.txt` 还在 `project()` 前核验模块依赖与芯片硬件能力（V2.2/V2.3）：`ui`、`motion` 与 `apps` 向 `esp32`、`esp32c3` 与 `esp32s3` 全量开放；`appearance` 要求芯片支持 PSRAM（`esp32` 或 `esp32s3`）；`usb_msc` 要求芯片具备 USB OTG；`usb_msc`、`jpeg_alloc`、`audio`、`voice`、`camera` 与 `rtc` 仅限 `esp32s3`。
- `capabilities` 支持 9 个布尔键：`status_led`、`temp_humidity_sensor`、`board_buttons`、`compact_display`、`battery`、`relay_actuator`、`sd_storage`、`audio_output` 与 `motion_sensor`（V2.3 新增的后三项在省略时默认为 `false`）。其中 `status_led`、`temp_humidity_sensor` 与 `relay_actuator` 依赖 `iot_kit`，`compact_display` 依赖 `ui`，`sd_storage` 依赖 `storage`，`audio_output` 依赖 `audio`，`motion_sensor` 依赖 `motion`。`project()` 完成后，每项启用能力还**必须**在 `sdkconfig` 中解析出对应的组件与 Stage B 叶子开关（`status_led` 需 `IOT_STATUS_LED`，`temp_humidity_sensor` 需 `DRIVER_AHT20` 或 `DRIVER_SHT3X`，`relay_actuator` 需 `DRIVER_RELAY` + `IOT_ACTUATOR_HUB`）。
- `motion` 与 `appearance` 独立于 `ui`。在 `rodakos_ui` 内部，`appearance` 控制 `appearance_service.cc` 与 `rodak_appearance`，`motion` 控制 QMI8658 驱动源码，`apps` 控制包含 `phone_shell.cc` 在内的外壳源码。因此 `env_display_node`（仅勾选 `iot_kit`、`ui`）不会编译 `rodak_appearance`、`appearance_service.cc`、`phone_shell.cc` 与 `qmi8658_motion_sensor.cc`，而 BigSmart 默认配方仍全量构建它们。

**电池接入边界（Gate 6 + V2.3 更新）。** 声明式产品（`headless-aiot` 或 `hybrid-aiot`）仅在同时满足以下三项条件时才**可以**声明 `battery=true`：

1. 若产品未声明 `amend_dir`，则 `RODAKOS_AMEND_HASH` 与生成目录中的 `components/gen_bmgr_codes/.rodakos_amend_hash` 标记**必须**同为 `none`。
2. 若产品声明了 `amend_dir`，该目录**必须**严格受限于仓库根或产品目录内且不含任何符号链接，`board_amend.yaml` 及所有 `apply` 引用的 YAML 片段**必须**在不包含重复键或合并键的前提下解析落于 `amend_dir` 内部，且目录 SHA-256 **必须**同时匹配 `RODAKOS_AMEND_HASH` 与 `components/gen_bmgr_codes/.rodakos_amend_hash`。
3. 生成的 Board Manager 元数据**必须**指向当前目标板、显式声明真实的单次采样 ADC 输入 `adc_battery_voltage`（以及声明时的 `adc_battery_charge`），并解析 `CONFIG_RODAKOS_BATTERY_ADC=y`；仅开启通用 ADC 外设支持不足以通过门禁。

任一条件不满足即触发 `FATAL_ERROR` 中止配置。全部通过后，根门禁向 `main` 私有定义 `RODAK_STANDARD_BATTERY_PROVIDER`，标准运行时才会构造唯一 `BatteryMonitor` 并注入 `UnifiedMqttService`（同时服务 `headless-aiot` 与 `hybrid-aiot` 的 `shadow/report`）。未声明 `battery=true` 的产品保持空指针且不编译监控实例；Shadow 处理器要么借用外部注入实例，要么构造单一兜底实例，绝不重复创建。BigSmart 不属于声明式产品，保留原有的 `BatteryMonitor` 注入路径，仅要求叠加记录一致。仓库自带的三个示例产品（`env_display_node`、`esp32s3_devkitc_psram_node` 与 `esp32_oled_button_node`）均声明 `battery=false`。目前标准电池正向路径仅由宿主机测试与合成门禁输入覆盖，真实硬件 ADC 读数仍属待闭合实机门禁。

### 跨芯片与无 PSRAM 平台辅助宏（`components/rodakos_core/phone_os/rodakos_platform.h`）

- `RODAK_EXT_BSS`：仅在 `CONFIG_SPIRAM` 开启时展开为 `EXT_RAM_BSS_ATTR`；在无 PSRAM 芯片（`ESP32-WROOM-32`、`ESP32-C3-MINI-1`、4 MiB `ESP32-S3-WROOM-1-N4`）上展开为空。
- `RODAK_APP_CORE_ID`：双核芯片（`CONFIG_SOC_CPU_CORES_NUM > 1`，即 `esp32`、`esp32s3`）取 `1`，单核 RISC-V（`esp32c3`）取 `0`。
- `RodakMallocPreferPsram` / `RodakCallocPreferPsram`：当编译期与运行期均存在 PSRAM 时优先分配 `MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT`，在纯内部 SRAM 目标上自动回退至 `MALLOC_CAP_DEFAULT | MALLOC_CAP_8BIT`。
- 根 `CMakeLists.txt` 按需加载 `mqtt_event_patch.cmake`、`cjson_patch.cmake`，以及在构建 `voice` 或 `esp_websocket_client` 时加载 `websocket_redirect_patch.cmake`；当目标组件不在构建图中时自动跳过 LVGL、`esp_codec_dev`、屏幕 JPEG、摄像头 DVP 与 ESP32-S3 AES-DMA 补丁。

## 3. 原型开发板硬件矩阵（`rymcu/ESP32-Open`）

全部四款开发板均位于 `components/rodakos_hal_boards/boards/rymcu/<board_name>/`，并由 `components/rodakos_core/phone_os/board_identity.h` 映射为带连字符的 `rodak-aiot/v1` `productKey`。

| 属性 | RYMCU BigSmart | RY-ESP32-DevKitC | RY-ESP32-C3-DevKitM-1 | ESP32-S3-DevKitC-1 |
| --- | --- | --- | --- | --- |
| **Board Manager ID**（`RODAKOS_BOARD`） | `rymcu_bigsmart` | `rymcu_esp32_devkitc` | `rymcu_esp32c3_devkitm_1` | `rymcu_esp32s3_devkitc_1` |
| **云端 `productKey`** | `rymcu-bigsmart` | `rymcu-esp32-devkitc` | `rymcu-esp32c3-devkitm-1` | `rymcu-esp32s3-devkitc-1` |
| **模组 / SoC** | `ESP32-S3`（双核 Xtensa LX7） | `ESP32-WROOM-32`（`esp32`，双核 Xtensa LX6） | `ESP32-C3-MINI-1`（`esp32c3`，单核 RISC-V） | `ESP32-S3-WROOM-1/2`（`esp32s3`，双核 Xtensa LX7） |
| **Flash / PSRAM 基线** | 16 MiB / 8 MiB PSRAM | 4 MiB / 无 PSRAM | 4 MiB / 无 PSRAM | 4 MiB / 无 PSRAM 基线（`products/esp32s3_devkitc_psram_node` 启用 PSRAM） |
| **运行时形态** | `phone-os` | `headless-aiot` | `headless-aiot` | `headless-aiot`（`products/env_display_node` 为 `hybrid-aiot`） |
| **分区表与 OTA** | `partitions_16m.csv`（`ota_0` + SD Recovery） | `partitions_4m_ab.csv`（`ota_ab` Direct A/B） | `partitions_4m_ab.csv`（`ota_ab` Direct A/B） | `partitions_4m_ab.csv`（`ota_ab` Direct A/B） |
| **USB / UART 桥接** | 原生 USB Serial/JTAG（`GPIO19`/`GPIO20`） | 单 Type-C -> `CH343P` -> `UART0`（`GPIO1`/`GPIO3`），**无原生 USB** | Type-C -> `CH343P` `UART0` + 原生 USB（`GPIO18`/`GPIO19`，`dual_uart_usb_jtag`） | 双 Type-C：`CH343P` `UART0` + 原生 USB（`GPIO19`/`GPIO20`，`dual_uart_usb_jtag`） |
| **板载 WS2812 RGB（`board_rgb`）** | `GPIO43`（RMT，GRB） | **`GPIO17`**（RMT，GRB，1 颗） | **`GPIO8`**（RMT，GRB，1 颗） | **`GPIO38`**（RMT，GRB，1 颗） |
| **用户 / BOOT 按键** | `GPIO10`（`IO10`，低电平有效） | **`GPIO0`**（`boot_button`，低电平有效） | **`GPIO9`**（`boot_button`，低电平有效） | **`GPIO0`**（`boot_button`，低电平有效） |
| **外接传感器 `i2c_master`（端口 0）** | 共享板内 I2C 总线 | **`SDA = GPIO21`，`SCL = GPIO22`**（严禁占用 `GPIO6..11` SPI Flash 引脚！） | **`SDA = GPIO4`，`SCL = GPIO5`** | **`SDA = GPIO8`，`SCL = GPIO9`** |

### 多开发板与声明式产品构建选择

`generate_board_config.ps1` 与 `build_rodakos.ps1` 支持 `-Board`（默认 `rymcu_bigsmart`）、`-Product`、`-Amend`、`-BuildDir` 与 `-Isolated` 参数，并在目标构建目录写入 `rodakos_selected_board.cmake`，使后续 `idf.py build` 自动沿用 `RODAKOS_BOARD`、`IDF_TARGET`、`RODAKOS_AMEND_HASH` 与 `SDKCONFIG_DEFAULTS`。`flash_rodakos.ps1` 提供跨 16 MiB 不可变 Recovery 与 4/8/16 MiB Direct A/B 布局的保留 NVS 增量安全刷写，`rodakos_studio.ps1` 则用于启动本地 [可视化裁剪与构建工作台](../tools/configurator/README.md)：

```powershell
. .\activate_idf.ps1 -Version v6.0.2

# 默认 BigSmart 构建与保留 NVS 增量刷写
.\build_rodakos.ps1
.\flash_rodakos.ps1 -Port COM6 -Mode PreserveNvs

# 4 MiB 无屏原型板隔离构建（输出至 build/<board>/）
.\build_rodakos.ps1 -Board rymcu_esp32_devkitc -Isolated
.\build_rodakos.ps1 -Board rymcu_esp32c3_devkitm_1 -Isolated
.\build_rodakos.ps1 -Board rymcu_esp32s3_devkitc_1 -Isolated

# 声明式产品隔离构建与刷写（输出至 build/<product>/）
.\build_rodakos.ps1 -Product env_display_node
.\build_rodakos.ps1 -Product esp32_oled_button_node
.\build_rodakos.ps1 -Product esp32s3_devkitc_psram_node
.\flash_rodakos.ps1 -Product env_display_node -Port COM8 -Mode PreserveNvs

# 启动本地可视化裁剪与构建工作台
.\rodakos_studio.ps1
```

切换 `-Board` 或 `-Amend` 时，脚本自动清理陈旧的 `sdkconfig` 与 `components/gen_bmgr_codes/`，再按目标芯片（`esp32`、`esp32c3` 或 `esp32s3`）重新生成 Board Manager 代码表。注意构建 `esp32c3` 时，ESP-IDF 6.0.2 环境除 `xtensa-esp-elf` 外还需安装 `riscv32-esp-elf` 工具链。

## 4. 4 MiB Direct A/B OTA 分区布局与安全模型

### `partitions_4m_ab.csv` 分区表

4 MiB 无屏开发板没有 SD 卡槽，无法在外部存储暂存完整备份镜像，因此采用标准 ESP-IDF 双槽 A/B 分区布局，所有十六进制偏移与容量均严格控制在 `0x400000`（4 MiB）以内；8 MiB 与 16 MiB 模组变体可选用 `partitions_8m_ab.csv` 或 `partitions_16m_ab.csv` 获得更大应用槽位：

```csv
# Name,   Type, SubType,  Offset,   Size,     Flags
nvs,      data, nvs,      0x9000,   0x6000,
otadata,  data, ota,      0xf000,   0x2000,
phy_init, data, phy,      0x11000,  0x1000,
ota_0,    app,  ota_0,    0x20000,  0x1d0000,
ota_1,    app,  ota_1,    0x1f0000, 0x1d0000,
coredump, data, coredump, 0x3c0000, 0x10000,
```

| 分区名 | 起始偏移 | 十六进制大小 | 容量（KiB） | 用途 |
| --- | ---: | ---: | ---: | --- |
| `nvs` | `0x9000` | `0x6000` | 24 KiB | WiFi、`device_cloud`、`unified_mqtt`、`serial_prov` 与 `ota_ab` 持久化状态 |
| `otadata` | `0xF000` | `0x2000` | 8 KiB | ESP-IDF A/B 启动槽选择与 `ESP_OTA_IMG_PENDING_VERIFY` 待确认回滚状态 |
| `phy_init` | `0x11000` | `0x1000` | 4 KiB | 射频 PHY 校准数据 |
| `ota_0` | `0x20000` | `0x1D0000` | 1,856 KiB | 应用槽位 A（1,900,544 B） |
| `ota_1` | `0x1F0000` | `0x1D0000` | 1,856 KiB | 应用槽位 B（1,900,544 B） |
| `coredump` | `0x3C0000` | `0x10000` | 64 KiB | 崩溃转储诊断区（结束于 `0x3D0000`，距 `0x400000` 预留 192 KiB 余量） |

### Direct A/B 签名状态机（`rodakos-ota-v2`）

为防止跨板型或跨分区架构误刷，`rodakos-ota-v2` 签名原文同时绑定第 2 行 `<productKey>` 与第 3 行 `<targetSlot>`（Direct A/B 固定为 `"ota_ab"`，SD-Recovery 固定为 `"ota_0"`）：

```text
rodakos-ota-v2
<productKey>
ota_ab
rsa2048-sha256
<taskNo>
<version>
<fileSize>
<checksumValue>
```

```mermaid
sequenceDiagram
  participant S as Rodak Server
  participant A as Running Slot (ota_0 / ota_1)
  participant P as Passive Slot (esp_ota_get_next_update_partition)
  participant B as ESP-IDF Bootloader
  S->>A: MQTT ota/notify {taskNo, toVersion}
  A->>S: POST /api/v1/ota/download-ticket + GET /api/v1/ota/manifest/{taskNo}
  Note over A: 1. Check RSA-2048 signature (productKey, ota_ab) & fileSize <= P.size BEFORE flash erase
  A->>P: esp_ota_begin(P, OTA_WITH_SEQUENTIAL_WRITES)
  A->>S: GET artifact stream (4 KiB chunks)
  loop each chunk
    A->>P: esp_ota_write() + incremental SHA-256 + ota/progress
  end
  Note over A: 2. Check exact byte count & SHA-256 == checksumValue BEFORE esp_ota_end
  A->>P: esp_ota_end() + esp_ota_set_boot_partition(P)
  Note over A: Persist ota_ab NVS {task_no, target_version, phase=booting_new}
  A->>B: esp_restart()
  B->>P: Boot passive slot in ESP_OTA_IMG_PENDING_VERIFY
  Note over P: Healthy startup -> esp_ota_mark_app_valid_cancel_rollback()
  P->>S: MQTT connect -> POST /api/v1/ota/tasks/{taskNo}/result {success: true}
```

三项安全不变量：

1. **擦写前先验签**：`OtaUpdateService` 在调用 `esp_ota_begin()` 触碰 Flash 之前，先拦截无效的 RSA-2048 签名、不匹配的 `productKey` 或 `targetSlot`，以及超出备用槽容量的 `fileSize`。
2. **切槽前校验摘要**：下载截断或传输比特翻转会在调用 `esp_ota_end()` 与 `esp_ota_set_boot_partition()` 前令最终 SHA-256 比对失败，保持当前运行槽位不受影响。
3. **Bootloader 自动回滚（`CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y`）**：若新槽位在 `OtaUpdateService::ConfirmRunningImage()` 标记有效前发生复位，Bootloader 自动回退至旧槽位。启动后 `OtaUpdateService` 比对当前运行分区与 `ota_ab` 持久化目标，识别回滚并将任务标记为失败，待网络恢复后按指数退避向服务端上报失败结果。

使用 `tools/ota_security.py` 为无屏 Direct A/B 目标签名：

```bash
python tools/ota_security.py sign \
  --manifest manifest.json \
  --private-key ota-private.pem \
  --public-key ota-public.pem \
  --image build/rymcu_esp32c3_devkitm_1/rodakos.bin \
  --task ota_1796800000000_1234abcd \
  --version 1.5.0 \
  --product-key rymcu-esp32c3-devkitm-1 \
  --target-slot ota_ab
```

## 5. UART0（`CH343P`）与 USB 配网及无屏交互设计

### `SerialConsoleTransport` 串口控制台传输层

BigSmart 直接走 ESP32-S3 内置的 `usb_serial_jtag` 外设，而三款 DevKit 串口形态各异：

- `RY-ESP32-DevKitC`（`ESP32-WROOM-32`）**无原生 USB 外设**（`SOC_USB_SERIAL_JTAG_SUPPORTED == 0`），其 Type-C 接口经板载 `CH343P` USB 转串口芯片连接至 `UART0`（`GPIO1` TX / `GPIO3` RX）。
- `RY-ESP32-C3-DevKitM-1` 与 `ESP32-S3-DevKitC-1` 同时将 `CH343P` 接入 `UART0`，并引出原生 USB Serial/JTAG（C3 为 `GPIO18`/`GPIO19`，S3 为 `GPIO19`/`GPIO20`）。

`SerialConsoleTransport`（`components/rodakos_cloud/phone_os/serial_console_transport.h` 与 `components/rodakos_cloud/phone_os/serial_console_transport.cc`）统一封装了控制台驱动安装、非阻塞环形缓冲读取（`4096 B` 接收环，高于 `2048 B` 协议帧上限）及发送排空同步。PR #96 将 `serial_prov` 任务栈提升至 `8,192 B`，并将 `sdkconfig.defaults.headless` 的 `app_main` 栈提升至 `10,240 B`：

- **BigSmart 默认路径**：原样保留 `usb_serial_jtag` VFS 驱动路径。
- **UART0 控制台路径**（`RODAKOS_CONSOLE_UART` 或 `!SOC_USB_SERIAL_JTAG_SUPPORTED`）：安装 ESP-IDF `UART_NUM_0` 环形缓冲驱动并挂载 `uart_vfs_dev_use_driver()`，使标准 `ESP_LOG*` 日志与 `RODAK_PROVISION_V1` 共享同一 `CH343P` 串口。
- **双口并发轮询**（`RODAKOS_CONSOLE_DUAL_UART_USB_JTAG`）：同时轮询 `UART0` 与 `usb_serial_jtag`，用户将 USB-C 线缆插入任一接口即可直接完成配网，无需重编固件。

### 无屏设备归属绑定、状态灯与物理按键控制

无屏开发板无法在 LCD 上显示 8 位配对码，因此组合以下三套本地交互机制：

1. **带随机挑战（Nonce）认证的 USB/UART 可信配网**：桌面端串口配网工具下发携带 WiFi 凭据、`bootstrap_url`、可选 `server_trust` 与 64 位十六进制 `binding_nonce` 的 `RODAK_PROVISION_V1` 指令（见 [串口配网协议](serial-provisioning.md)）。设备持久化随机生成的 256 位密钥，返回 `bindingProof = HMAC-SHA256(SHA256(deviceSecret), binding_nonce)`，待发送缓冲排空后重启，调用 `GET /api/v1/aiot/devices/bootstrap?productKey=<key>` 并携带板级 `productKey` 提交 `POST /api/v1/aiot/devices/binding/request`；服务端核对 `bindingProof` 后即可在无屏幕条件下完成归属绑定。
2. **`HeadlessStatusLed` WS2812 状态灯语义**：
   - **蓝色慢速呼吸**：WiFi 未配置，等待串口配网。
   - **青色闪烁**：正在关联 WiFi 或连接 Rodak 设备云。
   - **琥珀色双闪**：`binding/request` 已提交，等待家庭所有者确认。
   - **紫色快闪**：正在下载或写入 Direct A/B OTA 固件。
   - **在线且已绑定**：清除状态灯覆盖层（`LightService::SetOverlay(0, std::nullopt)`），板载 WS2812 立即响应用户 MQTT `light.patch` 颜色控制（关闭灯光时熄灭）。
3. **`boot_button` 物理按键动作**：
   - **单击**：调用 `SensorHubService::RequestImmediateSample()`，并立即触发一次 MQTT `telemetry` 与 `shadow/report` 上报。
   - **长按 5 秒**：在 `board_rgb` 上闪烁红色告警灯效，经 `RunPendingFactoryReset` 登记默认 `nvs` 分区恢复出厂设置并立即重启。

## 6. `AHT20` 与 `SHT3x` I2C 温湿度传感器接入

### 硬件接线与总线共享

外置 I2C 温湿度模块以 `3.3 V` 供电接入目标板 `i2c_master`（端口 0）引脚：

| 开发板 | `VCC` | `GND` | `SDA` | `SCL` | 支持的 I2C 从机地址 |
| --- | --- | --- | --- | --- | --- |
| `RY-ESP32-DevKitC` | `3V3` | `GND` | `GPIO21` | `GPIO22` | `0x38`（`AHT20`）、`0x44` / `0x45`（`SHT3x`） |
| `RY-ESP32-C3-DevKitM-1` | `3V3` | `GND` | `GPIO4` | `GPIO5` | `0x38`（`AHT20`）、`0x44` / `0x45`（`SHT3x`） |
| `ESP32-S3-DevKitC-1` | `3V3` | `GND` | `GPIO8` | `GPIO9` | `0x38`（`AHT20`）、`0x44` / `0x45`（`SHT3x`） |

`board_peripherals.yaml` 默认开启 GPIO 内部上拉，防止杜邦线悬空引入毛刺；标准 `AHT20` 与 `SHT30`/`SHT31`/`SHT35` 模块自带 4.7 kΩ–10 kΩ 上拉电阻，支持 100 kHz–400 kHz 通信速率。

### 纯 C++20 协议编解码器、Stage B 裁剪与 `ActuatorHub`（`rodakos_modules/rodakos_iot_kit/iot_kit/`）

两类传感器共用同一 **CRC-8** 多项式（`0x31`，`x^8 + x^5 + x^4 + 1`，`init = 0xFF`，输入输出不反转，`xor_out = 0x00`）。编解码实现零 ESP-IDF 头文件依赖，宿主机 ASan/UBSan 测试套件（`tests/iot_sensor_kit/`）可直接编译验证生产级解析代码：

- **`AHT20`（`0x38`）**：
  - 初始化：当状态字节校准位（`status & 0x08`）未置位时发送 `0xBE 0x08 0x00`，软复位指令为 `0xBA`。
  - 采样：发送 `0xAC 0x33 0x00`，等待约 80 ms 后读取 7 字节（`[status, rh_hi, rh_mid, rh_lo_t_hi, t_mid, t_lo, crc]`）。
  - 帧校验：若忙标志未清零（`(status & 0x80) != 0`）、未校准（`(status & 0x08) == 0`）或前 6 字节 CRC-8 与第 7 字节不符，直接拒收该帧。
  - 换算：20 位原始湿度 `S_RH / 2^20 * 100.0`（`0..100 %RH`），20 位原始温度 `S_T / 2^20 * 200.0 - 50.0`（`-40..85 °C`）。
- **`SHT30` / `SHT31` / `SHT35`（`0x44` ADDR=LOW，`0x45` ADDR=HIGH）**：
  - 采样：发送无时钟延展的单次高重复性测量指令 `0x24 0x00`（软复位为 `0x30 0xA2`），读取 6 字节（`[t_msb, t_lsb, t_crc, rh_msb, rh_lsb, rh_crc]`）。
  - 校验和：换算前分别独立校验温度与湿度两段 2 字节数据的 CRC-8。
  - 换算：`T = -45.0 + 175.0 * raw_t / 65535.0`，`RH = 100.0 * raw_rh / 65535.0`。

### 自动探测、增量轮询与协议上报映射

1. **支持热插拔的自动探测（`TempHumidityI2cSensor`）**：从 Board Manager 获取 `"i2c_master"` 的 `i2c_master_bus_handle_t`，按 `SHT3x (0x44)` -> `SHT3x (0x45)` -> `AHT20 (0x38)` 顺序探测。若总线上无传感器应答（例如裸板未接线先上电），驱动进入 `kOffline` 状态且仅在状态跳变（`kOffline <-> kOk <-> kError`）时打印日志，并在后台周期性重探，运行期接入传感器后可自动恢复。
2. **零堆分配的 `SensorHubService`**：单个 `4,096 B` 内部 SRAM 工作线程每 `10 s` 采样一次，以零 `std::string` 动态分配写入定长 POD 快照 `TempHumiditySnapshot`（`char model[16]`、`uint8_t i2c_address`、`float temperature_c`、`float humidity_rh`、`SensorReadStatus status`）。当状态变化、`|ΔT| >= 0.2 °C` 或 `|ΔRH| >= 1.0 %RH` 时，在 `>= 2 s` 限频约束下立即触发 MQTT 上报。
3. **协议契约对齐（见 [Rodak AIoT v1](rodak-aiot-contract-v1.md)）**：
   - 当 `status == "ok"` 时，`devices/{k}/telemetry` 与 `devices/{k}/shadow/report` 同步输出 `sensors.temperature_c`、`sensors.humidity_rh` 与 `sensors.temp_humidity`（含 `status: "ok"`、`model`、`address`、`temperature_c`、`humidity_rh`）。
   - 当 `status` 为 `"offline"` 或 `"error"` 时，`shadow/report` 仅输出不含数值读数的 `sensors.temp_humidity.status`，`telemetry` 则整体省略 `sensors` 字段——**严禁上报 `0.0` 或陈旧猜测值**。
   - 无屏节点还在 `shadow/report` 中上报 `capabilities`（`profile: "headless-aiot"`、`ota_mode: "direct-ab"`、`features: ["light", "button", "sensor.temp_humidity"]`），使服务端无需依赖固件版本号启发式推断即可识别节点硬件能力。
