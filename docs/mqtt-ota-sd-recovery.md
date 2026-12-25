# Rodak MQTT 与 SD 恢复 OTA

> [English](en/mqtt-ota-sd-recovery.md)

RodakOS 使用 Rodak 统一 MQTT v2 引导流程上报设备遥测并协同执行 OTA。`OtaUpdateService`（`components/rodakos_cloud/phone_os/ota_update_service.h` 与 `components/rodakos_cloud/phone_os/ota_update_service.cc`）将候选镜像暂存、启动确认与持久化结果上报委托给 `OtaStagingBackend`（`components/rodakos_cloud/phone_os/ota_staging_backend.h`）。

## OTA 暂存后端

RodakOS 提供两种 OTA 暂存后端：

1. **SD 卡暂存 Recovery OTA**（`rodakos_modules/rodakos_storage/phone_os/ota_sd_recovery.h` 与 `rodakos_modules/rodakos_storage/phone_os/ota_sd_recovery.cc` 中的 `SdRecoveryOtaStagingBackend`）：用于 `rymcu_bigsmart` 等采用 16 MiB `partitions_16m.csv` 分区表的开发板。主固件先将候选镜像暂存到 SD 卡，再由不可变出厂 Recovery 应用将其刷入内部单槽 `ota_0`。
2. **Flash 直接 A/B OTA**（`components/rodakos_cloud/phone_os/ota_direct_ab.h` 与 `components/rodakos_cloud/phone_os/ota_direct_ab.cc` 中的 `DirectAbOtaStagingBackend`）：4 MiB Direct A/B 开发板（`rymcu_esp32_devkitc`、`rymcu_esp32c3_devkitm_1`、`rymcu_esp32s3_devkitc_1`）及使用 `partitions_4m_ab.csv` 的标准 `UserApp` 产品的默认后端。该分区表提供 `ota_0` 与 `ota_1` 两个 `0x1d0000`（约 1.81 MiB）应用槽位。该后端调用 `VerifyDirectAbOtaSignature` 校验 RSA-2048/SHA-256 v2 清单签名，经 `esp_ota_begin/write/end` 将数据块直接流式写入备选 OTA 分区，在 `ota_ab` NVS 命名空间中用交替的 568 字节 CRC32 记录（`ab_slot_a` 与 `ab_slot_b`）跟踪状态，并依赖 ESP-IDF 引导加载程序回滚（`CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y`）。

下文详述 `rymcu_bigsmart` 所用的 16 MiB SD 卡暂存 Recovery 分区布局与实机验证证据。

## 容量模型

16 MiB Flash 分区布局（`partitions_16m.csv`）如下：

| 分区 | 偏移 | 大小 | 用途 |
| --- | ---: | ---: | --- |
| `nvs` | `0x9000` | `0x6000` | 设备与应用配置 |
| `otadata` | `0xF000` | `0x2000` | 启动槽位选择与回滚状态 |
| `phy_init` | `0x11000` | `0x1000` | PHY 射频校准数据 |
| `ota_state` | `0x12000` | `0x6000` | 独立隔离的 OTA 恢复日志 |
| `recovery` | `0x20000` | `0x280000` | 不可变出厂 Recovery 镜像 |
| `app` | `0x2A0000` | `0xD50000` | RodakOS 主固件镜像（`ota_0`） |
| `coredump` | `0xFF0000` | `0x10000` | 崩溃转储诊断数据 |

主应用槽位容量为 13.3125 MiB。正式发布镜像应控制在 12.5 MiB 以下，为镜像校验及后续格式开销预留安全余量。10 MiB 应用镜像可正常容纳，16 MiB 应用镜像无法装入。

## 引导与 MQTT

