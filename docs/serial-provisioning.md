# 串口配网

> [English](en/serial-provisioning.md)

本文定义用于配置 Wi-Fi 与设备云引导地址的串口配网通道（`components/rodakos_cloud/phone_os/serial_provisioning_service.h`、`components/rodakos_cloud/phone_os/serial_provisioning_service.cc`、`components/rodakos_cloud/phone_os/serial_console_transport.h` 与 `components/rodakos_cloud/phone_os/serial_console_transport.cc`）。该通道与运行时语音协议相互独立。只有在串口配网写入足以访问 Rodak 服务端接口的网络配置之后，设备绑定才会启动。AIoT 接口与凭据规则见 [Rodak AIoT v1](rodak-aiot-contract-v1.md)，实时语音线路格式见 [Rodak realtime voice v1](rodak-realtime-voice-contract-v1.md)。

## 范围

Rodak 是操作侧发送方，RodakOS 是设备侧接收方。配网请求携带的网络配置只包含：

- 写入既有 `wifi` NVS 命名空间的 Wi-Fi SSID 与密码。
- 写入既有 `device_cloud` NVS 命名空间（`prov_url` 键）的设备云引导地址。
- 可选经 USB 安装的 `server_trust` 证书、名称与身份标识。可信端点使用原子权威记录，而不是直接覆盖 `prov_url`。详见 [可信服务器发现](trusted-server-discovery.md)。

若设备尚未生成身份，携带绑定随机数的配网请求还可在 `device_cloud` 中初始化由设备自主生成的随机密钥。固件绝不从桌面端接收该密钥，也不会仅凭串口请求将设备标为已注册或授予云端访问权限。

MQTT 凭据、实时语音描述符、代理服务器参数与主题名称均不经串口下发。Wi-Fi 连通后，RodakOS 从已配置的标准 AIoT `bootstrap` 接口获取上述配置。

既有设置页继续支持传统配置与配对状态展示。安装服务器信任记录后，未经校验的手动地址修改无法替换该权威记录，必须走可信 USB 下发或带认证的服务发现。若 USB 请求携带另一台服务器的信任记录，RodakOS 会拒绝。要把已固定证书的设备迁往另一台服务器，须先在设备上执行 **设置 → 恢复出厂设置**（长按 IO10 键确认），在下次启动时擦除默认 NVS 分区。

### NVS 命名空间归属

界面与服务名称为 **设备云（Device Cloud）**，持久化 NVS 命名空间为 `device_cloud`（不是 `cloud`）。相关命名空间如下：

| 命名空间 | 写入或刷新的键 | 来源 |
| --- | --- | --- |
| `wifi` | `ssid`、`password` | 串口配网请求 |
| `device_cloud` | `prov_url` | 串口配网请求 |
| `device_cloud` | `server_pinned`、`server_auth` | 显式 USB 信任下发与带认证的候选晋升 |
| `device_cloud` | AIoT 身份与配对状态 | 设备自主发起的绑定流程 |
| `realtime_voice` | 标准端点与音频限制 | AIoT `bootstrap` / 令牌响应 |
| `unified_mqtt` | 代理地址、凭据与主题键 | `bootstrap` 响应 |

在未固定服务器证书的传统配置下，修改 `device_cloud/prov_url` 会在下次 `bootstrap` 前清空缓存的 `realtime_voice` 与 `unified_mqtt`。规范化地址未变化时，配网刷新保留已注册/已激活的设备身份，只刷新传输层凭据。不同源地址则构成明确的迁移边界，需由操作员显式选定可信引导地址；变更后，RodakOS 使用既有设备密钥向新源地址重新申请配对，不会自动发现或授权其他源地址。

安装 USB 证书固定记录后，设备只允许发现同一可信权威：HTTPS、MQTTS 与 WSS 均使用该证书与固定主机名。已绑定设备在晋升候选路由前，先在 TLS 上用既有密钥完成认证；认证被拒不会触发重新配对。固定名称解析可处理常规 IP 变更，有界 DNS-SD 查询可定位变更后的 HTTPS 端口，但固件目前尚未逐一探测多个 A/AAAA 候选地址。跨网实机切换、显式损坏信任恢复与硬件断电验收仍是 [可信服务器发现](trusted-server-discovery.md) 中的待闭环项。串口请求字段绝不接受 MQTT 与语音凭据。

