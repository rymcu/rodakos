# RodakOS 主机测试 CI

当前基线（`main` `efa154b`，Architecture V2.1）：[RodakOS host checks](../.github/workflows/host-checks.yml) 在所有 Pull Request、`main` push 和手动触发时运行。

工作流包含 4 个 job：`host`（Debian 13 容器 ASan/UBSan/LSan + Ruff + 合约与负对照）、`cjson-tsan`（原生 Linux 严格 TSan）、`host-gate`（合并门禁，要求前两个 job 均通过）和 `powershell`（Windows PowerShell 7 语法解析）。
Actions 是回归信号，不是交付门禁：软件验收以本地 runner、语法检查及源码/日志核验为准，Actions 不可用不阻塞交付，实际测试失败和硬件门禁独立处理。

历史状态（2026-10-14）：host-checks 自 2026-10-07（`6666a3e`）起曾因稀疏检出缺项失败，已由 `c91f608`、`f3f8405` 修复，`main` 上 [Actions 38524039977](https://github.com/rymcu/rodakos/actions/runs/38524039977) 通过。
下文带日期与 SHA 的早期记录只属于各自历史候选。025 的本地完整结果见[发布记录](ota-release-readiness.md#2026-10-07-mqtt-credential-client-replacement-025)。已取得的 main/PR 精确候选、Actions 与下载工件核验保留在 [#26](https://github.com/rymcu/rodakos/issues/26)，不能沿用旧候选绿灯，也不要求为后续候选补跑 Actions。

## 环境与依赖

- `host` job 使用 `ubuntu-24.04` runner 上的 `debian:13-slim` 容器（`timeout-minutes: 45`），安装 Debian 的 GCC/G++、CMake、Ninja、`libmbedtls-dev`、Python 3、venv、`python3-cryptography` 和 `zstd`。Debian 13 与当前 WSL 主机测试基线一致，使用 Mbed TLS 3.x。容器标签及 Debian 软件包会接收更新，因此该 job 不声称位级可复现，实际版本写入 `identities.log`。
- 隔离 venv `/opt/rodakos-host-python` 安装锁定的 `idf-component-manager==3.0.3` 与 `ruff==0.15.12`。CI helper 使用该固定版本的 `SolvedComponent`、`ComponentFetcher` 和目录哈希校验 API。升级 manager 时须同时复验 [prepare_host_dependencies.py](../.github/workflows/scripts/prepare_host_dependencies.py)。
- 先运行 `python3 tools/check_dependency_pins.py`（核验 22 个单归属托管依赖 pin 与 `dependencies.lock` 一致），再运行 `prepare_host_dependencies.py` 从 `dependencies.lock` 下载并校验主机测试使用的 **10 个** Registry 组件：`chmorgan/esp-libhelix-mp3`、`espressif/cjson`、`espressif/esp-sr`、`espressif/esp_codec_dev`、`espressif/esp_cam_sensor`、`espressif/esp_sccb_intf`、`espressif/esp_video`、`espressif/esp_websocket_client`、`espressif/mqtt`、`lvgl/lvgl`。只接受锁定来源，下载后用 Component Manager 重新计算目录哈希并对比 lock 中的 `component_hash`，不改写 lock 或任何 `*idf_component.yml`。
- 主仓库使用 `fetch-depth: 0` 完整历史检出，供负对照通过 `git show <commit>:<path>` 编译冻结基线。按锁文件与 helper 哈希缓存组件下载源，命中缓存后仍做哈希校验。测试构建目录、生成补丁及签名 fixture 每次重新生成，不从缓存恢复。
- ESP-IDF 稀疏检出 `v6.0.2` 提交 `7101770dc6db2667b3c477cc31365dd1acd6db4e` 到 `.host-idf`，并初始化 `components/heap/tlsf` 子模块（供 `mqtt_event_patch` 编译原版 TLSF 堆）。检出目录覆盖 `esp_event`、`tcp_transport`、`esp_common/include`、`esp_driver_cam/dma/gpio`、`esp_hal_cam`、`esp_hw_support/include`、`xtensa/include`、`freertos`、`mbedtls/port`、`soc/esp32s3`、`tools/cmake`、`nvs_flash`、`esp_rom`、`protocomm/srp6a`、`heap`。主机 job 不安装 Xtensa 编译器，不执行固件构建。
- `cjson-tsan` job 运行在原生 `ubuntu-24.04` 宿主机（`timeout-minutes: 20`），因为默认容器 seccomp 拒绝严格 TSan 所需的 `setarch -R`（`ADDR_NO_RANDOMIZE`）。`host-gate` job（`if: always()`，`needs: [host, cjson-tsan]`）要求 `host` 与 `cjson-tsan` 均成功。
- Actions 使用已核对的完整 commit SHA，工作流 token 只有 `contents: read`，checkout 不保留凭据，PR 检查不使用 `pull_request_target`。
- 容器内通过运行时 `pwd -P` 确定真实 workspace，再写入 `GITHUB_ENV` 供后续步骤使用。Git 仅信任当前仓库和嵌套 IDF checkout 的两个精确目录，artifact 使用 workspace 相对路径。

## 检查覆盖

### 1. Ruff 静态检查与 `run_release_host_checks.sh`

Python 代码由根目录 [`ruff.toml`](../ruff.toml) 统一检查：仅用 `extend-exclude` 隔离 vendored、生成及 CI 检出目录，没有全局 `ignore`，也没有新增 `# noqa`。
[release host runner](../tools/run_release_host_checks.sh) 以 `ruff check --config ruff.toml .` 作为强门禁（锁定 `ruff==0.15.12`），失败即中止。这是静态检查，不代表设备运行行为。

`host` job 以 `RODAKOS_HOST_CHECK_SCOPE=container` 运行 `tools/run_release_host_checks.sh`，在 ASan/UBSan/LSan（`ASAN_OPTIONS=detect_leaks=1:halt_on_error=1`，`UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1`）下依次编译并运行 **55 个 CMake 套件**（加上独立套件 `tests/apps_trimming` 共 56 个 CMake 主机套件目录）：

- **共享 LVGL UI 聚合套件（`ui_shared_lvgl`）**：把共享 `tests/home_ui/lv_conf.h` 的 14 个 UI 套件（`home_ui`、`smart_ui`、`calendar_ui`、`gyro_ui`、`music_ui`、`navigation_ui`、`system_info_ui`、`themes_ui`、`wol_ui`、`camera_ui`、`file_manager_ui`、`recorder_ui`、`assistant_ui`、`remote_input`）链接到同一份 LVGL 静态库，同时校验各套件私有 fakes、linker `--wrap` 集合与 wrapper 触发用例不互相串扰。每个套件仍支持独立构建。`photos_ui` 与 `lodepng_decode` 保留各自 `lv_conf.h` 独立构建。
- **云端、隔离与 Stage A/B 门禁（`mqtt_cloud_integration`、`display_service`、`env_display_node`、`user_app_actor`、`iot_sensor_kit`）**：
  - `mqtt_cloud_integration` 覆盖真实语音刷新、凭据附着、USB 代次、持久化失败、legacy MQTT-only 合同、Battery Stage B leaf（on / off / guessed-zero 负控），以及 `mqtt_cloud_header_isolation`（`test_header_isolation.py` 强制 `rodakos_core ⊬ rodakos_cloud` 与 `rodakos_cloud ⊬ UI/media`）、`mqtt_cloud_leaf_selection`（`test_cloud_leaf_selection.py`）、`mqtt_cloud_post_project_gate`（`test_post_project_gate.py`）和 `mqtt_cloud_fence_negative_controls`（`run_negative.py`）。
  - `display_service` 覆盖生产分配与生命周期、退场负控（`rodakos_display_retirement_negative_controls`）和 Stage A 门禁（`rodakos_display_stage_a_gate`，运行 `tests/display_service/run_stage_a_gate.py` 直接评估未修改的根/`rodakos_ui`/`rodakos_rtc` CMakeLists 与 ESP-IDF 6.0.2 `component_get_requirements.cmake`）。
  - `user_app_actor`、`env_display_node`、`iot_sensor_kit`、`task_retirement`、`system_work_queue`、`resource_arbiter` 覆盖模块化 AIoT `UserApp`、`AppActorLoop`、混合显示节点与后台任务调度。
  - **独立套件 `tests/apps_trimming`**：覆盖 `rodakos_apps` CMake 特性裁剪、`built_in_apps.cc` 注册矩阵、`app_features.h` 编译失败宏守卫、裁剪后的 `Settings`/`SystemInfo` LVGL UI 以及 `-Os --gc-sections` 符号裁剪验证。该套件目前独立于 `tools/run_release_host_checks.sh` 循环之外，可单独用 CMake/CTest 运行（与 runner 内 55 套件合计 56 个 ASan/UBSan 套件）。
- **受控 overlay 与底层子系统套件**：覆盖 `ota_security`、`codec_volume`、`cjson_patch`、`mqtt_event_patch`（含原版 ESP-IDF 6.0.2 TLSF 堆任务栈布局回归）、`mqtt_volume_service`、`mqtt_dispatch`、`websocket_redirect_patch`、`serial_provisioning`、`setup_qr_decoder`、`camera_calibration`、`server_trust`、`server_trust_nvs_storage`（使用真实 IDF `nvs_flash` 源码与内存分区）、`lan_trust_setup`、`wifi_adapter`、9 个语音服务/诊断套件、文件与录音套件、`camera_*` 与 `board_periph_lifecycle`、`dvp_deinit`、`dvp_rcc`、`aes_dma_cleanup`、`display_control_ack_service`、`light_service`、`appearance`、`screen_jpeg_allocator`、`lodepng_decode`、`lunar_calendar`。
- **语音负对照**：`tests/voice_volume_service/run_retirement_controls.py`（要求检出 6 个退场全 TU 变异）和 `run_capture_controls.py`（要求检出 5 个采集变异）。
- **仓库静态脚本与 9 组 Python unittest**：runner 随后执行 `tools/check_dependency_pins.py`、`tools/check_ui_glyphs.py`，以及 9 组 `unittest`（`tests/ota_security`、`tests/codec_volume`、`tests/cjson_patch`、`tests/mqtt_event_patch`、`tests/websocket_redirect_patch`、`tests/camera_deinit_lifecycle`、`tests/voice_serial_tool`、`tests/camera_serial_tool`、`tests/product_compose`）。

受控修补继续调用现有 generator：源码、锁文件、manifest 或 ESP-IDF 源文件不匹配时配置直接失败，不跳过检查，也不修改 `managed_components` 源文件。详见 [依赖维护](dependency-maintenance.md)。

### 2. 合约校验、板级生成与 JPEG 分配器负对照

`host` job 在完成 `run_release_host_checks.sh` 后执行以下独立门禁：

- **机器可读合约校验**：在隔离 venv（`jsonschema==4.23.0`、`PyYAML==6.0.2`、`cryptography==44.0.0`）运行 `python -I tools/check_aiot_contract.py`，校验 `contracts/rodak-aiot/v1` 和 `contracts/rodak-realtime-voice/v1` 的 JSON Schema 2020-12、valid/invalid fixture、OpenAPI/AsyncAPI 引用、OTA 签名样例和公开文本边界。
- **板级生成回归**：运行 `python -m unittest discover -s tests/board_generation -p 'test_*.py'`，覆盖 4 款受支持板型的 YAML 解析、条件补丁、4 MiB 分区表和路径归一化。
- **屏幕 JPEG 分配器负对照**：运行 `python3 tests/screen_jpeg_allocator/run_negative.py --output "$RODAKOS_CHECKS/jpeg-negative"`，验证 5 类变异（全局 bool、scope bypass、INTERNAL fallback、删除 `EncodeJpeg` scope、删除 `CaptureJpeg` scope）均以显式测试失败被检出。

### 3. 原生 Linux cJSON 严格 TSan 与 PowerShell 语法检查

- **`cjson-tsan` job**：在原生 `ubuntu-24.04` 上以 `RODAKOS_HOST_CHECK_SCOPE=cjson-tsan` 调用 `tools/run_release_host_checks.sh`，使用 `setarch "$(uname -m)" -R` 和 `TSAN_OPTIONS=halt_on_error=1:second_deadlock_stack=1`。脚本先通过 `ctest --show-only=json-v1` 确认恰好注册 `rodakos_cjson_patch` 和 `rodakos_cjson_upstream_race_negative` 两项，再通过 JUnit XML 确认两项均实际运行且通过。
- **`powershell` job**：独立 `windows-2025` job 用 PowerShell 7 parser 检查全部 Git 跟踪的 `.ps1` 文件语法，只解析、不执行脚本。该检查不验证 Windows 驱动、Board Manager 生成或刷写行为。

无论测试成功或失败，`host` job 上传 14 天保留期的 `rodakos-host-<候选 SHA>` artifact（包含身份日志、依赖日志、CTest 日志、负对照源码/日志和 `production-sources.json`），`cjson-tsan` job 上传 `rodakos-cjson-tsan-<候选 SHA>`。配置失败先查看对应 `<suite>.log`，测试失败查看 `Testing/Temporary/LastTest.log`。CI 没有真实串口、设备凭据或生产签名密钥，签名用例使用现场生成的测试 fixture，不产生可发布固件包。这不等于已运行桌面端跨仓库 conformance 调用或真实设备协议握手。

## 本地复跑

已有匹配 `managed_components`、`ruff==0.15.12` 和依赖的原生 Linux/WSL 环境可直接运行完整 scope（`all`，包含 ASan/UBSan 55 套件 + 严格 TSan cJSON + 语音负对照 + 9 组 Python 回归）：

```bash
export RODAKOS_IDF_PATH=/path/to/esp-idf-v6.0.2
export UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1
bash tools/run_release_host_checks.sh "$HOME/.cache/rodakos-release"
```

在禁用 `setarch -R` 的容器内运行主机检查时，传入 `RODAKOS_HOST_CHECK_SCOPE=container`，并在原生 Linux 宿主机补跑 `RODAKOS_HOST_CHECK_SCOPE=cjson-tsan`。
全新 checkout 先在 manager 3.0.3 的 venv 内运行 `python3 tools/check_dependency_pins.py` 与 `python3 .github/workflows/scripts/prepare_host_dependencies.py`（其可选 `--destination` 参数用于隔离验证下载，不改写锁文件）。
补充运行合约校验、板级生成、JPEG 负对照与独立 `apps_trimming` 套件：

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

使用 `0ef848f` 的独立 LF 归档快照，在 WSL Debian 13 中复跑 release runner 及额外五组：
26 个 CMake 项目、30 个 CTest 目标和 40 个 Python 测试全部通过，C/C++ 启用
ASan/UBSan 与泄漏检查。工作流通过 actionlint 1.7.7、YAML/Bash 语法检查；
11 个受 Git 跟踪的 PowerShell 脚本通过 PowerShell 7.6.5 parser。

manager 3.0.3 已在隔离冷缓存中下载并验证六组件，临时 cJSON 源码篡改被目录哈希检查
拒绝。本地验证没有执行 GitHub runner 容器；后续 Actions 结果单独记录如下。
从 Windows 导出本地快照时使用 `git -c core.autocrlf=false archive`，避免全局换行设置
把要求 LF 的证书 fixture 转成 CRLF。

### 2026-10-07 首轮 Actions 失败与修复

候选 `897bcce` 的 [Actions 37506516770](https://github.com/rymcu/rodakos/actions/runs/37506516770)
通过 PowerShell job，但 Linux job 在记录源码身份时因 Git `dubious ownership` 以
128 退出，尚未执行 Linux 主机测试。该轮同时暴露 job-level `github.workspace`
表达式展开为宿主路径 `/home/runner/work/rodakos/rodakos`，与容器实际 checkout
`/__w/rodakos/rodakos` 不同。

修复在两个 checkout 后，从容器运行目录生成 IDF/结果路径并通过 `GITHUB_ENV`
传递；仅对这两个仓库设置精确 `safe.directory`，上传改用相对路径。此修复重新通过
actionlint、YAML/Bash 静态检查及隔离目录的路径/信任配置验证；不重复已经通过的主机
回归。修复后的 Actions 结果见下一节。

### 2026-10-07 修复后 Actions 通过

候选 `ed63790ec628724711e93db260521292992b2e31` 的
[Actions 37507174582](https://github.com/rymcu/rodakos/actions/runs/37507174582)
已成功完成 Linux host 和 PowerShell 两个 job。此记录只验证该提交：不包含后续的
numeric route、WiFi 恢复或 WebSocket redirect 实现；这些改动需要在新提交上重新运行
CI。artifact 内容和 PR 检查展示仍应随发布验收检查。

后续候选 `38d79bb` 的 [Actions 37510590660](https://github.com/rymcu/rodakos/actions/runs/37510590660)
也已通过 Linux host 与 PowerShell 两个 job，覆盖该提交中的 numeric route、WiFi 恢复
与 WebSocket redirect。该历史 run 不包含随后新增的 authority v3 与真实 NVS Storage
suite；新增入口仍需新提交上的 CI 结果。

### 2026-10-07 authority v3 历史候选与工件复核

候选 `9a093c57b8f3026c2f9e1c5523e4d600181593b1` 的
[Actions 37514192380](https://github.com/rymcu/rodakos/actions/runs/37514192380)
已通过 Linux host 与 PowerShell 两个 job。下载日志中的源码和 IDF 身份匹配；29 个
CMake 项目、41 个 CTest 目标、767 个 harness 用例及 52 个 Python 测试通过，C/C++
开启 ASan/UBSan 与泄漏检查。其中 authority v3 的 `server_trust` 为 29 项（该历史提交的数量，当前为 54 项）、真实 SDK
`server_trust_nvs_storage` 为 6 项，均为零失败。

已下载复核工件 `rodakos-host-9a093c57b8f3026c2f9e1c5523e4d600181593b1`：
ID `11436647432`，86,906 字节；GitHub 报告的归档 SHA-256 为
`f9c6d0806371d42bd8b4eaebf20e72ac1160a0dbebde3cc073f7f7fa92d8e091`。
同一候选的固件构建和开发包复核见 [固件 CI](firmware-ci.md#2026-10-07-完整构建与工件复核通过)。

## 当前本地验证与发布边界

主应用、Recovery、4 MiB 板型、产品和 CI 探针的独立 ESP-IDF job 输入门禁、开发包边界及修复记录见 [固件 CI](firmware-ci.md)。
本页主机依赖校验覆盖前述 10 个 Registry 组件，以及 `tools/check_dependency_pins.py` 的 22 个单归属托管 pin。

后续候选继续记录本地 host、PowerShell 语法和固件构建/包校验的源码身份与实际结果；
不再把 PR Actions 展示、required checks 或保护规则配置作为待完成门禁。既有治理提案
不因本文自动采纳，生产发布与工件分发仍须有各自证据。
主机测试成功不会关闭 [发布验收](ota-release-readiness.md) 中的真实掉电、设备资源耗尽、
声学、跨网络和长期运行门禁。