权威身份模型与主人确认配网流程由 [Rodak AIoT v1](rodak-aiot-contract-v1.md) 定义。RodakOS 使用 `productKey = rymcu-bigsmart`、`protocol = rodak-aiot`，以及 Board Manager 独立的 `board.type = rymcu_bigsmart`。设备依次调用 `bootstrap`、`binding/request` 与 `binding/requests/{id}/status`；仅在状态达到 `confirmed` 或 `approved` 时服务端才返回访问令牌与统一 MQTT 配置。已绑定设备可凭持久化的密钥调用 `auth/token` 刷新令牌。旧版 `register`/`activate` 端点仅作为服务端兼容路径保留，不属于 RodakOS 标准配网序列。

设备将返回的访问令牌同时用作 MQTT 连接密码与 HTTP Bearer 凭据。响应负载支持 `unifiedMqtt` 与 `mqttConnectInfo` 两种 broker/topic 描述字段，缺省时回退到服务端源站与标准设备主题。AIoT 身份、MQTT 与实时语音配置在待提交标记保护下原子落盘；若写入中途复位留有未完成的候选配置对，启动流程会忽略该半成品并重新执行绑定或刷新。

RodakOS 将 MQTT 配置保存在 `unified_mqtt` NVS 命名空间中。WiFi 取得 IP 地址后，ESP-MQTT 建立连接，每 30 秒发布一次遥测，上报 `reported` 影子，订阅 `desired` 影子、OTA 通知、命令及 PC 状态主题，并启用 ESP-MQTT 自动重连。

在配备 Board Manager ADC 外设的开发板（含 `rymcu_bigsmart`）上，启用 `CONFIG_RODAKOS_BATTERY_ADC`（`components/rodakos_core/Kconfig.projbuild` 中 `depends on ESP_BOARD_PERIPH_ADC_SUPPORT`）后，`BatteryMonitor`（`components/rodakos_core/phone_os/battery_monitor.cc`）会编译 ADC 采样逻辑。当 ADC 读数有效时，遥测报文会携带板级 `battery` 电量百分比与 `charging` 充电状态。电池分压经板载 2:1 分压网络由 ADC2 CH0（GPIO11）采样；充电检测接在 ADC1 CH2（GPIO3），低于充电阈值时判定为充电中。若 ADC 读取失败，或在 `CONFIG_RODAKOS_BATTERY_ADC` 关闭且未注入 `BatteryStateProvider` 的开发板上，云端报文会直接省略 `battery` 与 `charging` 字段，绝不上报猜测值。`wifi_rssi`、`volume`、固件版本与健康计数器始终保留在常规遥测中。

未固定证书的旧版配置在局域网内使用明文 TCP（`mqtt://`）；严禁将 1883 端口暴露到可信局域网之外。已固定证书的可信服务器模式使用 MQTTS（`mqtts://`，默认端口 8883，详见 [可信服务器发现](trusted-server-discovery.md)）。

## OTA 状态机

```text
MQTT notify
  -> request HTTP download ticket
  -> request canonical manifest
  -> back up the running image to SD
  -> stream artifact to pending.bin.part
  -> verify size and SHA-256, fsync, rename to pending.bin
  -> atomically write the RSA signature to pending.sig
  -> persist pending in ota_state
  -> reboot into recovery
  -> verify SD image again
  -> esp_ota_begin/write/end into ota_0
  -> persist ready_to_boot and boot ota_0
  -> main app health confirmation
  -> persist confirmed
  -> MQTT connected confirmation
  -> promote SD backup and report HTTP result
  -> persist report_acknowledged
  -> clear the completed journal task
```

若新主固件在完成本地健康确认前复位，ESP-IDF 引导回滚路径会切回出厂 Recovery 镜像。Recovery 在触碰 `ota_0` 前先持久化 `restoring`，恢复备份镜像 `installed.bin`，再依次推进到 `rollback_ready` 与 `rollback_booting`。上述任一阶段断电后重启都会重新执行恢复或续接启动交接。恢复后的旧版主固件将回滚状态标记为 `confirmed`，并向 Rodak 上报任务失败。

