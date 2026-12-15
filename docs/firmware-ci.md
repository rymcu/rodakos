# RodakOS 固件构建 CI

[固件工作流](../.github/workflows/firmware-build.yml) 在 PR、推送到 `main` 和手动触发时独立运行。它先执行离线回归，再用 ESP-IDF 6.0.2 构建并检查 10 个目标，包括 4 款开发板、3 个示例产品、Recovery 和 2 个 CI 专用链接测试。工作流还会生成带有开发签名标记的 BigSmart 固件包。
Actions 是回归信号，不是交付门禁：固件以[本地构建与打包入口](firmware-download.md)验证源码、依赖、最终 ELF、签名包和产物摘要，再按对应门禁取实机证据；Actions 不可用不阻塞交付。
Architecture V2.1 裁剪收口合入前候选（`da745f21` / PR #98）仅取得本地 ESP-IDF 6.0.2 静态构建与本地审计证据；合入 `main`（`efa154b`）后，云端 [固件 Actions 49438043250](https://github.com/rymcu/rodakos/actions/runs/49438043250) 与 [主机检查 49438043267](https://github.com/rymcu/rodakos/actions/runs/49438043267) 均已通过。后续上板验收使用 `efa154b` 的合并产物，不再使用之前的 PR 构建；目前仍未刷写实机。

