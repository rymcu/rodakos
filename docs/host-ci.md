# RodakOS 主机测试 CI

> [English](en/host-ci.md)

当前基线（`main` `05ac48c`，Architecture V2.3 与 Studio/语音回声消除收口）：[RodakOS host checks](../.github/workflows/host-checks.yml) 在所有 Pull Request、`main` 推送与手动触发时运行。

工作流包含 4 个任务：`host`（Debian 13 容器 ASan/UBSan/LSan + Ruff + 协议契约与负对照）、`cjson-tsan`（原生 Linux 严格 TSan）、`host-gate`（合并门禁，要求前两项均成功）以及 `powershell`（Windows PowerShell 7 语法解析）。GitHub Actions 提供回归信号，不充当交付门禁：软件验收以本地 runner、语法检查及源码与日志核验为准，Actions 暂不可用不阻塞交付，测试失败与实机门禁独立核算。

历史状态（2026-10-14）：`host-checks` 自 2026-10-07（`6666a3e`）起曾因 ESP-IDF 稀疏检出缺项失败，已由 `c91f608`、`f3f8405` 修复并在 `main` 上通过 [Actions 38524039977](https://github.com/rymcu/rodakos/actions/runs/38524039977)。下文带日期与 SHA 的早期记录仅归属各自历史候选。025 候选的完整本地结果见[发布记录](ota-release-readiness.md#2026-10-07-mqtt-credential-client-replacement-025)，已取得的 `main`/PR 精确候选与下载工件核验汇总于 [#26](https://github.com/rymcu/rodakos/issues/26)。

## 环境与依赖

- `host` 任务运行在 `ubuntu-24.04` runner 上的 `debian:13-slim` 容器内（`timeout-minutes: 65`），安装 Debian 的 GCC/G++、CMake、Ninja、`libmbedtls-dev`（Mbed TLS 3.x，对齐 WSL Debian 13 基线）、Python 3、`python3-venv`、`python3-cryptography` 与 `zstd`。容器标签与 Debian 软件包会接收常规更新，因此该任务不声称位级可复现，实际工具与库版本写入 `identities.log`。
- 隔离虚拟环境 `/opt/rodakos-host-python` 锁定安装 `idf-component-manager==3.0.3` 与 `ruff==0.15.12`。辅助脚本调用该固定版本的 `SolvedComponent`、`ComponentFetcher` 与目录哈希校验接口；升级管理器版本时必须同步复验 [prepare_host_dependencies.py](../.github/workflows/scripts/prepare_host_dependencies.py)。
- 步骤先运行 `python3 tools/check_dependency_pins.py`（核验 21 个单归属托管依赖版本、板级 GT911 固定版本、26 个 Registry 包来源类型与 `dependencies.lock` 一致性），再运行 `prepare_host_dependencies.py` 按 `dependencies.lock` 下载并校验主机测试所需的 **9 个** Registry 组件：`espressif/cjson`、`espressif/esp-sr`、`espressif/esp_codec_dev`、`espressif/esp_cam_sensor`、`espressif/esp_sccb_intf`、`espressif/esp_video`、`espressif/esp_websocket_client`、`espressif/mqtt`、`lvgl/lvgl`。脚本只接受锁定来源，下载后重算整个目录哈希并与 `component_hash` 比对，绝不改写锁文件或任何 `*idf_component.yml`。
- 主仓库以 `fetch-depth: 0` 检出完整历史，供负对照用 `git show <commit>:<path>` 编译冻结历史基线。组件缓存键绑定锁文件与辅助脚本哈希，命中缓存后仍执行完整目录哈希校验；测试构建目录、生成补丁与签名夹具每次全新生成。
- ESP-IDF 稀疏检出 `v6.0.2` 提交 `7101770dc6db2667b3c477cc31365dd1acd6db4e` 至 `.host-idf`，并初始化 `.host-idf/components/heap/tlsf` 子模块（供 `mqtt_event_patch` 编译原版 TLSF 堆）。稀疏检出覆盖 `esp_event`、`tcp_transport`、`esp_common`、`esp_driver_cam`、`esp_driver_dma`、`esp_driver_gpio`、`esp_hal_cam`、`esp_hw_support`、`xtensa`、`freertos`、`mbedtls`、`soc/esp32s3`、`.host-idf/tools/cmake`、`nvs_flash`、`esp_rom`、`protocomm`（`srp6a`）与 `heap`。主机任务不安装交叉编译器，也不构建设备固件。
- `cjson-tsan` 任务直接在原生 `ubuntu-24.04` 宿主机运行（`timeout-minutes: 20`），因为默认容器 seccomp 会拦截严格 TSan 所需的 `setarch -R`（`ADDR_NO_RANDOMIZE`）。`host-gate` 任务（`if: always()`，`needs: [host, cjson-tsan]`）要求 `host` 与 `cjson-tsan` 同时成功。
- 第三方 GitHub Actions 均固定为已审计的完整提交 SHA，工作流令牌仅授予 `contents: read`，检出不持久化凭据，且 PR 检查不使用 `pull_request_target`。容器内通过 `pwd -P` 解析真实工作目录并写入 `GITHUB_ENV`，Git `safe.directory` 仅信任当前工作树与嵌套 `.host-idf` 两个精确路径。

## 检查覆盖

### 1. Ruff 静态检查与 `run_release_host_checks.sh`

全仓 Python 脚本统一受根目录 [`ruff.toml`](../ruff.toml) 约束：仅用 `extend-exclude` 排除第三方 vendored、生成目录与 CI 检出目录，无全局 `ignore`，无新增 `# noqa`。[主机回归入口脚本](../tools/run_release_host_checks.sh)将 `ruff check --config ruff.toml .`（锁定 `ruff==0.15.12`）作为首道硬门禁，失败即刻中止。

`host` 任务以 `RODAKOS_HOST_CHECK_SCOPE=container` 调用 `tools/run_release_host_checks.sh`，在 ASan/UBSan/LSan（`ASAN_OPTIONS=detect_leaks=1:halt_on_error=1`，`UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1`）下依次编译并运行 **55 个 CMake 构建目标**（外加独立套件 `tests/apps_trimming`）：

- **共享 LVGL UI 聚合目标（`ui_shared_lvgl`）**：将共用 `tests/home_ui/lv_conf.h` 的 **15 个 UI 套件**（`home_ui`、`smart_ui`、`calendar_ui`、`gyro_ui`、`messages_ui`、`music_ui`、`navigation_ui`、`system_info_ui`、`themes_ui`、`wol_ui`、`camera_ui`、`file_manager_ui`、`recorder_ui`、`assistant_ui`、`remote_input`）链接至同一份 LVGL 静态库，同时校验各套件私有替身、链接器 `--wrap` 符号集合与触发用例互不串扰；每个子套件仍可独立构建。`photos_ui` 与 `lodepng_decode` 保留各自 `lv_conf.h` 单独构建。
- **云端、头文件隔离与 Stage A/B 门禁（`mqtt_cloud_integration`、`display_service`、`env_display_node`、`user_app_actor`、`iot_sensor_kit`）**：
  - `mqtt_cloud_integration` 覆盖实时语音令牌刷新、凭据附着、USB 代次、持久化失败、旧版纯 MQTT 兼容、Battery Stage B 叶子注入（启用、关闭与猜零负控），以及 `mqtt_cloud_header_isolation`（强制 `rodakos_core ⊬ rodakos_cloud` 与 `rodakos_cloud ⊬ UI/media`）、`mqtt_cloud_leaf_selection`、`mqtt_cloud_post_project_gate` 与 `mqtt_cloud_fence_negative_controls`。
  - `display_service` 覆盖生产帧分配与生命周期、退场负控（`rodakos_display_retirement_negative_controls`）与 Stage A 门禁（调用 `tests/display_service/run_stage_a_gate.py` 直接在 ESP-IDF 6.0.2 `component_get_requirements.cmake` 下评估未修改的根、`rodakos_ui` 与 `rodakos_rtc` CMake 规则）。
  - `user_app_actor`、`env_display_node`、`iot_sensor_kit`、`task_retirement`、`system_work_queue`、`resource_arbiter` 覆盖模块化 AIoT `UserApp`、`AppActorLoop`、混合显示节点与后台任务仲裁。
  - **独立套件 `tests/apps_trimming`**：覆盖 `rodakos_apps` CMake 特性裁剪、`built_in_apps.cc` 注册矩阵、`app_features.h` 编译失败守卫、裁剪版 `Settings`/`SystemInfo` LVGL 界面以及 `-Os --gc-sections` 符号回收验证，可独立通过 CMake/CTest 运行。
- **受控补丁与底层子系统套件**：覆盖 `app_model`、`ota_security`、`codec_volume`、`cjson_patch`、`mqtt_event_patch`（含原版 ESP-IDF 6.0.2 TLSF 堆任务栈布局回归）、`mqtt_volume_service`、`mqtt_dispatch`、`websocket_redirect_patch`、`serial_provisioning`、`setup_qr_decoder`、`camera_calibration`、`server_trust`、`server_trust_nvs_storage`（编译真实 ESP-IDF `nvs_flash` 源码）、`lan_trust_setup`、`wifi_adapter`、9 个语音唤醒/回声消除/优先级诊断套件、文件与录音套件、`camera_*` 与 `board_periph_lifecycle`、`dvp_deinit`、`dvp_rcc`、`aes_dma_cleanup`、`display_control_ack_service`、`light_service`、`appearance`、`screen_jpeg_allocator`、`lodepng_decode`、`lunar_calendar`。
- **语音负对照**：运行 `tests/voice_volume_service/run_retirement_controls.py`（必须检出全部 6 个退场全翻译单元变异）与 `tests/voice_volume_service/run_capture_controls.py`（必须检出全部 5 个采集变异）。
- **静态门禁脚本与 12 组 Python `unittest`**：脚本随后执行 `tools/check_dependency_pins.py`、`tools/check_ui_glyphs.py` 以及 **12 组** Python 回归（`tests/ota_security`、`tests/codec_volume`、`tests/cjson_patch`、`tests/mqtt_event_patch`、`tests/websocket_redirect_patch`、`tests/camera_deinit_lifecycle`、`tests/voice_serial_tool`、`tests/camera_serial_tool`、`tests/product_compose`、`tests/cmake`、`tests/configurator` 与 `tools/test_run_qemu_smoke.py`）。

所有受控源码补丁继续调用生产生成器：上游源码、锁文件、组件清单或 ESP-IDF 文件一旦失配即在配置阶段直接失败，不跳过门禁，也不改动 `managed_components/`。详见[依赖维护](dependency-maintenance.md)。

### 2. 合约校验、板级生成与 JPEG 分配器负对照

`host` 任务在 `run_release_host_checks.sh` 通过后继续执行三项独立门禁：

- **机器可读协议契约校验**：在隔离虚拟环境（`jsonschema==4.23.0`、`PyYAML==6.0.2`、`cryptography==44.0.0`）运行 `python -I tools/check_aiot_contract.py`，校验 `contracts/rodak-aiot/v1` 与 `contracts/rodak-realtime-voice/v1` 的 JSON Schema 2020-12、正负样例、OpenAPI/AsyncAPI 引用、OTA 签名样例及公开仓文本边界。
- **板级生成回归**：运行 `python -m unittest discover -s tests/board_generation -p 'test_*.py'`，覆盖 4 款开发板及声明式产品的 YAML 解析、条件补丁、分区表与路径归一化。
- **屏幕 JPEG 分配器负对照**：运行 `python3 tests/screen_jpeg_allocator/run_negative.py --output "$RODAKOS_CHECKS/jpeg-negative"`，验证 5 类变异（全局布尔标志、作用域绕过、内部 SRAM 回退、删除 `EncodeJpeg` 作用域、删除 `CaptureJpeg` 作用域）均以显式断言失败被拦截。

### 3. 原生 Linux cJSON 严格 TSan 与 PowerShell 语法检查

- **`cjson-tsan` 任务**：在原生 `ubuntu-24.04` 上以 `RODAKOS_HOST_CHECK_SCOPE=cjson-tsan` 调用 `tools/run_release_host_checks.sh`，启用 `setarch "$(uname -m)" -R` 与 `TSAN_OPTIONS=halt_on_error=1:second_deadlock_stack=1`。脚本先用 `ctest --show-only=json-v1` 核对恰好注册 `rodakos_cjson_patch` 与 `rodakos_cjson_upstream_race_negative` 两项，再解析 JUnit XML 确认两项均实际执行并通过。
- **`powershell` 任务**：在独立 `windows-2025` 环境调用 PowerShell 7 语法解析器静态扫描全部 Git 跟踪的 `*.ps1` 脚本（当前共 10 个脚本），只解析 AST、不执行脚本，不替代 Windows 串口驱动、Board Manager 生成或实机烧录验证。

无论成功或失败，`host` 任务均上传保留 14 天的 `rodakos-host-<SHA>` 工件（含身份日志、依赖日志、CTest 日志、负对照源码与日志及 `production-sources.json`），`cjson-tsan` 任务上传 `rodakos-cjson-tsan-<SHA>`。CMake 配置或编译失败先查看 `<suite>.log`，单测断言失败查看 `Testing/Temporary/LastTest.log`。CI 无真实串口、设备凭据或生产签名私钥，签名测试使用临时生成的测试夹具，不产出可发布固件包。

## 本地复跑

已备好匹配 `managed_components/`、`ruff==0.15.12` 与 ESP-IDF 6.0.2 源码树的原生 Linux 或 WSL Debian 13 环境，可直接运行完整范围（`all`，覆盖 55 个 ASan/UBSan 目标 + 严格 TSan cJSON + 11 项语音负对照 + 12 组 Python 回归）：

```bash
export RODAKOS_IDF_PATH=/path/to/esp-idf-v6.0.2
export UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1
bash tools/run_release_host_checks.sh "$HOME/.cache/rodakos-release"
```

在禁用 `setarch -R` 的容器内运行时，设置 `RODAKOS_HOST_CHECK_SCOPE=container`，再到原生 Linux 宿主机补跑 `RODAKOS_HOST_CHECK_SCOPE=cjson-tsan`。全新检出环境请先在安装 `idf-component-manager==3.0.3` 的虚拟环境内执行 `python3 tools/check_dependency_pins.py` 与 `python3 .github/workflows/scripts/prepare_host_dependencies.py`（可选 `--destination` 参数支持隔离目录验证，不改写锁文件）。随后补跑协议契约、板级生成、JPEG 负对照与独立 `tests/apps_trimming` 套件：

```bash
python3 -I tools/check_aiot_contract.py
python3 -m unittest discover -s tests/board_generation -p 'test_*.py'
python3 tests/screen_jpeg_allocator/run_negative.py --output "$HOME/.cache/rodakos-jpeg-negative" --idf-path "$RODAKOS_IDF_PATH"
cmake -S tests/apps_trimming -B "$HOME/.cache/rodakos-apps-trimming" -G Ninja -DCMAKE_BUILD_TYPE=Debug \
  '-DCMAKE_C_FLAGS=-fsanitize=address,undefined -fno-omit-frame-pointer' \
  '-DCMAKE_CXX_FLAGS=-fsanitize=address,undefined -fno-omit-frame-pointer'
cmake --build "$HOME/.cache/rodakos-apps-trimming" -j 6
ASAN_OPTIONS=detect_leaks=1:halt_on_error=1 ctest --test-dir "$HOME/.cache/rodakos-apps-trimming" --output-on-failure
```

### 2026-10-07 本地验证

基于 `0ef848f` 的独立 LF 归档快照，在 WSL Debian 13 中完整运行主机回归与额外五组检查：当时基线下的 26 个 CMake 项目、30 个 CTest 目标与 40 个 Python 用例全部通过（C/C++ 均开启 ASan/UBSan 与内存泄漏检查）。工作流通过 `actionlint` 1.7.7 与 YAML/Bash 语法检查；当时跟踪的 11 个 PowerShell 脚本全部通过 PowerShell 7.6.5 解析器。

Component Manager 3.0.3 在隔离冷缓存中下载并校验了当时所需的 6 个组件，临时篡改的 cJSON 源码被目录哈希校验当场拒绝。从 Windows 导出快照时需使用 `git -c core.autocrlf=false archive`，防止全局换行转换将要求 LF 的证书夹具改写为 CRLF。

### 2026-10-07 首轮 Actions 失败与修复

候选 `897bcce` 的 [Actions 37506516770](https://github.com/rymcu/rodakos/actions/runs/37506516770) 通过了 PowerShell 任务，但 Linux 容器任务在记录源码身份时因 Git `dubious ownership` 以退出码 `128` 中止，同时暴露出任务级 `github.workspace` 展开为宿主机路径 `/home/runner/work/rodakos/rodakos`，与容器内实际挂载路径 `/__w/rodakos/rodakos` 不一致。

修复后在完成两次检出后由容器运行时 `pwd -P` 解析真实路径并写入 `GITHUB_ENV`，仅将主仓库与 `.host-idf` 两个精确目录加入 `safe.directory`，工件上传统一改用工作区相对路径。

### 2026-10-07 修复后 Actions 通过

候选 `ed63790ec628724711e93db260521292992b2e31` 的 [Actions 37507174582](https://github.com/rymcu/rodakos/actions/runs/37507174582) 顺利通过 Linux 主机与 PowerShell 两项任务（仅覆盖该提交当时的代码基线）。随后候选 `38d79bb` 的 [Actions 37510590660](https://github.com/rymcu/rodakos/actions/runs/37510590660) 亦通过两项任务，覆盖数值路由、Wi-Fi 恢复与 WebSocket 重定向拦截。

### 2026-10-07 authority v3 历史候选与工件复核

候选 `9a093c57b8f3026c2f9e1c5523e4d600181593b1` 的 [Actions 37514192380](https://github.com/rymcu/rodakos/actions/runs/37514192380) 通过全部任务，下载日志中的源码与 ESP-IDF 身份一致：当时 29 个 CMake 项目、41 个 CTest 目标、767 个测试夹具用例与 52 个 Python 测试在 ASan/UBSan 与泄漏检查下零失败通过（含当时 authority v3 `server_trust` 29 项与真实 SDK `server_trust_nvs_storage` 6 项）。

复核下载工件 `rodakos-host-9a093c57b8f3026c2f9e1c5523e4d600181593b1`（ID `11436647432`，86,906 字节，GitHub 归档 SHA-256 `f9c6d0806371d42bd8b4eaebf20e72ac1160a0dbebde3cc073f7f7fa92d8e091`）无误；同一候选的固件构建与开发包复核见[固件 CI](firmware-ci.md#2026-10-07-完整构建与工件复核通过)。

## Espressif QEMU 固件启动与栈水位冒烟

主机 CI 包含 [QEMU 运行器的单元测试](../tools/test_run_qemu_smoke.py)。要检查 32 位固件启动和 FreeRTOS 栈余量，请另行运行 [QEMU 冒烟测试](../tools/run_qemu_smoke.py)。

### 构建并运行 ESP32-S3

建议用独立的 Git 工作树测试当前提交。Board Manager 可能修改根目录的 `sdkconfig`，还会重写共享的 `components/gen_bmgr_codes/`。同一工作树内请逐板构建。QEMU 固件跳过 Wi-Fi 射频、RMT 灯带和 BOOT 按键初始化。**不得将 QEMU 镜像刷入实机。**

在仓库根目录打开新的 PowerShell 会话。安装好 ESP-IDF 6.0.2 后，运行下列命令。每次切换板型时，函数都会重新生成板级配置。仅指定 `-B` 无法选板。

```powershell
git worktree add --detach ../rodakos-qemu HEAD
if ($LASTEXITCODE -ne 0) { throw "Cannot create the QEMU worktree" }
Set-Location -LiteralPath ../rodakos-qemu -ErrorAction Stop
. .\activate_idf.ps1 -Version v6.0.2
python "$env:IDF_PATH/tools/idf_tools.py" install qemu-xtensa

function Invoke-RodakQemuBuild([string]$board) {
    .\generate_board_config.ps1 -Board $board -BuildDir "build/qemu/$board"
    $dir = (Resolve-Path -LiteralPath "build/qemu/$board").Path.Replace('\', '/')
    idf.py -B $dir `
        -D "SDKCONFIG=$dir/sdkconfig" `
        -D "RODAKOS_DEPENDENCIES_LOCK=$dir/dependencies.lock" `
        -D RODAKOS_QEMU_SMOKE=ON -D RODAKOS_QEMU_SMOKE_FAULT= reconfigure build
    if ($LASTEXITCODE -ne 0) { throw "QEMU build failed for $board" }
}

Invoke-RodakQemuBuild rymcu_esp32s3_devkitc_1
python tools/run_qemu_smoke.py --build-dir build/qemu/rymcu_esp32s3_devkitc_1
```

### 可选的 ESP32-C3 测试

C3 默认使用 `-icount shift=3,align=off,sleep=off`，按指令数推进仿真时钟，减少宿主机调度抖动对启动的影响。超时仍按宿主机实际耗时计算。

在同一会话中运行下列命令。函数会为 C3 单独生成 `sdkconfig` 和 `dependencies.lock`。两款板的镜像都保存在各自的 `build/qemu/<board>/` 下。

```powershell
python "$env:IDF_PATH/tools/idf_tools.py" install qemu-riscv32
Invoke-RodakQemuBuild rymcu_esp32c3_devkitm_1
python tools/run_qemu_smoke.py --build-dir build/qemu/rymcu_esp32c3_devkitm_1
```

### 验收与负例

运行器按 `flasher_args.json` 和 `partition-table.bin` 拼装 4 MiB Flash 镜像。检查构建目录中的 `qemu_smoke_serial.log` 和 `qemu_smoke_report.json`。正例必须返回 `0`，并满足以下条件。

- 固件初始化 NVS。SensorHub 至少完成一次探测，报告 `sensor_sequence > 0` 和 `sensor_offline=1`。
- 测试在 `app_main` 上运行独立的 `AppActorLoop` 和 `MqttCommandLedger`，共 100 轮。每轮检查队满时的 `busy` 回执、`in-flight` 重放和原子信号合并。`busy_rejections`、`inflight_replays` 和 `coalesced_batches` 各为 `100`。每轮通过 `SignalUserBits` 触发一次实际调度，`runtime_coalesced` 也必须为 `100`。
- `heap_caps_check_integrity_all(true)` 返回成功。`app_main` 的 `stack_min_free` 和 `actor_lowest_stack` 必须分别报告，且均不低于 `1,536 B`。两项都测量同一个任务栈。早期健康日志不能补齐缺失的指标。
- 固件输出一行 `RODAKOS_QEMU_SMOKE_METRICS`。随后单独一行输出 `RODAKOS_QEMU_SMOKE_PASS`。

用 `--inject-fault` 逐项验证负例。以下命令模拟传感器未完成探测。

```powershell
python tools/run_qemu_smoke.py --build-dir build/qemu/rymcu_esp32s3_devkitc_1 `
    --inject-fault sensor_unprobed
```

将 `sensor_unprobed` 依次换成 `sensor_not_started`、`low_stack`、`assert_fail` 和 `infinite_loop`。五个负例都必须返回非零退出码。逐次检查报告中的失败原因。下一次运行会覆盖默认报告和串口日志。也可以在构建时设置 `RODAKOS_QEMU_SMOKE_FAULT`。

测试覆盖 32 位 ABI、`--gc-sections` 链接结果、启动和事件调度，不覆盖 MQTT 端到端命令处理。按[路线图](roadmap.md)要求，Wi-Fi/TLS、I2S 音频、GT911 触控、LCD DMA 和断电测试仍需实机验证。

## 当前本地验证与发布边界

主应用、Recovery、4 MiB 无屏板型、声明式产品与 CI 链接探针的独立 ESP-IDF 容器构建门禁及开发签名包边界见[固件 CI](firmware-ci.md)。本页主机依赖准备覆盖前述 9 个 Registry 组件，并由 `tools/check_dependency_pins.py` 守护全仓 21 个单归属托管依赖版本与 26 个 Registry 包来源完整性。

后续候选继续如实记录本地主机测试、PowerShell 语法与固件构建校验的源码身份及结果，不将 PR Actions 展示或分支保护规则列为前置门禁。主机测试通过不会关闭[发布验收](ota-release-readiness.md)中的真实断电、板端资源耗尽、声学实测、跨网漫游与长时浸泡门禁。
