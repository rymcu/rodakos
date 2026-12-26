# RodakOS 固件构建与烧录指南

> [English](en/firmware-download.md)

本指南说明如何在 ESP-IDF 6.0.2 下为受支持开发板与声明式产品构建 RodakOS 固件、打包或烧录镜像，并核验串口启动日志。你也可以运行 `rodakos_studio.ps1` 启动本地[可视化配置工作台](../tools/configurator/README.md)，完成两级裁剪配置、隔离构建与安全刷写。

## 受支持目标与分区方案

RodakOS 在 ESP-IDF 6.0.2 下采用两类分区架构：

| 目标 | 类别 | 芯片与工具链 | 默认分区表 | 默认构建目录 |
| --- | --- | --- | --- | --- |
| `rymcu_bigsmart` | 旗舰板型（`board.json`） | `esp32s3`（`xtensa-esp32s3-elf-gcc`） | 16 MiB Recovery（`partitions_16m.csv`） | `build/`（加 `-Isolated` 时为 `build/rymcu_bigsmart/`） |
| `rymcu_esp32_devkitc` | 无屏板型（`board.json`） | `esp32`（`xtensa-esp32-elf-gcc`） | 4 MiB Direct A/B（`partitions_4m_ab.csv`） | `build/`（建议加 `-Isolated` 输出至 `build/<board>/`） |
| `rymcu_esp32c3_devkitm_1` | 无屏板型（`board.json`） | `esp32c3`（`riscv32-esp-elf-gcc`） | 4 MiB Direct A/B（`partitions_4m_ab.csv`） | `build/`（建议加 `-Isolated` 输出至 `build/<board>/`） |
| `rymcu_esp32s3_devkitc_1` | 无屏板型（`board.json`） | `esp32s3`（`xtensa-esp32s3-elf-gcc`） | 4 MiB Direct A/B（`partitions_4m_ab.csv`） | `build/`（建议加 `-Isolated` 输出至 `build/<board>/`） |
| `esp32s3_devkitc_psram_node` | 声明式产品（`products/*/product.json`） | `esp32s3`（`xtensa-esp32s3-elf-gcc`） | 4 MiB Direct A/B（`partitions_4m_ab.csv`） | `build/esp32s3_devkitc_psram_node/`（始终隔离） |
| `esp32_oled_button_node` | OLED 按键声明式产品（`products/*/product.json`） | `esp32`（`xtensa-esp32-elf-gcc`） | 4 MiB Direct A/B（`partitions_4m_ab.csv`） | `build/esp32_oled_button_node/`（始终隔离） |
| `env_display_node` | 声明式混合显示产品（`products/*/product.json`） | `esp32s3`（`xtensa-esp32s3-elf-gcc`） | 4 MiB Direct A/B（`partitions_4m_ab.csv`） | `build/env_display_node/`（始终隔离） |

分区布局对比：

- **16 MiB 不可变出厂恢复布局（`partitions_16m.csv`，BigSmart）**：保留不可变 `recovery`（`factory`，`0x20000`，`0x280000`，2.5 MiB）、独立 `ota_state`（`0x12000`，`0x6000`）与单主槽位 `app`（`ota_0`，`0x2a0000`，`0xd50000`，13.3125 MiB）。该布局必须用 `build_ota_bundle.ps1` 与 `flash_and_test.ps1`（或 `flash_rodakos.ps1`）打包刷写，严禁在根目录直接运行 `idf.py flash` 或 `idf.py app-flash`。
- **直刷双槽布局（`partitions_4m_ab.csv`，无屏板型与 4 MiB 产品）**：保留 `nvs`（`0x9000`，`0x6000`）、`otadata`（`0xf000`，`0x2000`）、`phy_init`（`0x11000`，`0x1000`）、对称双槽 `ota_0`（`0x20000`，`0x1d0000`，1,900,544 B）与 `ota_1`（`0x1f0000`，`0x1d0000`，1,900,544 B），以及 `coredump`（`0x3c0000`，`0x10000`）。8 MiB 与 16 MiB 模组还可在 `products/<product>/sdkconfig.defaults.user` 或 RodakOS Studio 中选用 `partitions_8m_ab.csv` 或 `partitions_16m_ab.csv`。Direct A/B 无线升级直接上传 `build/<target>/rodakos.bin`。

