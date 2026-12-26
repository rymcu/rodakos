# 可信服务器发现

> [English](en/trusted-server-discovery.md)

可信局域网传输建立在串口绑定基线 `7101282` 之上（核心实现位于 `components/rodakos_cloud/phone_os/server_trust.cc`、`components/rodakos_cloud/phone_os/server_trust_discovery.cc`、`components/rodakos_cloud/phone_os/server_trust_route.cc`、`components/rodakos_cloud/phone_os/server_trust_transport.cc` 与 `components/rodakos_cloud/phone_os/device_cloud_config.cc`）。它在宿主机 IP 地址变化时维持同一 Rodak 授权服务端身份：USB 有线通道建立信任锚点，mDNS 提供候选路由，TLS 认证每一次凭据发送目标。单独的 MAC 地址、明文服务器 ID 或签名 HTTP 随机数均不足以在发送设备密钥前认证服务端身份。

## USB 信任契约

固件在串口就绪行广播 `RODAK_PROVISION_READY {"version":1,"server_trust":1}`。桌面端必须先观测到 `server_trust:1`，才可在常规 `RODAK_PROVISION_V1` 帧中附带如下可选对象：

```json
{
  "server_trust": {
    "version": 1,
    "server_id": "<lowercase SHA-256 of certificate SubjectPublicKeyInfo DER>",
    "tls_name": "rodak-<first 16 server_id hex characters>.local",
    "ca_pem": "-----BEGIN CERTIFICATE-----\n...\n-----END CERTIFICATE-----\n"
  }
}
```

整帧维持 2048 字节上限，其中 `ca_pem` 证书上限为 1536 字节，其余字段与 JSON 转义开销也必须一并装入整帧限制内。固件仅解析单张 X.509 证书，核对其 SubjectPublicKeyInfo DER 的 SHA-256 摘要，并强制要求确定性的 `tls_name` 完全一致。服务端私钥绝不离开 Rodak。

`bootstrap_url` 必须采用规范稳定主机名 `https://rodak-<id-prefix>.local:9443/api/v1/aiot/devices/bootstrap`。在固定信任（Pin）模式下，固件拒绝纯数值 IP 地址、明文 HTTP、其他主机名以及与既有记录冲突的服务器指纹。不带扩展字段的旧版 `READY` 标记仍允许不携带 `server_trust` 的传统配网帧。USB HMAC 挑战响应继续作为独立的设备对桌面端绑定证据。

首次经 USB 写入信任锚点代表操作员显式信任当前所选工作区，并不从密码学上追溯证明此前运行无认证 HTTP 端点的是哪台服务器。已绑定设备仅在该新固定的 TLS 通道上校验既有设备密钥；一旦认证被拒，绝不自动发起替换配对。

## 持久化与恢复

`device_cloud/server_auth` 是单条带容量上限与版本号的 JSON 记录，内含 `active` 与 `pending` 两个端点槽位。第 3 版格式将两者共用的信任锚点提取到根对象只存一份，每个端点各自保留规范逻辑 URL、`requires_bound_identity` 以及经认证的数值连接地址 `connect_address`（为空时走常规主机名解析）。读取器向下兼容第 1 版和第 2 版记录（含每端点独立携带信任对象的旧格式），写入则统一输出第 3 版；若 `active` 与 `pending` 指纹不一致，编码器在合并根信任对象前即拒绝写入。序列化文本上限为 3999 字节（另加 NVS 结尾 `NUL`），且新记录必须完整满足容量要求后才会替换旧值。USB 信任帧保持第 1 版不变，既有设备密钥与注册标记继续存放在原 NVS 键下。USB 仅暂存 `pending` 候选而不覆盖上一条 `active` 端点；在 USB 候选待晋升期间，缓存的 MQTT 与语音连接能力暂停使用。

对于已绑定设备，候选端点必须先完成 TLS `/auth/token` 令牌换取并拿到完整合法的安全传输描述符，才可晋升为 `active`；未绑定新设备则可在该固定证书的候选端点上走完主人确认配对流程。受保护的凭据事务依次写入待提交屏障、MQTT/语音缓存、新授权记录，最后落盘完整身份标记。MQTT 缓存附带“服务器 ID + 逻辑 URL + 数值路由”复合校验键，键值不匹配或半途中断的缓存无法生效。若认证失败或候选探测耗尽，设备保留原有 `active` 授权记录；若持久化写入失败，则尽力回滚上一版记录与缓存，并在无法确认回滚结果时上报状态不确定。

一旦写入第 2 版记录，仅支持第 1 版的构建包 `20261007-010516`（006）及更早版本在读取该记录时会按故障关闭（fail-closed）策略拒绝上线；一旦写入第 3 版记录，仅支持到第 2 版的 007/008 包同样会故障关闭，不能作为回退包使用。遇到升级回退问题时必须保留 NVS 与不可变 Recovery，从支持当前存储版本的源码修复重编后按保留 NVS 流程刷机；擦除 NVS 强行兼容旧包会丢弃设备绑定，不属于受支持的迁移路径。

固件在写入首条授权记录前先提交 `device_cloud/server_pinned`。该标记置位后，若授权记录缺失、格式损坏、超长或读取失败，固件一律故障关闭，绝不退回明文 HTTP。受绑定身份约束的读取同样严格：密钥缺失或 NVS 读取报错时绝不生成新的替代设备身份。

中途中断的串口配网仍会清空 WiFi 配置以防新旧配网数据混杂，但会完整保留已安装的服务器信任锚点，绝不用明文默认配置覆盖既有指纹；若信任记录本身不可读，则保持待恢复挂起状态。真实硬件断电与 Flash 存储损坏恢复属于独立的验收门禁。

每当 USB 暂存新授权记录，或经认证的局域网发现更新了端点或数值路由时，运行态 `cloud_generation` 代次即递增；现有的语音、OTA 与外观（Appearance）快照在发起后续请求前均须核对当前代次。局域网自动发现绝不篡改已固定的服务器指纹。经服务端显式批准的解绑操作仅清空设备凭据并保留可信服务器锚点，允许设备随后在同一可信服务端重新完成主人确认配对。

## 发现与传输

在尚未认证数值路由前，固件通过 lwIP `.local` 解析器解析稳定主机名建立连接。若已保存的 HTTPS 端点或数值路由建连失败，已绑定设备通过锁定版本的 `espressif/mdns` 1.14.0 组件查询 `_rodak._tcp`。mDNS 服务随 WiFi 适配器一同启动并在运行期内常驻：首次联网前先设置 STA DHCP 主机名，并以实例名 `RodakOS` 注册同名 mDNS 主机 `rodakos-<STA MAC 末三字节>.local`。应答器跟随 STA `GOT_IP`/`LOST_IP` 状态切换，服务发现查询直接复用同一实例。在 BigSmart 等带 PSRAM 的开发板上，mDNS 任务栈与记录池均从 PSRAM 分配（`CONFIG_MDNS_TASK_CREATE_FROM_SPIRAM`、`CONFIG_MDNS_MEMORY_ALLOC_SPIRAM`），常驻运行不会挤占 WebRTC 与 TLS 所需的约 5 KB 内部 RAM；在无 PSRAM 的 4 MiB 无屏开发板上，`sdkconfig.defaults.headless` 显式改由内部 RAM 分配（`CONFIG_MDNS_TASK_CREATE_FROM_INTERNAL=y`、`CONFIG_MDNS_MEMORY_ALLOC_INTERNAL=y`）。若 mDNS 启动失败，固件仅记录告警，WiFi 与已保存路由照常工作。设备自身主机名不参与服务端信任判定，也不充当任何认证凭据。