固件不提供 `cloud bootstrap set` 或 `wifi provision` 这类文本命令，配网只接受下文的 `RODAK_PROVISION_V1` 帧行。上表中的命名空间仅描述持久化结构。独立的运行时应用启动命令（`RODAK_APP_LAUNCH_V1`）不读写配网状态。

## 线路格式

当前实现采用带显式帧前缀的换行分隔 UTF-8 JSON：

```text
RODAK_PROVISION_V1 {"ssid":"...","password":"...","bootstrap_url":"..."}\n
```

设备每行回复一条 JSON 结果。由于 ESP-IDF 日志输出与配网数据流共用串口控制台，主机端还必须能识别同一数据包或同一行中紧邻日志前缀的帧标记。

配网服务启动后会立即输出 `RODAK_PROVISION_READY {"version":1,"server_trust":1}`，此后约每 5 秒重复广播一次。发送传统配网请求前，主机必须等待该标记（纯文本 `RODAK_PROVISION_READY` 也可接受）。携带 `server_trust` 的请求要求设备明确声明数值能力 `server_trust:1`；桌面端不得向可能忽略未知 JSON 字段的旧固件发送该请求。配网服务通过板级串口控制台上的 `SerialConsoleTransport`（USB Serial/JTAG、UART 或双路 UART + USB Serial/JTAG）收发数据，不会在已被占用的端口上重复安装驱动。配网会话期间不得在同一控制台启动 ESP-IDF REPL 或其他读取器，否则两个读取器会争抢同一 RX 输入流。

```text
RODAK_PROVISION_RESULT {"ok":true,"deviceKey":"44:1b:f6:c3:b4:30"}\n
```

在操作员授权的自动绑定流程中，Rodak 可附带可选字段 `binding_nonce`（32 字节随机数，编码为正好 64 个十六进制 ASCII 字符）。若随机数格式非法，固件在修改 Wi-Fi 或云端配置前直接拒绝。校验通过后，固件确保 AIoT 配对所用的随机设备密钥已落盘，并在成功响应中附带 `bindingProof`。不带该字段的请求保持兼容，响应不含 `bindingProof`。

```text
bindingProof = lowercaseHex(HMAC-SHA256(
  key = SHA256(UTF8(deviceSecret)),
  message = ASCII(binding_nonce)
))
```

HMAC 密钥为 32 字节原始摘要，而非十六进制字符串。计算证明时保留随机数原始大小写。随机数与证明均不写入 NVS，长期设备密钥也绝不经串口返回。每个随机数仅绑定单次桌面端配网尝试：Rodak 不得仅凭 MAC 地址批准绑定，也不得把先前成功的证明复用于后续尝试。

密钥初始化会区分“NVS 键不存在”与“读取/类型/长度错误”，遇到错误时立即中止，不覆盖已存身份。串口保存云端配置并生成证明期间，持有与配对及解绑相同的刷新锁；若后台云端刷新正在运行，配网立即返回可重试错误，不会阻塞至超过串口响应时限，Wi-Fi 改动则循常规事务失败路径回滚。

错误响应使用稳定错误码，不回显凭据：

```text
RODAK_PROVISION_RESULT {"ok":false,"error":"invalid_bootstrap_url"}\n
```

接收方必须拒绝超长帧、格式损坏的 JSON、值内含控制字符的字段、未知协议版本，以及非 `http` / `https` 协议的地址。引导地址还要求主机名非空、端口合法（若有）且不含内嵌用户信息。接收方只接受标准路径 `/api/v1/aiot/devices/bootstrap`、纯 HTTP(S) 源地址或精确旧别名 `/xiaozhi/ota/`（自动规范化为标准 AIoT 路径），拒绝其他旧路径、查询串与片段。响应与日志绝不打印凭据。开放 Wi-Fi 网络允许空字符串 `password`；非空密码上限为 63 字节，SSID 上限为 32 字节。

2048 字节帧上限计入完整线路字节数，包括前缀、JSON 载荷与结尾换行符。LF 与 CRLF 均可识别；使用 CRLF 时两个换行字节均计入同一上限。拒绝超长行后，接收方丢弃直至行尾 LF 的剩余字节，随后正常接收下一帧。