## 环境准备

- 默认旗舰目标：`rymcu_bigsmart`（`esp32s3`，16 MiB Flash，默认串口 `COM3`）
- 基线工具链：ESP-IDF 6.0.2 及其 `$IDF_PATH/tools/tools.json` 指定的推荐 Xtensa 与 RISC-V GCC 工具链

在每个 PowerShell 会话中激活一次仓库本地环境脚本：

```powershell
. .\activate_idf.ps1                 # 优先激活已安装的 6.0.2 基线
. .\activate_idf.ps1 -Version v6.0.2 # 显式锁定 v6.0.2
. .\activate_idf.ps1 -List           # 列出本机已安装版本
```

激活脚本依次扫描 `C:\esp\<vX.Y.Z>\esp-idf\`、读取 `C:\Espressif\tools\eim_idf.json`，并回退到 `$env:IDF_PATH`，再按所选 ESP-IDF 的 `tools/tools.json` 注入推荐工具路径。激活后，`idf.py` 已位于 `PATH` 且 `$env:IDF_PATH` 指向 ESP-IDF 6.0.2，仓库脚本（`build_rodakos.ps1`、`generate_board_config.ps1`、`build_ota_bundle.ps1`、`flash_and_test.ps1`、`flash_rodakos.ps1`）无需依赖系统全局 `*PowerShell_profile.ps1` 即可直接运行。

核验当前环境：

```powershell
echo $env:IDF_PATH
idf.py --version
```

各归属组件清单（`components/*/idf_component.yml` 与 `rodakos_modules/*/idf_component.yml`）声明了由 `tools/check_dependency_pins.py` 强制校验的 21 项单归属托管依赖版本。`dependencies.lock` 记录完整解析依赖图并纳入评审，升级依赖必须显式提交，不得在板级配置生成时顺带漂移。根 `CMakeLists.txt` 在依赖解析后于构建目录内生成受检源码补丁，所有生成器均校验上游源码摘要并拒绝未评审漂移，切勿手工修改 `managed_components/`。详见[依赖维护](dependency-maintenance.md)。

## 首次构建、多板卡与产品构建

在默认 `build/` 目录构建旗舰 BigSmart 目标：

```powershell
. .\activate_idf.ps1
.\build_rodakos.ps1
```

在隔离目录 `build/<board>/` 构建 4 MiB 无屏开发板：

```powershell
.\build_rodakos.ps1 -Board rymcu_esp32_devkitc -Isolated
.\build_rodakos.ps1 -Board rymcu_esp32c3_devkitm_1 -Isolated
.\build_rodakos.ps1 -Board rymcu_esp32s3_devkitc_1 -Isolated
```

在隔离目录 `build/<product>/` 构建声明式产品：

```powershell
.\build_rodakos.ps1 -Product esp32s3_devkitc_psram_node
.\build_rodakos.ps1 -Product env_display_node
.\build_rodakos.ps1 -Product esp32_oled_button_node
```

传入 `-Isolated`（板型构建）或 `-Product`（产品构建）后，每个目标都会在 `build/<target>/` 下维护独立的 `sdkconfig` 与 `dependencies.lock`，也可传入 `-BuildDir` 指定其他隔离目录，根目录 `dependencies.lock` 保持不变。

**切换板型前请先保存根目录 `sdkconfig` 的本地改动。** Board Manager 会将该文件移至 `components/gen_bmgr_codes/sdkconfig.bmgr_board.old`，后续重新生成时可能清空该共享目录。同一工作树内每次只构建一个目标。

每次全新构建都会先清空对应输出目录。默认 BigSmart 构建会清空整个 `build/`（包括其下的其他隔离目标子目录）；如需保留其他目标产物，请改用 `-Board rymcu_bigsmart -Isolated`，并在打包或刷写时向 `build_ota_bundle.ps1`、`flash_and_test.ps1` 或 `flash_rodakos.ps1` 传入 `-BuildDir build/rymcu_bigsmart`。

`build_rodakos.ps1` 按以下 5 步执行：

1. 核验 ESP-IDF 6.0.2 环境、目标芯片编译器、分区表文件与默认配置层。
2. 清理目标构建目录。
3. 调用 `generate_board_config.ps1` 执行 Board Manager 生成、路径归一化与 `idf.py reconfigure`。
4. 检查 `components/gen_bmgr_codes/CMakeLists.txt` 与 `<buildDir>/rodakos_selected_board.cmake`。
5. 调用 `idf.py build` 编译所选目标。

### Board Manager 配置生成与保护诊断

`generate_board_config.ps1` 支持 `-Board`、`-Product`、`-Amend`、`-ValidateOnly`、`-BuildDir`、`-UserDefaults` 与 `-Isolated` 参数：

- 传入 `-Product` 时，脚本读取 `products/<product>/product.json`，自动加载其 `board`、可选 `"amend_dir"` 与可选 `"sdkconfig_defaults_user"`（且支持识别自定义 `CONFIG_PARTITION_TABLE_CUSTOM_FILENAME` 分区覆盖）。
- 传入 `-Amend <dir>`（或清单声明 `"amend_dir"`）时，脚本要求 `<dir>/board_amend.yaml` 存在，计算该目录全部文件的 SHA-256（记录为 `RODAKOS_AMEND_HASH`，无补丁时为 `none`），并向 `idf.py bmgr` 传入 `-a <amendDir>`。
- 重新生成前，只读保护诊断（`Board Manager guard`）核对三处共 8 项记录字段：`<buildDir>/rodakos_selected_board.cmake`（`RODAKOS_BOARD`、`RODAKOS_AMEND_HASH`、`RODAKOS_PRODUCT`）、目标 `sdkconfig`（`CONFIG_ESP_BOARD_NAME`、`CONFIG_IDF_TARGET`、`CONFIG_PARTITION_TABLE_CUSTOM_FILENAME`）以及 `components/gen_bmgr_codes/`（`gen_board_info.c` 板名与 `.rodakos_amend_hash`）。
- 任一记录值与当前所选目标不一致时，脚本打印 `Board Manager guard: <field> recorded '<old>', selected '<new>'`，并先清理陈旧的生成目录或构建目录再运行 Board Manager。
- 运行 `.\generate_board_config.ps1 -Board <board> -ValidateOnly`（或 `-Product <product> -ValidateOnly`）可在不激活 ESP-IDF、不改动任何文件的前提下静态校验板级清单、默认配置层与补丁目录。

BigSmart 手工等价命令：

```powershell
. .\activate_idf.ps1
.\generate_board_config.ps1
idf.py build
```

对隔离构建的 4 MiB 板型或产品，请向 `idf.py` 传入 `generate_board_config.ps1` 输出并写入 `build/<target>/rodakos_selected_board.cmake` 的相同 `-B`、`-DSDKCONFIG`、`-DRODAKOS_DEPENDENCIES_LOCK` 与 `-DRODAKOS_PRODUCT` 参数。

## 日常增量构建

完成板级生成后，日常修改 BigSmart 应用或服务源码可直接运行：

```powershell
. .\activate_idf.ps1
idf.py build
```

该命令在 `build/` 下编译主槽位 `ota_0` 镜像，不能用作 16 MiB Recovery 分区布局的首次刷机命令。

对隔离 4 MiB 产品执行增量重编译：

```powershell
idf.py -B build/env_display_node `
  -DSDKCONFIG=build/env_display_node/sdkconfig `
  -DRODAKOS_DEPENDENCIES_LOCK=build/env_display_node/dependencies.lock `
  -DRODAKOS_PRODUCT=env_display_node build
```