单次 mDNS 查询超时为 1500 ms，最多接收 8 条结果。仅当记录主机名匹配预期值、且恰好包含唯一 `v=1` 与唯一完整匹配 `id` 的 TXT 项时，才提取其中的地址与端口候选。每条结果最多检查 8 个地址，全轮最多尝试 6 组不重复的“地址 + 端口”组合，每组共享 6 秒 `bootstrap` + `token` 总截止时间，从而将候选 HTTP 探测总耗时严格限制在首次尝试与 mDNS 查询之外的 36 秒以内。路由支持 IPv4 与非作用域（non-scoped）IPv6 地址；未指定地址、环回地址、多播地址、IPv4 映射 IPv6 地址、IPv4 链路本地地址 `169.254/16` 以及链路本地/带作用域 IPv6 地址一律拒绝。由于持久化路由仅保存纯地址字符串而无网卡作用域契约，IPv4 链路本地与带作用域 IPv6 地址在引入网卡生命周期契约前保持禁用。

每个候选直接拨号其数值 IP 地址，同时在 TLS 层强制校验证书指纹与固定 `tls_name`/SNI。同一主机名与端口下的多个地址逐一独立测试。DNS-SD 的 TXT、SRV、A、AAAA 记录全程视为不可信路由提示：仅 `bootstrap` 通畅绝不足以晋升路由，同一候选路由上还必须同时通过 `/auth/token` 认证并拿到完整安全传输描述符后才可落盘。若在合法 TLS 连接上收到服务端明确拒绝凭据（如 401），固件立即终止发现且不触发替换配对。USB 配网与后台刷新互斥串行化，代次检查拦截过期请求与晚到提交，未确认的配对不随服务发现迁移。

| 通道 | 固定信任（Pin）模式传输要求 |
| --- | --- |
| Bootstrap、Token、配对与解绑 | 强制 HTTPS，校验已安装证书与固定预期 `tls_name`，禁用重定向 |
| MQTT | `unifiedMqtt.transport: "mqtts"`，broker 主机名等于 `tls_name`，校验端口，复用同一 TLS 信任锚点与名称 |
| 语音（Voice） | 对应 HTTPS 源站上的 WSS，在发送 Bearer 握手凭据前完成同一证书与 `tls_name` 校验 |
| OTA 接口、下载票据、清单、固件包与结果上报 | 当前逻辑源站上的 HTTPS，禁止跨源拉取固件包或跨源转发 Bearer 凭据 |
| 外观（Appearance）接口与资源包 | 当前逻辑源站上的 HTTPS，既有发布者公钥信任仍作为独立门禁保留 |

默认安全端口为 HTTPS/WSS 9443 与 MQTTS 8883，实际端口由发现流程认证通过的安全描述符下发。在固定信任模式下，固件禁用公共 CA 证书包与全局 CA 存储，且绝不跳过证书通用名（CN/SAN）检查。证书与 `tls_name` 缓冲区生命周期覆盖每一个异步客户端及其重连全过程。

经认证的数值路由由 `bootstrap`/`token`、MQTTS、WSS、OTA 与外观服务共同复用，跨客户端重建与整机重启持续有效。持久化的能力 URL 与同源检查继续保留逻辑主机名 URL，仅底层拨号连接 URI 填入数值 IP。HTTP 请求将唯一的 `Host` 请求头改写为逻辑主机名与端口；现行 ESP WebSocket 传输层则根据数值连接 URI 生成报文 `Host` 头（固定 TLS SNI/证书名与服务端指纹仍完成对 Rodak 的密码学认证，但该行为不支持任意反向代理虚拟主机路由，其非作用域 IPv6 数值 `Host` 头也仅作为私有 Rodak 服务的兼容边界接受，固件不会追加第二个 `Host` 头）。随包启用的 WebSocket 补丁层会在发起二次握手前直接拒绝重定向，启用数值路由时必须同步构建该补丁层。

MQTT 路由变更会撤销旧连接周期（epoch）与 SDK 状态。自 2026-10-09 起，只要 STA 的 IP、子网掩码或网关发生变化，即便旧 MQTT 客户端表面仍在线，固件也会立即排入认证发现任务：同一固定授权身份下若仅数值路由改变，可在校验通过后直接原地替换 SDK 客户端而免于重启设备；若 broker 端口、主题、绑定身份或信任锚点改变，则维持既有重启隔离策略。网络代次号防止较早发起的 HTTP 或 SDK 候选消费掉晚到的 `GOT_IP` 事件，具体边界与主机测试证据见 [MQTT 凭据刷新](mqtt-credential-refresh.md)（仍需独立实机漫游窗口）。此外，一旦当前显式发起的 WiFi `Connect` 代次成功拿到过 IP，后续遇到 AP 掉线时适配器会以带上限退避与单次 20 秒建连超时持续重试；从未在当前代次连上过的凭据仍沿用有限次初始尝试策略。显式断连、写入新配置或关停服务会取消上一轮重试代次；定时器守护任务仅投递重试事件，驱动调用由 API 互斥锁串行化，晚到的 STA/IP 事件必须与当前 AP/netif 状态匹配后才生效。

本固件保持关闭 `CONFIG_MBEDTLS_HAVE_TIME_DATE`：TLS 校验固定公钥与预期 `tls_name`，不宣称依赖可信墙钟校验证书有效期。安全启动（Secure Boot）、Flash 加密、生产证书轮换与吊销，以及信任存储遭蓄意篡改后的物理恢复需由各自独立策略覆盖，不包含在局域网发现能力之内。

外观信任同时绑定发布者公钥与精确源站（origin）。首次从 HTTP 升级至 HTTPS 属于源站变更，必须在设备屏幕上人工确认新源站的发布者指纹；此后普通数值 IP 变化保留同一逻辑 HTTPS 源站，而 HTTPS 端口变更仍视为源站变更。网络路由迁移绝不自动改写或授予外观发布者信任。

<a id="validation"></a>
## 验证

`tests/server_trust` 直接编译生产环境信任编解码器、HTTP TLS 配置、DNS-SD 过滤器与 `DeviceCloudConfigService`。其 57 个 Debug 与 ASan/UBSan/泄漏检测用例（`server_trust_test.cc` 54 项加 `device_cloud_json_test.cc` 3 项）覆盖公钥摘要不匹配、URL 混淆、协议降级、写入密钥前 TLS 打开失败、已绑定身份晋升、凭据被拒不重配、恶意 MQTT 描述符、伪造发现记录后接合法候选、候选耗尽、重启与重复 USB 刷新、授权/身份/事务屏障读取故障、写入失败、记录缺失降级拒绝、同端口多地址故障切换、路由持久化与重启复用、v1/v2 兼容读取、带写入上限的 v3 紧凑共享信任迁移、冲突指纹与歧义字段、数值拨号下的固定 `Host`/SNI、地址族过滤以及 USB 与后台刷新串行化。MQTT 主机测试目标另行核验数值路由客户端原地替换及 `GOT_IP` 例外范围外的重启隔离；链接路由模块后语音身份集成测试保持全绿。生产 WiFi 适配器拥有 22 个 Debug 与 ASan/UBSan/泄漏检测主机用例，覆盖退避重试、取消、超时截止与过期事件过滤。该测试套件以主机测试替身注入 HTTP、mDNS 与 NVS，不执行真实 TLS 握手，也不证明真实 Flash 物理断电行为。