本地应用健康与 Rodak 网络连通在设计上拆分为两道独立门禁。主固件完成本地服务与界面启动后即取消 ESP-IDF 引导加载程序回滚并持久化 `confirmed`；待后续 MQTT 连上服务端后再完成云端确认，将 `pending.bin` 晋升为已安装备份并上报成功。因此局域网临时断网不会触发正常固件误回滚，且在恢复联网前上一版 SD 备份始终保留可用。

本地确认成功后串口输出 `OtaUpdate: Local boot confirmation complete`。有线刷机脚本必须等到该标记出现后才可挂载交互式串口监视器，且监视器必须携带 `--no-reset`。若在该标记出现前复位处于 `PENDING_VERIFY` 状态的镜像，引导加载程序会在下次启动时将其判定为启动中止并触发回滚。

结果上报在遇到传输错误时采用带上限的指数退避重试。遇到终态 4xx 业务拒绝时立即结束本地任务，防止单个服务端已缺失任务永久阻塞后续 OTA。收到 HTTP 确认响应后，设备先持久化 `report_acknowledged` 再清理临时文件，确保清理重试绝不重复发送已确认结果。Rodak 服务端同样幂等处理重复终态上报，覆盖 HTTP 响应丢失或确认后落盘前复位的边界窗口。

恢复日志与默认 NVS 隔离，以携带 schema 版本号、代次号与 CRC32 的交替 A/B 二进制块存储。Recovery 选取最新有效代次；若两份副本均无效则故障关闭（fail-closed），绝不擦除默认 NVS 或静默修补损坏的 OTA 日志。日志存储格式 v1 及其阶段码、记录长度与字段上限属于不可变 Recovery ABI 的一部分，常规 OTA 镜像必须保持写入 v1。若需升级日志格式，必须经有线刷机同时替换 Recovery 与主固件。发布包清单通过 `otaJournalSchemaVersion` 声明所需日志版本。

## OTA 镜像认证

签名 OTA 采用 `manifestVersion: 2`、`signatureType: "rsa2048-sha256"` 以及固定 512 个小写十六进制字符的 `signatureValue`。签名算法使用 RSA-2048 PKCS#1 v1.5，签名输入为以下 UTF-8 文本行（含末尾换行符）的 SHA-256 摘要：

```text
rodakos-ota-v2
rymcu-bigsmart
ota_0
rsa2048-sha256
<taskNo>
<version>
<fileSize as an unsigned decimal integer>
<lowercase SHA-256>
```

任务号与版本号字段拒绝控制字符、超出日志长度上限的字符串及内嵌换行符；文件大小必须为整数且不超过 `ota_0` 容量。主固件在备份当前运行镜像或下载候选包前先校验清单签名，随后将 512 字节签名写入 `pending.sig.part`，确认刷盘关闭后原子重命名为 `pending.sig`，最后才持久化日志。暂存交接前会再次校验候选镜像与签名旁路文件（sidecar），在不改动日志 v1 布局与阶段码的前提下完成签名传递。

Recovery 在写入 `applying` 状态及调用 `esp_ota_begin()` 前，会完整重验签名与候选镜像文件。若在 `pending` 阶段验签失败，直接记录失败并保持 `ota_0` 原封不动；若在恢复中断的 `applying` 阶段验签失败，则回写已安装备份（因为前一次启动可能已擦除主槽位）。刷写循环会对实际写入 Flash 的字节流实时重算哈希，一旦发现篡改或不一致即在 `esp_ota_end()` 放行前中止。回滚校验使用锚定在内部 Flash 日志中的备份哈希，仅篡改 SD 卡文件无法替换该可信哈希。

主固件与 Recovery 构建均通过 `-DRODAK_OTA_PUBLIC_KEY=<PEM 绝对路径>` 注入公钥，仅在固件中嵌入 RSA-2048 公钥及其 SHA-256 指纹。未配置公钥的开发构建虽可正常启动，但会拒绝一切签名 OTA，源码树内不存在任何默认开发信任根。私钥必须保存在仓库之外；开发期生成的测试密钥仅可放在 gitignore 忽略的构建目录中，绝不具备生产放行资格。