## 运行时应用启动（`RODAK_APP_LAUNCH_V1`）

在包含 `PhoneSystem` 与 `rodakos_apps` 的固件（如 BigSmart）上，`PhoneSystem` 启动完成后，本地串口客户端可按精确应用 ID 或别名请求打开已注册应用：

```text
RODAK_APP_LAUNCH_V1 camera\n
```

服务经 `PhoneAppRegistry` 解析别名，并在 LVGL 线程排队执行导航。入队结果与完成结果分两行独立上报：

```text
RODAK_APP_LAUNCH_RESULT {"queued":true}
RODAK_APP_LAUNCH_COMPLETE {"ok":true}
```

未知应用标识或无法入队的请求返回 `queued:false` 的 `RODAK_APP_LAUNCH_RESULT`。入队成功后若导航失败，则返回 `ok:false` 的 `RODAK_APP_LAUNCH_COMPLETE`。该命令仅作本地连线诊断与控制通道，不授予额外应用权限。

<a id="030-bounded-navigation-admission"></a>
### 030 有界导航准入

`PhoneSystem::Start()` 在注册串口启动回调前，先于 PSRAM 预分配 4 个待处理请求槽位，并创建 1 个 30 ms LVGL 定时器。仅当系统启动成功后才注册回调。别名查找直接比对定型后的注册表，不分配临时归一化字符串；队列复制规范化应用 ID，不借用串口输入缓冲。长度超过 63 字节或包含 NUL 的 ID 直接拒绝。

生产者不再抢占 LVGL 锁，也不再按次动态分配 `lv_async_call` 请求。队列已满、未就绪或已关闭时直接返回 `queued:false`，不覆盖已入队任务，也不自动重试。定时器每次回调在 LVGL 线程最多派发 1 个请求；请求开始执行后即释放槽位，因此最多可同时存在 4 个排队请求与 1 个执行中请求。

`queued:true` 只代表准入成功，30 ms 周期不是完成时限：渲染、相机启停、前序请求及应用生命周期回调都可能延后实际执行。系统关停会取消排队请求并上报失败完成，已在执行中的请求则独立跑完。可恢复失败仅限于工厂创建/预分配失败，以及局部 UI 与定时器已成功销毁的 `OnCreate` 失败；宿主通过 RAII 恢复切换守卫。遇到未知生命周期异常或销毁失败时，固件直接中止，避免携带悬垂定时器用户数据继续运行（此时已准入请求可能不再输出完成行）。完成通知回调的异常在内部消化，不会重放请求。准入与导航成功始终严格区分。

Camera 应用的返回/桌面动作共用同一队列，被拒时弹出重试提示。其余应用与其他异步 LVGL 路径保持原有实现。启动时创建定时器仍走带配置断言的真实 LVGL 内存分配，本改动不承诺任意 UI 内存耗尽恢复。

028 批次实机出现的 `home queued:false` 仍记为独立历史故障（其后另行恢复），当时的原始日志无法区分 LVGL 锁超时与异步入队失败。030 真实 LVGL 主机用例验证的是新准入通道，而非复盘该历史根因或替代新一轮实机结果。详见 [030 任务退役与导航](task-retirement.md) 与 [导航主机测试覆盖](../tests/navigation_ui/README.md)。

## 事务规则

1. 修改 NVS 前先完整校验整条请求。
2. 在同一配网事务内保存 Wi-Fi 凭据与引导地址。
3. 每次接受配网请求（含相同引导地址的重复请求）均使缓存的实时语音与 MQTT 能力失效：传统模式直接清空缓存；可信模式暂存候选记录，并在认证晋升前屏蔽旧缓存。
4. 仅在 NVS 提交成功后返回 `ok:true`。
5. 用新保存的凭据启动或重连 Wi-Fi。
6. Wi-Fi 连通后，先等待成功响应完整排空至串口传输层，再调用云端刷新回调。若统一 MQTT 服务已在运行，回调会重启设备，防止在途旧 `bootstrap` 任务与 MQTT 发件箱跨越新配置边界。
7. 重启后调用设备云 `bootstrap`，持久化标准实时语音描述符与统一 MQTT 配置。