构建完成后立即通过 USB 或 UART 刷写 4 MiB Direct A/B 目标；若中途构建过其他目标，请先为当前目标重跑 `build_rodakos.ps1`，因为烧录命令可能从共享的 `components/gen_bmgr_codes/` 目录触发重编译：

```powershell
idf.py -B build/env_display_node -p COM7 flash monitor
```

## Recovery 与 OTA 打包（BigSmart 16 MiB）

激活 ESP-IDF 6.0.2 后，传入下方签名参数同时构建主应用与 Recovery，并生成交付升级包。

签名打包要求显式传入公私钥、Rodak 任务号以及与固件编译描述符严格一致的版本号。以下示例在构建主机本地使用开发测试密钥签名，私钥绝不写入固件或升级包：

```powershell
.\build_ota_bundle.ps1 `
  -SigningKeyPath C:\secure\ota-dev-private.pem `
  -VerificationKeyPath C:\secure\ota-dev-public.pem `
  -SigningTaskNo ota-20260928-001 `
  -SigningVersion 0.1.7 -DevelopmentPackage
```

使用生产信任根时，私钥保留在离线签名主机上：在构建主机传入 `-OfflineSigning` 与公钥生成待签请求，再按[生产环境 OTA 离线签名](production-signing.md)完成离线签署与合入。

