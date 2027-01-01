# RodakOS 架构 V2 蓝图：ESP-IDF 原生裁剪与系统层/用户层解耦

[English](en/architecture-v2-blueprint.md)

状态：**已落地（Phase 0–4 与 V2.1 全部完成）。** V2.2 与 V2.3 两阶段细粒度裁剪、宿主机测试、ESP-IDF 6.0.2 静态构建、CI Stage A/B 审计、`flash_rodakos.ps1` 统一刷写器以及 [可视化裁剪与构建工作台](../tools/configurator/README.md) 均已上线。实机验收已覆盖 `COM6` 上的 BigSmart V2.3 默认启动、三次冷启动堆方差、Camera 冒烟与双频段唤醒回声消除（AEC），以及 `COM8` 裸板上的 `rymcu_esp32s3_devkitc_1` 三次启动、V2.3 裁剪版 `env_display_node` LVGL DMA 启动与 `N8R2` 2 MiB Quad-PSRAM 节点启动 + MQTT 连通性；未接外设的长时间烤机、`ESP32`/`ESP32-C3` DevKit 实机门禁与生产固件签发仍待闭合。

演进基线：`1899ed2` -> V2.1 收口（`efa154b`，ESP-IDF 6.0.2，`components/rodakos_hal_boards/boards/rymcu/` 下 4 款开发板、2 个声明式 `products/*`、2 个 CI 专用链接探针）-> V2.2 静态测量基线 `6224873f`（3 个声明式 `products/*`）-> V2.3 跨芯片 UI、10 组 40 项 Stage B 叶子开关、9 项产品能力、受限目录 `battery=true` 校验以及双频段唤醒 AEC 叶子裁剪。

## 1. 设计目的与防回归约束

RodakOS 同一代码库同时构建 `rymcu_bigsmart`（`esp32s3`，16 MiB Flash，8 MiB PSRAM，`phone-os`）与三款 4 MiB 无 PSRAM `ESP32-Open` 开发板（`rymcu_esp32_devkitc`、`rymcu_esp32c3_devkitm_1`、`rymcu_esp32s3_devkitc_1`，`headless-aiot`），详见 [模块化 AIoT 与多开发板架构设计](modular-aiot-design.md)。早期 `1899ed2` 代码布局把所有业务逻辑堆在单一 `main/` 组件中，在 4 处按开发板名称硬编码分支，依靠 32 处 `#if RODAKOS_HEADLESS` 混杂 AIoT 核心与桌面头文件，缺少清晰的系统层与产品层边界。

本架构决策记录（ADR）定义 V2 目标架构，在严格顺应 ESP-IDF 6.0.2 真实构建顺序的前提下落地编译期裁剪，并守住 `rymcu_bigsmart` 的三项不变量：

1. **零运行期插件加载（纯编译期裁剪）**：严格对齐 `AGENTS.md` 非目标约束，固件不加载 `.ko` 动态模块，也不从 SD 卡执行代码。
2. **BigSmart 零回归**：2.5 MiB 不可变出厂 `recovery/` 保持 `rodak_ota_state` 的 RSA-2048 与 SHA-256 ABI 不变；启动时序固定不变（NVS -> 待执行恢复出厂设置 -> USB MSC 启动门禁 -> Board Manager -> UI/LVGL -> 带缓存触控桥 -> 字库 -> 背光 -> 系统服务 -> `PhoneSystem::Start()`）；内部 SRAM 与 DMA 连续内存余量**不得**退化。
3. **宿主机与设备端构建同构**：所有架构机制在 WSL ASan/UBSan/TSan C++ 宿主机测试与 ESP-IDF 6.0.2 静态库构建（`--gc-sections`）下保持一致语义。

---

## 2. 对齐 ESP-IDF 6.0.2 构建顺序的两阶段裁剪模型

Linux Kbuild（`obj-$(CONFIG_X) += foo.o`）在 Kconfig 解析**之后**运行，而 ESP-IDF 6.0.2 的执行顺序恰好相反：

1. 组件发现阶段自动扫描 `components/` 与 `EXTRA_COMPONENT_DIRS`。
2. 组件管理器（`prepare_dependencies`）读取所有已发现组件的 `idf_component.yml`（仅排除 `EXCLUDE_COMPONENTS`，**不按** `COMPONENTS` 过滤）并拉取托管依赖包。
3. 早期依赖展开阶段以脚本模式运行各组件 `CMakeLists.txt` 收集 `REQUIRES`；此时 `CONFIG_*` 尚未生成，仅可读取 `project()` 前设置的 IDF 构建属性。
4. ESP-IDF 从已纳入构建的组件汇总生成 Kconfig 并载入 `sdkconfig.cmake`。
5. `add_subdirectory()` 在 `CONFIG_*` 就绪后正式求值各组件 `CMakeLists.txt`。

受步骤 1–3 限制，若将可选重型模块放进自动扫描的 `components/` 或仅依赖 `COMPONENTS` 列表过滤，根本无法阻止构建期拉取 `lvgl`、`esp-sr`、`esp_peer` 或 `esp_tinyusb`。因此 RodakOS V2 将裁剪严格拆分为**职责互补的两个阶段**：

| 阶段 | 执行时机 | 唯一权威配置 | 核心职责 |
| --- | --- | --- | --- |
| **Stage A：模块与重依赖选择** | `project()` 之前 | `board.json` + `products/<product>/product.json` | 将选中的 `rodakos_modules/` 子目录追加至 `EXTRA_COMPONENT_DIRS`；写入 `idf_build_set_property(RODAKOS_FEATURES_CSV ...)` 控制条件 `REQUIRES`；隔离每款产品的 `build/<product>/`、`SDKCONFIG` 与 `DEPENDENCIES_LOCK`。 |
| **Stage B：模块内驱动与策略开关** | Kconfig 与 `add_subdirectory()` 期间 | 四层 `SDKCONFIG_DEFAULTS` + Kconfig | 切换叶子驱动（`CONFIG_RODAKOS_IOT_DRIVER_*`、`CONFIG_RODAKOS_UI_CJK_FONT`、`CONFIG_RODAKOS_BATTERY_ADC`、`CONFIG_RODAKOS_WAKE_*`）、选择升级策略（`OTA_DIRECT_AB` 与 `OTA_SD_RECOVERY`）并调整轮询周期。 |

`project()` 之后的根 CMake 断言会自动比对 `product.json` 特性列表、实际解析的 `BUILD_COMPONENTS` 与最终 `sdkconfig`，任何不一致立即触发 `FATAL_ERROR` 中止配置。

---

## 3. 组件边界与无环依赖有向图

**拆界准则**：*每一项可选的重型外部依赖定义一道独立的组件边界。*

所有可选模块（连同 `esp_peer`、`quirc`、`rodak_appearance` 与 `rodakos_fonts`）统一迁入不被自动扫描的 **`rodakos_modules/`**。`components/` 下仅保留与 `recovery/` 共用的 `rodak_ota_state`、`rodakos_hal_boards`、`esp_board_manager`、`cmake_utilities`、`json` 以及两个必选核心组件。

下图展示跨全部目标配方的组件并集拓扑，而非单一产品的构建图。声明式产品从 `products/<product>/main/app_main.cc` 进入，BigSmart 从调用 `rodak::Run(kBigSmartHooks)` 的 `main/main.cc` 进入；仅勾选 `iot_kit` 的目标才会纳入 `rodakos_iot_kit`（BigSmart 的 `board.json` 不含该模块）。模块间连线受 Stage A 特性门控（见第 7 节）：`rodakos_ui` 仅在开启 `appearance` 时依赖 `rodak_appearance`、仅在开启 `jpeg_alloc` 时依赖 `rodakos_jpeg_alloc`；`rodakos_rtc` 仅在开启 `camera` 时依赖 `rodakos_camera`、仅在同时开启 `ui` 与 `jpeg_alloc` 时依赖 `rodakos_ui`。