`tests/server_trust_nvs_storage` 进一步将生产授权编解码器与经审阅的 ESP-IDF NVS `Storage`/`Page`/`PageManager` 实现及官方 CRC 源码联合编译。其 6 个 Debug 与 ASan/UBSan/泄漏检测用例运行在合成的 6 页 NOR 存储与公开测试证书之上，绝不触碰真实设备分区或密钥：测试先复现旧版双份证书格式在总空闲空间充足时仍因单页空间不足而写入失败、核验旧授权记录与相邻哨兵键完好无损，随后在完全相同的页面布局上成功写入第 3 版紧凑记录；30 轮 `pending`/`active` 交替循环共执行 60 次更新、回读重载与真实 SDK 垃圾回收，并在构建期拦截上游 SDK 源码漂移。这组测试确立了存储回归根因与紧凑格式修复效果，但不追溯指认 007 当时未记录的硬件错误码，也不替代物理断电测试。

数值路由、重定向拒绝与 WiFi 持续恢复均已通过主机侧核验。第 3 版紧凑格式构建包 009 还通过了下文记录的有界可信 USB/端口/遥测实机门禁、独立的 45 秒已知热点断连恢复以及同端口双地址先败后成实机门禁；更广范围的候选/AP/网络故障矩阵仍待闭合。下文带日期的 006 实机记录早于数值路由与 v3 紧凑存储改动。此后在 `main` 分支（PR #96）上，`kProvisioningTaskStackBytes` 已由 6144 字节上调至 8192 字节（`components/rodakos_cloud/phone_os/serial_provisioning_service.cc`），为多开发板 Xtensa/RISC-V 留出栈余量。其余 006 跨网段、MQTTS 负例与 WSS 观测见服务端侧的网络核验记录。

```powershell
wsl -d Debian -- cmake -S /mnt/d/workspace/rodakos/tests/server_trust `
  -B /home/ronger/.cache/rodakos-server-trust -G Ninja -DCMAKE_BUILD_TYPE=Debug