后续运行中若 MQTT 鉴权被拒，RodakOS 会直接刷新 `bootstrap` 凭据，无需经串口重新传入任何密钥。自 025 起，作用权威未变化时采用完整 SDK 客户端替换（含已连接客户端与非空发件箱）：撤销旧工作项、等待 SDK 停止并销毁，再按持久化凭据精确校验后挂载新客户端；初始化失败时转入离线重试，不重复发起已成功的 HTTP 刷新。权威变更或 SDK 停止未确认时仍保留重启隔离，显式串口配网也保留上述重启边界。回调代数、语音延后、失败上限与验证记录见 [MQTT 凭据刷新](mqtt-credential-refresh.md)。

残缺请求不得擦除既有可用配置。`bootstrap` 刷新失败时可保留上一份云端凭据；已接受的传统配网请求会清空旧凭据；可信配网请求保留既有身份与当前生效权威，但在候选记录完成认证前禁止使用旧缓存。

### 中断事务恢复

在执行第一处配网 NVS 写入前，RodakOS 先提交 `serial_prov/pending=true`。只有 Wi-Fi 凭据、引导地址与云端缓存失效全部提交完毕后，才清除该标记。若标记置位期间掉电，下次启动不会混用新旧字段，而是清空已存 Wi-Fi 凭据、恢复默认引导地址、使缓存的实时语音描述符与 MQTT 凭据失效，最后清除标记。

已安装服务器证书固定记录时，清理策略随之收紧：清空 Wi-Fi，但完整保留既有权威及其候选记录，绝不回退到明文默认地址；若信任记录无法读取，则保持恢复标记挂起并禁用所有云端传输。任何恢复写入失败都会保留该标记，确保下次启动继续重试同一保守清理。

该恢复机制有意要求操作员重新配网，防止半写入的 Wi-Fi 与云端组合连向服务器。标记清除之后发生的运行期错误（如实时断开 Wi-Fi 超时或发起连接失败）不会擦除已完整提交的新配置，下次正常启动可直接使用。

## 安全边界与控制台传输

串口链路假定为近端有线物理连接，并非带认证的远程管理信道。发送端必须要求操作员显式触发，并使用短生命周期的配网会话。设备不得回显 Wi-Fi 密码、MQTT 密码、JWT 或实时语音令牌。串口配网本身不授予设备云访问权：设备自主发起的配对申请仍须经所有者批准，才能领到 AIoT 访问令牌并启用 MQTT 与实时语音。仅当显式串口配网会话中的随机数与 HMAC 证明匹配待处理配对身份时，Rodak 才可自动批准该配对；否则仍须走屏幕短码确认。

`SerialConsoleTransport`（`components/rodakos_cloud/phone_os/serial_console_transport.h` 与 `components/rodakos_cloud/phone_os/serial_console_transport.cc`）直接复用板级 ESP-IDF 控制台 VFS，不额外创建串口接口，并按芯片与板级控制台配置选择三种后端：

- `kUsbSerialJtag`：用乐鑫环形缓冲驱动（4096 字节 RX 环、512 字节 TX 缓冲）托管 USB Serial/JTAG 控制台 VFS。无驱动硬件 RX FIFO 仅 64 字节，而配网 JSON 帧最长可达 2048 字节。配网 RX 以零等待方式直接读取驱动环形缓冲，不走 `/dev/console` 或 `stdin`，标准输出与日志则继续经同一 COM 口使用控制台 VFS。
- `kUart`：在无 USB Serial/JTAG 的纯 UART 开发板（如 `rymcu_esp32_devkitc`）上安装同样带 4096 字节 RX 环的 UART 控制台驱动，并将 UART VFS 挂载到该驱动。
- `kDualUartAndUsbJtag`：用于 `rymcu_esp32s3_devkitc_1` 等以 UART 为主控制台、同时具备 USB Serial/JTAG 的双口开发板，使用独立帧累加器轮询双通道，并将响应原路发回收到请求的通道。

若 USB Serial/JTAG 或 UART 驱动已被其他服务占用，RodakOS 拒绝强行接管。`serial_prov` 任务固定在安装驱动的同一 CPU 核上，确保关停时按 ESP-IDF 要求在同一核上排空并卸载驱动。

### 任务栈预算（PR #96）