`tools/sign_ota_manifest.ps1` 会先核验私钥与 `VerificationKeyPath` 公钥匹配，再校验实际镜像字节、签发元数据并复核签名结果。打包脚本要求主固件与 Recovery 嵌入相同的信任指纹、编译版本与应用版本一致、签名有效且不含任何故障注入标记。Rodak 清单端点下发的 `taskNo`、`version`、文件大小、校验和及签名必须与签名输入完全一致；更换任务号必须重新签名。Rodak 经 `server:attachOtaTaskSignature` 按任务挂载签名，绝不为未签名的 v2 任务下发通知。该完整接口已在 099 实机 OTA 中验证通过。

尽管日志 ABI 仍为 v1，首次启用签名校验仍必须经有线刷机迁移 Recovery；早期未集成验签的出厂 Recovery 无法单靠主固件 OTA 获得验签能力，后续密钥轮换同样需要有线迁移 Recovery。迁移前请保存经校验的整片 Flash 备份。任何时候都不得仅凭清单版本号推断镜像可信。

发布级故障注入测试见 [OTA 发布就绪记录](ota-release-readiness.md)。软件复位仅能验证状态机断点续接，无法替代断电场景下的文件系统与 Flash 物理行为验证。

<a id="mqtt-worker-resources"></a>
## MQTT Worker 资源

MQTT 服务在本地语音唤醒监听启动前预留一个 8 KiB 内部 SRAM worker 任务。引导认证、凭据刷新、建连初始化与下行消息处理共用该 worker，遥测定时器仅负责投递调度标记。由于 NVS 读写要求任务栈位于内部 SRAM，该 worker 必须常驻内部 RAM。下行消息采用带溢出诊断的 8 槽位队列，建连与刷新事件使用独立合并标记；`PUBACK` 处理留在 MQTT 回调线程内完成，防止等待确认的 worker 自锁阻塞回执投递。

仅凭获取 WiFi IP 地址不足以证明 MQTT 已恢复。验收时必须核对串口 `Unified MQTT connected`、下行 PC 状态、Rodak 服务端新增的建连/影子事件以及至少两条遥测上报。早期按事件动态创建 6 KiB 任务的设计在已保存 WiFi 联网后、内部最大连续空闲块仅剩 5 KiB 时会静默分配失败；现行实现会显式记录 worker 预留失败与栈高水位线。通过此项检查仍不代表 OTA 独立下载/上报任务或开启 AEC 时具备足够内存余量。

实测可信 TLS 握手在原 6144 字节 worker 栈上消耗了 5244 字节，仅剩 900 字节余量。升级为 8 KiB 内部 SRAM worker 后恢复了 NVS 与 TLS 共存所需的栈安全边际。该 worker 与 ESP-MQTT 自身的 6 KiB MQTTS 任务相互独立，后者最小剩余栈由 SDK 回调单独记录。在这块 320 像素宽度的开发板上，将双缓冲 RGB565 显示 DMA 缓冲区由 40 行缩减为 24 行，共释放了 20 KiB 内部 RAM。

主固件关闭了 `ESP_WIFI_IRAM_OPT` 与 `ESP_WIFI_RX_IRAM_OPT`，将共享 SRAM 归还给运行时动态分配。静态 WiFi TX 缓冲区保持 8 个，RX 缓冲区与接收 BA 窗口维持适配 PSRAM 的容量。该配置属于吞吐量与内部内存之间的工程取舍，不影响无线协议兼容性。