开发测试密钥必须显式携带 `-DevelopmentPackage`，刷写该类测试包时也必须同步传入 `-AllowDevelopmentPackage`；两个开关均不会跳过签名校验或 Recovery 信任锚点比对。主应用与 Recovery 均在 CMake 编译期嵌入公钥指纹，传入 `-SkipBuild` 时脚本仍会校验已编译镜像内的公钥指纹并拒绝不匹配或未配置镜像。服务端清单接口必须返回 `manifestVersion: 2`、`signatureType` 与 `signatureValue` 以及原有 OTA 任务字段，旧版未签名包不能复用作签名版 Recovery 基线。

`build_ota_bundle.ps1` 构建前始终重新生成 Board Manager 组件（支持 `-BuildDir` 指定隔离主构建目录），防止陈旧的未跟踪生成文件混入发布包。首次有线迁移使用包内生成的 16 MiB 合并镜像；日常无线 Rodak OTA 仅上传 `rodakos.bin`，不上传合并镜像。

根目录 `idf.py flash` 与 `idf.py app-flash` 会误选 2.5 MiB `factory` 分区，严禁用于该布局。详见 [Rodak MQTT 与 SD Recovery OTA](mqtt-ota-sd-recovery.md)。

<a id="three-page-home-hardware-gate"></a>
### 三页桌面硬件门禁

下方命令中的 `$signing` 为包含上述四项签名参数的 PowerShell 哈希表（使用本次测试构建的新任务号与编译版本号）。

生产环境默认关闭的 `RODAKOS_HOME_HARDWARE_TEST_POPULATION` CMake 选项会补充隔离测试图标，直到主屏幕达到 25 个可见应用，并使用独立的 `home_hwtest` NVS 命名空间，避免图标编排测试污染正式 `home/layout` 数据。打包脚本会在 `manifest.json` 中标记该测试风味，未传入 `-AllowHomeHardwareTestPopulation` 时 `flash_and_test.ps1` 会拒绝刷写：

```powershell
idf.py -DRODAKOS_HOME_HARDWARE_TEST_POPULATION=ON reconfigure
idf.py build
.\build_ota_bundle.ps1 @signing -SkipBuild `
  -ImmutableRecoveryPackage .\build\packages\ota\<verified-package> `
  -AllowHomeHardwareTestPopulation
.\flash_and_test.ps1 -Port COM3 -VerifyOnly -AllowHomeHardwareTestPopulation
.\flash_and_test.ps1 -Port COM3 -NoMonitor -AllowHomeHardwareTestPopulation
```