```mermaid
flowchart TD
  PROD["products/&lt;product&gt;/ (User Product Layer: 3-line app_main + UserApp + product.json)"]

  subgraph MODS["rodakos_modules/ (Opt-in via EXTRA_COMPONENT_DIRS before project())"]
    APPS["rodakos_apps"]
    VOICE["rodakos_voice (esp-sr, esp-dsp, opus, ws, srmodels)"]
    RTC["rodakos_rtc (esp_peer, libsrtp)"]
    JPEG["rodakos_jpeg_alloc (Shim, WHOLE_ARCHIVE)"]
    UI["rodakos_ui (lvgl, lvgl_port, gt911, fonts, appearance)"]
    AUDIO["rodakos_audio (esp_codec_dev, mp3)"]
    CAM["rodakos_camera (esp_video, quirc)"]
    IOT["rodakos_iot_kit (SensorHub, ActuatorHub, StatusLed)"]
    STOR["rodakos_storage (fatfs, sdmmc, http_server, SD OTA)"]
    MSC["rodakos_usb_msc (esp_tinyusb)"]
  end

  subgraph CORE["Always-Present System Core"]
    CLOUD["rodakos_cloud (UnifiedMqtt, Provisioning, OTA + Direct A/B)"]
    BASE["rodakos_core (Stage Runner, Platform, WiFi, BoardAdapter, Time, Light)"]
  end

  subgraph HAL["Shared Foundation (components/)"]
    OTASTATE["rodak_ota_state (RSA-2048 + SHA-256, shared with recovery/)"]
    BMGR["rodakos_hal_boards + esp_board_manager (board.json, YAML, -a/--amend)"]
  end

  PROD --> APPS & IOT & CLOUD & BASE
  APPS --> UI & CLOUD
  VOICE --> AUDIO & CLOUD
  RTC --> CAM & UI & CLOUD
  UI --> JPEG & BASE
  CAM --> JPEG & BASE
  AUDIO --> CLOUD & BASE
  IOT --> CLOUD & BASE
  STOR --> CLOUD & BASE
  MSC --> STOR & BASE
  CLOUD --> BASE & OTASTATE
  BASE --> BMGR
```

### 3.1 组件清单（12 个生产组件 + 1 个测试专用模块）

| 组件 | 层级 | 存放目录 | 职责边界 | 独占重型依赖 |
| --- | --- | --- | --- | --- |
| `rodakos_core` | 必选系统核 | `components/` | `rodakos_platform.h`、`board_identity`、`settings`、`factory_reset`、`task-retirement`、`internal_work_slot`、阶段执行器、`board_device_adapter`、`wifi_*`、`time`、`light`、`battery_*`（`CONFIG_RODAKOS_BATTERY_ADC`） | `nvs_flash`、`esp_wifi`、`esp_board_manager`、`led_strip`、`button` |
| `rodakos_cloud` | 必选系统核 | `components/` | `server_trust*`、`device_cloud_*`、配对、串口/局域网首配（`CONFIG_RODAKOS_CLOUD_*`）、OTA + Direct A/B、`UnifiedMqtt`、`CommandLedger`、Shadow/分发钩子、流租约；按特性与 Stage B 裁剪叶子单元：`inbox_*`（`apps` + `APP_MESSAGES`）、`wake_on_lan_*`（`apps` + `APP_WOL`）、`voice_assistant_transport` + `realtime_voice_only`（`voice`）、`mqtt_stream_peer_commands`（`rtc`），以及零 ABI 语音/外观 JSON 与处理器分支门控 | `mqtt`、`mdns`、`cjson`、`protocomm`、`rodak_ota_state` |
| `rodakos_iot_kit` | 可选模块 | `rodakos_modules/` | `ThingCapability`、`SensorHubService`（`DRIVER_AHT20=n` 且 `DRIVER_SHT3X=n` 时省略）、`ActuatorHub`（`ACTUATOR_HUB`）、AHT20/SHT3x/继电器/SSD1306 驱动（`DRIVER_*`）、`HeadlessStatusLed`（`STATUS_LED`） | `esp_driver_i2c`、`esp_driver_gpio`、`esp_driver_ledc` |
| `rodakos_storage` | 可选模块 | `rodakos_modules/` | `file_*`、SD 暂存 `OtaStagingBackend`（`OTA_SD_RECOVERY`）、`WebFileSystemService`（`WEB_FILES`，借弱符号与 `rodakos_camera` 标定页解耦） | `fatfs`、`sdmmc`、`esp_http_server` |
| `rodakos_usb_msc` | 可选模块 | `rodakos_modules/` | `usb_msc_mode` 早期启动 U 盘门禁 | `esp_tinyusb` |
| `rodakos_ui` | 可选模块 | `rodakos_modules/` | 跨芯片（`esp32`/`esp32c3`/`esp32s3`）。常驻 `phone_ui/*` 基础控件、`backlight_adapter`、`lvgl_psram_alloc`；Stage B 字库（`CJK_FONT`、`LUNAR_FONT`、`BOOT_LOGO_FONT`、`ICON_FONT`、`LARGE_ICON_FONT`）；按 Stage A/B 选编外壳/导航/`input_router`（`apps`）、`lunar_calendar`（`APP_CALENDAR`）、`display_service`（`jpeg_alloc`）、`appearance_service`（`appearance`，限支持 PSRAM 的芯片）、QMI8658 `motion_service`（`motion`） | `lvgl`、`esp_lvgl_port`、`gt911`、`rodakos_fonts`；开启 `appearance` 时依赖 `rodak_appearance` |
| `rodakos_audio` | 可选模块 | `rodakos_modules/` | 编解码器输入/输出、`audio_*`、`AudioFocusMediaControl`、`music_player`（`AUDIO_MUSIC_PLAYER`）、`recording`（`AUDIO_RECORDER`）、音量 Shadow 贡献器 | `esp_codec_dev`（内置 CC0 `minimp3`） |
| `rodakos_voice` | 可选模块 | `rodakos_modules/` | `voice_assistant_service`、`realtime_voice_*` 与语音身份 Shadow 贡献器；Stage B 门控 `VOICE_LOCAL_WAKE`（`voice_wake_*`、`srmodels.bin`、`--defsym=_ctype_`）、`WAKE_AEC`（`wake_echo_filter.cc` + `esp-dsp`）、`WAKE_AGC`、`WAKE_CHIME`、`VOICE_DUAL_MIC_DUCK` 与 `VOICE_DIAGNOSTICS`（6 个诊断编译单元及配合 `WAKE_AEC` 的 `wake_echo_onset.cc`） | `esp-sr`、`esp-dsp`（`VOICE_LOCAL_WAKE` + `WAKE_AEC`）、`esp-opus`、`esp-opus-encoder`、`esp_websocket_client` |
| `rodakos_camera` | 可选模块 | `rodakos_modules/` | `camera_*`（借 `SetupQrAudioFocus` 与 `rodakos_audio` 及 `esp_http_server` 解耦）、`setup_qr_*`（`CAMERA_SETUP_QR`）、`camera_calibration*`（`CAMERA_CALIBRATION`）、`quirc` | `esp_video`、`esp_sccb_intf`、`usb_host_uvc`、`quirc` |
| `rodakos_rtc` | 可选模块 | `rodakos_modules/` | `webrtc_*` 与从 `components/` 迁入的 `esp_peer`，按 `RODAKOS_FEATURES_CSV` 选编摄像头流（`camera`）与屏幕流（`ui` + `jpeg_alloc`） | `esp_peer`、`esp_libsrtp` |
| `rodakos_apps` | 可选模块 | `rodakos_modules/` | 内置 `PhoneApp` 集合：`Home` 与 `Settings` 常驻，其余 14 款应用由 `app_features.h` 中的 Stage A 特性与 Stage B `CONFIG_RODAKOS_APP_*` 独立门控 | 依赖 `rodakos_ui` 及实际启用的业务模块 |
| `rodakos_jpeg_alloc` | 链接垫片 | `rodakos_modules/` | `screen_jpeg_allocation.cc`、`jpeg_encode_gate.h`、`--wrap=jpeg_calloc*`（`WHOLE_ARCHIVE`） | 独占锁定 `esp_new_jpeg`（供 `ui`、`camera`、`display` 共用） |
| `rodakos_release_diag` | 测试专用模块 | `rodakos_modules/` | `release_test_wiring`、`lvgl_alloc_failure`（`--wrap=heap_caps_*_default`）、`voice_feed_progress.lf` | 仅在 `RODAKOS_RELEASE_TESTS=ON` 时纳入构建 |