`components/rodakos_cloud/phone_os/serial_provisioning_service.cc` 中的 `kProvisioningTaskStackBytes` 为 8192 字节。早期构建使用 6144 字节，在 `rymcu_esp32_devkitc`（ESP32 Xtensa LX6）首次下发 `server_trust`（涉及 NVS 解码、`ServerAuthority` 编码及嵌套 X.509 / PSA 公钥导入）时发生栈溢出。PR #96 将 `kProvisioningTaskStackBytes` 提升至 8192 字节（COM7 实测 `stack_min_free=1944 B`），并将 `sdkconfig.defaults.headless` 中的 `CONFIG_ESP_MAIN_TASK_STACK_SIZE` 从 8192 字节提升至 10240 字节。

## 设备绑定

绑定流程由设备主导，在 Wi-Fi 连通后启动，绝不经串口从 Rodak 复制密钥。

1. RodakOS 首次使用时生成随机设备密钥，先提交到 `device_cloud` 命名空间，再发往服务器。
2. 设备将身份信息 POST 至 `/api/v1/aiot/devices/binding/request`。成功响应返回申请 ID、申请令牌、8 位配对码、过期时间与可选状态，同时兼容小驼峰（camelCase）与下划线（snake_case）字段名。
3. RodakOS 持久化申请字段，并在设置页的设备云页面显示配对码，因此重启后可恢复同一申请，无需重新生成密钥或配对码。
4. 设备云刷新任务携带申请令牌轮询 `/api/v1/aiot/devices/binding/requests/{requestId}/status`。`pending` 状态下云端访问保持关闭。
5. 只有 `confirmed` 或 `approved` 状态才能消费状态接口返回的访问令牌与 MQTT 配置，并以事务方式落盘；未知状态值一律按拒绝（fail-closed）处理。
6. 申请过期（含状态接口返回 HTTP 404 或 410）时清空已存申请，供设置页发起新申请。被拒绝或被撤销（`revoked`）的申请显示为已拒绝，同样必须显式重新发起，绝不复用已拒绝申请启用云端访问。

申请令牌仅授权查询绑定状态；设备访问令牌在所有者批准后签发，用于已认证的设备业务操作。设置界面与日志均不显示任何令牌或设备密钥。

### 解除绑定

仅当 AIoT 配置完成后，设置页才提供 **解除设备绑定**。在 Wi-Fi 已连接状态下，RodakOS 携带当前设备访问令牌请求 `/api/v1/aiot/devices/binding/unbind`。仅在服务器批准解绑后，固件才清除本地 AIoT 访问状态、配对申请、MQTT 凭据与实时语音描述符；Wi-Fi 凭据与已配置的引导地址保留不变，便于操作员重新绑定同一设备。

若网络请求或服务端响应失败，RodakOS 保留本地凭据并提示失败；若服务端已解绑但本地 NVS 清理失败，设置页明确提示清理失败，要求重试或恢复，绝不谎报本地解绑成功。

### 绑定响应主机测试

`tests/app_model/device_pairing_protocol_test.cc` 在无 ESP-IDF 硬件环境下测试生产级配对响应解析器，覆盖标准 Rodak 响应信封、扁平响应、小驼峰与下划线别名、状态归一化、创建/状态必填字段、服务端拒绝、损坏 JSON 以及失败零半写。`tests/app_model/device_pairing_policy_test.cc` 独立验证仅 `confirmed` 或 `approved` 状态可启用设备云。

上述测试不替代 HTTP/NVS 集成夹具或实机门禁。后续集成覆盖应向 `DeviceCloudConfigService` 注入假 HTTP 传输与假 NVS 存储，验证跨服务重启的申请持久化、`pending` 到 `confirmed` 轮询、拒绝/过期重开、凭据事务提交及服务端批准后的解绑清理。

`tests/serial_provisioning` 基于主机端 Mbed TLS 编译生产级 URL/帧解析器、绑定证明实现与 `SerialConsoleTransport`。共 23 项测试（15 项帧与 URL、4 项绑定证明、4 项 `SerialConsoleTransport`），覆盖精确旧路径别名、非法 URL 边界、超长帧恢复、独立 HMAC 向量、随机数格式校验、区分大小写的随机数字节、跨设备/跨会话隔离，以及 USB-JTAG / UART / 双通道控制台路由：