历史状态（2026-10-14）：板级组件迁移到 `rodakos_hal_boards` 后 firmware-build 曾因旧板级路径失败，已由 `b57375c` 修复，`main` 上 [Actions 38524039928](https://github.com/rymcu/rodakos/actions/runs/38524039928) 通过。
下文带日期与 SHA 的记录及其失败/修复结果保留为历史基线。已取得的 main/PR 精确 Actions 和下载工件核验由 [#26](https://github.com/rymcu/rodakos/issues/26) 汇总；当前设备运行的原开发根具名包见 [025 发布记录](ota-release-readiness.md#2026-10-07-mqtt-credential-client-replacement-025)。CI 临时根包不等于设备已刷包；当前不再要求配置 required checks，生产发布门禁仍独立。

## 固定输入与环境

使用 `ubuntu-24.04` runner 和官方 `espressif/idf:v6.0.2` 容器。启动后检查实际 IDF
commit 为 `7101770dc6db2667b3c477cc31365dd1acd6db4e`、版本为 6.0.2，并根据该提交的
`tools/tools.json` 核验推荐 Xtensa GCC 的安装目录和版本输出。镜像标签本身不是 digest
锁；IDF 或编译器不匹配会失败，不静默接受镜像变化。工具和候选 SHA 保存为证据。

Component Manager 固定 3.0.3，Board Manager 所需 PyYAML 固定 6.0.2。完整 Registry 依赖按锁定版本下载并逐个核验实际目录
哈希，仅接受 Registry 根地址 `https://components.espressif.com` 及带单个尾斜杠的写法；
其他 scheme、端口、userinfo、路径、query、fragment 或镜像地址仍被拒绝，不改写 lock。
构建后的依赖图必须与原 lock 一致。跨平台生成 manifest 的 `manifest_hash`
允许重新计算，依赖、来源、版本、component hash、direct dependencies 和 target 不允许
漂移；最终 lock 会随 artifact 保存。缓存仅包含下载源和 ccache，不缓存生成代码、
sdkconfig、CMake build tree、固件或签名密钥。

为防止冷启动生成 manifest 触发重新求解时升级传递依赖，CI 从原 lock 的全部 service
条目生成精确版本约束，通过 Component Manager 3.0.3 的 `IDF_COMPONENT_CONSTRAINT_FILES`
传入每次 IDF 操作。约束不会添加、删除或放宽依赖；reconfigure 后和完整构建后都执行
原有完整依赖图比较，仅允许 `manifest_hash` 变化。无论比较是否成功，都先保存原/新
lock；失败时输出逐项 diff，不能把版本、路径或来源变化当作平台差异忽略。

## Linux 构建流程与目标清单

工作流（`timeout-minutes: 120`）在构建前先运行离线单元测试：

```bash
python -m unittest discover -s .github/workflows/scripts -p 'test_firmware_ci.py'
```

[test_firmware_ci.py](../.github/workflows/scripts/test_firmware_ci.py) 的离线测试覆盖 Registry URL 校验、27 个锁定服务约束与依赖图漂移拒绝、Camera 卸载诊断编译与链接报告校验、无屏板型组件排除、`TRIM_TARGETS` 裁剪审计、Ninja `VALID` 对象与头文件依赖校验、4 MiB A/B 分区边界、跨配方负对照、工作区卫生检查与失败证据采集。

随后执行 [firmware_ci.py](../.github/workflows/scripts/firmware_ci.py) `build`，对应现有本地入口：

| 现有来源 | CI 使用方式 |
| --- | --- |
| `assert_idf6_environment.ps1` | 同样核验 6.0.2 和推荐 Xtensa GCC。适配官方 Linux 的 `IDF_TOOLS_PATH/tools/...`，不伪造 Windows EIM 路径 |
| `generate_board_config.ps1` | 复用仓库 `idf.py bmgr -b <board> -c <board 目录>`（支持 `-a <amend 目录>`），冷生成两遍、写入 `.rodakos_amend_hash` 再配置构建 |
| `fix_gen_paths.ps1` | 同规则规范化生成文件的本地 board 路径，拒绝绝对工作区路径和旧 `brookesia_hal_boards` 引用 |
| 根 CMake 受控 overlay 与链接审计 | 原样执行来源、版本及源码哈希门禁，以及 `screen-jpeg-linked.json` 与 `camera-teardown-linked.json` 最终 ELF 审计，不改 managed 源码 |
| `build_ota_bundle.ps1` | 对 BigSmart 执行同分区、flash 设置、rollback、journal v1、flavor、容量和 16 MiB merged 区段一致性检查 |
| `tools/ota_security.py` | 原工具生成编译期 trust anchor、签名、验签和 `verify-package`，不在 CI 重写密码学实现 |

### 10 个构建目标

| 目标 | 类别 | 芯片与分区布局 | 隔离构建目录 | 审计重点 |
| --- | --- | --- | --- | --- |
| `rymcu_bigsmart` | 旗舰板型（`board.json`） | `esp32s3`，16 MiB `partitions_16m.csv` | `build/` | 完整依赖图、普通 flavor、board/voice 符号、6 个受检 overlay、`screen-jpeg-linked.json`（`scope_context=full`）、`camera-teardown-linked.json` |
| `recovery/` | 独立 Factory 工程 | `esp32s3`，2.5 MiB `factory` | `recovery/build/` | 与主应用共用本次临时公钥、无 `IDF_EXTRA_ACTIONS_PATH`、不可变资产打包为 `development-baseline` 与 `development-refresh` |
| `rymcu_esp32_devkitc` | 4 MiB 无屏板型 | `esp32`，`partitions_4m_ab.csv` | `build/rymcu_esp32_devkitc/` | 隔离 `sdkconfig` 与 `RODAKOS_DEPENDENCIES_LOCK`、`ota_0` 容量、保留 `rodakos_core`/`rodakos_cloud`/`rodakos_iot_kit`/`main`、排除 `lvgl`/`esp-sr`/`esp_peer`/`esp_video`/`tinyusb` |
| `rymcu_esp32c3_devkitm_1` | 4 MiB 无屏板型 | `esp32c3`，`partitions_4m_ab.csv` | `build/rymcu_esp32c3_devkitm_1/` | 同上 |
| `rymcu_esp32s3_devkitc_1` | 4 MiB 无屏板型 | `esp32s3`，`partitions_4m_ab.csv` | `build/rymcu_esp32s3_devkitc_1/` | 同上 |
| `esp32s3_devkitc_psram_node` | 声明式无屏产品 | `esp32s3`，`partitions_4m_ab.csv` | `build/esp32s3_devkitc_psram_node/` | 无屏组件排除、`CONFIG_SPIRAM=y`、`CONFIG_SPIRAM_MODE_OCT=y` |
| `esp32_oled_button_node` | OLED 按键产品 | `esp32`，`partitions_4m_ab.csv` | `build/esp32_oled_button_node/` | 按 `headless-aiot` 检查，不引入 LVGL。确认未启用 PSRAM 和继电器驱动，并核对生成的 OLED 和外接按键配置 |
| `env_display_node` | 声明式混合显示产品 | `esp32s3`，`partitions_4m_ab.csv` | `build/env_display_node/` | 含 `products/env_display_node/amend`、`CONFIG_SPIRAM` 与 `CONFIG_RODAKOS_UI_CJK_FONT` 关闭、`iot_kit` + `ui`、`TRIM_TARGETS` 完整审计 |
| `ci_mid_ui_apps_probe` | CI 专用链接探针（非产品 SKU） | `esp32s3`，`partitions_4m_ab.csv` | `build/ci_mid_ui_apps_probe/` | `tests/product_compose/fixtures/mid_ui_apps_probe/product.json`（`ui` + `apps`），验证恰好注册 8 个内置 App，不含媒体/存储/外观/运动/RTC/JPEG 模块，`TRIM_TARGETS` 完整审计 |
| `ci_rtc_display_probe` | CI 专用链接探针（非产品 SKU） | `esp32s3`，`partitions_4m_ab.csv` | `build/ci_rtc_display_probe/` | `tests/product_compose/fixtures/rtc_display_probe/product.json`（`jpeg_alloc` + `rtc` + `ui`），无 Camera 链接真实 `DisplayService` 与 `WebRtcDisplayService`，校验 `screen-jpeg-linked.json`（`scope_context=display-encoder`），`TRIM_TARGETS` 完整审计 |

所有隔离构建均传入独立 `SDKCONFIG` 与 `RODAKOS_DEPENDENCIES_LOCK`，并校验跟踪的根目录 `dependencies.lock` 字节不变。

### BigSmart、Recovery 与底层链接审计

CI 必须从无 `build/`、`recovery/build/` 和 `components/gen_bmgr_codes/` 的 checkout 启动。已有 `sdkconfig` 与 `recovery/sdkconfig` 先移存为证据，再由 Board Manager 与项目 defaults 重新生成。
对 BigSmart `inspect_builds` 执行以下核验：

- `compile_commands.json` 必须包含生成的 `gen_board_device_config.c`、`gen_board_periph_config.c` 和仓库本地 `components/rodakos_hal_boards/boards/rymcu/rymcu_bigsmart/setup_device.c`，ELF 必须包含 `g_esp_board_devices` 和 `g_esp_board_peripherals`。
- 必须实际编译 6 个受检 overlay 生成文件（`esp_codec_dev/esp_codec_dev.c`、`esp_codec_dev/platform/audio_codec_data_i2s.c`、`esp_mqtt/mqtt_client.c`、`esp_websocket_client/esp_websocket_client.c`、`camera_teardown/esp_video_device_common.c`、`camera_teardown/esp_cam_ctlr_dvp_cam.c`），且不能编译对应原始 managed 源文件。
- 语音模型的 ELF 起止符号跨度（`_binary_rodakos_voice_models_start` 到 `_binary_rodakos_voice_models_end`）必须等于新生成的 `srmodels.bin` 字节数。
- **`screen-jpeg-linked.json` 审计**：BigSmart 始终在 `scope_context=full` 下审计全部 3 个审阅调用者（`DisplayService::EncodeJpeg`、`CameraService::CaptureJpeg`、`ImageLibrary::LoadMemoryImage`）。CI 专用探针 `ci_rtc_display_probe` 仅对其自身 ELF 使用 `scope_context=display-encoder`（仅 `DisplayService::EncodeJpeg`），不会放宽 BigSmart 或任何产品构建的 `full` 门禁。
- **`camera-teardown-linked.json` 审计**（`inspect_camera_teardown`）：核验 `CONFIG_STDATOMIC_S32C1I_SPIRAM_WORKAROUND=y` 保持开启，仅 `rodakos_modules/rodakos_camera/phone_os/camera-teardown-diagnostics.cc` 以最终编译参数 `-mno-disable-hardware-atomics` 覆盖，其余 Camera 翻译单元保留 `-mdisable-hardware-atomics`（展开并校验构建目录内的响应文件）；核验 `camera-teardown-linked.json` 绑定当前 ELF 与 `sdkconfig` 的 SHA-256，DRAM 表大小为 536 B 且位于 `0x3FC88000..0x3FD00000`，IRAM 记录器位于 `0x40370000..0x403E0000`，`native_cas_count == 1`，无外部调用和后向分支。

主应用和 Recovery 使用同一次临时 RSA-2048 开发公钥构建。检查普通 flavor 的 CMake 开关关闭，以及二进制中没有 Home 测试人口和 release fault marker。两份分区表必须一致，rollback 必须开启，main 位于 13.3125 MiB 的 `ota_0`，Recovery 不超过 2.5 MiB `factory`。
使用 IDF `parttool.py` / `check_sizes.py` 和 esptool 生成 16 MiB merged 镜像，逐一核对 bootloader、分区表、otadata、Recovery、main 的精确区段。

先构建本次 CI 的 `development-baseline`，再把其中不可变资产原样用于 `development-refresh`。两个包均通过现有 `ota_security.py verify-package`，并核对 `flash_and_test.ps1` 所需的普通 flavor、schema、分区与资产哈希字段。CI 不调用 `flash_and_test.ps1 -VerifyOnly`，因为该模式仍会访问和复位真实设备。

这证明本次 CI 内的 Recovery 资产保留，不证明与任一已经安装的设备 Recovery 兼容。包中 `buildFlavor: production` 表示普通功能开关，`developmentPackage: true` 和 `CI-DEVELOPMENT-ONLY.txt` 明确其使用临时信任根，不能当作生产发布。

### `TRIM_TARGETS` 裁剪审计、负对照与工作区卫生

`audit_trimmed_target` 对 `env_display_node`、`ci_mid_ui_apps_probe` 和 `ci_rtc_display_probe` 三个裁剪目标执行同构静态审计，输出 `<target>-trim-audit.json` 与 `<target>-symbols.txt`：

1. **配方与图一致性**：核对 manifest 身份、`CMakeCache.txt`、Board Manager `gen_board_info.c` 板名与 `.rodakos_amend_hash`、末尾 `sdkconfig` defaults 层、隔离 lock 与根 lock 的服务版本/哈希一致性、精确组件名与别名（允许 SDK 传递依赖如 `fatfs`、`esp_driver_jpeg`、`esp_hal_jpeg`，拒绝任何已禁用 Stage A 模块），以及 `sdkconfig` 必须开启/关闭的开关。
2. **Ninja `VALID` 对象与头文件依赖审计**：运行 `ninja -C <build_dir> -t deps`，要求 `compile_commands.json` 中每个 C/C++ 编译对象都是该构建目录内真实存在的普通未硬链接文件，具有唯一且状态为 `VALID` 的非空 Ninja 依赖记录，依赖首项匹配其自身源文件，不出现重复目标文件（允许汇编 `.S` 目标无 depfile）。核验受门控翻译单元（`GATED_TRANSLATION_UNITS`）在启用时仅从规范路径编译一次、禁用时编译零次，且所有编译依赖中不出现禁用模块源码或禁用头文件（按 basename 大小写无关匹配，防止别名目录绕过）。
3. **ELF 符号、App 集合与 4 MiB 分区槽**：用 `nm -C --defined-only` 检查必需符号存在、禁用特性符号与 `esp_psram_get_size` 缺失，并核对 `ci_mid_ui_apps_probe` 恰好注册 8 个内置 App（`Calendar`、`Clock`、`Home`、`Messages`、`Settings`、`Smart`、`SystemInfo`、`Wol`）。核验二进制分区表恰好只包含 `ota_0@0x20000/0x1d0000` 与 `ota_1@0x1f0000/0x1d0000`，且镜像大小不超过两个槽位上限。
4. **JPEG 链接回执**：仅当配方包含 `jpeg_alloc`（即 `ci_rtc_display_probe`）时要求存在并校验 `screen-jpeg-linked.json`（`scope_context=display-encoder`），不含 `jpeg_alloc` 的目标必须不存在该回执。
5. **跨配方负对照（`cross_negative_controls`）**：把 3 个目标的真实产物分别代入另外 2 个目标的审计规则（共 6 组交叉组合），要求每组均在内容层面（组件图、源码、头文件或 ELF）失败，不能只靠身份字段失败。
6. **Stage A 负对照（`stage_a_negative_controls`）**：对 `tests/product_compose/fixtures/invalid_recipes.json` 中 6 个非法配方（`apps_without_ui`、`appearance_without_ui`、`motion_without_ui`、`rtc_display_without_jpeg`、`rtc_without_transport`、`unknown_feature`）执行真实根 `idf.py reconfigure`，要求全部以预期 `root_gate` 报错拒绝。
7. **工作区卫生（`worktree_hygiene`）**：检查 `git status --porcelain=v1 -z`，除允许重生成的 `sdkconfig`、`recovery/sdkconfig`、`dependencies.lock`（仅允许 `manifest_hash` 变化）和 `firmware-ci-results/` 外，拒绝任何意外变更或未跟踪文件。

## 密钥与输出

每次 run 在 runner 临时目录生成 private key，以 0600 权限保存，离开签名流程时清理。
artifact 路径只包含公开证据、ELF/map、生成 board 文件和两个 development 包，不包含
runner 临时目录；包校验额外拒绝带 private-key PEM 的文件。公共 `ota-public.pem`
随包保留，便于独立验证。CI 不接受生产密钥，不访问串口、不自动发布或刷写。

结果保留 14 天：`identity.json`、`result.json`、`negative-controls.json`、`worktree-hygiene.json`、各目标 `*-trim-audit.json` 与 `*-symbols.txt`、工具/构建日志、原/新 lock、版本约束、sdkconfig、CMake/project/flash 元数据、ELF/map（`build/rodakos.{elf,map}`、`recovery/build/rodakos_recovery.{elf,map}`）、`build/screen-jpeg-preflight.json`、`build/screen-jpeg-linked.json`、`build/camera-teardown-linked.json`、生成 board 配置、`camera-generated/` 与两个开发签名包。
失败时写入 `failure.json` 并按固定 schema 收集对应目标的公开诊断文件，先查看 `build.log` 与 `failure.json`；尚未生成的后续证据不会被假称已通过。

仅验证一个已有的开发包可以运行：

```bash
python .github/workflows/scripts/firmware_ci.py verify-package /path/to/development-package
```

`build` 子命令限定在临时 Actions checkout，避免覆盖本机开发构建；本地继续使用项目原有
构建和打包入口，不为验证而绕过此限制。引用已有云端构建时保留对应 run 与工件身份，
无需为交付新增 Actions 结果或 required checks。生产密钥、
有线迁移、掉电、资源故障和长期实机门禁仍见 [OTA 发布验收](ota-release-readiness.md)。

## 2026-10-07 本地验证边界

工作流通过 actionlint 1.7.7、YAML/Bash 语法检查，Python 通过 AST 解析；隔离 fixture
验证了 board 路径规范化及未处理绝对路径的拒绝。使用本机已有真实 main/Recovery
构建产物进行只读核验，分区/容量、普通 flavor、board/model ELF 符号、模型长度及四个
overlay 实际编译来源检查通过，没有重新构建或修改这些产物。

已存在的开发包 `20261007-010516` 通过新入口和原 `ota_security.py verify-package`。
临时副本上的 flavor 不一致以及 Recovery 区段篡改（即使更新 merged 总哈希）均被拒绝。
这验证了校验逻辑，没有验证新的 Linux 冷构建或新包生成；后者必须由首次 Actions run
确认。本地 Docker Registry 元数据查询遇到 TLS EOF，未下载镜像或安装额外构建运行时。

## 2026-10-07 首轮 Actions 失败与修复

候选 `38d79bb` 的 [Actions 37510590510](https://github.com/rymcu/rodakos/actions/runs/37510590510)
已通过实际 IDF commit、版本及推荐 Xtensa GCC 核验，但冷组件准备在 `espressif/dl_fft`
处失败：原校验只接受 Registry 地址带尾斜杠的形式，而锁文件同时包含两种合法根地址。
该轮尚未完成固件构建或生成开发包。

修复仅允许上述两个精确字符串，组件来源、版本及目录哈希检查保持不变。工作流在构建
前运行离线回归，检查实际 lock 中每个 service 条目及恶意/不规范 URL 负例。修复后的
云端冷构建和开发包仍须以新 Actions run 结果为准。

本地 3 个回归测试通过，包含实际 lock 的全部 27 个 service 组件以及 21 个非法 URL/
来源负例；生产 helper 对已存在组件执行只读目录哈希校验全部通过，lock 字节未变。
两个工作流重新通过 actionlint；此次没有运行本机固件构建或重新下载组件。

## 2026-10-07 第二轮依赖漂移与修复

候选 `f72cb79` 的 [Actions 37512599635](https://github.com/rymcu/rodakos/actions/runs/37512599635)
通过 Registry 输入检查并完成主应用和 Recovery 编译，但在依赖图门禁失败。日志确认
重新求解把 `espressif/usb` 从锁定的 `1.5.0` 升级为 `1.6.0`；这是实际版本漂移，不能
忽略。该轮没有通过最终固件校验，也没有生成经过验证的开发包。

修复加入上述 27 个精确版本约束及编译前门禁，保留所有原有来源、版本、哈希与图比较。
6 个离线回归测试通过：官方 3.0.3 solver 在这组约束下仅保留 USB 1.5.0；版本、哈希、
Registry、本地路径、组件删除、依赖边、直接依赖和 target 的 8 类变化仍被拒绝，原/新
lock 与 diff 在失败时保留。新的云端完整构建仍需后续 Actions 成功证据。

## 2026-10-07 完整构建与工件复核通过

候选 `9a093c57b8f3026c2f9e1c5523e4d600181593b1` 的
[Actions 37514192397](https://github.com/rymcu/rodakos/actions/runs/37514192397)
最终成功，完成普通 flavor 主应用与 Recovery 冷构建，以及两个开发签名包的生成和验证。
实际 IDF commit 和推荐 GCC 与本文固定输入一致；27 个 Registry 组件哈希、完整 30 条
依赖图、Board Manager 生成/链接、四个 overlay、语音模型跨度、分区容量与普通 flavor
门禁通过。下载的原/新 lock 仅 `manifest_hash` 不同，USB 保持 `1.5.0`。

工件 `rodakos-development-firmware-9a093c57b8f3026c2f9e1c5523e4d600181593b1`：
ID `11435973303`，48,823,592 字节；GitHub 报告的归档 SHA-256 为
`63370d0bd560d54a632314fa18891074ba8afcdfba91b90a647b509dd3b515b9`。
下载后，`development-baseline` 与 `development-refresh` 均再次通过本 CI 入口和原
`ota_security.py verify-package` 的签名、flavor、哈希及 merged 区段检查；两个包的
bootloader、分区表、otadata、Recovery 与公钥逐字节一致。

主应用为 7,095,392 字节，SHA-256
`588f2f1d29c9d9a675d0f48d7e6a17c1e1d5568134eb2e7d4d4042ff8020d07a`；
Recovery 为 338,592 字节。同一候选的主机测试见
[Actions 37514192380](https://github.com/rymcu/rodakos/actions/runs/37514192380)。
这些包使用本次 CI 的临时开发信任根；未刷设备，不替代已安装 Recovery 的兼容性、
生产密钥、实际掉电或长期实机验收。当时未完成的 PR required checks/保护规则配置
按本文开头的用户决定不再作为当前交付前置条件。