系统核心与链接垫片的关键设计点：

- **`rodakos_core` 合并基础工具与板级驱动**：没有任何 RodakOS 产品在脱离 Board Manager、Wi-Fi 或时钟服务的条件下运行；`recovery/` 是仅依赖 `rodak_ota_state` 的独立工程。头文件隔离测试保障 `rodakos_core` 内部纯 C++ 模块的可移植性；`rodakos_cloud` 与 `rodakos_core` 保持分离，既为未来的纯离线本地产品留出空间，也让 `core ⊬ cloud` 单向依赖可由脚本强制守护。
- **破环扩展接口**：Phase 1 用 `rodakos_cloud` 中的四组注册接口彻底替换了 32 处 `#if RODAKOS_HEADLESS`：`MqttShadowContributor`、`OtaStagingBackend`、`MqttStreamHandler` 的加锁流传输回调接口，以及串口诊断命令注册表。
- **LVGL 自定义堆路由**：`lvgl_psram_alloc.c` 放在 `rodakos_ui` 内，并在 `rodakos_ui` 的 `INTERFACE` 上声明 `-u lv_mem_init`；由于 `rodakos_ui` 恒先于 `lvgl` 链接，符号解析顺序完全确定。每当构建 `rodakos_ui` 时，配置期断言强制校验 `CONFIG_LV_USE_CUSTOM_MALLOC=y`。
- **托管组件补丁与锁文件隔离**：`cmake/` 下的 7 个补丁校验脚本统一接收指向所属模块的 `--project-manifest` 参数，`tools/check_dependency_pins.py` 确保每个托管包在全仓仅由唯一清单锁定版本；内置 `cJSON.c` 统一归口至 `third_party/cjson/`。

---

## 4. 系统核心层与用户产品代码层

在 RodakOS 上开发硬件产品的工程师不应修改系统启动主干、MQTT 传输管道、OTA 验签状态机或共享开发板定义。

### 4.1 `app_main()` 归属与固定阶段执行器（禁用链接器 Initcall）

- **系统组件永不定义 `app_main()`**：FreeRTOS 链接时传入 `-u app_main`，会静默选取第一个提供该符号的静态库。每款产品各自拥有仅 3–5 行的 `products/<product>/main/app_main.cc`，显式调用 `rodak::Run(...)` 或 `rodak::RunStandardProduct(...)`。
- **单一固定阶段执行器（`rodak::Run`）**：不采用自定义链接段 Initcall——Initcall 会打破宿主机与设备端 `--gc-sections` 裁剪一致性、因 `WHOLE_ARCHIVE` 撑爆 4 MiB Flash、丢失编译期构造函数依赖注入，且无法表达 BigSmart 阶段内部的 SRAM 预留时序。

`rodak::Run(const ProductHooks& hooks)` 内部固定的 12 步执行顺序：

1. `NVS init` -> `RunPendingFactoryReset()`
2. `hooks.early_gate()`（BigSmart 在此运行可能不返回的 USB MSC 启动门禁）
3. `hooks.shape_heap()`（BigSmart 预热中断线与 GPIO ISR 服务）
4. `esp_board_manager_init()`
5. `hooks.display(ctx)`（可选：初始化主题、`PhoneUi`、LVGL 端口、带缓存触控桥、字库与背光）
6. `hooks.compose(ctx)`（纯 C++ 对象构造与编译期引用注入）
7. `hooks.start(ctx)`（启动轻量级常驻传感器并执行有界首样等待，如 `<= 300 ms`；音频编解码器、摄像头与 IMU 等重外设遵循 `AGENTS.md` 按需打开）
8. `[System]` 启动串口配网与 `UnifiedMqttService::Start()`（在启动后续高内存服务前优先锁定 MQTT 内部 SRAM 任务栈）
9. `hooks.post_transport(ctx)`（BigSmart 在 MQTT 栈预留完成后启动 Inbox 与 `VoiceWakeService`）
10. `[System]` `OtaUpdateService::ConfirmRunningImage()`（除非产品显式注册健康谓词，外接传感器未接好不会阻塞新固件确认）
11. `[System]` 启动 Wi-Fi 自动重连
12. `[System]` 进入主任务事件泵循环

**启动阶段与可重入事件的界限**：`OnCloudConnected` 是**可重复触发的连接事件**（首次连云与每次断线重连都会触发），绝非一次性启动阶段。`UnifiedMqttService::OnConnected` 已自动拉取各提供方当前快照上报遥测与 Shadow，用户回调**不得**重复触发初始全量上报。

### 4.2 双层级产品接入模型

两类产品共享同一个 `rodak::Run()` 执行核，使一套启动时序回归测试同时守护全系目标：

- **Tier 1 —— 标准 AIoT 产品（`rodak::RunStandardProduct(kMyUserApp)`）**：
  - 适用目标：无屏传感/执行节点与紧凑型混合屏节点（如 `products/env_display_node`）。`main/standard_product_runtime.h` 中的 `CompactDisplaySession` 以 1 字节原子状态提供开机期单次打开、一次性发布、有界持锁渲染。
  - 配置期由 `product.json` 自动生成包含显式拓扑调用 `ComposeStandard(StandardCtx&)` 的 `rodakos_compose_generated.cc`，宿主机测试直接编译同一份生成代码。
  - 产品开发者仅需实现 `rodak::UserApp` 与静态 `constexpr UserAppDescriptor`（零动态分配、禁用 `std::function`，全面采用借用语义的 `std::string_view` / `std::span`）：
    - `commands[]`：返回 `CmdResult::kDone` 或携带仅可移动 `DeferredReply` 的 `CmdResult::kDeferred`；`CommandLedger` 维护 **`in-flight`** 执行态，杜绝重放命令 ID 触发二次执行。
    - `shadow[]`：声明 `{key, apply, report}` 字段表，系统自动托管版本号演进、增量差值分发与 `reported` 回显。
    - `OnTelemetry(AppCtx&, TelemetryWriter&)`：取代早期硬编码的温湿度回调钩子。
    - `OnEvent(AppCtx&, const Event&)`：消费 16 字节 POD 本地传感器/按键事件以编写边缘联动逻辑。
    - `OnSystemReady(AppCtx&)`。
  - 标准层级仅开放 Command、Shadow 与 Telemetry 三类通道，原始 `MqttTopicRoute` 仅限高级层级注册，避免越权订阅主题引发 Broker ACL 踢线。