完成硬件门禁测试后，必须关闭该开关并重新构建恢复普通生产风味，再将设备投入日常使用：

```powershell
idf.py -DRODAKOS_HOME_HARDWARE_TEST_POPULATION=OFF reconfigure
idf.py build
.\build_ota_bundle.ps1 @signing -SkipBuild `
  -ImmutableRecoveryPackage .\build\packages\ota\<verified-package>
.\flash_and_test.ps1 -Port COM3 -VerifyOnly
.\flash_and_test.ps1 -Port COM3 -NoMonitor
```

## 烧录与串口监视（BigSmart 16 MiB）

本节命令默认针对标准签名包；若刷写上节生成的开发签名包，请在每条 `flash_and_test.ps1` 命令（含 `-VerifyOnly`）后追加 `-AllowDevelopmentPackage`。

改写设备 Flash 前，先只读核验板端已安装的分区表与不可变 Recovery 是否与最新固件包一致：

```powershell
.\flash_and_test.ps1 -Port COM3 -VerifyOnly
```

该模式只回读并计算两处区域哈希，不写入任何字节，随后复位设备并退出。若摘要不一致，必须走下方显式 `-Erase` 首次迁移路径。

```powershell
. .\activate_idf.ps1
.\flash_and_test.ps1
```

默认路径面向已完成当前 Recovery 布局迁移的设备：它先回读校验板端分区表与不可变 Recovery，通过后仅将包内 `ota_data_initial.bin` 写入 `0xF000`、将 `rodakos.bin` 写入 `0x2A0000`，保留默认 `nvs`、独立 `ota_state` 日志、不可变 Recovery 与 `coredump`。

首次迁移至 Recovery 分区布局时，显式擦除并写入完整 16 MiB 合并镜像：

```powershell
.\flash_and_test.ps1 -Port COM3 -Erase -NoMonitor
```

两种刷写路径均使用 `--after no-reset`，在释放硬件复位前先独占打开串口并采集完整的 Recovery 到主应用交接过程。仅当全部启动健康标记与本地 OTA 确认标记均命中后，脚本才切换到交互式监视器；一旦失败或超时则直接返回非零退出码，不会触发二次复位。

自动化验收无需进入交互监视器时可传入 `-NoMonitor`：

```powershell
.\flash_and_test.ps1 -Port COM3 -NoMonitor
```

`-CaptureSeconds` 控制首次启动采集超时，默认值为 45 秒。可通过 `-Port` 指定其他串口：

```powershell
.\flash_and_test.ps1 -Port COM5
```

设备完成受检启动后，可在不复位设备的前提下挂载 ESP-IDF 串口监视器：

```powershell
idf.py -p COM3 monitor --no-reset
```

退出串口监视器快捷键：

```text
Ctrl+]
```

## 预期启动日志（BigSmart）

健康的 BigSmart 冷启动串口输出应依次包含以下关键标记：

```text
RodakOS: Starting RodakOS with Board Manager HAL
Board manager initialized
Touch input registered with cached polling
LVGL port initialized
BacklightAdapter: Backlight adapter initialized
Audio services ready - focus, assistant, and playback open codec on demand
Web file system ready - start from Settings when needed
Camera service ready - camera opens on demand
PhoneSystem: Starting Phone OS
HomeApp: Phone desktop ready with N apps
OtaUpdate: Local boot confirmation complete
RodakOS: RodakOS started successfully
```

其中 `N` 取决于 `rodakos_modules/rodakos_apps/apps/built_in_apps.cc` 在当前 Stage A/Stage B 配置下注册的可见内置应用数量。

## 固件构建产物

BigSmart 在 `build/`（或隔离目标在 `build/<target>/`）构建成功后输出以下核心产物：

- `build/bootloader/bootloader.bin`
- `build/partition_table/partition-table.bin`
- `build/rodakos.bin`
- `build/rodakos.elf`

历史签名实机包 `20261001-234748` 的主镜像体积为 6,897,584 字节（约 6.58 MiB），详见[外观包校验](appearance-verification.md)。当前源码基线、固件包摘要与各批次上板证据统一记录在 [OTA 发布就绪记录](ota-release-readiness.md)中；后续本地构建拥有各自的体积与哈希，不替代既有实机观测记录。BigSmart 的 `ota_0` 主分区容量为 13.3125 MiB，Recovery 镜像不得超出 2.5 MiB `factory` 分区；各 4 MiB Direct A/B 目标镜像必须装入 1,900,544 字节（`0x1d0000`）的 `ota_0` 与 `ota_1` 槽位。

## 跨分区统一安全刷写（flash_rodakos.ps1）

对于 Studio 隔离构建目录（`build/<board>/`、`build/<product>/`、`build/studio_<id>/`）以及 4/8/16 MiB Direct A/B 板卡与产品（`partitions_4m_ab.csv`、`partitions_8m_ab.csv`、`partitions_16m_ab.csv`），推荐使用 `flash_rodakos.ps1`（`rodakos_studio.ps1` 内部同样调用该脚本）：

```powershell
# 智能保留 NVS 增量刷写 + 首次启动标记核验（适用于 Direct A/B 或已迁移的 BigSmart）：
.\flash_rodakos.ps1 -BuildDir build/env_display_node -Port COM8 -Mode PreserveNvs -VerifyBoot
.\flash_rodakos.ps1 -BuildDir build/rymcu_bigsmart -Port COM6 -Mode PreserveNvs -VerifyBoot