采集串口日志时必须保留 `MQTT health` 行中的内部堆空闲量、DMA 空闲/最大连续块以及 worker 栈余量。即便将 Mbed TLS I/O 缓冲区放入 PSRAM，硬件 SHA/AES 驱动仍需从内部 DMA 内存分配上下文或反弹缓冲区；一旦出现任何密码学内存分配失败，即便仍有部分遥测到达，稳定性验收也立即判为无效。`battery` 与 `charging` 已在 `rymcu-bigsmart` 物模型中声明为只读属性，擅自附加其他未声明遥测字段会触发 Rodak 校验告警。

串口日志同时出现 `Unified MQTT connected`、下行 PC 状态、至少两条遥测上报及一次 `reported` 影子，且保留 `MQTT health` 内部空闲堆、最大块与 worker 栈余量记录时，MQTT 资源门禁方为通过。该门禁不涵盖 OTA 下载/上报任务、活跃 AEC、凭据轮换或峰值吞吐下的内存余量。

## 构建产物

激活 ESP-IDF 环境后执行：

```powershell
. .\activate_idf.ps1 -Version v6.0.2
.\build_ota_bundle.ps1 -SigningKeyPath C:\secure\ota-private.pem `
  -VerificationKeyPath C:\secure\ota-public.pem `
  -SigningTaskNo <rodak-task> -SigningVersion <compiled-version>
```

每次构建发布包前，脚本都会重新生成 Board Manager 组件代码，杜绝陈旧生成代码混入 Recovery 或 OTA 产物。

打包产物包含：

- `rodakos_sd_recovery_merged.bin`：整整 16 MiB 的首次有线迁移整片镜像，从偏移 `0x0` 刷写。
- `rodakos.bin`：常规 Rodak OTA 升级包唯一上传的主固件镜像。
- `rodakos_recovery.bin`、引导加载程序与分区表：供工厂维修刷写使用。
- `manifest.json`（带签名认证的主镜像元数据）与 `ota-public.pem`（对应验签公钥）。

在此分区布局下严禁在仓库根目录直接执行 `idf.py flash` 或 `idf.py app-flash`：ESP-IDF 默认将这些目标指向 factory 分区，而根目录工程编译的主固件目标槽位是 `ota_0`。

## 首次迁移

旧版应用无法在运行态自行从早期 factory/storage 分区表迁移至新布局。请先备份必要配置，再通过有线连接整片擦除 Flash 并刷入合并镜像；整片擦除会按设计清空旧 NVS 与内部 FAT 文件系统数据。

## 安全边界

SHA-256 仅能检测传输或存储损坏，无法认证镜像发布者身份。未启用签名的阶段必须严格限制在可信局域网内使用；生产环境放行必须在 Recovery 调用 `esp_ota_begin()` 前强制校验应用镜像签名。

### 2026-10-12 端到端 Rodak OTA（098）

098 修复了阻塞真实 Rodak OTA 的三项缺陷。（1）设备收到 `ota/notify` 后，因内部 RAM 最大连续块仅 8,192 字节而无法分配 10 KiB 内部 RAM `ota_download` 任务栈，且调用方忽略了创建失败导致通知丢失；修复后将该任务栈移入 PSRAM，所有涉及 Flash 或 NVS 的步骤经任务通知唤醒 `app_main` 内部栈代理执行（静态预留 10 KiB 内部栈因破坏远程相机 8 KiB 门禁被否决）。（2）OTA HTTP 请求此前沿用 10 分钟有效期的 AIoT 访问令牌且从不续期，设备运行满 10 分钟后请求即返回 401；修复后每次请求前会提前续期临近过期的令牌，遇到 401 时先使旧令牌失效再刷新。（3）6 KiB `ota_report` 任务在 401 后刷新凭据时发生栈溢出；修复后改在内部主栈执行刷新，同时运行镜像备份至 SD 卡的耗时从约 225 秒降至 14 秒。常规构建包 `20261012-192434`（主镜像 SHA-256 `6750ed82…`）在开机约 20 分钟、初始令牌已过期的条件下经 Rodak 成功升级至 `dev.2`，任务状态 `succeeded`，全程零 401、零栈溢出、零崩溃（串口日志 SHA-256 `d7d2cdfb…`），远程相机仍保持 8,192 字节内部/DMA 最大连续块。098 结束后，Rodak 服务端 OTA 后 `firmwareVersion` 陈旧及缺少按任务签名接口两项问题仍待收口（由下文 099 解决），发布状态维持 **NO_GO**。

