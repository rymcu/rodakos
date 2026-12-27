# RodakOS 固件构建 CI

> [English](en/firmware-ci.md)

[固件工作流](../.github/workflows/firmware-build.yml)在 Pull Request、推送到 `main` 以及手动触发时独立运行。它先执行离线单元测试，再用 ESP-IDF 6.0.2 构建并审计 10 个目标（4 款开发板、3 款声明式产品、独立 `recovery/` 工程与 2 个 CI 专用链接探针），最后生成带开发签名标记的 BigSmart 基线包与增量刷新包。

GitHub Actions 提供回归信号，不充当交付门禁：固件交付以[本地构建与烧录指南](firmware-download.md)核验源码、依赖图、最终 ELF、签名包与产物摘要，并结合实机采集窗口验收；Actions 暂不可用不会阻塞交付。Architecture V2.1 合入 `main`（`efa154b` / PR #98）后，云端[固件 Actions 49438043250](https://github.com/rymcu/rodakos/actions/runs/49438043250) 与[主机检查 49438043267](https://github.com/rymcu/rodakos/actions/runs/49438043267) 均已通过；随后 Architecture V2.2（`7ea3030`）、V2.3（`a3ca068`）及语音诊断与会话收尾更新（`d0a0e95`、`afa3a69`）将 `firmware_ci.py` 扩展至 18 项 Stage A 负对照及全量 Stage B 解析 `sdkconfig`/编译单元/ELF 审计。

