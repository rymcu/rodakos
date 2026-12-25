# RodakOS 路线图

> [English](en/roadmap.md)

更新日期：2026-12-25。本页汇总当前代码基线（`05ac48c`）与尚未关闭的交付工作。[OTA 发布就绪记录](ota-release-readiness.md)与下方关联的各专题文档保存按日期归档的候选证据（固件包、哈希摘要与串口观测窗口）；本页早期历史版本归档于[文档归档目录](archive/README.md)。

本页区分三个证据等级：

- **已实现（Implemented）**：源码路径已落盘。
- **主机已验证（Host-verified）**：已记录的软件或主机测试覆盖了该路径。
- **实机已验证（Hardware-verified）**：已记录的真实设备或测试夹具窗口覆盖了该路径。

新增主机单测或本地固件编译不会自动关闭既有的实机硬件门禁。

## 发布判定

当前正式量产发布判定为 **NO_GO**，以下三项硬门禁仍阻塞正式发版：

- 生产签名信任根部署及一次经生产密钥签署的 Rodak OTA 实机升级（[#30](https://github.com/rymcu/rodakos/issues/30)）。
- 下载阶段、FAT 刷盘/重命名阶段与 Flash/NVS 写入阶段的真实物理断电测试（[#29](https://github.com/rymcu/rodakos/issues/29)）。
- 具名普通生产风味固件的 8 小时连续浸泡验收（[#28](https://github.com/rymcu/rodakos/issues/28)）。

GitHub Actions 提供回归信号，不充当交付门禁；实际交付门禁由本地主机测试、本地固件构建、签名包校验与实机串口窗口共同构成，详见[主机测试 CI](host-ci.md) 与[固件构建 CI](firmware-ci.md)。

## 当前基线

- **硬件平台与构建基础**：旗舰 ESP32-S3 BigSmart（16 MiB Flash、8 MiB PSRAM、`phone-os`、LVGL 9.3 与 `esp_lvgl_port` 2.8），以及基于 ESP-IDF 6.0.2、`components/rodakos_hal_boards` + Board Manager 的 3 款 4 MiB 无 PSRAM `rymcu/ESP32-Open` 开发板（`rymcu_esp32_devkitc`、`rymcu_esp32c3_devkitm_1`、`rymcu_esp32s3_devkitc_1`）与 3 款声明式 `products/*` 目标（`esp32s3_devkitc_psram_node`、`esp32_oled_button_node`、`env_display_node`），全仓依赖图锁定并配合编译期溯源补丁（[依赖维护](dependency-maintenance.md)、[Architecture V2 蓝图](architecture-v2-blueprint.md)、[模块化 AIoT 设计](modular-aiot-design.md)）。
- **OTA 升级与离线签名**：不可变 Recovery、独立 A/B 状态日志、SD 卡暂存 `ota_0` 更新、按任务附着于 Rodak 服务端的 RSA-2048 签名清单，以及离线生产签名工具链（[生产环境 OTA 离线签名](production-signing.md)）。端到端 Rodak OTA（098/099）与中断矩阵的全部软件复位行（100/101）已在实机通过。
- **内存与资源恢复**：以下故障注入与实机边界已通过硬件验证：
  - 主屏幕、图像解码、Camera、语音、MQTT、OTA 下载、TLS 与 NVS 的单点分配失败恢复（095、102）。
  - 真实 `STREAMON` 内存不足及同请求重试恢复（096）。
  - 任意 LVGL 任务分配失败（097；LVGL 核心内部分配点经 panic 重启恢复）。
  本地与远端 Camera 停流后最大连续内部/DMA 块均恢复至 8,192 B（085、094），Camera 关闭后的首次语音会话同样满足该门限（106）。
- **相机与语音互斥**：Camera 运行期间的 SRTP 不再占用内部 DMA 弹跳缓冲区（104）；语音会话开启 WebSocket 前会先行停止远端 Camera 推流（105）。
- **可信配网与网络发现**：支持 USB 串口写入或局域网首次配网（屏幕 6 位 SRP6a 验证码）安装固定证书信任锚点，守护 HTTPS/MQTTS/WSS；具备有界 DNS-SD 路由校验、同授权域 MQTT 客户端替换、连接代次结果隔离、令牌到期前后台续期及设备 mDNS/DHCP 主机名（[可信服务端发现](trusted-server-discovery.md)、[局域网首次配网](lan-onboarding-design.md)、[MQTT 凭据刷新](mqtt-credential-refresh.md)）。局域网首次配网已在热点、Wi-Fi 切换与 A/B/C 三类伪造响应器对抗场景下通过实机验证（2026-10-18/20）。
- **桌面外壳与内置应用**：静态应用注册表、Shell 统一接管的锁屏与控制中心、精确 ID 主屏幕分页与文件夹（仅驻留当前页及相邻页控件，见[主屏幕布局设计](home-layout-design.md)）、分类渐变与 Ionicons 线性图标（[图标视觉刷新](icon-visual-refresh.md)），以及承载配色预设、签名外观包状态与发布者信任的 Themes 应用（[主题商店设计](theme-store-design.md)）。
- **实时语音与本地唤醒**：本地 MultiNet 唤醒（含唤醒期 AEC、AGC、静音重对齐检测窗与唤醒提示音，见[唤醒词评测](voice-wake-evaluation.md)），以及拥有独立 `assistant_play` 放音任务、20 秒回复停滞看门狗与版本化声纹身份的 `rodak-realtime-voice/v1` 会话（[语音助手](voice-assistant.md)）。固件不注册设备侧 MCP 工具，音量与灯光统一走 MQTT 效果控制。
- **回复字幕与消息中心**（已实现并完成主机验证，含 2026-11-27 联调实测与 PR [#105](https://github.com/rymcu/rodakos/pull/105) 排版加固）：Shell 语音条按已写入 RAV1 音频帧序号同步展示轮次进度与 `output.caption` 字幕，`VoiceCaptionTimeline` 按自然子句标点分页 1–5 行多行字幕并移除 40 px 裁切上限（[语音助手](voice-assistant.md)、[实时语音契约](rodak-realtime-voice-contract-v1.md)）；`MessagesApp`、主屏幕顶栏入口与锁屏计数遵循 `inbox/changed` + 固定证书 HTTPS 接口（[AIoT 契约](rodak-aiot-contract-v1.md)），并为单/双行省略标签设置显式像素高度、右侧时间列动态留白与标题摘要去重（`tests/messages_ui` 已并入 `ui_shared_lvgl` 15 套件聚合构建）。
- **服务端发起播报会话**（已实现并完成主机验证）：MQTT `voice.announce` 在 `wake_notify` 任务上启动只放音实时语音会话（[实时语音契约](rodak-realtime-voice-contract-v1.md)），忙碌时保留最新一条并在准入 30 秒后丢弃，同时阻止后续重绑定越代打开（[系统架构](architecture.md)）。`tests/voice_volume_service/` 覆盖状态机与代次栅栏，尚无实机运行记录。
- **后台繁忙门禁与 MQTT 分发拆分**（已实现并完成主机验证）：外观包与收件箱同步依据无锁 Voice、Camera、Display 与 OTA 观测状态延后执行（仅门控这两个消费方）；`UnifiedMqttService` 将领域逻辑委托给固定分发表与三个处理器；`SystemWorkQueue` 仅限主机测试编译，不进入生产固件（[系统架构](architecture.md)）。
- **主循环内部工作槽**（已实现并完成主机验证）：OTA、局域网首次配网与配网二维码扫描各自经单槽将 Flash、NVS 与深栈 TLS 操作移交 `app_main` 顺序泵送（OTA -> LAN -> QR），未绑定宿主任务时显式失败，绝不在 PSRAM 栈上执行（[系统架构](architecture.md)）。
- **Wave 2 核心模块化与缺陷收敛**（已实现并完成主机验证）：`DisplayService` 隐私遮罩首帧门控与 OOM 回滚、`RecorderApp` 测试音单飞互斥、`CloudBindingCoordinator` 后台解绑与收件箱代次保护、`InputRouter` 与 `busy_gate_policy.h` 抽离、`HomeCollectionModal`/`HomeArrangeController` 拆分、`VoiceDiagnosticAudioBuffer`/`VoiceWakeEvaluator` 拆分、`DeviceCloudConfigService` 3 命名空间 NVS 事务拆分，以及 `OtaUpdateService` 在指数退避间隙回收 6 KiB `ota_report` 内部栈。
- **Wave 4–7 生命周期、治理、语音恢复与 DVP 竞态加固**（已实现并完成主机及 `COM6` 增量实机验证，[#86](https://github.com/rymcu/rodakos/pull/86)、`b7b41f3d`–`781b6d35`、Wave 7 `20261208-185552`）：cJSON `global_error` 无竞态补丁、WebRTC Camera 锁外终态发布与代次租约、PSRAM 单飞 SD 探测槽、根目录 `ruff.toml`（`ruff==0.15.12`）零豁免门禁、`VoiceAssistantService`/`UnifiedMqttService`/`RodakRealtimeVoiceTransport` 锁收敛、ES7210 `-6 dB` 模拟增益避让 `1/4` 功率换算与空识别续听、`VoiceWakeService` PSRAM 监督栈扩至 `8,192 B`（`COM6` 语音后 `supervisor_stack_min_free=6,000 B`），以及 DVP 传感器先启、VSYNC 中断门控与 IRAM 自旋锁 `stream_generation` 同步（`COM6` 冷启与语音后各 3 轮 Camera 冒烟 `0` `VS-ISR OVF`/`E:RX`，`internal_heap_median_drop=0.0 B`，详见 [OTA 发布就绪记录](ota-release-readiness.md)）。
- **Architecture V2 模块化、无屏栈预算与 Camera PSRAM 峰值收敛**（[#90](https://github.com/rymcu/rodakos/pull/90)–[#97](https://github.com/rymcu/rodakos/pull/97)）：将仓库拆分为常驻核心 `components/`（强制 `rodakos_core ⊬ rodakos_cloud`、`rodakos_cloud ⊬ UI/media`）与 Stage A 按需模块 `rodakos_modules/*`，统一 `rodak::Run(...)` 与 `rodak::RunStandardProduct(...)`（收敛 `main/headless_runtime.cc`），新增声明式 `UserApp`、零额外栈 `AppActorLoop`、4 层 `SDKCONFIG_DEFAULTS`、Board Manager `board_amend.yaml` 哈希守卫、Direct A/B OTA（`partitions_4m_ab.csv`）、`SerialConsoleTransport` 与首款 4 MiB 无 PSRAM 混合显示产品 `products/env_display_node`；将配网任务栈调至 `8,192 B`（`COM7` 实测余量 `1,944 B`）、`sdkconfig.defaults.headless` 主任务栈调至 `10,240 B`，并将 `esp_peer` SCTP 缓存从 `800 KiB` 降至 `224 KiB`、复用 `PreviewTask` 原地 180 度旋转与共享 `JpegEncodeGate` 暂存区。
- **Architecture V2.1 / V2.2 / V2.3 两级编译期裁剪收口**：分别见下方 [Architecture V2.1 裁剪收口](#architecture-v21-trimming-closure)、[Architecture V2.2 裁剪](#architecture-v22-trimming) 与 [Architecture V2.3 裁剪](#architecture-v23-trimming)。
- **BigSmart 双频段唤醒回声消除、24 dB 余量归一化、音量上限仲裁与本地停止 `session.end`**（已实现、主机验证并在 `COM6` 完成 2026-12-22 声学与串口验收，[#108](https://github.com/rymcu/rodakos/pull/108)、[#109](https://github.com/rymcu/rodakos/pull/109)，`d0a0e95`、`afa3a69`）：新增互补双频段 `WakeEchoFilter`（仅在强放音期间按需申请内部 SRAM 热块，结合 Xtensa 浮点位转换将 CPU 开销降低逾 2 倍）、跨 525 采样流水线延迟对齐的纯回声区间 MultiNet 窗口重对齐、跨 TTS 子句停顿锁存的 24 dB 对话 ADC 余量与 200–320 ms 混响衰减门限、多归属者音量上限状态机、受 `CONFIG_RODAKOS_VOICE_DIAGNOSTICS` 门控的串口诊断命令与 `esp-dsp` 链接，以及本地主动退出实时会话时发送 `session.end` 并区分远端打断与本地停止（[语音 AEC 集成](voice-aec-integration.md)、[实时语音契约](rodak-realtime-voice-contract-v1.md)）。
- **RodakOS Studio 可视化配置工作台与跨分区统一安全刷写**（已实现并完成主机与浏览器回归验证，[#104](https://github.com/rymcu/rodakos/pull/104)、[#106](https://github.com/rymcu/rodakos/pull/106)，`a3ca068`–`05ac48c`）：提供零外部依赖本地 HTTP/SSE 配置服务（`rodakos_studio.ps1`、`tools/configurator/`），内置最小化 Three.js 0.187.0 3D 引脚预览、向导模式与单行专家顶栏（900 px 以上单行自适应）、按标签页隔离的 14 天浏览器草稿自动备份与恢复、可点击跳转的 GPIO 引脚冲突定位、由模组规格唯一派生的只读 PSRAM 摘要、8/16 MiB Direct A/B 分区覆盖（`partitions_8m_ab.csv`、`partitions_16m_ab.csv`）、固件配置匹配校验，以及跨 16 MiB Recovery 与 Direct A/B 布局保留 NVS 的统一刷写脚本 `flash_rodakos.ps1`，由 `tests/configurator` 与 `tests/configurator/ui_smoke.js` 守护（[可视化配置工作台](../tools/configurator/README.md)）。

<a id="architecture-v21-trimming-closure"></a>
## Architecture V2.1 裁剪收口

V2.1 使 Stage A 特性配方与 Stage B 解析配置全部默认失败闭合（fail-closed）；详细规则、合法与拒绝配方、2 个 CI 专用链接探针及 `esp_lvgl_port` 记录边界见 [Architecture V2 蓝图](architecture-v2-blueprint.md)，声明式 `battery` 规则见[模块化 AIoT 设计](modular-aiot-design.md)。

**验证边界**：合入前候选 `da745f21` 取得主机与本地 ESP-IDF 6.0.2 静态构建证据；合入 `main`（`efa154b`）后，云端 GitHub Actions 双工作流均通过（[固件构建 49438043250](https://github.com/rymcu/rodakos/actions/runs/49438043250)、[主机检查 49438043267](https://github.com/rymcu/rodakos/actions/runs/49438043267)）。该批次未刷写实机。

候选 `da745f21`（ESP-IDF 6.0.2）静态体积如下表所示，差值对比初始基线 `394cd489`（与 D2 `4aef2cc4` 相比所有生产镜像差值均为 0 B）。剩余空间 = 槽位容量 − 镜像体积；所有 4 MiB 目标的 `ota_0` 与 `ota_1` 容量均为 1,900,544 B。“具名组件数”统计 `project_description.json` 中 `build_components` 的非空条目数（原始数组各含 1 个空字符串，故原始长度各多 1）：

| 目标 | 镜像体积 (B) | 对比 `394cd489` (B) | 槽位（容量 B） | 剩余空间 (B) | 内部 SRAM `394cd489` -> `da745f21` | `.dram0.data` / `.dram0.bss` (B) | 具名组件数 |
| --- | ---: | ---: | --- | ---: | --- | --- | ---: |
| `rymcu_bigsmart` | 7,631,504 | −1,152 | `ota_0` (13,959,168) | 6,327,664 | DIRAM 170,181 -> 170,165, IRAM 16,384 | 46,406 / 17,800 -> 17,784 | 186 |
| Recovery | 338,864 | 0 | `factory` (2,621,440) | 2,282,576 | DIRAM 45,888, IRAM 16,384（不变） | 12,601 / 2,944 | 65 |
| `rymcu_esp32_devkitc` | 1,486,048 | −11,392 | `ota_0`/`ota_1` (1,900,544) | 414,496 | IRAM 69,587（不变）, DRAM 61,271 -> 61,263 | 36,495 / 24,776 -> 24,768 | 151 |
| `rymcu_esp32c3_devkitm_1` | 1,622,336 | −12,928 | `ota_0`/`ota_1` (1,900,544) | 278,208 | DRAM 118,314 -> 118,306 | 32,236 / 24,800 -> 24,792 | 150 |
| `rymcu_esp32s3_devkitc_1` | 1,498,816 | −11,248 | `ota_0`/`ota_1` (1,900,544) | 401,728 | DIRAM 119,345, IRAM 16,384（不变） | 39,730 / 23,176 | 155 |
| `env_display_node` | 1,743,664 | −7,088 | `ota_0`/`ota_1` (1,900,544) | 156,880 | DIRAM 120,764 -> 120,748, IRAM 16,384 | 39,953 / 24,008 -> 23,992 | 159 |
| `esp32s3_devkitc_psram_node` | 1,509,920 | −11,184 | `ota_0`/`ota_1` (1,900,544) | 390,624 | DIRAM 127,465 -> 127,449, IRAM 16,384 | 40,882 / 23,416 -> 23,400 | 155 |
| `ci_mid_ui_apps_probe`（仅 CI） | 1,126,912 | — | `ota_0`/`ota_1` (1,900,544) | 773,632 | — | — | 159 |
| `ci_rtc_display_probe`（仅 CI） | 313,072 | — | `ota_0`/`ota_1` (1,900,544) | 1,587,472 | — | — | 163 |

- **BigSmart**：对比基线未增删任何组件，内置应用集与 11 步启动顺序不变，`screen-jpeg-linked.json`（`full`）与 `camera-teardown-linked.json` 均返回 `success=true`。
- **`env_display_node`**：对比基线移除了 `rodak_appearance`，不再编译 `appearance_service.cc`、`phone_shell.cc` 或 `qmi8658_motion_sensor.cc`。
- **D3 CI 裁剪审计与主机测试**：`env_display_node`（1,515）、`ci_mid_ui_apps_probe`（1,542）与 `ci_rtc_display_probe`（1,533）的全部 C/C++ 目标文件均为 `VALID`，6 组跨配方负对照与 6 组 Stage A 负对照全部拦截；WSL Debian ext4 克隆上 `tools/run_release_host_checks.sh`、`tools/check_aiot_contract.py`、`test_firmware_ci.py`（97 项）与板级生成测试全部通过。

上表保留 `da745f21` 历史静态数据；最新静态体积见下方 [Architecture V2.3 裁剪](#architecture-v23-trimming)。

<a id="architecture-v22-trimming"></a>
## Architecture V2.2 裁剪

V2.2 从三方面扩展了 V2.1 门禁（规则详见 [Architecture V2 蓝图](architecture-v2-blueprint.md)）：

- **A. `project()` 前置 Stage A 门禁**：根 `CMakeLists.txt` 拒绝缺失前置模块（`usb_msc` -> `storage`、`voice` -> `audio`、`camera` -> `audio` + `jpeg_alloc`，其中 `camera` 对 `audio` 的依赖已在后续 V2.3 解耦）、无 USB OTG 芯片启用 `usb_msc`、无 PSRAM 支持芯片启用媒体模块、非 `esp32s3` 芯片启用专属模块，以及缓存或环境变量中与当前板卡芯片不符的 `IDF_TARGET`。板级独占外设（PCA9557、GT911）收敛回板级层。
- **B. Stage B Kconfig 叶子开关**：新增默认均为 `y` 的 `rodakos_iot_kit` `RELAY`/`SSD1306` 驱动、农历与启动字标字库、局域网首次配网与串口配网通道，以及 6 个基础内置应用开关（Calendar、Clock、Messages、Smart、System Info、WoL）；同时将出站实时语音消息构造器拆入随 Stage A `voice` 编译的独立单元。
- **C. 电池注入与 CI Stage B 审计**：Standard 运行时仅在通过声明式 `battery=true` 校验后才构造单个 `BatteryMonitor`；`firmware_ci.py` 新增专属 Stage A 负对照表并审计解析后的 `sdkconfig`、编译单元与 ELF 应用类符号。

**验证边界**：V2.2（`6224873f4687fa2536514d807d7e55090874bc16`）仅采集主机与本地 ESP-IDF 6.0.2 静态构建证据，未刷写实机，亦未发布独立 V2.2 固件包：

| 目标 | 镜像体积 (B) | 剩余空间 (B) | 内部与外部 RAM (B) |
| --- | ---: | ---: | --- |
| `rymcu_bigsmart`（16 应用） | 7,631,008 | 6,328,160 | DIRAM 170,165, External RAM 35,148, IRAM 16,384 |
| `rymcu_bigsmart`，`CONFIG_RODAKOS_APP_SYSTEM_INFO=n`（15 应用） | 7,606,432 | 6,352,736 | DIRAM 170,113, External RAM 35,068, IRAM 16,384 |
| `rymcu_esp32_devkitc` | 1,486,608 | 413,936 | IRAM 69,587, DRAM 61,423 |
| `rymcu_esp32c3_devkitm_1` | 1,623,264 | 277,280 | DRAM 118,458 |
| `rymcu_esp32s3_devkitc_1` | 1,498,784 | 401,760 | DIRAM 119,489, IRAM 16,384 |
| `esp32s3_devkitc_psram_node` | 1,509,856 | 390,688 | DIRAM 127,593, IRAM 16,384 |
| `esp32_oled_button_node` | 1,369,152 | 531,392 | DRAM 62,165, IRAM 61,787 |
| `env_display_node` | 1,740,800 | 159,744 | DIRAM 120,892, IRAM 16,384 |
| `ci_mid_ui_apps_probe`（仅 CI，8 应用） | 1,121,056 | 779,488 | DIRAM 62,104, IRAM 16,384 |
| `ci_mid_ui_apps_probe`，关闭全部 6 个应用叶子（仅 Home 与 Settings） | 1,039,136 | 861,408 | DIRAM 62,052, IRAM 16,384 |
| `ci_rtc_display_probe`（仅 CI） | 312,560 | 1,587,984 | DIRAM 62,508, IRAM 16,384 |

在 `ci_mid_ui_apps_probe` 上关闭 6 个基础应用叶子（8 -> 2 应用）节省 81,920 B 镜像与 52 B DIRAM；在 BigSmart 上关闭 System Info（16 -> 15 应用）节省 24,576 B 镜像、52 B DIRAM 与 80 B 外部 RAM。上表为 `6224873f` 历史基线，当前静态体积见下节。

<a id="architecture-v23-trimming"></a>
## Architecture V2.3 裁剪

V2.3 完成了跨四个领域的两级编译期裁剪矩阵（完整规则见 [Architecture V2 蓝图](architecture-v2-blueprint.md) 与[模块化 AIoT 设计](modular-aiot-design.md)）：

- **跨芯片 UI 开放与模块解耦**：`rodakos_ui` 向 `esp32`、`esp32c3` 与 `esp32s3` 全面开放，而 `appearance` 仍限定于支持 PSRAM 的芯片（`esp32`/`esp32s3`）；`rodakos_camera` 借 `SetupQrAudioFocus` 抽象移除对 `rodakos_audio` 与 `esp_http_server` 的依赖（`camera` 现仅依赖 `jpeg_alloc`），`rodakos_storage` 借弱符号解耦 `rodakos_camera`。
- **媒体、存储、语音与全部 14 个非核心应用 Stage B 叶子**：新增默认均为 `y` 的 `rodakos_storage`（`OTA_SD_RECOVERY`、`WEB_FILES`）、`rodakos_camera`（`SETUP_QR`、`CALIBRATION`）、`rodakos_audio`（`MUSIC_PLAYER`、`RECORDER`）、`rodakos_voice`（`LOCAL_WAKE` 可省去 2,203,819 B `srmodels.bin` MultiNet 模型并保留云端/按键/播报 `VoiceAssistantService`，另含 `DIAGNOSTICS`）及剩余 8 个特性应用开关（`ASSISTANT`、`CAMERA`、`FILES`、`GYRO`、`MUSIC`、`PHOTOS`、`RECORDER`、`THEMES`），使全部 14 个非核心内置应用均可独立开关，并联动裁剪跨组件 `inbox_*`（`APP_MESSAGES`）、`wake_on_lan_*`（`APP_WOL`）与 `lunar_calendar.cc`（`APP_CALENDAR`）。
- **4 MiB Flash 进一步瘦身**：新增 `UI_ICON_FONT`（20 px）、`UI_LARGE_ICON_FONT`（30 px）、`IOT_ACTUATOR_HUB` 与 `IOT_STATUS_LED`，在 `AHT20` 与 `SHT3X` 同时为 `n` 时自动省去 `SensorHubService`，并将 `RealtimeVoiceSessionGate` 与入站实时语音解析器一并迁入 `realtime_voice_only.cc`。`env_display_node` 较 V2.2 缩减 `22,112 B`，`esp32_oled_button_node` 缩减 `13,760 B`，各 4 MiB 无屏目标缩减 `13,456`–`15,152 B`。
- **9 项声明式产品能力与电池边界扩展**：`product.json` 能力扩展至 9 项（新增默认 `false` 的 `sd_storage`、`audio_output`、`motion_sensor`），并允许 `headless-aiot` 及受限无符号链接、经 YAML 校验且哈希一致的 `amend_dir` 配方声明 `battery=true`。
- **ESP-IDF 6.0.2 实时 CI 全量审计**：`firmware_ci.py` 对真实根 `CMakeLists.txt` 执行全部 18 组 Stage A 负对照、6 组跨配方负对照，并对裁剪目标与默认 BigSmart（16 应用、`DIRAM 170,181 B`、`External RAM 35,148 B`、`IRAM 16,384 B`）执行全量 Stage B 审计。

**验证边界**：主机测试（WSL ASan/UBSan/TSan + Python/CMake 门禁）及本地 Windows ESP-IDF 6.0.2 静态构建与 `firmware_ci.py` 审计已覆盖全部目标。在 `COM6`（`rymcu_bigsmart`）上，签名包 `20261219-150117`（`7,617,072 B`）通过 `-VerifyOnly`、保留 NVS 增量刷写、全部启动健康标记（16 应用、`VoiceWakeService` 启动期 `internal_free=58,491 B` / `internal_largest=28,672 B`）、保留 Wi-Fi + `UnifiedMqtt connected=1`、3 轮 Camera 冒烟（`software-smoke-observed`，`0` 错误，开相机 `internal_largest=8,704 B`，空闲 `12,288 B`，中位堆降 `0 B`）及 3 次冷启动 `Main health` 方差（`internal_free` `46,443..46,855 B`，跨度 `412 B`；`internal_largest >= 8,192 B`；`stack_min_free=5,316 B`）。在 `COM8` 裸板（`RYMCU ESP32-S3-DevKitC-1`，`ESP32-S3-WROOM-1-N8R2`，未外接物理 ST7789 玻璃、温湿度传感器或继电器）上，`rymcu_esp32s3_devkitc_1`（`1,485,184 B`）通过 3 次冷启 Direct A/B `ota_0` 确认、Wi-Fi + `UnifiedMqtt connected=1` 与 `Main health`（`internal_free=157,664..157,704 B`，跨度 `40 B`）；V2.3 裁剪版 `env_display_node`（`1,718,688 B`）完成 SPI ST7789 + LVGL `CompactDisplaySession`（`240x240`，`DMA=11,520 B`）初始化、无传感器优雅降级至 `sensor_status=offline` 并连上 `UnifiedMqtt connected=1`；2 MiB Quad-PSRAM 节点 `esp32s3_n8r2_psram_node`（`1,491,088 B`，`CONFIG_SPIRAM_MODE_QUAD=y`）完成 2 MiB 80 MHz PSRAM 池校验并连上 `UnifiedMqtt connected=1`（`psram_free=2,050,168 B`，详见 [OTA 发布就绪记录](ota-release-readiness.md)）。接屏肉眼核验、真实外设接线与 `ESP32`/`ESP32-C3` 开发板上板仍保持开放：

| 目标 | 镜像体积 (B) | 对比 V2.2 (B) | 槽位容量 (B) | 剩余空间 (B) | 具名组件数 |
| --- | ---: | ---: | ---: | ---: | ---: |
| `rymcu_bigsmart`（16 应用） | 7,616,112 | −14,896 | 13,959,168 | 6,343,056 | 186 |
| `rymcu_esp32_devkitc` | 1,472,832 | −13,776 | 1,900,544 | 427,712 | 151 |
| `rymcu_esp32c3_devkitm_1` | 1,608,112 | −15,152 | 1,900,544 | 292,432 | 150 |
| `rymcu_esp32s3_devkitc_1` | 1,485,184 | −13,600 | 1,900,544 | 415,360 | 151 |
| `esp32s3_devkitc_psram_node` | 1,496,400 | −13,456 | 1,900,544 | 404,144 | 151 |
| `esp32_oled_button_node` | 1,355,392 | −13,760 | 1,900,544 | 545,152 | 151 |
| `env_display_node` | 1,718,688 | −22,112 | 1,900,544 | 181,856 | 155 |
| `ci_mid_ui_apps_probe`（仅 CI，8 应用） | 1,106,544 | −14,512 | 1,900,544 | 794,000 | 155 |
| `ci_rtc_display_probe`（仅 CI） | 312,560 | 0 | 1,900,544 | 1,587,984 | 159 |

## 待完成工作

| 领域 | 待完成事项 | 归属文档与跟踪单 |
| --- | --- | --- |
| 生产正式发版 | 生成并部署生产离线密钥，完成有线 Recovery 迁移与回读校验，执行一次离线签署的 Rodak OTA。 | [生产环境 OTA 离线签名](production-signing.md), [#30](https://github.com/rymcu/rodakos/issues/30) |
| 真实物理断电 | 搭建受控断电夹具，在下载、FAT 刷盘/重命名、Flash 写入与 NVS 写入阶段执行物理断电验收。 | [OTA 发布就绪记录](ota-release-readiness.md#interruption-matrix), [#29](https://github.com/rymcu/rodakos/issues/29) |
| 8 小时浸泡验收 | 在普通生产风味固件上完成 8 小时浸泡（关相机 8 KiB 门限，并在开相机并发 TLS/MQTT/投屏下标定开相机门限）。 | [OTA 发布就绪记录](ota-release-readiness.md#resource-failures-and-soak), [#28](https://github.com/rymcu/rodakos/issues/28) |
| Architecture V2/V2.3 BigSmart 回归 | V2.3 包 `20261219-150117` 已在 `COM6` 通过启动、3 冷启堆方差与 Camera 冒烟，且 PR #108/#109 已记录 2026-12-22 `COM6` 双频段唤醒 AEC 验收；后续合并基线上的全功能联合语音与媒体回归仍持续跟踪。 | [Architecture V2 蓝图](architecture-v2-blueprint.md), [OTA 发布就绪记录](ota-release-readiness.md) |
| 多目标 AIoT 与混合显示产品 | `COM8` 裸板已验证 `rymcu_esp32s3_devkitc_1`、`env_display_node` LVGL DMA 与 2 MiB Quad-PSRAM 节点启动；仍待完成 `rymcu_esp32_devkitc`、`rymcu_esp32c3_devkitm_1` 与 `esp32_oled_button_node` 上板、负载下 MQTT 命令/影子压测、Direct A/B 云端 OTA 与回滚、5 秒长按恢复出厂、真实接线 `AHT20`/`SHT3x`/继电器与物理 ST7789 肉眼检查及 `products/env_display_node` 24 小时浸泡。 | [模块化 AIoT 设计](modular-aiot-design.md), [Architecture V2 蓝图](architecture-v2-blueprint.md) |
| Architecture V2.1–V2.3 裁剪风味实机验收 | 验证 `esp_lvgl_port` `2.8.0~1` 部分 DMA 分配边界、关闭农历字库/启动字标/System Info 的真实屏幕显示、关闭单一配网通道的行为、BigSmart `VOICE_LOCAL_WAKE=n` 纯云端/按键/播报风味、真实 ADC 电池电压与充电读数，以及 `sd_storage`、`audio_output`、`motion_sensor` 标准产品能力的实机运行。 | [V2.1 裁剪收口](#architecture-v21-trimming-closure), [V2.2 裁剪](#architecture-v22-trimming), [V2.3 裁剪](#architecture-v23-trimming) |
| Smart「我的家」全屋控制 | 在固定证书 HTTPS、共享 `CloudSyncWorker` 与 PSRAM Slab 存储上落地家庭级设备展示与 6 类控制原语，满足 BigSmart 8 KiB DMA 门限。 | [Smart Home 设计](smart-home-design.md), [#84](https://github.com/rymcu/rodakos/issues/84) |
| 资源异常与存储边界 | DMA/IRQ/关缓存故障、物理拔出 SD 卡与慢卡测试（本地 Camera 应用期间按设计由音频焦点阻断语音）。 | [相机卸载诊断](camera-teardown-diagnostics.md), [#28](https://github.com/rymcu/rodakos/issues/28) |
| 相机画质与供电 | 使用测试卡核验实机色彩、曝光、光学表现与相机供电轨稳定性。 | [相机卸载诊断](camera-teardown-diagnostics.md) |
| 可信服务端恢复 | 新地址与单接口漫游、陈旧 DNS 缓存、AP 隔离、未知 SSID 及信任记录损坏/缺失恢复。 | [可信服务端发现](trusted-server-discovery.md), [#33](https://github.com/rymcu/rodakos/issues/33) |
| 桌面与外壳交互 | 实机滑动、图标编排、页码恢复、可读性，以及 25 应用测试风味下的三页翻页实测。 | [主屏幕布局设计](home-layout-design.md), [#27](https://github.com/rymcu/rodakos/issues/27) |
| 语音与远场声学 | 音乐/录音共存、重复唤醒抑制、TTS 尾音、不同距离与音量下真人说话人声学打断、误唤醒/拒识率及长时统计。 | [语音助手](voice-assistant.md), [语音 AEC 集成](voice-aec-integration.md), [唤醒词评测](voice-wake-evaluation.md), [#23](https://github.com/rymcu/rodakos/issues/23), [#63](https://github.com/rymcu/rodakos/issues/63) |
| 字幕与消息中心实机核验 | 长短回复字幕与扬声器偏差、打断清屏、投屏首帧无字幕泄漏、GT911 触控未读点与下拉条、收件箱同步期间内部 SRAM/DMA 余量，以及离线或待核对状态恢复。 | [实时语音契约](rodak-realtime-voice-contract-v1.md), [AIoT 契约](rodak-aiot-contract-v1.md) |
| 播报会话实机核验 | 只放音启动、无追问、无自动重连、唤醒词打断停止、`busy` 回执、30 秒超时丢弃、准入期重绑定与音乐播放期紧急播报实测。 | [实时语音契约](rodak-realtime-voice-contract-v1.md), [AIoT 契约](rodak-aiot-contract-v1.md) |
| 后台门禁、MQTT 拆分与工作槽 | 语音/推流/OTA 期间外观包与收件箱延后、MQTT 四类处理器拆分、经 `app_main` 内部工作槽保存局域网配网与二维码配网的实机测试（任何服务迁入 `SystemWorkQueue` 均须单独审批并提交栈与内部 SRAM 实测证据）。 | [系统架构](architecture.md), [#28](https://github.com/rymcu/rodakos/issues/28) |
| 局域网首次配网异常流 | 错误验证码、过期请求与用户主动取消的实机验证。 | [局域网首次配网](lan-onboarding-design.md) |
| 云端诊断页面 | 真实凭据过期与吊销、DNS/HTTP 取消时延、实机排版与触控测试。 | [语音助手](voice-assistant.md), [#24](https://github.com/rymcu/rodakos/issues/24) |
| 声纹与语音身份 | NVS 断电重启、时钟同步、内存压力下模型恢复、多人说话人与双设备隔离实测。 | [声纹与唤醒词身份](voice-identity-wake-word.md) |
| 音频与灯光驱动 | 编解码器启停故障恢复、扬声器实际放音、RGB 驱动错误与实机灯效输出。 | [MQTT 音量效果](mqtt-volume-effects.md), [MQTT 灯光效果](mqtt-light-effects.md) |
| 媒体与远程输入 | 实机 SD 卡与触控、高负载远程输入时序与 GT911 触控验证。 | [媒体浏览](media-browsing.md), [媒体保存](media-save.md), [MQTT 命令语义](mqtt-command-semantics.md) |
| 板级遥测上报 | 实机电池电压与充电状态读数、I2C/SD/内存压力诊断上报。 | [AIoT 契约](rodak-aiot-contract-v1.md) |

早期已记录的 `COM3` 语音、配网、WebRTC 与外观包实机门禁在其既定边界内继续有效；常规回归重跑不构成生产密钥、物理断电、声学或资源耗尽的新证据。

## 延后设计决策

- 在实机分页与触控联合测试完备前，继续延后自由拖拽编排。
- 当主机测试能够干净隔离 `PhoneSystem` 的硬件依赖后，再将主机 LVGL 覆盖扩展至 `PhoneSystem` 策略层。
- 持续细化由后台服务驱动的状态展示、`Settings` 与 `SystemInfo` 中的应用能力可见性及统一的返回/回桌面过渡，并敲定拍照默认落盘路径（`/photos` 或 `/DCIM`）。
- 原生应用能力字段当前仅作描述性元数据；未来若引入非受信 MiniApp 运行时，必须建立独立的能力代理、按应用隔离存储、资源配额、鉴权传输与签名分阶段安装机制（见 [OpenOS 对比](openos-comparison.md)）。
- 在固件引入 PIN 码、加密存储、Secure Boot 与 Flash Encryption 策略前，滑动解锁仅作为防误触与隐私遮罩。
- 仅当上游 Board Manager 为 IMU 提供原生设备类型后，再评估将 IMU 纳入 Board Manager 元数据。
- 在不增加第二套内部 SRAM 同步任务栈的前提下，将 Smart 应用从板载灯光控制扩展至经固定证书 HTTPS 同步的家庭级「我的家」设备展示与能力控制（见 [Smart Home 设计](smart-home-design.md) 与 [#84](https://github.com/rymcu/rodakos/issues/84)）。

## 维护规则

- 固件构建、签名打包与烧录统一遵循[固件构建与烧录指南](firmware-download.md)，保持 16 MiB Recovery 分区布局、4/8/16 MiB Direct A/B 分区边界以及 Board Manager 生成代码的归属边界。
- 每个新候选的源码提交、固件包、哈希摘要与实机观测窗口应作为带日期小节记录在 [OTA 发布就绪记录](ota-release-readiness.md)或对应专题文档中，随后再同步更新本页的当前基线与待完成工作表。
- 请勿在本页或根目录 `README.md` 中堆叠按日期排列的流水日志。
- 设备投入日常使用前，必须关闭测试专用应用人口与故障注入编译开关。
- 运行时动态加载二进制插件、从 SD 卡直接执行应用镜像，以及手写平行的板级硬件抽象层（禁止新增 `main/board/`）均不在当前工程范围内。