```sh
cmake -S tests/serial_provisioning -B ~/.cache/rodakos-serial-provisioning -G Ninja
cmake --build ~/.cache/rodakos-serial-provisioning
ctest --test-dir ~/.cache/rodakos-serial-provisioning --output-on-failure
```

主机证明测试不驱动真实 USB/UART 硬件驱动、真实 NVS 落盘、HTTP 批准或设备重启，这些路径由集成实机门禁验证。

## Rodak 桌面端集成

Rodak 的串口实验室（Serial Lab）提供包含目标串口、Wi-Fi 凭据与引导地址的配网表单。操作员显式发起操作时生成全新随机数挑战，主进程仅针对本地运行中的服务端自动批准匹配的待处理配对申请。界面将“配置已写入”与后续“绑定已完成”区分展示，不暴露随机数、证明或设备密钥。

`.env` 辅助脚本保留为兼容路径：从本地忽略文件中读取 `WIFI_SSID`、`WIFI_PASSWORD` 与 `RODAK_BOOTSTRAP_URL`，经确认后下发。该脚本不触发服务端自动绑定批准，因此设备仍可能走常规屏幕短码确认流程。

服务端 `bootstrap` 接口仍是 MQTT 与实时语音能力的唯一权威配置来源，绝不接受桌面端配网流程传入的 MQTT 密钥。

## 验收标准

- 擦除 NVS 的全新设备接受合法配网帧并自动连上 Wi-Fi。
- 合法引导地址持久化落盘，重启后继续生效。
- 返回成功结果后，运行中的设备先等待结果完整排空至串口传输层，再触发云端刷新并执行一次设备自主重启。
- 格式损坏或超长帧不改动既有 NVS 内容。
- NVS 写入中途复位可在下次开机时检出，绝不带着新旧混杂的 Wi-Fi / 云端配置启动。
- 每次接受配网请求都会刷新陈旧网络与传输状态；已验证的既有绑定保持有效，鉴权被拒时绝不静默重新配对。
- 串口输出不含任何密码或令牌。
- Rodak 显示设备返回结果，并随后观测到设备的 `bootstrap` 请求与 MQTT 连接。

## 历史实机验收

以下早期门禁早于随机数 / HMAC 自动绑定扩展，用于记录当次实测确立的串口、`bootstrap` 与 MQTT 行为，不覆盖当前自动绑定证明、NVS 故障路径或后续新构建固件。

有线 BigSmart 门禁在板载 USB Serial/JTAG 端口上检验了保留设置的固件更新与串口配网。抓取的启动日志包含 `RODAK_PROVISION_READY`、成功的配网结果、Wi-Fi 地址以及 `Unified MQTT connected`，随后 Rodak 收到该设备的周期遥测，确认 `bootstrap` 与 MQTT 通路正常。

固件日志同时报告 MultiNet 已在 TDM 槽位 2（MIC2）加载且 `listening=1`。该轮测试现场无人说出唤醒词，因此这只代表唤醒引擎处于就绪监听状态，不代表真人语音唤醒验收通过。本地 MultiNet 门禁不依赖 Rodak 近场录音预设；音频夹具仅测试唤醒后的云端链路。

## 实机门禁记录

<a id="2026-10-06-hotspot-and-binding-proof-gate"></a>
### 2026-10-06 热点与绑定证明门禁

源码基线为 `b8d8f8a` 加本次串口配网改动，由 ESP-IDF 6.0.2 构建。开发签名包为 `build/packages/ota/20261006-225642`，任务 `serial-binding-20261006-001`，版本 `0.1.2-dev.1`，采用无故障注入且无桌面测试填充数据的常规应用配置。主镜像大小 7,015,312 字节，SHA-256 为 `ad93a118807ac909066d91229302d22fee46f9a16ccaf3da69cec835d9e7c7a3`；16 MiB 合并镜像 SHA-256 为 `0dffd4a47c53b45767157f23cdf4b735ec922dd0109d1d1ab91b6408e3935428`。

标准刷新命令 `flash_and_test.ps1 -Port COM3 -NoMonitor -AllowDevelopmentPackage` 保留了 NVS，并复用了经校验的不可变 Recovery 包 `20260930-231358`。`build/logs/first-boot-20261006-225704.log` 通过了 Recovery、主程序、桌面（Home）与本地 OTA 启动确认。