- **Tier 2 —— 高级定制产品（`rodak::Run(kBigSmartHooks)`）**：
  - 适用目标：`rymcu_bigsmart` 及多子系统复杂设备。
  - 复用 `ComposeStandard()` 基础积木，借可在宿主机单测的 `resource_arbiter.h` 抢占表编排跨域资源礼让，并在 LVGL 线程显式注册 `PhoneApp` 实例，经不可变快照或 `PostToApp(Event)` 与后台服务交互。

### 4.3 基于 `app_main` 的零额外栈 Actor 循环

为避免在内存吃紧的 4 MiB 无 PSRAM 芯片（如 `rymcu_esp32_devkitc`）上额外切出 4 KiB 内部 SRAM 任务栈，所有 `UserApp` 回调均在 `app_main` 栈上串行执行（PR #96 后 `sdkconfig.defaults.headless` 为 `10,240 B`，BigSmart `sdkconfig.defaults` 为 `8,192 B`，均可安全直接读写 NVS）。该事件循环严格遵守五项规则：

1. **系统内部槽位优先**：每次唤醒先排空 `PumpInternalWork()`（处理 OTA 与局域网配网移交任务），且每执行完一条用户事件后立即复查内部工作槽位。
2. **回调内严禁同步阻塞等待**：同步等待 MQTT 或后台工作线程会直接死锁；单次回调耗时超过约 50 ms 会记录告警日志，异步外设动作**必须**改用 `DeferredReply` 或 `PostToApp`。
3. **单一门铃唤醒，双通道输入隔离**：统一用 `ulTaskNotifyTake(pdTRUE, wait)` 唤醒主循环。云端命令写入有界无阻塞队列（如 `8 x 16 B`），队列满时先在 `CommandLedger` 登记 `busy` 再回传 ACK，保证后续重放获得一致回执；高频传感器与按键事件合并为原子位标志，每次唤醒轮询全部输入源。
4. **任务栈水位门禁**：在并发执行 OTA、凭据刷新与用户命令的压力下，`Main health` 日志中的 `stack_min_free` **必须**保留安全余量（目标 `>= ~1.5 KiB`）。PR #96 在观测到 `rymcu_esp32_devkitc` 仅剩 `884 B` 后，将 `sdkconfig.defaults.headless` 的 `app_main` 栈从 `8,192 B` 提升至 `10,240 B`，并将 `serial_prov` 栈从 `6,144 B` 提升至 `8,192 B`（COM7 实测 `stack_min_free=1,944 B`）。
5. **可注入纯 C++ 循环内核**：截止时间调度（`min(led_tick, user_timer, health_log)`，保留 100 ms 状态灯节拍）封装在可注入时钟与门铃接口的纯 C++ 类中，可直接用 `std::thread` 在宿主机并发验证。

### 4.4 四层编译期配置优先级与原生硬件叠加

- **编译期四层配置覆盖序**（配合每产品独立 `build/<product>/` 与 `-D SDKCONFIG=build/<product>/sdkconfig` 强制生效）：
  1. `base.defaults`（最低优先级基线）
  2. `feature.defaults`（按选中的 Stage A 模块自动追加）
  3. `boards/<vendor>/<board>/sdkconfig.defaults.board`（板级覆盖）
  4. `products/<product>/sdkconfig.defaults.user`（最高编译期优先级；CI 全量执行干净构建，防止陈旧 `sdkconfig` 掩盖用户覆盖项）
- **运行期优先级**：`编译期默认值 < NVS 持久化配置 < 云端 Shadow desired`。
- **原生硬件叠加机制**：直接复用内置 `esp_board_manager 0.5.15` 原生的 **`-a/--amend` + `board_amend.yaml` + `gen_skip`**，不另造私有板级补丁格式。`generate_board_config.ps1` 在切板脏检查中同步计算 `-Amend` 目录哈希；`products/esp32s3_devkitc_psram_node/sdkconfig.defaults.user` 已退役原有的孤立文件 `sdkconfig.psram.overlay`。

---

## 5. 四阶段迁移路线与验收门禁

在 Phase 1 彻底解耦前不移动任何源码文件，每个阶段均可独立回滚：

| 阶段 | 实施范围 | 验收门禁 |
| --- | --- | --- |
| **Phase 0：基线测量与脚手架**（零行为改动） | 1. 建立逻辑源码路径映射表（`tests/cmake/rodak_sources.cmake` + `tools/rodak_paths.py`），将 `cJSON.c` 迁至 `third_party/cjson/`。<br>2. 将各板元数据集中定义于 `board.json` 并生成 `board_identity`。<br>3. 隔离每款产品的 `build/<product>/`、`SDKCONFIG` 与 `DEPENDENCIES_LOCK`。<br>4. 固化 4 板体积基线并核查 S3 DevKitC 依赖拉取。 | `tools/run_release_host_checks.sh` 全绿；4 款开发板在 ESP-IDF 6.0.2 下干净编译通过；`-ValidateOnly` 通过；固件段大小与符号集合零变化。 |
| **Phase 1：原位解耦**（不搬移文件） | 1. 用云端注册扩展点替换全部 32 处 `#if RODAKOS_HEADLESS`。<br>2. 落地 `OtaStagingBackend` 与加锁流传输回调。<br>3. 合入 `rodak::Run()`、启动时序宿主机测试及 `tests/mqtt_cloud_integration/test_header_isolation.py`（`cloud ⊬ ui/media`）。<br>4. 在 3 款无屏 DevKit 实机点亮并采集栈与堆水位。 | 全部宿主机测试通过；BigSmart 通过 9 项启动标记、堆方差门禁与 `RELEASE_TESTS` 并发校验；3 款 DevKit 实机跑通配网、MQTT、带回滚 Direct A/B OTA 与恢复出厂设置。 |
| **Phase 2：独立目录组件拆分**（1 组件 = 1 提交） | 按 DAG 拓扑顺序逐个拆出：`core` + `cloud` -> `iot_kit` -> `storage` -> `usb_msc` -> `ui`（`-u lv_mem_init` + `CONFIG_LV_USE_CUSTOM_MALLOC=y`） -> `jpeg_alloc` -> `audio` -> `voice` -> `camera` -> `rtc` -> `apps`；将 `esp_peer`、`quirc`、`rodak_appearance`、`rodakos_fonts` 迁入 `rodakos_modules/`；参数化 7 个 `cmake/` 补丁脚本并新增 `tools/check_dependency_pins.py`。 | 每笔提交均通过 4 板构建；**CI 断言全部 3 款无屏板的 `build_components` 不含 `lvgl`、`esp-sr`、`esp_peer`、`esp_video` 与 `tinyusb`**；Map 差异仅限目标文件路径；BigSmart 冒烟通过。 |
| **Phase 3：用户产品层与首款混合屏产品** | 落地 `UserApp`、`app_main` Actor 事件泵、`CommandLedger` `in-flight`、自动生成 `rodakos_compose_generated.cc`、`products/` + 外部 `EXTRA_COMPONENT_DIRS` 及 `board_amend.yaml` 脏检查；将约 15 处 UI `EXT_RAM_BSS_ATTR` 改为 `RODAK_EXT_BSS`；交付 `products/env_display_node`。 | 混合屏产品装入 4 MiB 无 PSRAM Flash 且 24 小时烤机 `internal_largest` 稳定；宿主机单测覆盖示例 `UserApp`；BigSmart 全量回归通过。 |
| **Phase 4：架构 V2 收口与 Stage B 驱动裁剪** | 1. 落地 Stage B Kconfig 叶子驱动开关（`CONFIG_RODAKOS_IOT_DRIVER_*`、轮询周期、`CONFIG_RODAKOS_UI_CJK_FONT`）。<br>2. 交付零堆分配 `ActuatorHub` 与预锁存 `GpioRelayDriver` 并接入 `StandardProductSpec`。<br>3. 将 `main/headless_runtime.cc` 的 `RunHeadlessRodakOs()` 收敛至 `rodak::RunStandardProduct(...)` 并同步 V2 文档。 | 严格 `sdkconfig` `#undef` 组合测试与 `ActuatorHub` ASan/UBSan 测试通过；`headless_runtime` 与 `products/*` 共用同一 `StandardProductRuntime`；4 板 + 2 声明式产品干净构建通过。 |