wsl -d Debian -- cmake --build /home/ronger/.cache/rodakos-server-trust
wsl -d Debian -- ctest --test-dir /home/ronger/.cache/rodakos-server-trust --output-on-failure
```

MQTT 服务主机测试目标单独核验异步建连返回后的 MQTTS URI 以及证书/TLS 名称缓冲区存活期；发布级主机回归脚本同时纳入 `server_trust` 与 `serial_provisioning`。构建打包记录与 COM3 实机证据必须精确绑定到对应签名固件包。006 包已通过下文记录的 COM3 有界可信 USB 刷新、认证 MQTT/遥测与双向 SRV 端口迁移门禁（补充跨网段与 WSS 观测见上文说明）；007 写入失败、008 诊断构建与 009 紧凑记录构建按时间顺序分节记录如下。长时资源压力烤机、更广候选漫游故障以及物理信任损坏/断电恢复仍属独立门禁，早期热点与串口测试记录不能替代它们。

### 签名构建包

构建包 `20261007-000651` 基于 `7101282` 上未提交的可信服务器改动，使用 ESP-IDF 6.0.2 与 `ninja -C build -j2` 编译生成（首次不限并发编译在未改动的 ESP-DSP 卷积源码处触发 GCC 内部编译器错误，改用低并发与最终增量编译后顺利完成）。签名包复用 `20260930-231358` 的不可变 Recovery，并保持既有分区布局与 OTA 公钥不变。本节仅为构建产物存证，不代表该包已完成刷机或网络实测。

| 产物 | 身份摘要 |
| --- | --- |
| 主固件镜像 | 7,080,096 字节，SHA-256 `22fa8544be031a2c39a574f2d97b1af644cc3e2e17dc5e71c11651571538de2c` |
| 合并整片镜像 | 16,777,216 字节，SHA-256 `38179b2d7b6309d3768d333716616f4f4fe289e8b57c66046978b092f0694068` |
| 不可变 Recovery | SHA-256 `ffa412ebe30c714c691bba73c8ab6e4efcaaab14fce5229f595707a8a08f75fd` |
| 版本 / 签名任务号 | `0.1.2-dev.1` / `trusted-server-lan-001`，开发期 RSA-2048/SHA-256 签名 |
| 构建风味 | 生产应用集，关闭 Home 测试数据填充与发布故障注入 |
| `sdkconfig` | SHA-256 `d241f837ae97109b3b7cd10d8c74e9d81a59c4e176bd7a77df3362fda6ba41fc` |
| `dependencies.lock` | SHA-256 `62261e93cf1d9df629c38af9ce54eae6a1b34e1318a1c8455d098059027f19b9` |

打包脚本已校验主固件装入 `ota_0`（剩余 49%）及不可变 Recovery 装入 factory 分区（剩余 87%）。根工程通用构建提示“主镜像超出 Recovery 分区大小”不对应合法刷写目标；刷机只允许走受支持的签名包保留 NVS 流程。

### 第一次实机尝试：验收失败

`20261007-000651` 在 COM3 上成功接收可信 USB 配置，并以既有绑定身份和 `tokenVersion` 4 短暂重连成功，但连上后反复崩溃重启。首份串口日志包含 `LoadProhibited`、中断看门狗超时以及明确的 `main` 与 `serial_prov` 栈溢出报告。这些复位直接宣告本轮网络验收无效，旧脚本输出的 `ROUND_VERIFIED` 不得视为通过。更新后的采集器会保留脱敏后的完整串口日志，且一旦检测到崩溃或栈溢出立即判败退出。

实机证据保存在 `.codex-temp/trusted-network-hardware.log`、`trusted-network-hardware-repro.log` 与 `trusted-serial-live.log`，对应原始 ELF 为 `build/logs/trusted-network-first.elf`（SHA-256 `660f38d631845096319a670ed14e1e36ff9dc72354ceb9bfaf75e46e43f36924`）。重复出现的串口崩溃符号均解析至 FreeRTOS 栈溢出钩子，其最末一帧 NVS 调用栈指针已损坏，并非真实的 NVS 故障点。

排查确认：MQTT 连上后，`app_main` 每 5 秒轮询一次 `AppearanceService::OnNetworkReady`。修复前，`app_main` 常驻栈帧已占 720 字节，栈上局部云配置快照再占 816 字节，而实测 `Load` → 授权解码 → X.509 解析 → EC 公钥导入调用链在计入分配器与锁栈帧前已至少深达 2160 字节，直接超出当时配置的 3584 字节主栈上限；重复执行串口配网时，4096 字节的 `serial_prov` 任务栈内同样嵌套运行该证书校验链并耗尽栈余量。

修复方案将外观通知路径中的云配置快照改为临时堆分配，并将 `main` 与 `serial_prov` 任务栈预算双双上调至 8192 字节。每次读取 NVS 信任记录仍执行完整的证书与公钥校验，不引入信任缓存，也不跳过任何校验步骤。`main` 每 30 秒输出一次最小剩余栈与内部堆统计，`serial_prov` 在每次请求处理完毕后输出同类指标。两项栈扩容合计多占用 8704 字节内部 RAM，必须重新构建签名包并实测最小剩余栈与堆水位后才能判定硬件门禁通过。跨网段、多地址候选探测与信任损坏断电恢复仍作为独立门禁保留。

### 栈空间修复构建

替换构建包 `20261007-002717` 使用签名任务号 `trusted-server-stack-002`，通过完整 ESP-IDF 6.0.2 `ninja -C build -j2` 编译与保留 Recovery 打包校验。主固件大小 7,079,472 字节（SHA-256 `4cb272857b9acd664e2c59d8850af1c4aeaa65bef81c729490a8c091e4c976b9`），合并镜像 SHA-256 为 `7445542f2b4d18de4439661512f963fad2ad81bc827a173d60c482dee6f617fe`，保持版本 `0.1.2-dev.1`、同一不可变 Recovery、开发签名、生产应用集以及关闭 Home/故障注入测试模式不变。

更新后的 `sdkconfig` SHA-256 为 `767b0e9a2a238a7e0557937c4b44ddaa940bcb5c1cab4775af37950b27f17077`，依赖锁哈希不变。生成的 `build/config/sdkconfig.h` 确认主栈常量及其兼容别名均解析为 8192；反汇编确认 `OnNetworkReady` 栈帧由 816 字节降至 48 字节。19 项信任服务主机测试在 ASan/UBSan/泄漏检测下保持全绿（主机测试不反映 ESP32 任务栈余量，且该包在下文第二次实机尝试中未能通过网络验收）。

### 第二次实机尝试：内部堆耗尽

`20261007-002717` 彻底消除了此前观测到的栈溢出崩溃：串口任务最小剩余栈为 3976 字节（已用 4216 字节），主任务最小剩余栈为 2640 字节（已用 5552 字节），语音唤醒初始化上报 `enabled=1 listening=1`。但在 HTTPS 令牌刷新成功后，ESP-MQTT SDK 无法创建 6144 字节的 MQTT 任务：当时内部空闲堆虽有 10591 字节，最大连续空闲块却仅有 4096 字节（后续重试约 9443 字节空闲、最大块仍为 4096 字节）。因此令牌换取虽成功，设备却无法建立 MQTTS 连接或持续上报影子。

完整串口证据保存在 `.codex-temp/trusted-network-hardware-serial-1791304199043.log`，采集器摘要保存在 `trusted-network-hardware-fixed.log`。本次失败运行完整保留了既有 WiFi、固定服务器锚点与设备绑定。擦除 NVS 或关停本地语音唤醒监听均不属于可接受的修复手段。

下一轮尝试保持 `main` 栈 8192 字节不变，依据实测剩余余量将 `serial_prov` 栈回调至 6144 字节（仍留约 1928 字节余量），并在语音唤醒初始化前的 MQTT 服务启动阶段先行预留一块 7168 字节的连续内部内存，待最终通过服务/客户端/代次准入检查、即将启动认证 SDK 任务前一刻再释放该内存块（预留失败仍走既有重试路径，服务停止或初始化失败时确保只释放一次）。这属于分配时序调整：释放预留块并不能令随后的 SDK 分配在双核间具备原子性，且持块期间会压缩唤醒初始化可用内存，因此仍须实机同时跑通唤醒监听、MQTTS、连续遥测/影子、零崩溃/零分配错误并记录栈与堆余量才算合格。

### 内部内存修复构建

构建包 `20261007-004058`（签名任务号 `trusted-server-memory-003`）包含上述分配时序预留方案，通过 ESP-IDF 6.0.2 增量编译（`ninja -C build -j2`）及保留 Recovery 签名打包校验。主固件大小 7,080,496 字节（SHA-256 `294e70c650efcfe23f220cc74fcce0f5937b0f9b4f5567097db4fa95dd6814d9`），合并镜像 SHA-256 为 `0af84b91e1cda6a151f6b0c7a7bf74972018dc061bfe5498bd28c8d4fcc34056`，SDK 配置、不可变 Recovery、版本号与开发签名配置与上一包一致。

全部 3 个 MQTT 主机测试目标在 Debug 与 ASan/UBSan/泄漏检测下均通过，新增用例覆盖预留分配失败、未配置状态反复启停、并发启停及 SDK 启动前释放，原有的固定 MQTTS 证书/名称生命周期用例继续保留。主机测试无法复现 ESP32 内部堆碎片化；下文实机尝试宣告失败，因此本包严禁充当资源压力验收通过的证据。

### 第三次实机尝试：放弃预留策略

`20261007-004058` 在本地语音唤醒启动阶段耗尽了内部 DMA 内存：串口先报错 `allocate memory for dma descriptor failed`，紧接着触发 `LoadProhibited` 崩溃。结合留存 ELF `build/logs/trusted-network-memory-third.elf`（SHA-256 `b59a78bfe19b4c61f325d598511f27557aa28460b74c2625cf773bdc219a9649`）解析调用栈，崩溃点位于 `VoiceAudioFrontend::StartListening` → `AudioCodecInput::OpenForOwner` → 编解码器 I2S 格式切换 → `i2s_channel_enable` → `i2s_tx_channel_start`。事实证明 7168 字节早期预留不可行：它在 MQTT 启动前挤占了本地唤醒监听器必需的 DMA 描述符预算。

完整刷机与启动崩溃日志保存在 `.codex-temp/trusted-network-memory-flash.log`，主机执行脚本以退出码 3 判败；随后按保留 NVS 流程回退至第二版构建包，顺利通过 Recovery/主固件/OTA/Home 启动检查且唤醒恢复 `listening=1`（见 `.codex-temp/trusted-network-safe-rollback-flash.log`）。

代码随即移除该 7168 字节预留逻辑及配套主机测试替身，保留 `Start`/`Stop` 生命周期互斥锁、最终 SDK 启动准入检查、8192 字节 `main` 栈与 6144 字节 `serial_prov` 栈。下一轮单独检验缩减 `serial_prov` 栈省下的 2048 字节是否足以分配连续的 MQTT 任务栈，同时另行审阅音频编解码器在 DMA 分配失败后继续解引用空指针的防护修复。

### 仅缩减串口栈构建

构建包 `20261007-004529`（签名任务号 `trusted-server-serial-budget-004`）保留 8192 字节 `main` 栈、6144 字节 `serial_prov` 栈、无早期内存预留以及 MQTT 生命周期/准入锁修复（尚未合入独立的编解码器 DMA 失败处理补丁）。移除预留后，3 个 MQTT 主机测试目标、ESP-IDF 6.0.2 增量编译及保留 Recovery 打包校验全部通过。

主固件大小 7,079,920 字节（SHA-256 `dafcfb7e20a249c2731ce1aca405f49249e8e46d5e3bbd7b2db44daa107d79b7`），合并镜像 SHA-256 为 `0f95cc9cb1ec9d4c1e9e615f2fcfa08520bc1703efcb0ee42872407e3703b882`，版本号、SDK 配置、不可变 Recovery 与开发签名均未改变。

该包在保留 NVS 刷机后正常通过启动检查，唤醒启用且处于监听态，`serial_prov` 最小剩余栈为 1932 字节；但在 HTTPS 令牌刷新成功后，内部空闲堆虽达 12451 字节，最大连续块仍只有 4608 字节（随后降至 4096 字节），MQTT 任务创建依旧失败（日志见 `.codex-temp/trusted-network-hardware-serial-1791305225438.log`，对应 ELF `build/logs/trusted-network-serial-fourth.elf`，SHA-256 `628b730c5654afe65aa40617667137da80033dc63507079e86c7247702b7e779`）。

下一步内存预算调整将两块内部 RGB565 显示 DMA 缓冲区的高度各由 40 行缩减至 32 行：在宽度 320 像素的本开发板上可释放 10240 字节常驻内部 RAM（由 51200 字节降至 40960 字节），同时完整保留双缓冲、屏幕分辨率与语音唤醒能力（大面积重绘仅略微增加分段刷屏次数，启动日志会打印行数与总字节预算）。下一轮硬件门禁在合入经审阅的编解码器 DMA 故障门闩补丁后，同步核验屏幕启动/导航/刷新、唤醒监听与稳定 MQTTS。

### 显示 DMA 预算与编解码器修复构建

构建包 `20261007-005456`（签名任务号 `trusted-server-dma-budget-005`）合并了 32 行显示缓冲区与经审阅的编解码器 DMA 故障处理覆盖层（实际编译命令同时覆盖生成的 `esp_codec_dev.c` 与 `platform/audio_codec_data_i2s.c`；首次编译因旧版 `SOC_I2S_NUM` 宏报错，最终覆盖层与主机测试替身统一改用 ESP-IDF 6 的 `I2S_LL_GET(INST_NUM)` 接口），低并发完整编译与保留 Recovery 签名打包校验均获通过。

主固件大小 7,080,224 字节（SHA-256 `574be45b38c08026315c569809ee55a15e328c67b5ceb608f1c1205adcfc00c0`），合并镜像 SHA-256 为 `eaaeeed0e07cbcec0f54b80ba3f91598b2e554cfc843849d4f80401cb099fd18`，留存 ELF 为 `build/logs/trusted-network-dma-fifth.elf`（SHA-256 `0b342706b63b7516a9640de05f5ec95d4a7093b1b1e5936567f6677569beb683`），版本号、SDK 配置、不可变 Recovery 与开发签名保持不变。

定稿后的编解码器覆盖层通过 19 项 Debug 与 ASan/UBSan/泄漏检测用例及 15 项生成器检查，未打补丁的上游负对照则在含两项 I2S 分配故障在内的 11 个相关用例上按预期失败；现行 MQTT 生命周期亦通过全部 3 个主机测试目标。编解码器故障门闩按硬件 I2S 端口锁定，跨编解码器/数据接口重建持续生效，仅整机重启可清除，从而阻止在 DMA 链已损坏的情况下继续运行（并不代表内存重压下音频仍能稳定工作）。

### 第五次实机尝试：协议恢复通过但 TLS 共存失败

第 5 版包在实机上顺利接受两次 `bindingStatus=not_needed` 的可信 USB 刷新，保持 `tokenVersion` 4，在 HTTPS/MQTTS 端口双向切换中均成功恢复 MQTTS 连接并上报最新遥测与影子，同时语音唤醒维持启用监听态，`main` 与 `serial_prov` 最小剩余栈分别为 2640 字节与 1896 字节。以上结果仅证明协议恢复功能打通，不能算作稳定性通过。

同一份完整串口日志 `.codex-temp/trusted-network-hardware-serial-1791305836753.log` 反复报错 `esp-aes: Failed to allocate memory`、TLS 读写 `-0x0084` 以及 HTTPS `mbedtls_ssl_setup returned -0x008D`，末尾唤醒报告记录的内部堆历史最低值仅剩 103 字节，MQTT worker 最小剩余栈也触及 900 字节。初版采集器因只检查崩溃及 `main`/`serial_prov`/唤醒状态、遗漏了密码学内存分配错误而误输出 `HARDWARE_TRUSTED_NETWORK_GATE_PASSED`；修订后的严格门禁将任何密码学分配失败与 MQTT 任务分配失败一并列为硬性判败条件。

在 ESP-IDF 6.0.2 中，`-0x008D` 对应 `PSA_ERROR_INSUFFICIENT_MEMORY`（-141），亦复用于 `MBEDTLS_ERR_SSL_ALLOC_FAILED`：SSL 初始化本身不创建任务、不取随机数也不分配密钥槽，其 I/O 结构体虽走已配置的 PSRAM 分配器，但硬件加速的 PSA SHA 握手哈希上下文必须显式分配内部 DMA 内存，且 AES 驱动在处理非对齐 PSRAM 数据时也会申请 1600 字节的内部 DMA 反弹缓冲区（AES 分配失败已在日志中直接观测到，SSL 初始化的具体失败子项则无法仅凭该错误码唯一定位）。

下一版内存布局将两块显示 DMA 缓冲区进一步缩减为 24 行（总计 30720 字节，较 005 包再省出 10240 字节内部 RAM），同时将内部 MQTT worker 栈扩容至 8192 字节，净增 8192 字节内部内存余量；`main` 保持 8192 字节、`serial_prov` 保持 6144 字节、MQTTS SDK 任务保持 6144 字节（全屏刷新分段数约由 8 段增至 10 段，像素负载与双缓冲机制不变）。`main`、`serial_prov` 与 `MQTT health` 日志新增内部 `DMA | 8BIT` 空闲量/最大连续块指标，SDK 回调独立上报 MQTTS 任务最小剩余栈。修订后的严格门禁要求全程零密码学/任务分配错误、唤醒保持监听、双向端口迁移成功，且每个受测任务观测到的最小剩余栈均不少于 1024 字节。

### TLS 余量构建

构建包 `20261007-010516`（签名任务号 `trusted-server-tls-headroom-006`）合入 24 行显示缓冲 + 8 KiB MQTT worker 布局及独立的 DMA/SDK 栈诊断指标。主固件大小 7,081,040 字节（SHA-256 `8f2af6a9155035cc56a6c1c9c73ab5f2f5d3dbb3f93ace1867088d663fec8dfa`），合并镜像 SHA-256 为 `c7581cbd35c06cc3adf41a039368a4baae500fbd63ce83cb56584d96dd2000c8`，留存 ELF 为 `build/logs/trusted-network-tls-sixth.elf`（SHA-256 `1c40e3e46ff4e697d16ad5c65149b109b54ce66f64854601958d33b5f2a46a10`）。3 个 MQTT 主机测试目标通过 ASan/UBSan/泄漏检测，ESP-IDF 6.0.2 编译与保留 Recovery 签名打包校验通过，版本号、SDK 配置、不可变 Recovery 与开发签名均未改变。该包在下文有界严格硬件门禁中验收通过。

<a id="sixth-hardware-attempt-bounded-strict-gate-passed"></a>
### 第六次实机尝试：有界严格门禁通过

2026-10-07，构建包 `20261007-010516` 在保留 NVS 的 COM3 启动检查与严格可信网络采集器中以退出码 0 通过（脱敏完整串口日志见 `.codex-temp/trusted-network-hardware-serial-1791307010945.log`，采集器记录见 `.codex-temp/trusted-network-hardware-final.log`）。整轮运行约 5 分钟（含末尾 1 分钟稳态观察窗口），不替代八小时发布级长稳测试。

测试设备 `44:1b:f6:c3:b4:30` 全程连接宿主机 `RodakOS-Lab` 热点（`192.168.137.24`）。两次可信 USB 刷新均返回 `not_needed`，设备 ID 与 `tokenVersion` 4 保持不变，未发生解绑或替换配对；每轮均建立新的认证 MQTTS 会话、上报当前影子并送达至少两条遥测。HTTPS/MQTTS 端口从 9443/8883 切至 9444/8884 再切回原端口，两次均经认证 DNS-SD 候选发现完成恢复（恢复过程仍包含对旧端口的重试及设备端受控重启隔离，并非零中断热迁移，也不构成真实 WiFi/跨子网切换证明）。

Home 界面与本地 OTA 启动确认全程健康，语音唤醒在重启前后均保持启用且 `listening=1`（证明唤醒链路已就绪武装，不含真人语音识别率评测）。整轮运行零崩溃、零任务分配失败、零 AES 分配错误、零 TLS 初始化 `-0x008D` 或读写 `-0x0084` 错误，Rodak 服务端亦未收到该设备的物模型 schema 告警。

| 全程观测指标 | 实测最低值 |
| --- | --- |
| `main` 剩余栈 / 8192 字节预算 | 2640 字节 |
| `serial_prov` 剩余栈 / 6144 字节预算 | 1904 字节 |
| MQTT worker 剩余栈 / 8192 字节预算 | 3076 字节 |
| MQTTS SDK 剩余栈 / 6144 字节预算 | 3128 字节 |
| 唤醒监管任务剩余栈 | 2436 字节 |
| 采样内部 DMA 空闲堆 | 7083 字节 |
| 采样最大内部 DMA 连续块 | 6656 字节 |
| 上报的内部堆历史最低水位 | 5799 字节 |

DMA 数值为周期性采样结果，不等于分配器全时段瞬时下界或永不耗尽证明。屏幕启动与触控轮询全程处于活跃状态，但本门禁未定量测试触屏交互可读性与动画帧率。WSS 语音轮次、宿主机真实换 IP/换网、多 A/AAAA 候选探测、物理断电、信任损坏物理恢复及长时烤机仍在 [路线图](roadmap.md) 中作为独立待办跟踪；下节的 HTTPS 错误证书拒绝实验提供配套的负例实机证据。

<a id="https-wrong-certificate-hardware-rejection"></a>
### HTTPS 错误证书实机拒绝验证

同一构建包还以退出码 0 通过了独立的 COM3 负例门禁：在 9443 端口启动一个伪造 HTTPS 监听服务，令其出示预期 `tls_name` 但使用另一把自签名私钥签发证书。设备发起真实 TLS 握手后以 `mbedtls_ssl_handshake returned -0x2700` 拒绝连接，伪造监听端仅记录到 1 次 TLS/证书握手失败且收到 0 条 HTTP 请求，设备端零崩溃、零内存分配失败；切回真实 Rodak 服务端后，设备无需重新配对即恢复原设备 ID、`tokenVersion` 4、已绑定状态、MQTTS 会话及两条新遥测上报。

实机日志保存在 `.codex-temp/trusted-negative-hardware-final.log` 与 `.codex-temp/trusted-negative-serial-1791307651509.log`。本次生效的伪造监听端运行在防火墙已放行的 Electron 宿主进程内（此前独立 Node 监听进程因被防火墙拦截仅产生连接超时而未进入 TLS 握手，已从有效证据中剔除）。本实验仅覆盖 HTTPS 错误密钥/证书分支，不涵盖 WSS 或 MQTTS 伪造监听、重放/过期拒绝、多地址探测、证书轮换/吊销或物理信任恢复。

### 数值路由与 WiFi 恢复构建

构建包 `20261007-020911`（签名任务号 `trusted-server-route-recovery-007`）基于已提交源码 `8188e7e22364ca9373cfb020ef834745cd80a609` 构建（打包时工作区无未提交跟踪改动），通过 ESP-IDF 6.0.2 `ninja -C build -j2` 编译与保留 Recovery 签名打包校验。该包新增数值路由认证与持久化、跨服务传输复用、带校验的 WebSocket 重定向拒绝，以及带 STA/IP 事件世代防护的 WiFi 持续断连恢复，生产编译命令已包含生成的 WebSocket 客户端覆盖层与路由源码。

| 产物 | 身份摘要 |
| --- | --- |
| 主固件镜像 | 7,093,088 字节，SHA-256 `8e0beefcc725dc7b9651e27f1cf82ec0b4b38011ff18724c05c4f175e7cf704c` |
| 合并整片镜像 | SHA-256 `d077e6e2bebed5ed9e8c3befdb93b84a19e9394de7aff4ce269299b7697bb80e` |
| 留存 ELF | `build/logs/trusted-network-route-seventh.elf`，SHA-256 `bb1f7c91abc82f0af0bb736ee5e0333ea9089f8af89050e57585b8b6be44c699` |
| 不可变 Recovery | 复用自 `20260930-231358`，SHA-256 `ffa412ebe30c714c691bba73c8ab6e4efcaaab14fce5229f595707a8a08f75fd` |

版本号保持 `0.1.2-dev.1`（开发签名、生产应用风味、关闭 Home 测试填充与发布故障注入），`sdkconfig` SHA-256 为 `767b0e9a2a238a7e0557937c4b44ddaa940bcb5c1cab4775af37950b27f17077`，`dependencies.lock` 保持 `62261e93cf1d9df629c38af9ce54eae6a1b34e1318a1c8455d098059027f19b9`，主槽位与 Recovery 分区分别剩余 49% 与 87% 空间。

26 项信任测试、3 个 MQTT 测试目标、语音身份集成、22 项生产 WiFi 适配器用例及 WebSocket 覆盖层检查均通过主机回归。一旦设备写入第 2 版授权记录，后续恢复必须使用支持 v2 及以上的构建包并保留 NVS，严禁拿 006 包作网络回滚。

### 第七次实机尝试：NVS 写入门禁失败

007 包在保留 NVS 刷机后正常通过 Recovery 与 Home 启动，但首次可信 USB 刷新返回 `nvs_state_uncertain`，未能通过网络验收。故障分支发生在授权记录 JSON 编码与往返校验成功之后、写入 NVS 持久化期间。受保护的只读分区快照显示：NVS 内已存有一条完好的第 2 版 `active` 授权记录（路由字段为空），说明启动时的 v1→v2 迁移已成功，原有设备 ID 与服务端 `tokenVersion` 4 亦完好无损。

快照中的单端点 `active` 记录长 994 字节；追加 `pending` 端点时第 2 版格式重复存了一份 PEM 证书，使总长度膨胀至 1946 字节，需要单个 NVS 页面内拥有连续 62 个条目槽位。当时活跃页尾部仅剩 43 个槽位，垃圾回收后最优页也恰好卡在 62 槽位临界点。仅凭回滚后的静态快照无法反推具体报错的 SDK API（将该快照载入内存运行真实 ESP-IDF NVS 实现可写入成功）；但独立的合成碎片压力测试复现了“总空闲条目充足、却因单页限制返回 `ESP_ERR_NVS_NOT_ENOUGH_SPACE` 并保留旧值”的现象，证明双份证书格式存在存储设计缺陷（此前主机端简单哈希表替身未建模 NVS 单页跨度限制）。

脱敏日志保存在 `.codex-temp/trusted-network-seventh-hardware.log` 与 `.codex-temp/trusted-network-hardware-serial-1791310298167.log`；设备原始 NVS 备份含敏感凭据，严格留在私有环境且绝不入库。

### NVS 诊断构建

构建包 `20261007-022059`（任务号 `trusted-server-nvs-diagnostic-008`）基于 `38d79bb3fb5f9a704d52d841a0c0ebab54b11d80` 构建，仅在生产环境 Settings 写入器中补充不含敏感值的诊断日志（命名空间/键名、失败的 SDK 错误码、字符串字节长度、旧值长度查询结果与 NVS 条目统计），不打印任何凭据内容，也不改动存储格式或身份策略。

ESP-IDF 6.0.2 编译与保留 Recovery 签名打包通过：主固件 7,094,080 字节（SHA-256 `05865dc206b40474d4c380bc7d4f3e1acc7c4f31653596024caa80f889964618`），合并镜像 SHA-256 为 `61fec43fc33726f7227ef4031710a2a831ef6d786305b13bd2b1a03558e0af1a`，留存 ELF 为 `build/logs/trusted-network-nvs-eighth.elf`（SHA-256 `640748619c9690391510e4430132c17861af83a76ec9b5f750d9f36307493c30`），不可变 Recovery、SDK 配置、依赖锁、版本号、开发签名及生产风味配置均保持不变。

### 第八次实机尝试：有界门禁通过

008 采集器以退出码 0 完成：两次可信 USB 请求均返回 `not_needed`，原设备 ID、`tokenVersion` 4 与绑定状态保持不变；HTTPS/MQTTS 顺利走完 `9443/8883 → 9444/8884 → 原端口` 双向恢复及 60 秒稳态观察窗口，唤醒正常、新遥测持续上报、零内存分配错误且零物模型告警。最小剩余栈分别为 `main` 2640 字节、`serial_prov` 1696 字节、MQTT worker 2852 字节、SDK MQTT 2988 字节。

实机证据保存在 `.codex-temp/trusted-network-eighth-hardware.log` 与 `.codex-temp/trusted-network-hardware-serial-1791311102582.log`。本轮未复现 NVS 写入失败：设备启动恢复流程在接收新请求前已处理掉上一轮遗留的串口待提交标记并清空了 WiFi 键，使 NVS 页面布局不再处于 007 失败瞬间的临界状态。因此本轮通过既未指认 007 当时的 SDK 错误码，也未消除已被独立复现的大记录单页容量隐患，仍需通过下节的第 3 版紧凑记录从根源修复。

### 紧凑授权记录构建

构建包 `20261007-023218`（任务号 `trusted-server-compact-authority-009`）基于源码 `2af9ce5afd8652b97e8aafa644506b6a58bf4e0b` 构建，通过 ESP-IDF 6.0.2 编译与保留 Recovery 签名打包校验（打包时工作区仅有独立维护的主机 CI 工作流及其文档未提交，固件编译输入与该提交完全一致；完整元数据留存于 `build/logs/trusted-network-compact-ninth.json`）。

| 产物 | 身份摘要 |
| --- | --- |
| 主固件镜像 | 7,095,392 字节，SHA-256 `54454d01c01bd9682572b78b0f37d65eff6a7cae34ca42bd24fb281b655a1b38` |
| 合并整片镜像 | SHA-256 `1a5f0d2c0cb078db375ca787ad408d952488f2f9fa5e02f7e742943b60b2b101` |
| 留存 ELF | `build/logs/trusted-network-compact-ninth.elf`，SHA-256 `7dee4ca8add14bfd7173ea15b341c5e16b377c193a11c29a0a73fd57069536e6` |

SDK 配置、依赖锁、不可变 Recovery、开发签名及关闭 Home/故障注入的生产风味配置保持不变。该提交当时的 29 项信任服务测试（现已扩展至 54 项）与 6 项真实 ESP-IDF NVS 存储压力测试全部通过 Debug 与 ASan/UBSan/泄漏检测。第 3 版授权格式只保存单份共享信任锚点，同时保留严格的 v1/v2 兼容读取与整条记录原子替换。一旦设备写入 v3 记录，后续恢复刷机必须使用支持 v3 的构建包并保留 NVS。

### 第九次实机尝试：有界门禁通过

保留 NVS 刷入 009 包后，采集器以退出码 0 通过（日志见 `.codex-temp/trusted-network-ninth-hardware.log` 与 `.codex-temp/trusted-network-hardware-serial-1791311628082.log`）。两次可信 USB 刷新均返回 `not_needed`，原设备 ID、绑定状态与 `tokenVersion` 4 保持不变；每轮均建立新 MQTTS 连接、上报当前影子与至少两条新遥测，顺利完成 `9443/8883 → 9444/8884 → 原端口` 双向迁移（含既有受控设备重启隔离）及 60 秒稳态观察窗口。

语音唤醒全程正常，采集器未检出任何内存分配失败或物模型 schema 告警；最小剩余栈分别为 `main` 2640 字节、`serial_prov` 1808 字节、MQTT worker 2812 字节、SDK MQTT 3132 字节。以上数据为该具名镜像在有界窗口内的实测值，不代表通用分配下界或八小时长稳结果；独立的 AP 掉线恢复、WSS 静音会话与同端口双地址故障切换紧随其后分轮验证。

### 第九版包已知热点断连恢复

通过 WinRT 关停笔记本热点 45 秒后重新开启，009 AP 恢复采集器以退出码 0 通过（日志见 `.codex-temp/trusted-wifi-recovery-ninth.log` 与 `.codex-temp/wifi-recovery-serial-1791311934626.log`）。设备按 `1/2/4/8/16/30` 秒带上限退避策略调度并执行了 6 次重连尝试，重新取得新 DHCP 地址（`192.168.137.60` → `192.168.137.139`），随后恢复 MQTTS 连接与两条新遥测上报，设备 ID、`tokenVersion` 4 与绑定状态保持不变，采集器记录 `rebootCount=0`、`fault=false`、`serialProvisioningUsed=false`。

本实验证明已保存凭据的已知 AP 短暂消失重现（含设备端 DHCP 地址变更）可免重启自愈，不涵盖未知 SSID 自动选择、AP 客户端隔离、各类 DHCP 耗尽故障、服务端换 IP 迁址或长时断网恢复。

### 第九版包 WSS 静音与资源边界

在 MQTTS 保持在线的前提下使用合成静音跑完两轮真实 WSS 语音会话（每轮均走完 `ready`/音频输入与显式停止），009 WSS 采集器以退出码 0 通过（日志见 `.codex-temp/trusted-wss-ninth.log` 与 `.codex-temp/trusted-wss-serial-1791312060232.log`）；两轮结束后唤醒监听保持健康，两条新遥测正常送达且 `fault=false`。

运行期间设备上报的内部堆历史最低水位降至 **863 字节**；其中一次交互启动采样显示内部空闲堆仅 2727 字节、最大连续块 2176 字节，同时语音助手 I/O 栈最小剩余 25776 字节（位于 PSRAM）、唤醒监管栈最小剩余 1848 字节。任务栈与共享内部堆是两项独立指标：宽裕的任务栈空间不能弥补 863 字节的共享内部堆低水位。静音会话未触发故障不代表全双工真实音频、并发 TLS 传输、任意分配压力或长时运行绝对安全；该内部堆低水位继续归入 RodakOS issue #28 的资源压力门禁跟踪。

### 第九版包同端口双地址恢复

009 多地址采集器以退出码 0 通过（日志见 `.codex-temp/trusted-multia-ninth.log` 与 `.codex-temp/trusted-multia-serial-1791312183343.log`）。常规 HTTPS/MQTTS 迁往 `9444/8884` 端口触发服务发现，同一 SRV 端口下的候选地址顺序为不可达的 `192.168.137.254` 在前、真实服务端 `192.168.137.1` 在后。首个地址在约 6 秒超时后失败（`credential_rejection=0`），第二个地址随即通过固定证书 TLS 校验、令牌认证与安全描述符校验并晋升其数值路由。

经过既有的受控重启后，设备在日志中打印所选 8884 端口数值 MQTTS 路由，成功建立 MQTT 并上报两条新遥测；随后打印同一数值 WSS 路由，用合成静音走通真实 `session-ready`/音频输入链路，全程保持原设备 ID、绑定状态与 `tokenVersion` 4。撤除注入的假地址并恢复 `9443/8883` 端口后，设备再次认证回迁路由，恢复原服务配置、两条新遥测与空闲语音态，输出 `MULTIA_GATE_PASSED`。

本实验证明共享同一主机名与 SRV 端口的两个地址可逐一独立探测，且晋升后的数值路由在重启后可被 MQTTS 与 WSS 持久化复用。由于真实服务端地址本身未变、失败候选仅为网络不可达而非错误证书监听端，服务端真实换 IP、单网卡漫游、IPv6、凭据过期/重放变体、真实音频以及并发 OTA/外观下载仍需各自独立取证。

### MQTT 客户端替换与语音内部内存

切换 WiFi 网络后，经认证的路由迁移会原地替换 MQTT 客户端。在修复前的 `0.1.2-dev.1` 固件上，仅从热点切回路由器一次（代次 `1 → 3`），内部最大连续空闲块即从 11,264 B 跌至 5,888 B 且不再恢复：约 5.3 小时后的最后一次语音唤醒记录 `internal_largest=5888`，因 `Error create websocket task`（`required_internal_stack=6144`）失败并播报 `"Device memory low"`。堆内存分布图显示，新建的 6 KiB MQTT 任务栈恰好落入原先 11.7 KiB 空闲区间中部并将其切碎；根因分析与 `esp_mqtt` 静态任务存储覆盖层详见 [依赖维护](dependency-maintenance.md)。

修复后的实机核验（主固件 SHA-256 `c90f7b283324a10636d57f8a9c2a5bb524a854df116f171ee16ad93cd17ad8e6`，保留 NVS）：复位并静置 150 秒后，在热点与路由器之间连续往返切换 6 次（代次 `1 → 13`），每次完成客户端替换后采集一次堆分布图并触发一次静音语音唤醒：

| 切换轮次 | 内部最大连续块 | WebSocket 启动时最大块 | 语音唤醒 |
|---|---|---|---|
| 切换前基线 | 11,264 B | — | — |
| 第 1–6 次切换 | 10,752–11,264 B | 10,240 B | 6/6 就绪 |

约 13 分钟的 6 轮替换全程零崩溃、零 `Device memory low`、零任务创建失败、零栈大小错误（串口 SHA-256 `4f80319393aa99d2f9d18c664b49034b9abd5786bc47ff0be289aaea8faaf6cc`，日志位于 `.codex-temp/gain-host/wifi-cycle-fixed.log`）。

已提交修复版本（`ee656d4`，主固件 SHA-256 `2f6b3d64d3317d3c6b6d6e32dcd7cf46f242f05d12080a9ede3ba1b5adc2f909`，保留 NVS）的 6 小时烤机测试共执行 75 轮：每轮包含 1 次等待 TTS 播报回复的真人语音会话加 2 次静音唤醒，每 3 轮在热点与路由器之间切换一次 WiFi：

| 统计项 | 计数 |
|---|---|
| 触发 MQTT 客户端替换的 WiFi 切换 | 27 / 27 |
| 到达 WebSocket 启动阶段的唤醒次数 | 184（每次启动时内部最大连续块均为 8,192 B） |
| 收到 TTS 语音回复的口语会话 | 61（34–389 个音频包） |
| 热点网络下在 3 秒凭据准备窗口内超时的唤醒 | 36 |
| `output.start` 后无音频下发的卡滞会话（第 74 轮） | 1（阻塞了后续 5 次唤醒） |

除第 74 轮卡滞会话期间外，其余空闲堆分布图测得的内部最大连续块均为 8,192 B（仅 1 次采样恰逢会话释放中途测得 4,608 B），内部总空闲内存稳定在约 20.9 KB 至 25.3 KB 之间且无下降趋势；全程零崩溃、零 `Device memory low`、零 MQTT 丢包、零任务创建失败、零栈溢出错误。

热点侧的 36 次唤醒准备超时均发生在切入热点约 575 秒、10 分钟令牌临近到期之时：刷新凭据需发起两次新 HTTPS 请求，在较慢的热点链路上超出了唤醒阶段的 3 秒准备预算（WebSocket 建连中位耗时在热点上为 1.9 秒，在路由器上为 0.9 秒）。[语音助手](voice-assistant.md) 中的后台令牌提前续期机制专门解决该问题。

在第 74 轮中，Rodak 下发 `output.start` 后既未发送音频包也未发送 `output.stop`，导致 WebSocket 保持打开长达 17 分 45 秒、设备一直停留在活跃会话态（会话活跃期间本身占用内部 RAM，使最大连续块维持在 2,176 B；全部 184 次会话活跃期实测均在 2,048–2,432 B 之间）。随后的例行 WiFi 切换断开该 WebSocket 后，会话正常收尾，内部内存立即回升至 24,983 B 空闲与 8,192 B 最大连续块；[语音助手](voice-assistant.md) 新增的回复停滞看门狗现会在 `output.start` 后连续 20 秒无音频到达时自动结束会话（串口 SHA-256 `e87508c9ad70ec57aeb808597a4da765baf56146ced222f948b148cf17e265ea`，日志位于 `.codex-temp/gain-host/soak-6h.log` 与 `soak-6h.csv`）。