设备 `44:1b:f6:c3:b4:30` 接入 Windows 热点 `RodakOS-Lab`（2.4 GHz / WPA2），取得 `192.168.137.24`，标准引导地址为 `192.168.137.1:9080`（宿主机上行链路为有线以太网，未测 Wi-Fi 上行与热点并发）。Rodak 串口实验室校验设备密钥证明后，于 15:00:14 UTC 返回 `bound`；重复下发同一配置于 15:00:53 UTC 返回 `not_needed`，`tokenVersion` 保持 4 不变。两轮均观测到新的 MQTT 连接、已上报设备影子（Shadow）及至少两条遥测上报。恢复常规桌面端实例后设备正常重连。桌面测试主机留存了串口绑定实机日志与核验记录。

既有外观版本上报 `fallback/package_unavailable`（本轮未重新部署外观包，也未授予发布端信任）。该次门禁早于后续实现的 [可信服务器传输与 DNS-SD 发现通道](trusted-server-discovery.md)，未覆盖服务端密钥迁移、断电、配对拒绝、凭据轮换、生产签名及声学测试。

当期主机检查：Debug 与开启泄漏检测的 ASan/UBSan 下通过 19 项协议与证明测试，以及 278 项应用模型测试。真实 USB / NVS / HTTP / MQTT 通路由上述两轮实机测试支撑，单靠主机测试不足以证明。

### 2026-10-07 可信网络门禁

开发签名包 `20261007-010516`（任务 `trusted-server-tls-headroom-006`）在同一设备与热点上通过严格 COM3 门禁。两次可信 USB 刷新均返回 `not_needed`，保留既有设备 ID 与令牌版本 4，并各自建立新的 MQTTS 连接、同步当前影子及持续上报遥测。HTTPS / MQTTS 端口经 `9443/8883 → 9444/8884 → 9443/8883` 切换时，设备通过带认证的服务发现与受控重启自动找回，无需再次插 USB 配置或重新配对。

全程保持唤醒 `listening=1`、桌面与 OTA 正常启动，且 `main`、串口配网、MQTT 工作线程、MQTT SDK 与唤醒监控任务的实测最小剩余栈均不少于 1024 字节。门禁严查 panic、任务分配失败与密码学内存分配错误，全程零发生；串口任务在 6144 字节总栈下最小剩余 1904 字节（早于 PR #96 扩容至 8192 字节）。完整包标识与测量数据见 [可信服务器发现](trusted-server-discovery.md)。

这轮 5 分钟测试覆盖了保留绑定的串口刷新与同网段端口迁移恢复，未覆盖真实跨 Wi-Fi / 跨子网 / 跨 IP 切换、WSS 交互、长时烤机、独立 A/AAAA 探测、损坏信任硬件恢复及断电测试。另一项独立 HTTPS 错证门禁验证了设备在发出任何 HTTP 请求前即拒绝同名异钥服务器，并在切回真服务器后凭原绑定与原令牌恢复连接与遥测（详见 [可信服务器发现](trusted-server-discovery.md)），但该结果不自动代表重放、过期等其余协议负向用例已覆盖。

### 完整回归要求

测试配网前须使用保留 Recovery 的安全刷机流程，核对已安装的分区表与不可变 Recovery 镜像，并以 `--no-reset` 挂载串口监视器抓取完整启动与配网序列。

仅当按顺序观测到以下全部事件时，实机门禁才算通过：

1. 输出 `RODAK_PROVISION_READY`。
2. 返回成功的配网结果，且零凭据回显。
3. 完成 Wi-Fi 关联并发起已配置的 AIoT `bootstrap` 请求。
4. 完成所有者批准的设备绑定，或完成已绑定设备的令牌刷新。
5. 输出 `Unified MQTT connected`、上报设备影子并至少收到两条遥测上报。
6. 桌面（Home）正常启动并完成本地 OTA 启动确认。

在受控重启、中断的 NVS 事务、过期/被拒的配对申请以及服务端令牌轮换之后，需分别重复上述流程。这些检查仅覆盖串口 / AIoT / MQTT 持久化与恢复，不代表真人 MultiNet 语音唤醒或声学音质验收。