### 2026-10-12 Rodak 按任务签名与固件版本同步（099）

Rodak 服务端提交 `d7c41b3e` 与 `dd8bad4c` 补齐了 098 留下的两项服务端缺口。（1）此前 Rodak 仅在设备首次注册时写入 `firmwareVersion`；现改为直接读取遥测与上报影子已携带的 `firmware` 字段，使 OTA 升级、Recovery 回滚或有线重刷后无需重新注册即可更新设备固件版本记录。（2）由于 v2 签名覆盖创建任务时才分配的 `taskNo`，新增的 Rodak IPC `server:attachOtaTaskSignature` 接收 `tools/ota_security.py sign` 针对该 `taskNo` 签发的清单，核对任务号、版本号、大小与 SHA-256 与发布快照一致并用公钥验签后，将签名存入任务记录并合并进清单响应，私钥全程留在离线签名工具侧。未挂载签名的 `manifestVersion: 2` 任务保持 `pending`，Rodak 不为其发布 `ota/notify`，请求其清单则返回 HTTP `409`。

零手工改库的真实 OTA 验收在构建包 `20261012-194546` 上完成：任务 `ota_1791813228456_b1864b48` 未签名时被 Rodak 挂起；挂载并验签通过后任务启动，设备从 `0.1.2-dev.1` 升级至 `dev.2`，任务达成 `succeeded`，Rodak 根据遥测将 `firmwareVersion` 更新为 `dev.2`，串口日志零崩溃（串口 SHA-256 `a0b09508…`）。本次 OTA 开始前，Rodak 重启后的首条遥测也自动将 098 遗留的 `dev.2` 陈旧记录修正回实际的 `dev.1`。OTA 真实断电、并发 TLS/NVS 故障、生产密钥签发与八小时长稳门禁仍未关闭，发布状态维持 **NO_GO**。

### 2026-10-13 主固件侧 OTA 中断矩阵（100）

中断矩阵的全部 6 个主固件侧复位边界均在实机通过，每项边界独立执行一次按任务签名的真实 Rodak OTA（`dev.1` → `dev.2`，零数据库直写）。每轮试验均为单次触发的软件复位（`esp_restart`），非物理断电；全部任务最终均在 `dev.2` 上达成 `succeeded`，串口日志零崩溃。

| 试验编号 | 中断边界 | 实机结果 |
| ----- | -------- | ------ |
| m100a | `after_download_fsync` | 在 `dev.1` 上重启且不进 Recovery；配合下方服务端修复后重新接收重发任务并完成下载升级。 |
| m100b | `after_pending_sidecar` | 在 `dev.1` 上重启且不进 Recovery；本地尚无日志记录，重新接收重发任务并完成升级。 |
| m100c | `after_pending_journal` | 在 `dev.1` 上重启后恢复已暂存确认流程，随后切入 Recovery 刷入 `dev.2`。 |
| m100e | `after_boot_confirmation` | `dev.2` 首次启动在日志写入 `confirmed` 后复位；下次启动保留 `dev.2` 并完成结果上报。 |
| m100f | `after_result_http_ack` | Rodak 记录结果后设备复位；下次启动清理本地记录，Rodak 不重复计数。 |
| m100g | `after_report_acknowledged` | 落盘 `report_acknowledged` 后复位；下次启动清理已确认的日志项及签名旁路文件。 |