---

## 6. 实测数据与收口说明

以下结论均由真实编译产物与实机采样支撑：

1. **ESP-IDF 6.0.2 四板干净构建实测基线（Phase 0 采集）**：
   - `rymcu_esp32_devkitc`（`esp32`，隔离目录 `build/rymcu_esp32_devkitc/`）：`1,441,456 B`（占 `1.8125 MiB` 槽位的 `1.375 MiB`，剩余 24.1%），`149` 个构建组件，0 个 UI/多媒体/语音组件。
   - `rymcu_esp32c3_devkitm_1`（`esp32c3`，隔离目录 `build/rymcu_esp32c3_devkitm_1/`）：`1,571,824 B`（占 `1.8125 MiB` 槽位的 `1.499 MiB`，剩余 17.3%），`148` 个构建组件，0 个 UI/多媒体/语音组件。
   - `rymcu_esp32s3_devkitc_1`（`esp32s3`，隔离目录 `build/rymcu_esp32s3_devkitc_1/`）：`1,454,144 B`（占 `1.8125 MiB` 槽位的 `1.387 MiB`，剩余 23.5%）。Phase 2 迁入 `rodakos_modules/*` 后，全部 3 款无屏板的 `build_components` 均不含 `lvgl`、`esp-sr`、`esp_peer`、`esp_video`、`tinyusb`、`esp_codec_dev`、`esp_websocket_client` 与 `esp_libsrtp`，由 `.github/workflows/scripts/firmware_ci.py` 在 CI 中强制核验。
   - `rymcu_bigsmart`（`esp32s3`，默认 `build/`）：`7,620,448 B`（占 `13.3125 MiB` `ota_0` 槽位的 `7.267 MiB`，剩余 45.4%），`176` 个构建组件，JPEG 分配器审计与摄像头销毁审计双双通过（`success=True`）。
2. **ESP-IDF 6.0.2 下 `DEPENDENCIES_LOCK` 隔离机制（Phase 0–3 验证）**：
   - 在 `project(rodakos)` 前**同时**调用 `set(DEPENDENCIES_LOCK ...)`（由 `component.cmake:247` 读取）与 `idf_build_set_property(DEPENDENCIES_LOCK ...)`（由 `build.cmake:678` 读取），即可将 `build/<target>/dependencies.lock` 与 `build/<target>/sdkconfig` 彻底隔离，保持受控根目录 `dependencies.lock` 零改动。
   - 注意：`idf.py bmgr` 切板时仍会清空根目录 `sdkconfig`（自动备份至 `components/gen_bmgr_codes/sdkconfig.bmgr_board.old`）并共用 `components/gen_bmgr_codes/`。
3. **`esp_board_manager -a/--amend`（`board_amend.yaml`）与 Stage B Kconfig `bool=n` 语义兼容性（Phase 3–4 验证）**：
   - `generate_board_config.ps1` 在切板脏检查中纳入 `-Amend`（`board_amend.yaml`）哈希。`products/env_display_node`（`rymcu_esp32s3_devkitc_1` 叠加 SPI ST7789 240x240 紧凑屏幕，无触控与中文字库）在 4 MiB 无 PSRAM Flash 上使用原生 `-a` 叠加；设置 `CONFIG_RODAKOS_UI_CJK_FONT=n` 直接省去 1.2 MiB 的 `font_puhui_16_4.c` 编译单元。
   - 由于 ESP-IDF Kconfig 在 `sdkconfig.h` 中将关闭的 `bool` 项输出为 `#undef` 而非 `0`，Stage B 头文件（如 `iot_kit_config.h`、`phone_fonts.cc`）统一采用 `defined(CONFIG_X) && CONFIG_X` 判式，并由严格宏定义单测守护。
4. **待闭合的实机硬件门禁**：
   - `COM6` 上 BigSmart 三次冷启动 `Main health` 堆方差（跨度 `412 B`）以及 `COM8` 裸板上 `rymcu_esp32s3_devkitc_1` 三种形态（无屏基线、`env_display_node` 与 `N8R2` 2 MiB Quad-PSRAM）空闲/MQTT 下的 `app_main` 栈水位（`stack_min_free=2,640..5,768 B`）均已实机测得。Direct A/B 云端 OTA、凭据刷新与用户命令三路并发下的 `stack_min_free` 水位，以及接满真实 ST7789 与 AHT20/SHT3x 外设的 `products/env_display_node` 24 小时实机烤机仍待执行。
5. **V2.1 裁剪收口**：第 7 节记录已落地的 Stage A 与 Stage B 门禁细则，静态构建数据与待测硬件清单见 [项目路线图](roadmap.md)。
6. **V2.2 裁剪（A/B/C）**：第 7 节记录新增的 Stage A 模块前置与芯片规则、扩展的 Stage B 叶子开关以及标准运行时电池注入；上文第 1 条为 Phase 0 历史基线，V2.2 静态体积与待测设备清单见 [项目路线图](roadmap.md)。
7. **V2.3 裁剪**：第 7 节记录跨芯片开放 `ui`、`camera` 与 `audio` 解耦、覆盖多媒体/存储/语音/字库/`iot_kit`/14 款应用的全套 Stage B 叶子开关（含 `rodakos_cloud`/`rodakos_ui` 跨组件裁剪与 `realtime_voice_only.cc` 分支裁剪）、9 项声明式产品能力，以及支持 `headless-aiot` 与受限 `amend_dir` 的 `battery=true` 门禁。全部 18 项 Stage A 负例控制、6 项跨配方互检、9 个 ESP-IDF 6.0.2 目标构建 + Stage B 审计、`COM6` BigSmart 实机记录（`20261219-150117`）以及 `COM8` `ESP32-S3-DevKitC-1 N8R2` 三形态实机记录详见 [项目路线图](roadmap.md) 与 [OTA 发版就绪台账](ota-release-readiness.md)。

---

## 7. V2.1–V2.3 特性配方规则（Stage A）与解析配置规则（Stage B）

V2.1 起两阶段门禁均采用失败即封闭（fail-closed）策略：根 `CMakeLists.txt` 在 `project()` 前校验 Stage A；`main/CMakeLists.txt` 在 `project()` 期间调用 `tools/generate_product_compose.py`，非零退出即报 `FATAL_ERROR`；`project()` 后的根断言核对实际解析的 `BUILD_COMPONENTS` 与 `sdkconfig`。三道门禁均在编译任何源码前的 CMake 配置期直接拦截非法配方。V2.2 与 V2.3 进一步扩展两阶段规则：Stage A 补齐模块前置与芯片约束，将 `ui` 开放至 `esp32`/`esp32c3`/`esp32s3` 并解除 `camera` 与 `audio` 的耦合（§7.1）；Stage B 将叶子裁剪推广至 `rodakos_iot_kit`、`rodakos_storage`、`rodakos_ui`、`rodakos_audio`、`rodakos_camera`、`rodakos_voice`、`rodakos_cloud` 及全部 14 款非核心应用，新增三项标准产品能力（`sd_storage`、`audio_output`、`motion_sensor`），并向 `headless-aiot` 与受限 `amend_dir` 产品开放 `battery=true`（§7.3）。

### 7.1 Stage A 特性清单与前置约束