历史状态（2026-10-14）：板级组件迁入 `components/rodakos_hal_boards` 后，`firmware-build` 曾因旧板级路径失败，已由 `b57375c` 修复并在 `main` 上通过 [Actions 38524039928](https://github.com/rymcu/rodakos/actions/runs/38524039928)。下文带日期与 SHA 的早期记录保留为历史基线。已取得的 `main`/PR 精确 Actions 与下载工件核验汇总于 [#26](https://github.com/rymcu/rodakos/issues/26)；历史开发信任根实机包见 [025 发布记录](ota-release-readiness.md#2026-10-07-mqtt-credential-client-replacement-025)。CI 临时信任根签名包不等同于设备已刷固件包；仓库不强制要求配置分支 required checks，生产发布门禁仍独立核算。

## 固定输入与环境

工作流运行在 `ubuntu-24.04` runner 与官方 `espressif/idf:v6.0.2` 容器中。启动后立即核验实际 ESP-IDF 提交为 `7101770dc6db2667b3c477cc31365dd1acd6db4e`、版本号为 `6.0.2`，并按 `$IDF_PATH/tools/tools.json` 核验推荐 Xtensa GCC 的安装目录与版本输出。容器标签本身不是镜像摘要锁；一旦 ESP-IDF 或编译器版本不匹配即刻失败，绝不静默接受镜像漂移。工具身份与候选源码 SHA 均写入构建证据。

`idf-component-manager` 固定为 `3.0.3`，Board Manager 所需的 `PyYAML` 固定为 `6.0.2`。全部 27 个 Registry `service` 依赖按锁定版本下载并逐一核验实际目录哈希，仅接受 `https://components.espressif.com` 及其带单个尾斜杠的根地址；其他协议、端口、用户信息、路径、查询参数、片段或镜像地址一律拒绝，且不改写锁文件。构建后的依赖图必须与原 `dependencies.lock` 一致：仅允许跨平台生成的顶层 `manifest_hash` 重新计算，依赖项、来源、版本、`component_hash`、`direct_dependencies` 与 `target` 均不得漂移，最终锁文件随构建工件保存。缓存仅包含组件下载源与 `ccache`，不缓存生成代码、`sdkconfig`、CMake 构建树、固件镜像或签名密钥。

为防止冷启动生成清单触发重新求解时升级传递依赖，CI 从原锁文件的全部 27 个 `service` 条目生成精确版本约束，借 `IDF_COMPONENT_CONSTRAINT_FILES` 传入每次 `idf.py` 调用。该约束不会增删或放宽依赖；`reconfigure` 后与完整构建后均执行完整依赖图比对，仅允许 `manifest_hash` 变化。无论比对是否成功都先保存原锁与新锁；一旦失败即输出逐项 `dependency-diff.txt`，绝不将版本、路径或来源变化当作平台差异忽略。

## Linux 构建流程与目标清单

工作流（`timeout-minutes: 120`）在编译固件前先运行离线单元测试：

```bash
python -m unittest discover -s .github/workflows/scripts -p 'test_firmware_ci.py'
```

[test_firmware_ci.py](../.github/workflows/scripts/test_firmware_ci.py) 离线覆盖 Registry URL 校验、27 个锁定服务约束与依赖图漂移拒绝、板级独占外设组件隔离、Camera 卸载诊断编译与链接报告校验、无屏板型组件排除、`TRIM_TARGETS` 两级（Stage A + Stage B）裁剪审计、16 个内置应用类符号零残留检查、Ninja `VALID` 目标文件与头文件依赖校验、4 MiB A/B 分区槽边界、跨配方与 Stage A 负对照、工作区卫生检查及失败证据采集。

随后运行 [firmware_ci.py](../.github/workflows/scripts/firmware_ci.py) `build`，复用仓库本地脚本与门禁合同：

| 本地入口或门禁 | CI 对应执行方式 |
| --- | --- |
| `assert_idf6_environment.ps1` | 同样核验 ESP-IDF 6.0.2 与推荐 Xtensa GCC，适配官方 Linux 容器的 `$IDF_TOOLS_PATH/tools/...`，不伪造 Windows EIM 路径 |
| `generate_board_config.ps1` | 复用 `idf.py bmgr -b <board> -c <board 目录>`（支持 `-a <amend 目录>`），冷启动生成两遍、写入 `components/gen_bmgr_codes/.rodakos_amend_hash` 后再配置构建 |
| `fix_gen_paths.ps1` | 按相同规则归一化生成文件中的本地板级路径，拒绝绝对工作区路径及已移除的旧 `brookesia_hal_boards` 引用 |
| 根 `CMakeLists.txt` 受控补丁与链接审计 | 原样执行来源、版本与源码哈希门禁，以及 `screen-jpeg-linked.json`、`camera-teardown-linked.json` 与 Stage A/Stage B 裁剪门禁，不改动 `managed_components/` |
| `build_ota_bundle.ps1` | 为 BigSmart 执行相同分区、Flash 参数、回滚开关、日志 schema v1、构建风味、槽位容量与 16 MiB 合并镜像区段一致性校验 |
| `tools/ota_security.py` | 直接调用原工具生成编译期信任锚点、签名、验签并执行 `verify-package`，不在 CI 另写密码学逻辑 |

### 10 个构建目标

| 目标 | 类别 | 芯片与分区布局 | 构建目录 | 审计重点 |
| --- | --- | --- | --- | --- |
| `rymcu_bigsmart` | 旗舰板型（`board.json`） | `esp32s3`，16 MiB `partitions_16m.csv` | `build/` | 完整依赖图与板级外设（`esp_io_expander_pca9557`、GT911）、普通风味、16 个默认应用与 `bigsmart-stage-b.json`、板级/语音模型符号、6 个受检补丁、`screen-jpeg-linked.json`（`scope_context=full`）、`camera-teardown-linked.json` |
| `recovery/` | 独立 Factory 工程 | `esp32s3`，2.5 MiB `factory` | `<worktree>/recovery/build/` | 与主应用共用本次临时 RSA-2048 公钥、卸载 `IDF_EXTRA_ACTIONS_PATH`、不可变资产打包为 `development-baseline` 与 `development-refresh` |
| `rymcu_esp32_devkitc` | 4 MiB 无屏板型 | `esp32`，`partitions_4m_ab.csv` | `build/rymcu_esp32_devkitc/` | 隔离 `sdkconfig` 与 `RODAKOS_DEPENDENCIES_LOCK`、`ota_0` 容量、保留 `rodakos_core`/`rodakos_cloud`/`rodakos_iot_kit`/`main`、排除 `lvgl`/`esp-sr`/`esp_peer`/`esp_video`/`tinyusb` 及 BigSmart 板级外设 |
| `rymcu_esp32c3_devkitm_1` | 4 MiB 无屏板型 | `esp32c3`，`partitions_4m_ab.csv` | `build/rymcu_esp32c3_devkitm_1/` | 同上 |
| `rymcu_esp32s3_devkitc_1` | 4 MiB 无屏板型 | `esp32s3`，`partitions_4m_ab.csv` | `build/rymcu_esp32s3_devkitc_1/` | 同上 |
| `esp32s3_devkitc_psram_node` | 声明式无屏产品 | `esp32s3`，`partitions_4m_ab.csv` | `build/esp32s3_devkitc_psram_node/` | 无屏组件与板级外设排除、`CONFIG_SPIRAM=y`、`CONFIG_SPIRAM_MODE_OCT=y` |
| `esp32_oled_button_node` | OLED 按键声明式产品 | `esp32`，`partitions_4m_ab.csv` | `build/esp32_oled_button_node/` | 含 `products/esp32_oled_button_node/amend`，按无屏规则排除 LVGL，核验 `CONFIG_SPIRAM`、`CONFIG_RODAKOS_IOT_DRIVER_RELAY` 与 `CONFIG_RODAKOS_IOT_ACTUATOR_HUB` 关闭，并核对生成的 OLED 与外接按键绑定 |
| `env_display_node` | 声明式混合显示产品 | `esp32s3`，`partitions_4m_ab.csv` | `build/env_display_node/` | 含 `products/env_display_node/amend`、`iot_kit` + `ui`，核验 `CONFIG_SPIRAM`、5 项可选字库、`RELAY`、`SSD1306` 与 `ACTUATOR_HUB` 关闭，执行 `TRIM_TARGETS` 全量两级审计 |
| `ci_mid_ui_apps_probe` | CI 专用链接探针（非产品 SKU） | `esp32s3`，`partitions_4m_ab.csv` | `build/ci_mid_ui_apps_probe/` | `tests/product_compose/fixtures/mid_ui_apps_probe/product.json`（`ui` + `apps`），核验恰好注册 8 个基础应用且其余 8 个裁剪应用类零符号残留，不含媒体/存储/外观/运动/RTC/JPEG 模块 |
| `ci_rtc_display_probe` | CI 专用链接探针（非产品 SKU） | `esp32s3`，`partitions_4m_ab.csv` | `build/ci_rtc_display_probe/` | `tests/product_compose/fixtures/rtc_display_probe/product.json`（`jpeg_alloc` + `rtc` + `ui`），无 Camera 链接真实 `DisplayService` 与 `WebRtcDisplayService`，核验 `screen-jpeg-linked.json`（`scope_context=display-encoder`） |

所有隔离构建均传入独立 `SDKCONFIG` 与 `RODAKOS_DEPENDENCIES_LOCK`，并逐次断言受 Git 跟踪的根目录 `dependencies.lock` 字节不变。

### BigSmart、Recovery 与底层链接审计

CI 要求启动时工作树中不存在 `build/`、`recovery/build/` 与 `components/gen_bmgr_codes/`。仓库中原有的 `sdkconfig` 与 `recovery/sdkconfig` 先移存为证据，再由 Board Manager 与项目默认配置层重新生成。`inspect_builds` 为 BigSmart 执行以下核验：

- `build/compile_commands.json` 必须包含生成的 `components/gen_bmgr_codes/gen_board_device_config.c`、`components/gen_bmgr_codes/gen_board_periph_config.c` 与仓库本地 `components/rodakos_hal_boards/boards/rymcu/rymcu_bigsmart/setup_device.c`，且 `build/rodakos.elf` 必须定义 `g_esp_board_devices` 与 `g_esp_board_peripherals`。
- 必须实际编译 `build/rodak_patches/` 下的 6 份受检补丁生成文件（`build/rodak_patches/esp_codec_dev/esp_codec_dev.c`、`build/rodak_patches/esp_codec_dev/platform/audio_codec_data_i2s.c`、`build/rodak_patches/esp_mqtt/mqtt_client.c`、`build/rodak_patches/esp_websocket_client/esp_websocket_client.c`、`build/rodak_patches/camera_teardown/esp_video_device_common.c`、`build/rodak_patches/camera_teardown/esp_cam_ctlr_dvp_cam.c`），且不得编译 `managed_components/` 中对应的原始文件。
- 语音模型在 ELF 中的符号跨度（`_binary_rodakos_voice_models_start` 至 `_binary_rodakos_voice_models_end`）必须等于 `build/srmodels/srmodels.bin` 的实际字节数，同时 `verify_bigsmart_stage_b` 审计全部默认 Stage B 叶子开关、跨组件编译单元及 16 个默认应用并输出 `bigsmart-stage-b.json`。
- **`build/screen-jpeg-linked.json` 审计**：BigSmart 始终在 `scope_context=full` 下核验全部 3 个调用入口（`DisplayService::EncodeJpeg`、`CameraService::CaptureJpeg`、`ImageLibrary::LoadMemoryImage`）。CI 探针 `ci_rtc_display_probe` 仅针对其自身 ELF 使用 `scope_context=display-encoder`（仅 `DisplayService::EncodeJpeg`），绝不放宽 BigSmart 或任何产品构建的 `full` 门禁。
- **`build/camera-teardown-linked.json` 审计**（`inspect_camera_teardown`）：核验 `CONFIG_STDATOMIC_S32C1I_SPIRAM_WORKAROUND=y` 保持开启，仅 `rodakos_modules/rodakos_camera/phone_os/camera-teardown-diagnostics.cc` 以最终编译参数 `-mno-disable-hardware-atomics` 覆盖，其余 Camera 翻译单元保留 `-mdisable-hardware-atomics`（展开构建目录内的响应文件核对）；核验报告绑定当前 ELF 与 `sdkconfig` 的 SHA-256，DRAM 表大小为 536 B 且位于 `0x3FC88000..0x3FD00000`，IRAM 记录器位于 `0x40370000..0x403E0000`，`native_cas_count == 1`，且无外部调用与后向分支。

主应用与 Recovery 共用同一次临时生成的 RSA-2048 开发公钥构建。CI 核验普通风味 CMake 测试开关全部关闭、二进制不含桌面测试人口与故障注入标记、两份分区表摘要一致、回滚支持开启、主镜像装入 13.3125 MiB `ota_0`、Recovery 装入 2.5 MiB `factory`，并用 `parttool.py`、`check_sizes.py` 与 `esptool` 合成 16 MiB 合并镜像后逐段比对 Bootloader、分区表、`otadata`、Recovery 与主镜像。

脚本先构建 `development-baseline`，再将其中的不可变资产原样复用于 `development-refresh`。两个包均通过 `tools/ota_security.py verify-package`，并核对 `flash_and_test.ps1` 所需的风味、schema、分区与资产哈希字段。CI 不调用会访问和复位真实串口设备的 `flash_and_test.ps1 -VerifyOnly`。包内 `buildFlavor: production` 表示普通功能风味，而 `developmentPackage: true` 与 `CI-DEVELOPMENT-ONLY.txt` 标明其采用临时开发信任根，不得用作生产发布或既有设备 Recovery 基线。

### `TRIM_TARGETS` 两级裁剪审计、负对照与工作区卫生

`audit_trimmed_target` 为 `env_display_node`、`ci_mid_ui_apps_probe` 与 `ci_rtc_display_probe` 执行同构静态审计，输出 `<target>-trim-audit.json` 与 `<target>-symbols.txt`：

1. **配方、组件图与 Stage B 归属一致性**：核对清单身份、`CMakeCache.txt`、`components/gen_bmgr_codes/gen_board_info.c` 板名与 `.rodakos_amend_hash`、末尾默认配置层、隔离锁文件与根锁文件的服务版本及哈希一致性、精确组件集合（放行 `fatfs`、`esp_driver_jpeg` 等 SDK 传递组件，拒绝任何已禁用 Stage A 模块与 BigSmart 板级外设），以及 Stage B `STAGE_B_OWNERS` 开关归属、孤儿符号零残留与 `BOARD_ADC`/`BATTERY_ADC` 配对规则。
2. **Ninja `VALID` 对象与受门控翻译单元审计**：运行 `ninja -C <build_dir> -t deps`，要求 `compile_commands.json` 中每个 C/C++ 目标文件均为当前构建目录内真实存在的未硬链接普通文件，具备唯一且状态为 `VALID` 的非空依赖记录且首项匹配自身源文件。核验 `GATED_TRANSLATION_UNITS`、`STAGE_B_LEAF_UNITS`、`CROSS_COMPONENT_STAGE_B_UNITS` 与 `CLOUD_FEATURE_UNITS`（含 `CONFIG_RODAKOS_VOICE_DIAGNOSTICS` 与 `realtime_voice_only.cc`）在启用时仅从规范路径编译一次、禁用时编译零次，且所有头文件依赖中不出现禁用模块的源码或私有头。
3. **ELF 符号、应用类集合与 4 MiB 双槽边界**：用 `nm -C --defined-only` 检查必需符号存在、禁用特性符号与 `esp_psram_get_size` 缺失，按类成员、虚表、`typeinfo`、thunk 与重整名严格拦截未注册内置应用类（核对 `ci_mid_ui_apps_probe` 恰好仅注册 `Calendar`、`Clock`、`Home`、`Messages`、`Settings`、`Smart`、`SystemInfo`、`Wol` 共 8 个应用）。核验二进制分区表恰好仅含 `ota_0@0x20000/0x1d0000` 与 `ota_1@0x1f0000/0x1d0000`，且镜像不超出任一槽位。
4. **JPEG 链接回执**：仅当配方包含 `jpeg_alloc`（即 `ci_rtc_display_probe`）时要求存在并校验 `screen-jpeg-linked.json`（`scope_context=display-encoder`）；不含 `jpeg_alloc` 的目标不得生成该回执。
5. **跨配方负对照（`cross_negative_controls`）**：将 3 个裁剪目标的真实产物分别代入其余 2 个目标的审计规则（共 6 组交叉组合），要求每组均在组件图、编译源码、头文件依赖或 ELF 符号等内容层面失败，不能仅靠身份字段报错。
6. **Stage A 负对照（`stage_a_negative_controls`）**：对 **18 组**非法配方执行真实根工程 `idf.py reconfigure`（含 `tests/product_compose/fixtures/invalid_recipes.json` 中的 6 组前置 D2 配方，以及 `STAGE_A_CI_NEGATIVE_CASES` 中覆盖模块前置依赖、芯片 USB OTG/PSRAM/`esp32s3` 限制、环境变量 `IDF_TARGET` 冲突与报错优先级的 12 组配方），要求全部由根 `CMakeLists.txt` 以预期诊断精确拒绝。
7. **工作区卫生（`worktree_hygiene`）**：检查 `git status --porcelain=v1 -z`，除允许重生成的 `sdkconfig`、`recovery/sdkconfig`、`dependencies.lock`（仅限 `manifest_hash` 变化）与 `firmware-ci-results/` 外，拒绝任何意外改动或未跟踪文件。

## 密钥与输出

每次运行在 `$RUNNER_TEMP` 临时目录内以 `0600` 权限生成临时 RSA-2048 私钥，离开签名作用域后立即销毁。上传工件路径仅包含公开诊断日志、ELF/map、生成板级文件与两个开发签名包，不包含 `$RUNNER_TEMP`；`verify-package` 额外扫描并拒绝任何含私钥 PEM 标记的文件。公钥 `ota-public.pem` 随包保留供独立验签。CI 不接受生产私钥，不连接串口，也不自动发版或刷机。

构建工件保留 14 天，包含 `identity.json`、`result.json`、`bigsmart-stage-b.json`、`negative-controls.json`、`worktree-hygiene.json`、各目标 `*-trim-audit.json` 与 `*-symbols.txt`、构建日志、原锁与新锁、版本约束、各目标 `sdkconfig` 快照、CMake/project/flash 元数据、`build/rodakos.{elf,map}`、`recovery/build/rodakos_recovery.{elf,map}`、`build/screen-jpeg-preflight.json`、`build/screen-jpeg-linked.json`、`build/camera-teardown-linked.json`、`generated-board/`、`camera-generated/` 以及两个开发签名包。任一阶段失败时写入 `failure.json` 与 `failure-evidence.json`，排查时先查看 `build.log` 与 `failure.json`。

单独校验本地已有的开发签名包可运行：

```bash
python .github/workflows/scripts/firmware_ci.py verify-package /path/to/development-package
```

`build` 子命令仅允许在临时 GitHub Actions 检出环境中运行，防止覆盖本机开发构建目录；本地构建与打包请继续使用 `build_rodakos.ps1` 与 `build_ota_bundle.ps1`。生产密钥、有线迁移、真实断电、资源耗尽与长时浸泡门禁仍以 [OTA 发布就绪记录](ota-release-readiness.md)为准。

## Espressif QEMU 无外设启动与栈水位冒烟边界

默认构建保持 `RODAKOS_QEMU_SMOKE=OFF`，不编译冒烟负载。固件 CI 和 `flash_rodakos.ps1` 会拒绝包含 `RODAKOS_QEMU_SMOKE_METRICS` 的常规镜像。要运行仿真，请按[主机 CI 的 QEMU 步骤](host-ci.md#espressif-qemu-固件启动与栈水位冒烟)安装工具。建议在独立工作树中先构建 ESP32-S3，再按需构建 ESP32-C3。切换板型时须重新生成板级配置。QEMU 固件跳过 Wi-Fi 射频、RMT 灯带和 BOOT 按键初始化。**不得将 QEMU 镜像刷入实机。**

两款无屏板都用 `RODAKOS_QEMU_SMOKE=ON` 构建后，可以在同一 PowerShell 会话中复跑两项测试。仅测试 S3 时，省略 `--optional-build-dir` 及其参数。该选项只允许在缺少对应模拟器时跳过测试，仍需先构建 C3 镜像。

```powershell
python tools/run_qemu_smoke.py `
    --build-dir build/qemu/rymcu_esp32s3_devkitc_1 `
    --optional-build-dir build/qemu/rymcu_esp32c3_devkitm_1
```

[运行器](../tools/run_qemu_smoke.py)在各自的构建目录中拼装 4 MiB Flash 镜像。每款板都须完成 NVS 初始化和传感器探测。传感器应报告 `offline`。测试在 `app_main` 上用独立的 `AppActorLoop` 和 `MqttCommandLedger` 执行 100 轮，不覆盖 MQTT 端到端命令处理。

验收要求 `heap_integrity=1`，且 `stack_min_free` 与 `actor_lowest_stack` 各不少于 `1,536 B`。固件须在指标行后单独输出 `RODAKOS_QEMU_SMOKE_PASS`。运行器遇到超时、Panic、Guru Meditation、Watchdog 或断言失败时，返回非零退出码。`SKIP` 不计为通过。

按[路线图](roadmap.md)要求，QEMU 仅验证 32 位 ABI、`--gc-sections` 链接结果、启动、事件调度和 FreeRTOS 栈余量。Wi-Fi/TLS、I2S 音频、GT911 触控、LCD DMA 和断电测试仍需实机验证。

## 2026-10-07 本地验证边界

工作流通过 `actionlint` 1.7.7 与 YAML/Bash 语法检查，Python 脚本通过 AST 解析；隔离夹具验证了板级路径归一化及未处理绝对路径拦截。只读核验本机已有真实主应用与 Recovery 构建产物时，分区容量、普通风味、板级与语音模型 ELF 符号、模型长度及四项早期补丁实际编译来源检查均通过，期间未重编译或改动既有产物。

既有开发包 `20261007-010516` 同时通过新 CI 入口与 `tools/ota_security.py verify-package`。临时副本上的风味篡改以及 Recovery 区段篡改（即便同步重算合并镜像总哈希）均被拒绝。该轮仅验证校验逻辑，新的 Linux 冷启动构建与打包留待首次云端 Actions 运行确认。

## 2026-10-07 首轮 Actions 失败与修复

候选 `38d79bb` 的 [Actions 37510590510](https://github.com/rymcu/rodakos/actions/runs/37510590510) 通过了 ESP-IDF 提交、版本号与推荐 Xtensa GCC 核验，但冷组件下载在 `espressif/dl_fft` 处失败：初版校验仅接受带尾斜杠的 Registry 地址，而锁文件中同时存在带尾斜杠与不带尾斜杠两种合法根地址。该轮未进入固件编译。

修复后仅精确放行上述两种根地址字符串，组件来源、版本与目录哈希校验保持不变，并在构建前新增离线回归逐条核验锁文件全部 27 个 `service` 条目与 21 个非法 URL 负例。两个工作流重新通过 `actionlint`。

## 2026-10-07 第二轮依赖漂移与修复

候选 `f72cb79` 的 [Actions 37512599635](https://github.com/rymcu/rodakos/actions/runs/37512599635) 通过了 Registry 输入检查并完成主应用与 Recovery 编译，但在依赖图比对门禁失败：冷启动重新求解将 `espressif/usb` 从锁定的 `1.5.0` 升级至 `1.6.0`。该实际版本漂移被门禁拦截，未生成通过校验的开发包。

修复后引入前述 27 条 `IDF_COMPONENT_CONSTRAINT_FILES` 精确版本约束与编译前复核，保留全部来源、版本、哈希与完整依赖图比对。6 项离线回归确认 Component Manager 3.0.3 求解器在该约束下保持 `espressif/usb` 为 `1.5.0`，且版本、哈希、Registry、本地路径、组件删除、依赖边、直接依赖与 `target` 共 8 类篡改均被拒绝并保留锁文件 diff。

## 2026-10-07 完整构建与工件复核通过

候选 `9a093c57b8f3026c2f9e1c5523e4d600181593b1` 的 [Actions 37514192397](https://github.com/rymcu/rodakos/actions/runs/37514192397) 完成普通风味主应用与 Recovery 冷构建，并生成及验签两份开发签名包。实际 ESP-IDF 提交与推荐 GCC 与固定输入一致；27 个 Registry 组件目录哈希、完整 30 条依赖图、Board Manager 生成与链接、当时 4 个受检补丁、语音模型跨度、分区容量与普通风味门禁全部通过。下载复核的原锁与新锁仅 `manifest_hash` 不同，`espressif/usb` 保持 `1.5.0`。

下载工件 `rodakos-development-firmware-9a093c57b8f3026c2f9e1c5523e4d600181593b1`（ID `11435973303`，48,823,592 字节，GitHub 归档 SHA-256 `63370d0bd560d54a632314fa18891074ba8afcdfba91b90a647b509dd3b515b9`）后，`development-baseline` 与 `development-refresh` 再次通过本地 `firmware_ci.py verify-package` 与 `tools/ota_security.py verify-package` 校验，两包内的 Bootloader、分区表、`otadata`、Recovery 与公钥逐字节一致。

该候选主应用镜像为 7,095,392 字节（SHA-256 `588f2f1d29c9d9a675d0f48d7e6a17c1e1d5568134eb2e7d4d4042ff8020d07a`），Recovery 为 338,592 字节；同一候选的主机检查见 [Actions 37514192380](https://github.com/rymcu/rodakos/actions/runs/37514192380)。这批固件包使用单次 CI 临时开发信任根且未刷入实机，不替代既有板端 Recovery 兼容性、生产离线密钥、真实断电或长时浸泡验收。