`m100a` 检出一项服务端缺陷：设备在写入本地 OTA 日志前复位会彻底遗忘该任务，而 Rodak 原本仅重发 `pending` 或 `notified` 任务，导致任务永久卡在 `in_progress`。修复后设备重新订阅时 Rodak 会重发进行中的任务（Rodak 服务端提交 `bfdbe0c2`）；对于本地已暂存、安装中或待上报的任务，设备侧日志仍会拒绝重复执行。

`m100d` 因 Recovery 重启时 USB 重新枚举导致串口采集提前断开、无完整证据而作废；采集工具现已支持自动重开串口，并由 `m100e` 完整复测同一边界。各轮串口日志 SHA-256：`m100a` 为 `218ee072…`、`m100a` 续接为 `c3d50adf…`、`m100b` 为 `eab4d51c…`、`m100c` 为 `e89d0c01…`、`m100e` 为 `2148e62e…`、`m100f` 为 `ff4ac133…`、`m100g` 为 `61bf3a77…`。测试结束后设备已恢复至常规 `dev.1` 包 `20261012-192434`。

双侧共用（Both）与 Recovery 侧边界在本轮后仍待测试（需专门刷入故障注入版 Recovery，而常规刷机脚本拒绝与不可变基线不一致的 Recovery）。下载、FAT 刷盘/重命名以及 Flash 擦写期间的真实物理断电仍需受控电源夹具验证。发布状态维持 **NO_GO**。

### 2026-10-13 Recovery 侧 OTA 中断矩阵（101）

全部 15 个双侧共用与 Recovery 侧中断边界均在实机通过，至此中断矩阵中所有软件复位行均已具备实机证据。每个边界均在测试机上使用临时故障注入版 Recovery 跑完一次按任务签名的真实 Rodak OTA（零数据库直写）。各轮试验均为单次软件复位而非物理断电，串口日志零崩溃。

- 试验开始前先用 `esptool` 完整回读并备份 2.5 MiB Recovery 分区；每轮试验擦除该分区、写入故障注入版 Recovery，并将 `ota_0` 恢复为常规 `dev.1` 包 `20261012-192434`，由 `esptool` 校验全部三个区域。
- 镜像刷写边界（`r101a`–`r101f`）：`after_applying_state`、`before_image_erase`、`after_image_erase`、`during_image_write`、`after_image_write` 与 `after_ready_to_boot` 各触发一次复位；重启后 Recovery 重新验签并重刷候选镜像（`after_ready_to_boot` 直接续接首次启动），6 项任务全部在 `dev.2` 上达成 `succeeded`。
- 日志 A/B 写入边界（`r101g`–`r101i`）：Recovery 在 `before_journal_set`、`after_journal_set` 与 `after_journal_commit` 触发复位；下次启动自动加载最新有效代次并完成升级，3 项任务全部达成 `succeeded`。
- 回滚恢复边界（`r101j`–`r101o`）：构造一个在 Flash 映射代码段翻转单字节、但保持文件大小、描述符及签名 SHA-256 清单合法的 `dev.2` 镜像，使其通过 SD 卡验签后在 `esp_ota_end` 阶段因 `ESP_ERR_OTA_VALIDATE_FAILED` 被拒并触发 Recovery 回滚。6 个恢复阶段复位点各复位一次，最终均成功恢复至 `dev.1`，Rodak 将每次任务记录为 `failed`，错误码 `RECOVERY_FLASH_FAILED`（“新固件启动失败，上一版本已恢复”）。试验前使用基线 Recovery 配合同一损坏包亦复现相同回滚。

试验全部结束后刷回基线 Recovery（`ffa412eb…`），回读整块分区与初始备份逐字节一致（SHA-256 `c69e24d6…`）；`flash_and_test.ps1 -VerifyOnly` 校验通过，设备运行常规 `dev.1` 包。各轮串口日志 SHA-256 见 [OTA 发布就绪记录](ota-release-readiness.md)。

下载、FAT 刷盘/重命名与 Flash 擦写期间的真实物理断电仍需受控电源夹具验证。发布状态维持 **NO_GO**。