# 仅刷新应用槽位的快速增量模式（要求板端 Bootloader 与分区表已匹配）：
.\flash_rodakos.ps1 -Product env_display_node -Port COM8 -Mode AppOnly -VerifyBoot

# 使用开发密钥打包隔离 BigSmart 构建并调用 flash_and_test.ps1 守卫刷写：
.\flash_rodakos.ps1 -BuildDir build/rymcu_bigsmart -Port COM6 -Mode SignedBundle -DevelopmentPackage
```

`flash_rodakos.ps1` 使用 `parttool.py` 解析 `<BuildDir>/partition_table/partition-table.bin`：遇到 `partitions_16m.csv` 构建时，先校验板端已安装的分区表与 `0x20000` Recovery 镜像头，通过后仅将 `rodakos.bin` 写入 `0x2a0000`（`app` / `ota_0`，绝不覆写 `0x20000` `recovery`）；遇到 Direct A/B 构建时，全程跳过 `0x9000`（`nvs`），并在板端 Bootloader 与分区表已匹配时自动省去冗余引导写入。传入 `-Erase` 执行整片擦除前，脚本默认先将板端 `0x9000` NVS 自动备份至 `build/device-backup/`。

## 直接使用 esptool 刷写

早期单镜像布局曾可直接使用 `idf.py -p COM3 flash`。当前 16 MiB Recovery 布局首次有线迁移也可直接用 `esptool` 刷写包内合并镜像：

```powershell
python -m esptool --chip esp32s3 -p COM3 -b 460800 `
  --before default-reset --after hard-reset write-flash `
  0x0 build\packages\ota\<timestamp>\rodakos_sd_recovery_merged.bin
```

在已完成迁移的设备上，保留配网与设置参数的增量刷新必须先核验分区表与 Recovery，再仅写入 `otadata` 与主槽位。日常操作优先使用 `flash_and_test.ps1` 或 `flash_rodakos.ps1`，以自动完成前置校验与首次启动日志采集。

## 重置设备状态

如需主动清空 NVS 设置、Wi-Fi 凭据与 OTA 状态并恢复完整合并镜像，可运行：

```powershell
.\flash_and_test.ps1 -Port COM3 -Erase
```

仅在明确需要重置整机状态时使用该命令。

## 常见问题

有关 Board Manager 恢复、工具链核验、分区错误、触控轮询、SD 卡报错与运行时诊断的排查步骤，请参阅 [TROUBLESHOOTING.md](../TROUBLESHOOTING.md)。