Stage A 共包含 12 个特性名，规范拓扑序固定为：`iot_kit`、`storage`、`usb_msc`、`jpeg_alloc`、`ui`、`appearance`、`motion`、`audio`、`voice`、`camera`、`rtc`、`apps`。其中 `appearance`（`rodak_appearance`）与 `motion`（`rodakos_ui` 内的 QMI8658 驱动）已从 `ui` 中独立拆出；唯独默认 BigSmart `board.json` 配方保留早期完整 `ui` 语义，由根 `CMakeLists.txt` 针对该精确配方自动展开补齐 `appearance` 与 `motion`，其余所有开发板、产品及显式 `-DRODAKOS_FEATURES` 参数一律严格按字面解析。根 `CMakeLists.txt` 将解析后的列表发布为构建属性 `RODAKOS_FEATURES_CSV`；声明式产品若传入显式 `-DRODAKOS_FEATURES`，其内容只允许原样复述 `product.json` 的 `features`，否则直接中止配置。

根 `CMakeLists.txt` 按下表顺序逐条检查所有开发板、产品与显式特性列表，遇到首个违规即输出对应诊断并停止：

| 校验规则 | 根 CMake 配置期错误文本 |
| --- | --- |
| 特性名不在上述 12 项内 | `Unknown RodakOS Stage A feature '<x>'` |
| 勾选 `appearance`、`motion` 或 `apps` 但未选 `ui` | `RodakOS Stage A feature '<x>' requires 'ui'` |
| 同时勾选 `ui` + `rtc`（屏幕流）但未选 `jpeg_alloc` | `RodakOS Stage A features 'ui' and 'rtc' select the display peer, which requires 'jpeg_alloc'` |
| 勾选 `rtc` 但既未选 `camera` 也未选 `ui` | `RodakOS Stage A feature 'rtc' has no transport: ...` |
| `usb_msc` 缺 `storage`、`voice` 缺 `audio`、`camera` 缺 `jpeg_alloc`（V2.2/V2.3） | `RodakOS Stage A feature '<x>' requires '<y>'` |
| 在无 USB OTG 芯片上勾选 `usb_msc`（V2.2） | `RodakOS Stage A feature 'usb_msc' requires a chip with USB OTG; '<chip>' has none` |
| 在硬件不支持 PSRAM 的芯片上勾选 `jpeg_alloc`、`appearance`、`audio`、`voice`、`camera` 或 `rtc`（V2.2/V2.3） | `RodakOS Stage A feature '<x>' requires a chip that supports PSRAM; '<chip>' has none` |
| 在非 `esp32s3` 芯片上勾选 `usb_msc`、`jpeg_alloc`、`audio`、`voice`、`camera` 或 `rtc`（V2.2） | `RodakOS Stage A feature '<x>' is restricted to esp32s3, the only target its managed components and ABI resolve for; board '<b>' chip '<c>' is not supported` |
| CMake 缓存或环境变量残留的 `IDF_TARGET` 与目标板芯片不一致（V2.2） | `IDF_TARGET '<x>' from the CMake cache does not match board ...` 或 `IDF_TARGET '<x>' from the environment does not match board ...` |

前置依赖规则排在 `rtc` 规则之后，确保非法 `rtc` 配方优先报出传输诊断；芯片规则始终读取目标板自身的 `chip` 字段而非缓存或环境变量中的 `IDF_TARGET`；`IDF_TARGET` 一致性检查排在最后，使配方与芯片错误优先于陈旧目录报错。具备 PSRAM 控制器但板载未贴装 PSRAM 颗粒的芯片仍可正常配置（与无 PSRAM CI 探针一致）。

针对声明式产品清单，`tools/generate_product_compose.py` 也会在配置期同步拦截非法配方：

- 未知特性名（`unknown Stage A features [...]`）、重复项（`duplicate entries in 'features'`）与空列表。
- 缺失 `FEATURE_PREREQUISITES` 前置特性（报 `Stage A feature '<x>' requires [<missing>]`）：`usb_msc` -> `storage`、`appearance`/`motion`/`apps` -> `ui`、`voice` -> `audio`、`camera` -> `jpeg_alloc`；同步复核两条 `rtc` 传输规则，拒绝在不支持 PSRAM 的芯片（`esp32c3`）上开启 `appearance`，并保持 `ui`、`motion`、`apps` 跨 `esp32`、`esp32c3`、`esp32s3` 开放。
- 声明了未启用对应 Stage A 特性的能力项（报 `capability '<c>' requires Stage A feature '<f>'`）：`status_led`、`temp_humidity_sensor`、`relay_actuator` 需 `iot_kit`，`compact_display` 需 `ui`，`sd_storage` 需 `storage`，`audio_output` 需 `audio`，`motion_sensor` 需 `motion`。

首批发版的 6 项负例控制在 `da745f21` 与 V2.3 的真实 ESP-IDF 6.0.2 CMake 下均按预期非零退出：`apps_without_ui`（`apps`）、`appearance_without_ui`（`iot_kit,appearance`）、`motion_without_ui`（`iot_kit,motion`）、`rtc_display_without_jpeg`（`ui,rtc`）、`rtc_without_transport`（`jpeg_alloc,rtc`）与 `unknown_feature`（`ui,display`）。

V2.2 与 V2.3 在 `.github/workflows/scripts/firmware_ci.py`（`STAGE_A_CI_NEGATIVE_CASES`）中新增 12 项独立 CI 负例表，不改动产品生成器夹具 `tests/product_compose/fixtures/invalid_recipes.json`。每条用例均绑定真实开发板以绕过前置基础检查、精准命中目标门禁，覆盖模块前置依赖（`voice` -> `audio`、`camera` -> `jpeg_alloc`、`usb_msc` -> `storage`）、`esp32c3` 与 `esp32` 上的 `usb_msc`（无 USB OTG）、`esp32c3` 上的 `appearance` 与 `audio`（无 PSRAM）、`esp32` 上的 `jpeg_alloc`（非 `esp32s3`）、环境变量 `IDF_TARGET` 错配，以及两条报错优先级用例。`tests/product_compose/test_generate_product_compose.py`、`.github/workflows/scripts/test_firmware_ci.py` 与真实 ESP-IDF 6.0.2 `stage_a_negative_controls` 共同验证全部 18 项 Stage A 负例控制。

### 7.2 已构建并审计的目标配方

| 目标 | 类别 | Stage A 特性集合 | 是否为生产固件目标 |
| --- | --- | --- | --- |
| `rymcu_esp32_devkitc`、`rymcu_esp32c3_devkitm_1`、`rymcu_esp32s3_devkitc_1` | 4 MiB 无屏开发板（`board.json`） | `iot_kit` | 是 |
| `esp32s3_devkitc_psram_node` | 声明式无屏产品 | `iot_kit` | 是 |
| `env_display_node` | 声明式混合屏产品 | `iot_kit`、`ui`（不含 `appearance`、`motion`） | 是 |
| `esp32_oled_button_node` | 声明式无屏产品（无 LVGL 的 SSD1306 OLED） | `iot_kit` | 是 |
| `rymcu_bigsmart` | 旗舰手持设备（`board.json`，Advanced 层级） | `storage`、`usb_msc`、`jpeg_alloc`、`ui`、`appearance`、`motion`、`audio`、`voice`、`camera`、`rtc`、`apps` | 是 |
| `recovery/` | 独立出厂恢复工程 | 无（不适用 Stage A） | 是 |
| `ci_mid_ui_apps_probe`（`tests/product_compose/fixtures/mid_ui_apps_probe`） | CI 专用链接探针 | `ui`、`apps`（无 PSRAM） | **否**：仅作测试夹具，非量产 SKU |
| `ci_rtc_display_probe`（`tests/product_compose/fixtures/rtc_display_probe`） | CI 专用链接探针 | `jpeg_alloc`、`ui`、`rtc`（不含 `camera`） | **否**：仅作测试夹具，非量产 SKU |