### 2026-10-13 TLS/NVS 并发故障与远程相机期间 AES（102-104）

4 项单次触发的发布级故障注入在实机通过：OTA 下载中途 TLS 读取失败、凭据刷新期间 TLS 失败、OTA 日志已落盘但报错失败，以及 MQTT 凭据已落盘但报错失败。ESP-IDF 6 的 NVS 在调用 `nvs_set_*` 时即写入底层存储，`nvs_commit` 为空操作，因此“保存返回失败”在真实或注入故障下都可能对应“数据已写入但向调用方返回失败”。

本轮修复了三项固件缺陷：`kPending` 日志实际已写入但报错失败后设备停留在旧镜像直至重启（`e6502cd`）；随后内部 RAM 碎片化导致重试路径创建第二个 6 KiB 任务失败，现改为由重试 worker 在自身栈上直接执行交接（`00ffd9a`）；结果无法保存时的上报重试循环此前持 SD 锁无限等待，现限制在 2 分钟后停止（`e6502cd`）。

远程相机推流期间，硬件 AES 曾出现 316 次内存分配失败：WebRTC 在 PSRAM 内原地加密 SRTP，而 ESP-IDF 为非对齐 PSRAM 输出分配反弹缓冲区时默认占用内部 DMA RAM。提交 `3def20e` 改为从 64 字节对齐的 PSRAM 分配该反弹缓冲区；修复后持续 74 秒的远程相机推流实现零 AES 分配失败。

远程相机推流期间不支持 MQTT 重连：按设计，MQTT 断连会立即撤销视频流租约。远程相机运行期间触发语音唤醒时，内部空闲堆仅剩 3.3–3.5 KB、最大连续块 1,600 B，导致创建 WebSocket 任务失败；该相机并发内部内存缺陷在当时仍待修复，发布状态维持 **NO_GO**。

### 2026-10-14 语音优先于远程相机（105）

提交 `78a5c82` 在语音会话打开 WebSocket 传输前主动停止远程相机推流。远程相机推流期间内部最大连续块仅约 1 KB，无法启动语音 WebSocket 任务；新增的 `SetBeforeTransportCallback` 在录音采集启动后、传输连接打开前先行关闭远程相机流。

实机测试（`105a`、`105e`）中，停流耗时 320–440 ms，随后内部最大连续块回升至 6.1–6.6 KB，4 轮语音 WSS 全部建连成功，AES 分配失败、WebSocket 任务创建失败与崩溃均为零。

105 后仍留有一项碎片残留：紧跟在远程相机推流之后的首轮语音会话结束时，内部最大连续块停在 6,144 B 而未回到 8,192 B（一个 84 B 已用块切分了原 8 KiB 空闲段）。单独运行相机、单独运行语音（`105d`）或先语音后相机（`105e`）均无此残留。本地屏幕相机应用不在此范围内（按代码分析，本地相机独占音频焦点，语音唤醒无法抢占焦点，未在实机单独测试）。发布状态维持 **NO_GO**。

### 2026-10-14 远程相机后首轮语音会话的内存碎片残留（106）

切分 8 KiB 空闲段的 84 B 内存块定位为常驻任务 `wake_notify` 的 lwIP 线程级信号量：lwIP 在该任务首次写入 socket 时从内部 RAM 分配该信号量，并在任务存活期间一直持有。若首次写入发生在远程相机推流之后，当时碎片化的堆布局会使该 84 B 块恰好落在 8 KiB 连续段内部。

提交 `a75ecba` 在 `wake_notify` 启动时即调用 `netconn_thread_init()`，使该信号量在开机初始化阶段完成分配。实机验证显示，冷启动后依次运行远程相机与首轮语音会话，结束后内部最大连续块恢复至完整的 8,192 B（`106b`，修复前 `106a` 为 6,144 B）；继续追加两轮测试同样稳定保持 8,192 B（`106c`）。发布状态维持 **NO_GO**。