`.github/workflows/scripts/firmware_ci.py` 的 `TRIM_TARGETS` 针对 `env_display_node` 与两个探针的真实构建图、已编译源文件与最终链接 ELF 执行全量审计：

- **`ci_mid_ui_apps_probe`**：在默认应用叶子全开（`=y`）时，链接产物精确注册 8 款基础应用：Calendar、Clock、Home、Messages、Settings、Smart、SystemInfo 与 Wol。该探针复用 `env_display_node` 用户默认配置，关闭了中文、农历、开机标识、20 px 图标与 30 px 大图标字库；`rodakos_audio`、`rodakos_voice`、`rodakos_camera`、`rodakos_rtc`、`rodakos_storage`、`rodakos_usb_msc`、`rodakos_jpeg_alloc`、`rodak_appearance`、`esp_peer`、`esp-sr`、`esp_codec_dev`、`esp_video`、`esp_websocket_client` 与 TinyUSB 均不出现在构建图中。
- **`ci_rtc_display_probe`**：在不引入 Camera 的条件下链接真实 `DisplayService` 与 `WebRtcDisplayService`，并运行仅限屏幕编码器的 JPEG 分配器审计（`scope_context=display-encoder`）；该范围与 BigSmart 生产审计相互独立，BigSmart 仍强制运行 `full` 范围审计。
- **跨配方交叉互检**：审计脚本还将每个目标的构建产物代入其余目标的规则反向校验，并拒绝全部 6 组跨配方配对，防止单一宽松规则冒充另一配方的审计证据。

在 V2.3 中，所有 C/C++ 目标文件均绑定构建路径与 Ninja 依赖记录并报告 `VALID`：`env_display_node` 共 `1,516` 个，`ci_mid_ui_apps_probe` 共 `1,546` 个，`ci_rtc_display_probe` 共 `1,540` 个（对比 V2.1 `da745f21` 分别为 `1,515`、`1,542` 与 `1,533` 个）。

### 7.3 Stage B 解析后配置校验规则

- `project()` 完成后，根断言将解析后的 `sdkconfig` 同 `BUILD_COMPONENTS` 及 `product.json` 比对。每组 Stage B 前缀绑定唯一所属组件，且仅当所属组件参与构建时允许出现在 `sdkconfig` 中：

  | 配置前缀 | 所属组件 | 构建该组件时必须解析的叶子开关 |
  | --- | --- | --- |
  | `CONFIG_RODAKOS_IOT_*` | `rodakos_iot_kit` | `DRIVER_AHT20`、`DRIVER_SHT3X`、`DRIVER_RELAY`、`DRIVER_SSD1306`、`ACTUATOR_HUB`、`STATUS_LED` |
  | `CONFIG_RODAKOS_STORAGE_*` | `rodakos_storage` | `OTA_SD_RECOVERY`、`WEB_FILES` |
  | `CONFIG_RODAKOS_UI_*` | `rodakos_ui` | `CJK_FONT`、`LUNAR_FONT`、`BOOT_LOGO_FONT`、`ICON_FONT`、`LARGE_ICON_FONT` |
  | `CONFIG_RODAKOS_AUDIO_*` | `rodakos_audio` | `MUSIC_PLAYER`、`RECORDER` |
  | `CONFIG_RODAKOS_CAMERA_*` | `rodakos_camera` | `SETUP_QR`、`CALIBRATION`（`CALIBRATION=y` 依赖 `SETUP_QR=y`） |
  | `CONFIG_RODAKOS_BATTERY_*` | `rodakos_core` | 无（`BATTERY_ADC` 仅在开启 Board Manager ADC 支持时可见） |
  | `CONFIG_RODAKOS_CLOUD_*` | `rodakos_cloud` | `LAN_ONBOARDING`、`SERIAL_PROVISIONING` |
  | `CONFIG_RODAKOS_WAKE_*` | `rodakos_voice` | `AEC`、`AGC`、`CHIME`（任一项 `=y` 均依赖 `VOICE_LOCAL_WAKE=y`） |
  | `CONFIG_RODAKOS_VOICE_*` | `rodakos_voice` | `LOCAL_WAKE`、`DIAGNOSTICS`、`DUAL_MIC_DUCK` |
  | `CONFIG_RODAKOS_APP_*` | `rodakos_apps` | `ASSISTANT`、`CALENDAR`、`CAMERA`、`CLOCK`、`FILES`、`GYRO`、`MESSAGES`、`MUSIC`、`PHOTOS`、`RECORDER`、`SMART`、`SYSTEM_INFO`、`THEMES`、`WOL` |

  若组件已构建却漏解析任一必选叶子，配置立即中止。对于 8 款依赖特性的应用（`ASSISTANT`、`CAMERA`、`FILES`、`GYRO`、`MUSIC`、`PHOTOS`、`RECORDER`、`THEMES`），Kconfig `depends on` 在对应 Stage A 特性或 Stage B 服务叶子缺失时强制取消勾选，且 `project()` 后门禁也会拦截缺失前置条件的 `=y`；任何无归属规则的孤立 `CONFIG_RODAKOS_*` 符号同样中止配置。表中所有叶子默认值均为 `y`，未作覆盖的配方自动保持 BigSmart 默认全量行为。
- 控制编译单元的叶子在设为 `n` 时直接从源列表剔除对应文件（仅 `WAKE_AGC` 与 `WAKE_CHIME` 保留为 `voice_wake_frontend.cc` 与 `voice_wake_service.cc` 内部的 `#if` 条件分支）：
  - `IOT_DRIVER_RELAY`、`IOT_DRIVER_SSD1306`、`IOT_ACTUATOR_HUB` 与 `IOT_STATUS_LED` 分别剔除 `relay_gpio_driver.cc`、`ssd1306_oled_canvas.cc` + `ssd1306_i2c_oled.cc`、`actuator_hub.cc` 与 `headless_status_led.cc`；当 `IOT_DRIVER_AHT20` 与 `IOT_DRIVER_SHT3X` 同时为 `n` 时，`rodakos_iot_kit` 额外省略 `sensor_hub_service.cc`。`env_display_node` 关闭 `SSD1306`、`RELAY` 与 `ACTUATOR_HUB`，`esp32_oled_button_node` 关闭 `ACTUATOR_HUB`。
  - `STORAGE_OTA_SD_RECOVERY` 与 `STORAGE_WEB_FILES` 分别剔除 `ota_sd_recovery.cc` 与 `web_file_system_service.cc` + `web_access_guard.cc`（启用 `apps` 时同步剔除 `settings_web_files_page.cc`）；关闭 SD 暂存升级时 BigSmart 自动回退至 `DirectAbOtaStagingBackend`。
  - `UI_LUNAR_FONT`、`UI_BOOT_LOGO_FONT`、`UI_ICON_FONT` 与 `UI_LARGE_ICON_FONT` 分别剔除 12 px 农历子集、36 px EDIX 字标、20 px 图标字库（`rodakos_icons_20_4.c`）与 30 px 大图标字库（`rodakos_icons_30_4.c`），界面自动回退至内置 Montserrat 文本字体；`env_display_node` 将上述四项连同 `UI_CJK_FONT` 全部设为 `n`。
  - `AUDIO_MUSIC_PLAYER` 与 `AUDIO_RECORDER` 分别剔除 `audio_service.cc` + `music_player_service.cc` 与 `recording_service.cc`（`AudioFocusService` 经 `AudioFocusMediaControl*` 抽象解耦）。
  - `CAMERA_SETUP_QR` 与 `CAMERA_CALIBRATION` 分别剔除 `setup_qr_{decoder,payload,provisioning,provisioning_store,scan_service}.cc` 与 `camera_calibration.cc` + `camera_calibration_service.cc`（`SetupQrAudioFocus` 解除 `rodakos_camera` 与 `rodakos_audio` 的编译耦合）。
  - 关闭 `VOICE_LOCAL_WAKE` 后，构建系统剔除 `voice_wake_{frontend,service,settings}.cc`、约 2.10 MiB 的 `srmodels.bin` 和 `--defsym=_ctype_=__ctype_ptr__`。云端、按键和服务端播报仍可使用 `VoiceAssistantService`。
  - `WAKE_AEC` 控制 `wake_echo_filter.cc` 和 `esp-dsp` 的链接。只有同时启用 `VOICE_DIAGNOSTICS` 才编译 `wake_echo_onset.cc`。关闭 `VOICE_DIAGNOSTICS` 后，构建系统剔除 6 个诊断与观测编译单元。
  - 关闭 `VOICE_DUAL_MIC_DUCK` 后，构建系统剔除 `voice_dual_mic_sidechannel.cc`。对话中的[双麦分析](voice-aec-integration.md)不依赖本地唤醒或唤醒 AEC。
  - `CLOUD_LAN_ONBOARDING` 与 `CLOUD_SERIAL_PROVISIONING` 分别剔除 `lan_onboarding_service.cc` + `trust_setup_{protocol,transport}.cc` 与 `serial_console_transport.cc`。
  - 全部 14 项 `APP_*` 叶子独立剔除对应应用编译单元并保留 `Home` 与 `Settings`；跨组件联动在 `APP_MESSAGES=n` 时剔除 `rodakos_cloud` 的 `inbox_{model,service}.cc`，在 `APP_WOL=n` 时剔除 `rodakos_cloud` 的 `wake_on_lan_{packet,service}.cc`，在启用 `apps` 且 `APP_CALENDAR=n` 时剔除 `rodakos_ui` 的 `lunar_calendar.cc`。
- `rodakos_cloud` 仅在 Stage A 勾选 `voice` 时编译 `realtime_voice_only.cc`（含带 `local-stop` 的 `session.end` 出站构造器、入站会话/MCP/轮次/字幕/RAV1 解析器及 `RealtimeVoiceSessionGate`）与 `voice_assistant_transport.cc`，仅在勾选 `rtc` 时编译 `mqtt_stream_peer_commands.cc`；`device_cloud_json.cc`、`mqtt_shadow_effects_handler.cc` 与 `mqtt_ota_appearance_handler.cc` 内部采用零 ABI 函数体门控，在未选 `voice` 或 `appearance` 时省略对应协议分支。
- 9 项声明式产品能力各自要求所属 Stage A 特性、组件与 Stage B 叶子均解析为 `y`：`status_led`（`IOT_STATUS_LED`）、`temp_humidity_sensor`（`DRIVER_AHT20` 或 `DRIVER_SHT3X`）、`board_buttons`、`compact_display`（`ui`）、`battery`（`BATTERY_ADC` + 板级 ADC 元数据）、`relay_actuator`（`DRIVER_RELAY` + `IOT_ACTUATOR_HUB`）、`sd_storage`（`storage`）、`audio_output`（`audio`）与 `motion_sensor`（`motion`）。
- 标准运行时电池注入（V2.2/V2.3）：仅当声明式 `battery=true` 通过全部电池门禁后，根门禁才向 `main` 定义 `RODAK_STANDARD_BATTERY_PROVIDER`。V2.3 同时向 `headless-aiot` 与 `hybrid-aiot` 开放 `battery=true`，并允许传入不含任何符号链接、严格受限于目录内部的 `amend_dir`（所有 `board_amend.yaml` `apply` 片段经严格 YAML 校验落于 `amend_dir` 内，且目录 SHA-256 同时匹配 `RODAKOS_AMEND_HASH` 与 `components/gen_bmgr_codes/.rodakos_amend_hash`）。当前仅宿主机单测与合成门禁输入覆盖该正向路径，尚无实机电池 ADC 采样数据。
- 关闭的 Kconfig `bool` 选项在 `sdkconfig.h` 中体现为 `#undef` 而非 `0`，Stage B 头文件统一保持 `defined(CONFIG_X) && CONFIG_X` 写法。
- 声明式 `battery=true` 细则详见 [模块化 AIoT 与多开发板架构设计](modular-aiot-design.md)。

### 7.4 已登记但未修改的上游 SDK 边界

在当前锁定的 `esp_lvgl_port 2.8.0~1` 中，若第二块显示 DMA 缓冲区分配失败，第一块已分配的缓冲区可能残留未释放，其大小取决于显示配置。对于 Gate 3 审查的 `env_display_node`（240 像素 x 12 行 x RGB565，双内部 DMA 缓冲共 11,520 B），单块残留容量为 5,760 B。该边界属于上游托管组件既有行为，V2.1 如实登记而不打私有补丁，对应实机验证留在路线图待办项中。

### 7.5 CI Stage B 静态与符号审计（V2.2 / V2.3）

`.github/workflows/scripts/firmware_ci.py` 独立维护一份归属表、叶子间前置约束、跨组件联动单元与叶子到编译单元映射表，并同各审计目标的真实 `sdkconfig`、已编译源文件列表及链接 ELF 逐项核对；`.github/workflows/scripts/test_firmware_ci.py` 中的宿主机单测确保 CI 副本与根 `CMakeLists.txt` 及各组件门禁完全一致：

- 已构建组件缺失必选叶子、未构建组件残留叶子符号、违反叶子或特性应用前置约束、出现孤立 `CONFIG_RODAKOS_*` 符号，均直接判定审计失败。
- 所属组件已构建且设为 `y` 的叶子，其名下每个编译单元**必须**精确编译 1 次；设为 `n` 或所属组件未构建的叶子，其编译单元编译次数**必须**为 0，且最终 ELF **不得**命中任何禁用符号模式。跨组件联动单元（`wake_echo_onset.cc`、`inbox_*`、`wake_on_lan_*`、`lunar_calendar.cc` 及设置/相机子页面）在控制叶子为 `n` 时遵循同样禁令。
- 构建 `rodakos_apps` 时，实际注册的应用集合**必须**严格等于 `Home` + `Settings` 加上叶子为 `y` 且满足 Stage A/B 前置条件的应用；未勾选 `apps` 时，任何应用类、注册函数或 `SoftKeyboard` 符号均**不得**链入 ELF。
- `rodakos_cloud` 的应用、语音（`voice_assistant_transport.cc` + `realtime_voice_only.cc`）与 `rtc` 单元严格服从对应 Stage A/B 门控，共享核心云端单元在每个目标中均精确编译 1 次。
- `env_display_node` **必须**将 `SSD1306`、`RELAY`、`ACTUATOR_HUB`、`CJK_FONT`、`LUNAR_FONT`、`BOOT_LOGO_FONT`、`ICON_FONT` 与 `LARGE_ICON_FONT` 解析为 `n`；`ci_mid_ui_apps_probe` 复用这五项字库关闭配置，而 `ci_rtc_display_probe` 保持字库为 `y`；`esp32_oled_button_node` **必须**将 `ACTUATOR_HUB`、`RELAY`、`AHT20`、`SHT3X` 解析为 `n` 且将 `SSD1306` 解析为 `y`；所有审计目标均保持局域网首配与串口配网为 `y`。
- BigSmart **必须**将除 `iot_kit` 外的全部叶子及 `BATTERY_ADC` 解析为 `y`，每个门控单元各编译 1 次，精确注册 16 款默认应用，并链入唤醒模型（`srmodels.bin`）、全套字库与 `SoftKeyboard` 符号。
