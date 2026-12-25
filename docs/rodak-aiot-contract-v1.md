# Rodak AIoT v1 跨仓契约

> [English](en/rodak-aiot-contract-v1.md)
>
> 契约标识：`rodak-aiot/v1`
> 标准服务端：Rodak
> 固件实现：RodakOS `components/rodakos_cloud/phone_os/` 与 `components/rodakos_core/phone_os/`
> 机器可读契约：[`contracts/rodak-aiot/v1/`](../contracts/rodak-aiot/v1/README.md)
> 权威准则：以 Rodak 服务端实际行为为准；本文与服务端行为不一致时更新本文。

本文定义设备身份、所有者绑定、凭据生命周期、统一 MQTT、影子状态（Shadow）与 OTA 协同的规范契约。文中的**必须（MUST）**、**不得（MUST NOT）**、**应当（SHOULD）**与**可以（MAY）**按 RFC 2119 解释；标为*说明性（Informative）*的段落描述当前实现细节，不构成面向对端的协议要求。

实时语音线路契约独立成册，详见 [Rodak 实时语音 v1](rodak-realtime-voice-contract-v1.md)。小智（XiaoZhi）协议不在本契约范围内，Rodak 不包含小智兼容层。

## 0. 阅读指南

| 读者角色 | 必读章节 | 按需延伸 |
| --- | --- | --- |
| 实现或修改 Rodak 服务端 | §2、§4、§5、§7、§8、§9、§12 | [MQTT 命令语义](mqtt-command-semantics.md) |
| 实现设备或协议模拟器 | §2–§9 | [MQTT 命令语义](mqtt-command-semantics.md)、[AIoT 固件实现说明](aiot-implementation-notes.md) |
| 维护 RodakOS 固件 | 全部章节 | [AIoT 固件实现说明](aiot-implementation-notes.md) |
| 校验线路报文 | §14 | `contracts/rodak-aiot/v1/schemas/` |

协议文档按三层职责拆分：

| 文档 | 内容边界 |
| --- | --- |
| 本契约 | 双端**必须**发送与接受的线路载荷与状态规则。 |
| [MQTT 命令语义](mqtt-command-semantics.md) | 重放账本、精确流停止（Exact Stop）、流租约与结果队列容量上限。 |
| [AIoT 固件实现说明](aiot-implementation-notes.md) | 固件内部细节：音量/灯光/语音身份证据边界、编解码器补丁覆盖层与主机测试范围。 |

## 1. 架构概览与术语

```mermaid
flowchart LR
  subgraph Device[RodakOS device]
    DCC[DeviceCloudConfigService]
    UMS[UnifiedMqttService]
    OTA[OtaUpdateService]
  end
  subgraph Rodak[Rodak server]
    HTTP[HTTP API /api/v1/aiot]
    MQ[MQTT broker]
    DESK[Desktop owner UI]
  end
  DCC -- bootstrap, binding, token --> HTTP
  DESK -- owner confirms pairing code (desktop IPC) --> Rodak
  UMS <-- telemetry, shadow, commands --> MQ
  OTA -- manifest, ticket, result --> HTTP
  MQ -- ota/notify --> OTA
```

| 术语 | 含义 |
| --- | --- |
| 设备标识（Device key） | 设备稳定身份，默认取小写 WiFi STA MAC（如 `aa:bb:cc:dd:ee:ff`）。 |
| 设备密钥（Device secret） | RodakOS 生成 32 字节随机数并编码为 64 位小写十六进制，作为 `deviceSecret` 与 `credentialSecret` 发送；Rodak 仅存摘要。配对阶段接受任意去空白非空字符串；令牌刷新阶段限制不超过 512 字符且不含控制字符。 |
| 申请 ID（Request ID） | Rodak 签发的 32 位小写十六进制标识。 |
| 申请令牌（Request token） | 32 字节随机数的 base64url 编码（43 字符），用作绑定状态轮询与 `/trust` 的 Bearer 令牌（信任建立完成后轮换一次）。 |
| 访问令牌（Access token） | 头部为 `{"alg":"HS256"}` 的 HS256 JWT，含 `tv`、`exp` 及紧凑选取的 `did`、`dk`、`pk`（§4.4），用作 MQTT 密码及 HTTP（OTA、解绑）和实时语音的 Bearer 令牌。 |
| 响应信封（Envelope） | Rodak HTTP 统一响应包装 `{"code","message","data"}`（§4.1）。 |
| 兼容模式（Legacy mode） | 未安装服务器信任固定，允许使用明文 HTTP/MQTT 或公共 CA。 |
| 固定模式（Pin mode） | 通过 USB 或局域网信任建立安装服务器信任锚点与固定 TLS 名称 `rodak-<16 位十六进制>.local`，详见[可信服务器发现](trusted-server-discovery.md)与[无 USB 局域网首次接入](lan-onboarding-design.md)。 |
| 授权域（Authority） | 签发当前凭据的单一服务器身份（源站 + 信任锚点）；更换授权域会清空设备侧命令去重状态。 |
| Board Manager | 乐鑫板级抽象组件，其下划线板型名（如 `rymcu_bigsmart`、`rymcu_esp32c3_devkitm_1`）与连字符云端产品标识 `productKey` 互相独立。 |

## 2. 首次接入与绑定时序

```mermaid
sequenceDiagram
  autonumber
  participant D as RodakOS
  participant S as Rodak HTTP
  participant O as Owner (Rodak desktop)
  participant B as Rodak MQTT
  D->>S: GET /bootstrap
  S-->>D: module, protocol, productKey, mqttPort, realtimeVoice
  Note over D: generate + persist device secret (if absent)
  D->>S: POST /binding/request (identity, secret)
  S-->>D: requestId, requestToken, 8-digit pairingCode, expiresAt (+10 min), pollIntervalSeconds=2
  D->>D: show pairingCode on screen
  loop every pollIntervalSeconds
    D->>S: GET /binding/requests/{id}/status (Bearer requestToken)
    S-->>D: status=pending
  end
  O->>O: owner enters pairingCode in Rodak desktop (IPC, not HTTP)
  D->>S: GET /binding/requests/{id}/status
  S-->>D: status=confirmed + token response (accessToken, unifiedMqtt, mqttConnectInfo, realtimeVoice)
  Note over D: pending marker -> commit token + MQTT + voice as one snapshot
  D->>B: CONNECT (username=deviceKey, password=accessToken)
  D->>B: SUBSCRIBE shadow/desired, ota/notify, commands/+, pc_status
  D->>B: PUBLISH telemetry, shadow/report
```

已绑定设备在访问令牌过期后跳过第 3–9 步，直接调用 `POST /auth/token`（§4.4）续期。

无 USB 的局域网信任建立（HTTPS 监听端口）用 SRP6a 交换替代服务端生成配对码：`binding/request` 携带 `trustSetup`，状态经 `pending → awaiting-device` 流转，设备向 `binding/requests/{id}/trust` 提交证明，加密响应下发服务器信任锚点与轮换后的新申请令牌，随后的 `confirmed` 轮询与上图一致，详见[无 USB 局域网首次接入](lan-onboarding-design.md)。

## 3. 设备身份定义

| 字段 | 规范取值 |
| --- | --- |
| `protocol` | `rodak-aiot` |
| `protocolVersion` | `1` |
| `productKey` | 符合 `^[a-z0-9]+(-[a-z0-9]+)+$`（最长 64 字符）的已注册 RodakOS 产品标识。内置原型键包含 `rymcu-bigsmart`、`rymcu-esp32-devkitc`、`rymcu-esp32c3-devkitm-1`、`rymcu-esp32s3-devkitc-1`，并支持符合同一正则的自定义注册键。 |
| 板型区分字段 | `board.type` 中的 Board Manager 名称（如 `rymcu_bigsmart`、`rymcu_esp32_devkitc`、`rymcu_esp32c3_devkitm_1`、`rymcu_esp32s3_devkitc_1`）；Rodak 同时兼容读取 `board.board_manager_type` 与 `board.name`。 |
| `application.name` | `rodakos` |

- RodakOS **必须**拒绝满足任一异常条件的引导响应：`module` 出现且不为 `aiot`、`protocol` 出现且不为 `rodak-aiot`、`productKey` 出现且不等于当前构建编译的产品键（或未出现在 `productKeys` 中），或 `protocolVersion` 出现且不为 `1`。
- RodakOS **不得**读取小智遗留引导字段、旧版 WebSocket 凭据或旧版 NVS 命名空间。

## 4. HTTP 接口

所有路径均相对于已配置的服务器源站（由配网写入的引导 URL 提取源站）。

RodakOS 使用的接口清单：

| 方法与路径 | 认证方式 | 请求体 | 成功 `data` |
| --- | --- | --- | --- |
| `GET /api/v1/aiot/devices/bootstrap` | 无 | 可选 `?productKey=<key>` | [bootstrap](../contracts/rodak-aiot/v1/schemas/bootstrap.schema.json) |
| `POST /api/v1/aiot/devices/binding/request` | 无 | [binding-request](../contracts/rodak-aiot/v1/schemas/binding-request.schema.json) | [binding-request-created](../contracts/rodak-aiot/v1/schemas/binding-request-created.schema.json) |
| `GET /api/v1/aiot/devices/binding/requests/{requestId}/status` | Bearer 申请令牌 | – | [binding-status](../contracts/rodak-aiot/v1/schemas/binding-status.schema.json) |
| `POST /api/v1/aiot/devices/binding/requests/{requestId}/trust` | Bearer 申请令牌（仅限 HTTPS） | SRP 证明 | `{status: confirmed, sealed}` 或 `{status: revoked}` |
| `POST /api/v1/aiot/devices/auth/token` | 无（密钥在请求体） | [token-refresh-request](../contracts/rodak-aiot/v1/schemas/token-refresh-request.schema.json) | [token-response](../contracts/rodak-aiot/v1/schemas/token-response.schema.json) |
| `POST /api/v1/aiot/devices/binding/unbind` | Bearer 访问令牌 | 忽略 | [unbind-response](../contracts/rodak-aiot/v1/schemas/unbind-response.schema.json) |
| OTA 相关接口 | Bearer 访问令牌 | §12 | §12 |

`GET /api/v1/aiot/devices/bootstrap` 支持可选查询参数 `?productKey=<key>`。省略 `productKey` 时（BigSmart 默认保持原 `/api/v1/aiot/devices/bootstrap` 线路地址），Rodak 默认选中 `rymcu-bigsmart` 并在 `data.productKeys` 中列出所有已注册产品键；其余多板型构建传入 `?productKey=<key>`（如 `?productKey=rymcu-esp32c3-devkitm-1`），Rodak 校验 `<key>` 后在 `data.productKey`（**必须**包含于 `data.productKeys`）中返回，格式非法或未注册时返回业务错误码 `400` 或 `404`。

Rodak 另提供一组携带访问令牌的 HTTP 兜底路由（RodakOS 不调用）：`POST /heartbeat`、`POST /telemetry`、`POST /shadow/report`、`GET /shadow/desired`、`GET /commands/pull`、`POST /commands/{commandNo}/ack` 与 `POST /api/v1/ota/tasks/{taskNo}/progress`。外观资源使用 `/api/v1/aiot/appearance/` 独立路由，详见[外观资源定制](appearance-customization.md)。除外观路由外的所有设备 HTTP 接口均收录于 [`openapi.yaml`](../contracts/rodak-aiot/v1/openapi.yaml)。

Rodak 保留 `POST /devices/register` 与 `/devices/activate` 仅作历史迁移接口（`rymcu-bigsmart` 调用注册接口固定返回业务 `403`）；它们不属于本契约，设备**不得**调用。

### 4.1 响应信封

```json
{"code": 200, "message": "获取配对状态成功", "data": { }}
{"code": 401, "message": "配对申请令牌无效", "data": null}
```

| 场景 | HTTP 状态码 | 信封 `code` | `data` |
| --- | --- | --- | --- |
| 请求成功 | 200 | 200 | 路由业务对象 |
| 业务错误（外观路由以外的全部路由） | **200** | 400、401、403、404、409、410、413、429、500、503 | `null` |
| 外观路由错误（`/api/v1/aiot/appearance/*`） | 与 `code` 相同 | 400–503 | `null`（产物下载的非法 `Range` 返回 HTTP 416 空响应体） |
| 访问令牌前置守卫拦截（缺失、无效、已吊销） | **401** | 401 | `null` |

- 客户端**必须**先检查 HTTP 状态码，再检查信封 `code`；本文提到的“401”涵盖这两处来源。
- *说明性：*RodakOS 同时兼容无外层信封的扁平响应对象（直接将根对象视作 `data`），Rodak 始终返回完整信封。

### 4.2 发起绑定申请

设备发送本请求前**必须**先在本地生成并持久化设备密钥。

```json
{
  "protocol": "rodak-aiot",
  "protocolVersion": 1,
  "productKey": "rymcu-bigsmart",
  "deviceKey": "aa:bb:cc:dd:ee:ff",
  "deviceSecret": "<64 hex characters>",
  "credentialSecret": "<same secret>",
  "clientId": "<persistent client UUID>",
  "application": {"name": "rodakos", "version": "<firmware>"},
  "board": {"type": "rymcu_bigsmart", "productKey": "rymcu-bigsmart"}
}
```

Rodak 字段读取优先级（首个出现的非 `null` 字段生效）：

| 语义项 | 读取顺序 | 校验规则 |
| --- | --- | --- |
| 设备标识 | `deviceKey`、`deviceCode` | 去除首尾空白后为 1–128 个 UTF-16 码元，不含 C0 控制字符或 DEL；建议保持简短 ASCII 以适配 MQTT（§4.4）。 |
| 产品标识 | `productKey`、`credentialKey` | **必须**为已注册的 RodakOS 产品键，符合 `^[a-z0-9]+(-[a-z0-9]+)+$`（最长 64 字符，内置原型键含 `rymcu-bigsmart`、`rymcu-esp32-devkitc`、`rymcu-esp32c3-devkitm-1`、`rymcu-esp32s3-devkitc-1`）。 |
| 设备密钥 | `deviceSecret`、`credentialSecret`、`secret` | 常规配对：选中的密钥去除空白后必填且非空（本步不限最大长度）。信任建立模式：选中密钥（`deviceSecret ?? credentialSecret`）**必须**为空且**不得**出现 `secret` 键（纯空白字符串同样拒绝）。 |
| `trustSetup` | `{version: 1, srpSalt, srpB, seenSpki}` | 仅 HTTPS 监听端口接受。 |

“首个出现”指首个存在且不为 `null` 的键；Rodak 将其转为字符串并去除首尾空白，因此空白的 `deviceKey` 会遮蔽有值的 `deviceCode`。若标准字段与别名字段同时出现且取值不同，Rodak 对设备标识和产品标识返回业务 `400`（密钥字段仅取首个出现值）。

Rodak 在服务端固定写入 `protocol`，并在确认绑定时读取 `product_key`、`application`、`board`、`deviceName`、`firmwareVersion` 与 `hardwareVersion` 生成设备档案；RodakOS 会完整发送这些字段。

错误码：`400` 输入非法或别名冲突；`413` 待落库申请记录（剔除密钥与 `trustSetup` 后的正文加常规配对密钥哈希）超过 64 KiB；`429` 全局未过期申请满 256 条、单设备待确认申请满 3 条或同一来源在 60 秒固定窗口内超过 20 次请求；`503` 配对服务未就绪。

创建成功的响应分两种形态：

| 模式 | 返回字段 |
| --- | --- |
| 常规配对 | `requestId`、`requestToken`、`pairingCode`（8 位数字）、`expiresAt`（含毫秒 ISO 时间，+10 分钟）、`status: pending`、`pollIntervalSeconds: 2` |
| 信任建立 | `requestId`、`requestToken`、`trustSetup: {required: true}`、`expiresAt`（ISO 时间，+5 分钟）、`status: pending`、`pollIntervalSeconds: 1` |

设备在屏幕展示配对码前**必须**先持久化 `requestId`、`requestToken`、`pairingCode` 与 `expiresAt`。

### 4.3 轮询绑定状态

设备携带 `Authorization: Bearer <requestToken>` 轮询。每次响应固定包含 `requestId`、`deviceKey`、`productKey`、`status`、`requestedAt` 与 `expiresAt`，已知时附带 `deviceId`、`deviceName`、`confirmedAt` 与 `trustSetup`。

| `status` | 含义 | 附加字段 |
| --- | --- | --- |
| `pending` | 等待所有者确认 | – |
| `awaiting-device` | 信任建立模式：所有者已输码，等待设备提交 SRP 证明 | `trustSetup: {srpA, srpM1, serverBind}`（分别为 384、64、32 字节的 base64） |
| `confirmed` | 已完成绑定 | 在状态记录之上展开完整令牌响应（§4.4）；缺 `deviceId` 时仅返回基础状态记录；设备已停用或解绑时返回业务 `403`。 |
| `expired` | 已过 `expiresAt` 且记录尚未清理（返回一次后立即删除；若已被顺带清理则直接返回 `404`） | – |
| `revoked` | 所有者取消、连续 5 次输错码、信任建立校验失败或已解绑 | – |

- 携带凭据的 `confirmed` 响应中，令牌响应覆盖同名字段，此时 `expiresAt` 为**访问令牌**的 Unix 秒级数值时间戳；其余所有状态下 `expiresAt` 均为 ISO 字符串。
- 业务 `401` 表示缺失或错误的申请令牌；业务 `404` 表示申请不存在或过期后已被清理。
- *说明性：*RodakOS 不区分大小写归一化状态值，同时将 `approved` 映射为 `confirmed`、`rejected` 映射为 `revoked`（Rodak 不会发送这两个旧值）。

### 4.4 令牌响应与续期刷新

无挂起申请的已绑定设备调用 `POST /auth/token` 换取新访问令牌：

```json
{"protocol": "rodak-aiot", "productKey": "rymcu-bigsmart",
 "deviceKey": "aa:bb:cc:dd:ee:ff", "credentialSecret": "<64 hex characters>"}
```

Rodak 依次从 `credentialKey`/`productKey`、`deviceCode`/`deviceKey` 与 `credentialSecret`/`deviceSecret`/`secret`/`devicePassword` 中取首个非空白字符串，并忽略 `protocol`。

每次令牌响应（来自 `/auth/token` 或 `confirmed` 状态轮询）固定包含：

| 字段 | 取值 |
| --- | --- |
| `deviceToken`、`token`、`accessToken` | 同一串 HS256 JWT |
| `tokenType` | `Bearer` |
| `expiresIn`、`tokenTtlSeconds` | 秒级有效期（至少为 `1`） |
| `expiresAt`、`expires_at` | Unix 秒级过期时间戳 |
| `deviceId`、`deviceKey`、`deviceCode` | 设备身份（`deviceCode` 恒等于 `deviceKey`） |
| `productKey`、`credentialKey` | 已注册产品键（默认 `rymcu-bigsmart`，多产品构建返回如 `rymcu-esp32c3-devkitm-1`） |
| `activationStatus`、`activationRequired` | `1`、`false` |
| `unifiedMqtt` | §7.1 |
| `mqttConnectInfo` | 不含 `keepalive` 的驼峰版 `unifiedMqtt`，另附 `endpoint`、`sslEndpoint`、`wsEndpoint`、`clientId`、`subscribeTopics`、`publishTopics`、`vendorType: rodak-local`、`authMode: device-jwt` |
| `realtimeVoice` | §11 |
| `mqttHost`、`mqttPort` | 仅固定模式出现：固定 TLS 域名与 MQTTS 端口 |

*说明性：*RodakOS 依次从 `deviceToken`、`accessToken`、`token` 或 `mqttToken` 读取令牌，并在响应缺少 `realtimeVoice` 时清空本地缓存的语音描述符（Rodak 始终下发）。

续期错误码（均为业务码，`/auth/token` 不返回 `401`）：

| 错误码 | 原因 |
| --- | --- |
| 400 | 凭据字段缺失、超长或含控制字符 |
| 403 | 产品键或密钥不匹配、设备已停用，或已注册但未完成配对的 RodakOS 设备 |
| 404 | 未知设备 |

| 传输模式 | 收到 `403` 或 `404` 拒绝时的设备行为 |
| --- | --- |
| 兼容模式 | 清空令牌与 MQTT 配置，退回所有者绑定流程（§5）。 |
| 固定模式 | 保留本地身份并上报 `credentials rejected`，禁止自动发起新配对。 |

常规令牌续期**不得**静默新建绑定申请。

访问令牌为头部 `{"alg":"HS256"}` 的 HS256 JWT，固定包含声明 `dk`（设备标识）、`tv`（令牌版本）与 `exp`，并在编码后总长不超过 255 字符时附带 `did`（设备 ID）与 `pk`（产品键）。MQTT Broker 校验 `dk` 与 MQTT 用户名一致。

### 4.5 解除绑定

设备携带 `Authorization: Bearer <accessToken>` 请求解绑（Rodak 忽略请求体，RodakOS 发送 `{}`）：

```json
{"code": 200, "message": "设备已解除绑定", "data": {"deviceId": "6f1c2b9a-…", "status": "unbound"}}
```

解绑成功后服务端立即停用设备并作废该令牌；若响应在网络上丢失，设备持旧令牌重试会收到 HTTP `401` 而非第二次成功。

## 5. 绑定状态机

```mermaid
stateDiagram-v2
  [*] --> unbound
  unbound --> pending: POST binding/request OK
  pending --> pending: status = pending
  pending --> awaiting: status = awaiting-device (trust setup)
  awaiting --> pending: POST /trust, sealed reply
  pending --> bound: status = confirmed (credentials committed)
  pending --> unbound: status = expired | revoked
  pending --> unbound: code 401 | 404 on status poll
  bound --> bound: auth/token OK
  bound --> unbound: auth/token 403 | 404 (legacy mode only)
  bound --> unbinding: user requests unbind
  unbinding --> unbound: data.status = unbound + local cleanup
  unbinding --> unbinding: request or cleanup failed (retry)
```

| 原状态 | 事件 | 目标状态 | 设备动作 |
| --- | --- | --- | --- |
| `pending` | `pending` | `pending` | MQTT 与实时语音**必须**保持关闭。 |
| `pending` | `confirmed` | `bound` | 将令牌、MQTT 与语音描述符作为同一快照原子提交（§6.1）。 |
| `pending` | `expired` 或 `revoked` | `unbound` | 清除已存申请；重新配对需用户显式触发。 |
| `pending` | 状态轮询返回 `401` 或 `404` | `unbound` | 清除已存申请。 |
| `pending` | `awaiting-device` | 信任建立分支 | 仅 `LanOnboardingService` 处理；常规配对路径按失败闭合拒绝。 |
| `pending` | 未知状态值 | `pending` | 失败闭合，不得启用设备云连接。 |
| `pending` | 缺少必填字段或凭据的响应 | `pending` | 拒绝该响应，保持现行运行配置不变。 |
| `bound` | 解绑确认成功 | `unbound` | 清空令牌、申请、MQTT 与语音配置，保留 WiFi 与引导 URL。 |

*说明性：*RodakOS 遇到业务 `410` 时也会清理申请记录（Rodak 仅在 `/trust` 路由返回 `410`）。

解绑由服务端确认驱动：只要网络请求或本地 NVS 清理任一步失败，状态就保持 `unbinding` 等待重试；两步全部完成前**不得**对外报告解绑已完成。

## 6. 凭据事务与传输模式

### 6.1 事务提交规则

- AIoT 身份、访问令牌、实时语音描述符与统一 MQTT 配置**必须**作为同一事务提交。
- 写入候选配置前**必须**先落盘待完成标记（pending marker）；若复位重启时该标记仍存在，启动阶段**不得**启用未完成候选，须按绑定状态重试或清理。
- 提交中途失败**必须**恢复上一份完整快照。
- 密码、访问令牌、申请令牌与设备密钥**不得**出现在常规日志、串口回复或影子报文中。

### 6.2 兼容模式与固定模式对比

| 维度 | 兼容模式（Legacy mode） | 固定模式（Pin mode） |
| --- | --- | --- |
| 信任根来源 | 公共 CA 证书包或明文传输 | 经 USB 或局域网信任建立安装的服务器证书与固定 TLS 名 `rodak-<16 位十六进制>.local` |
| HTTP | `http` 或 `https` | 仅限固定源站上的 `https` |
| MQTT | Rodak 省略 `transport` | Rodak 下发 `transport: mqtts`，RodakOS 强制要求 MQTTS 且 Broker 主机名等于固定 TLS 名 |
| `http_base_url` | 任意源站（默认取引导源站） | **必须**匹配当前固定的 HTTPS 源站 |
| 实时语音 | `ws://`（或受信 HTTPS 反代后的 `wss://`） | 仅限固定源站上的 `wss://` |
| HTTP 重定向与公共 CA 回退 | 允许 HTTP 客户端默认处理 | 全部禁用 |
| OTA 与外观产物下载 | 已配置源站 | 同一固定证书与固定 TLS 名 |
| 令牌续期被拒 | 退回绑定流程 | 保留身份并上报失败，不自动重配 |
| 修改配网引导 URL | 下次引导前清空 AIoT、MQTT 与语音缓存 | 作为待验证候选暂存端点与证书，仅在通过认证后才晋升生效 |

串口配网仅下发 WiFi、引导 URL 与可选服务器信任锚点，绝不下发 MQTT 或语音凭据，详见[串口配网](serial-provisioning.md)与[扫码配网](qr-provisioning.md)。

## 7. 统一 MQTT

### 7.1 `unifiedMqtt` 描述符

MQTT 载荷版本号（`protocol_version: 2`）独立于 `rodak-aiot` 协议版本 `1`。

```json
{
  "protocol_version": 2,
  "broker_address": "rodak.local",
  "broker_port": 1883,
  "username": "aa:bb:cc:dd:ee:ff",
  "password": "<access token>",
  "keepalive": 240,
  "device_key": "aa:bb:cc:dd:ee:ff",
  "http_base_url": "http://rodak.local:8080",
  "http_bearer_token": "<access token>",
  "home_enabled": 0,
  "topics": {
    "telemetry": "devices/aa:bb:cc:dd:ee:ff/telemetry",
    "shadow_report": "devices/aa:bb:cc:dd:ee:ff/shadow/report",
    "shadow_desired": "devices/aa:bb:cc:dd:ee:ff/shadow/desired",
    "ota_notify": "devices/aa:bb:cc:dd:ee:ff/ota/notify",
    "ota_progress": "devices/aa:bb:cc:dd:ee:ff/ota/progress",
    "commands": "devices/aa:bb:cc:dd:ee:ff/commands/+",
    "pc_status": "devices/aa:bb:cc:dd:ee:ff/pc_status",
    "home_prefix": "rymcu/home/v1"
  }
}
```

Rodak 固定返回上方全部字段：

- `username` 等于 `device_key`，`password` 与 `http_bearer_token` 均等于访问令牌。
- `keepalive` 固定为 `240`，`protocol_version` 固定为 `2`。
- `home_enabled` 为整数 `0` 或 `1`（*说明性：*RodakOS 在此处忽略 JSON 布尔值）。
- `home_prefix` 为全屋共享的家庭主题前缀（默认 `rymcu/home/v1`），Broker ACL 允许设备在其下订阅与发布（*说明性：*RodakOS v1 仅持久化保存，暂未订阅）。
- 固定模式额外附加 `"transport": "mqtts"`，兼容模式省略 `transport`。

*说明性：*对接其他省略可选字段的服务端时，RodakOS 采用以下缺省推导：

| 字段 | 缺省推导值 |
| --- | --- |
| `broker_address` | 引导源站主机名（仅限兼容模式） |
| `broker_port` | 引导响应的 `mqttPort`，否则取 `1883` |
| `username` | `device_key` |
| `password` | 访问令牌 |
| `device_key` | WiFi STA MAC 设备标识 |
| `http_base_url` | 引导源站 |
| `keepalive` | `240` |
| `protocol_version` | `2` |
| 除 `home_prefix` 外的设备主题 | 按 §7.3 推导 `devices/{deviceKey}/...` |

### 7.2 兼容别名表

*说明性。*Rodak 固定下发标准字段名；在 v1 兼容窗口内，RodakOS 按下表顺序取首个匹配别名：

| 标准字段 | 兼容别名 |
| --- | --- |
| `unifiedMqtt`（令牌响应） | `unified_mqtt`、`mqttConnectInfo`、`mqtt_connect_info`、`mqtt`，否则回退读取引导根对象 |
| `broker_address` | `brokerAddress`、`host`、`address`、`broker.address`、`broker.host`、`broker.brokerAddress`、引导响应 `mqttHost`/`mqtt_host` |
| `broker_port` | `brokerPort`、`port`、`broker.port`、`broker.brokerPort`、引导响应 `mqttPort`/`mqtt_port` |
| `protocol_version` | `protocolVersion` |
| `password` | `httpBearerToken`、`http_bearer_token` |
| `device_key` | `deviceKey` |
| `http_base_url` | `httpBaseUrl`、`baseUrl` |
| `home_enabled` | `homeEnabled` |
| `topics.shadow_report` 等 | 对应驼峰写法（如 `shadowReport`、`otaNotify`、`pcStatus`、`homePrefix`） |
| `requestId`、`requestToken`、`pairingCode`、`expiresAt` | 对应下划线写法 |
| `realtimeVoice` | `realtime_voice` |

### 7.3 主题列表与访问控制

| 主题 | 方向 | QoS | Retain | 载荷 Schema |
| --- | --- | --- | --- | --- |
| `devices/{k}/telemetry` | 设备 → 服务端 | 0 | 否 | [telemetry](../contracts/rodak-aiot/v1/schemas/telemetry.schema.json) |
| `devices/{k}/shadow/report` | 设备 → 服务端 | 0 | 否 | [shadow-report](../contracts/rodak-aiot/v1/schemas/shadow-report.schema.json) |
| `devices/{k}/ota/progress` | 设备 → 服务端 | 0（RodakOS 在 `stepCode: staged` 时用 1） | 否 | [ota-progress](../contracts/rodak-aiot/v1/schemas/ota-progress.schema.json) |
| `devices/{k}/effects/receipt` | 设备 → 服务端 | 0 | 否 | [effect-receipt](../contracts/rodak-aiot/v1/schemas/effect-receipt.schema.json) |
| `devices/{k}/commands/{commandNo}/ack` | 设备 → 服务端 | 0 | 否 | [command-ack](../contracts/rodak-aiot/v1/schemas/command-ack.schema.json) |
| `devices/{k}/shadow/desired` | 服务端 → 设备 | 0 | 否 | [shadow-desired](../contracts/rodak-aiot/v1/schemas/shadow-desired.schema.json) |
| `devices/{k}/ota/notify` | 服务端 → 设备 | 0 | 否 | [ota-notify](../contracts/rodak-aiot/v1/schemas/ota-notify.schema.json) |
| `devices/{k}/commands/{commandNo}` | 服务端 → 设备 | 0（设备订阅 `commands/+`） | 否 | [command-request](../contracts/rodak-aiot/v1/schemas/command-request.schema.json) |
| `devices/{k}/pc_status` | 服务端 → 设备 | – | – | 预留兼容主题，无内置发送方 |
| `devices/{k}/inbox/changed` | 服务端 → 设备 | 0 | 否 | [inbox-changed](../contracts/rodak-aiot/v1/schemas/inbox-changed.schema.json)（草案，§7.6） |

- Broker ACL 仅放行本设备上述主题及 `home_prefix` 子树，不限制 QoS 或保留位；自 Rodak 1.1.1 起，订阅 ACL 允许设备订阅自身标识下的 `inbox/changed`（§7.6），订阅其他设备标识时返回 SUBACK `128`。
- `effects/receipt` 固定为 `devices/{k}/effects/receipt`，虽未列入 `topics` 与 `mqttConnectInfo.publishTopics`，但 Broker ACL 显式放行。
- 每次订阅立即触发服务端按需补发：`shadow/desired` 推送当前期望快照，`commands/+` 推送待处理命令，`ota/notify` 推送最新活跃且已附加签名的 OTA 任务，重连后无需额外轮询。
- 设备在 WiFi 取得地址后建连，并在建连成功后立即上报一次遥测与上报影子。
- `pc_status` 仅作固件兼容保留，Rodak 无内置采集器（未来可由外部宿主采集器转发），主题保持静默属正常现象。
- *说明性：*其他受权组件也可能向本设备的 `devices/{k}/`（不含 `shadow/desired`）发布自定义报文，设备**必须**严格校验每条入站报文。

完整通道定义见 [`asyncapi.yaml`](../contracts/rodak-aiot/v1/asyncapi.yaml)。

### 7.6 消息中心（草案）

> 状态：草案。RodakOS 与 Rodak 均已实现该链路（`unifiedMqtt.topics.inbox_changed`、Broker ACL 以及下方 HTTPS 快照与动作接口）。设备在 MQTT 建连及至多每 15 分钟也会经 HTTPS 刷新，因此丢失通知仅会延迟同步。线路结构仍可能演进。

服务端为已绑定设备保存家庭通知与待办提醒，并独立决定是否同时发起语音播报。`voice.announce`（§8.4）只是带 30 秒认领窗口的瞬时播报请求（跳过离线设备，也承载语音点播音乐），绝非消息记录；是否播报过语音不代表记录是否落库，播报完成也不代表用户已听见或已读。

四个标识符将网络重试与过期界面操作严格区分开：

| 字段 | 含义 | 设备可执行动作 |
| --- | --- | --- |
| `noticeId` | 单条展示通知记录 | 标为已读 |
| `todo.taskId` | 待办事项本体 | 完成待办 |
| `todo.occurrenceId` | 该待办当前触发的提醒实例 | 延后 10、30 或 60 分钟 |
| `announceSeq` | 单次主动语音播报尝试（§8.4） | 无（不属于消息记录） |

交互流程：

1. 服务端新增或变更记录后递增 `inboxRevision`，并发布不含正文的 [`inbox/changed`](../contracts/rodak-aiot/v1/schemas/inbox-changed.schema.json)（信号可丢失、重复或合并，空对象也合法）。
2. 设备持访问令牌访问固定 HTTPS 源站的 `GET /api/v1/aiot/devices/inbox`，拉取按最新排序且含总 `unreadCount` 的[收件箱快照](../contracts/rodak-aiot/v1/schemas/inbox-snapshot.schema.json)（开机、重绑、收到未知高版本号通知及至多每 15 分钟全量拉取一次）。
3. 设备向 `POST /api/v1/aiot/devices/inbox/actions` 提交[动作请求](../contracts/rodak-aiot/v1/schemas/inbox-action-request.schema.json)，获取[动作结果](../contracts/rodak-aiot/v1/schemas/inbox-action-result.schema.json)。

核心规则：

- 设备锁屏只是无 PIN 码的滑动遮罩，因此服务端仅下发全屋家庭可见的记录。
- `opId` 由设备端生成，服务端按绑定维度保留 7 天幂等记录：同一请求重发直接返回原结果，确保丢响应重试至多生效一次；同一 `opId` 搭配不同请求内容返回业务 `409`。
- `conflict` 表示记录已在桌面端等其他入口变更，响应中的 `item` 携带最新状态供界面直接刷新，不算用户错误；`rejected` 为终态拒绝。
- 延后截止时刻由服务端按自身时钟计算，仅作用于当前 `occurrenceId`，不移动周期性待办的后续提醒。
- 解除绑定仅清除该设备的收件箱视图，家庭记录仍保留在服务端。

*说明性：*RodakOS 在内存中最多保存 40 条记录（零 NVS 写入），由单一工作任务串行发起 HTTPS 请求并在语音、WebRTC、OTA 或外观下载活跃期间暂停让路；离线时禁用完成与延后按钮，未获应答的请求显示“待核对”并仅用原 `opId` 重试。已完成待办在列表保留 24 小时；2026-11-27 在 BigSmart 实机验证了服务端变更后 1 秒内收到 `inbox/changed` 同步，以及点击延后 10 分钟与完成待办各按独立 `opId` 幂等生效一次。

## 8. 远程命令

### 8.1 命令信封

命令下发至 `devices/{k}/commands/{commandNo}`。Rodak 命令号格式：普通命令为无连字符 UUIDv4（32 位十六进制），推流启动为 `rodak-video-start-<32 位十六进制>`，推流信令为 `rodak-video-<32 位十六进制>`，推流停止为 `rodak-video-stop-<32 位十六进制>`。载荷为含 `command`（或 `type`）及参数的 JSON 对象（`ping` 同时允许纯文本或 JSON 字符串）；受管推流命令另附 `_meta["rodak/videoSignal"]`（`schema: "rodak.videoSignal.v1"`、`dispatchId`），RodakOS 直接忽略 `_meta`。

设备在 `devices/{k}/commands/{commandNo}/ack` 上回复一次：

```json
{"status": "ok", "result": {"pong": true, "firmware": "1.4.0"}}
{"status": "error", "errorCode": "unsupported_command"}
```

`ok` 仅代表已准入受理，对异步命令不代表已完成执行（§10）。

### 8.2 命令清单

| 命令名 | 必填字段 | 成功 `result` | 规范延伸 |
| --- | --- | --- | --- |
| `ping` | – | `{pong: true, firmware}` | – |
| `voice.announce` | `announceSeq`、`priority`（`normal` 或 `urgent`，Rodak 固定携带） | 无 | §8.4 |
| `camera.stream.start` / `display.stream.start` | Rodak 下发 `sessionId`（UUIDv4）、`transport`、`width: 320`、`height: 240`、`fps: 5`、`expiresAt`、可选 `clientId` 及屏幕推流 `quality: 65`（RodakOS 仅强制要求 `sessionId`） | `{sessionId, transport: "webrtc-datachannel", startCommandNo}` | [WebRTC 对端集成](esp-peer-integration.md) |
| `camera.stream.stop` / `display.stream.stop` | `sessionId`、`startCommandNo`（Rodak 固定携带，RodakOS 兼容缺省） | `{sessionId, startCommandNo, stopOutcome}` | [精确流停止](mqtt-command-semantics.md#exact-stream-stop-026) |
| `camera.stream.signal` / `display.stream.signal` | `sessionId`、`type`（`sdp`/`candidate`）、base64 `data` | `{sessionId}` | [WebRTC 对端集成](esp-peer-integration.md) |

其余未知命令一律返回 `unsupported_command`。契约中不存在 `volume.set` 命令，音量与灯光统一走期望影子（§9.3）。

相机与屏幕推流会话互斥。后续流状态与信令回调复用启动命令的 `/ack` 主题，写入 `result.cameraStream` 或 `result.displayStream`；它们属于旁路消息，绝不将启动命令结单或覆盖首条应答。

Rodak 按三步归类普通命令 ACK：

1. 旁路信令：顶层 `event` 为 `signal`/`state`，或 `cameraStream`/`camera_stream`/`displayStream`/`display_stream` 内含 `event: signal|state` 或 `type` 为 `sdp`/`offer`/`candidate`/`ice-candidate`。
2. 失败：`status: "error"` 或 `ok: false`，接受任意字符串 `errorCode` 并依次从 `errorMessage`、`message`、`errorCode`、`error_code` 提取详情。
3. 成功：其余所有非旁路应答（含纯文本；推流信令与停止 ACK 额外要求匹配的会话字段，且首条终态结果一经写入即冻结）。

### 8.3 错误码定义

| `errorCode` | 触发原因 |
| --- | --- |
| `unsupported_command` | 未知命令名，或已知命令未绑定处理结果。 |
| `invalid_payload` | 字段格式错误、歧义重复 JSON 键、内嵌 NUL 字节或非法 `announceSeq`。 |
| `missing_session_id` | 推流命令缺少 `sessionId`。 |
| `invalid_start_command_no` | 携带的 `startCommandNo` 为空、非字符串或超过 128 字节。 |
| `invalid_signal` / `invalid_signal_encoding` | 信令 `type`/`data` 非法，或 `data` 不是合法 base64。 |
| `camera_stream_unavailable` / `display_stream_unavailable` | 当前固件构建未编入对应推流服务（先于会话校验检查）。 |
| `camera_stream_busy` / `display_stream_busy` | 已有另一路推流处于活跃状态。 |
| `camera_stream_start_failed` / `display_stream_start_failed` | 原生推流启动失败。 |
| `camera_stream_not_found` / `display_stream_not_found` | 未知会话、`startCommandNo` 不匹配、流类别不符或清理证明已过期。 |
| `camera_signal_rejected` / `display_signal_rejected` | WebRTC 对端拒绝该信令。 |
| `stream_instance_capacity_exceeded` | 流实例随机数耗尽。 |
| `stream_lease_expired`、`command_scope_expired` | 命令执行期间连接纪元或授权域发生切换。 |
| `voice_unavailable` | 当前固件构建未编入主动语音播报处理器。 |
| `busy` | 设备无法接纳当前播报、Actor 队列已满或达到用户在途命令上限（按同一 `commandNo` 缓存终态失败，重试需分配新 `commandNo`）。 |
| `command_timeout`、`command_abandoned` | 延迟执行的用户命令超时或在完成前被放弃（记为该 `commandNo` 的终态失败）。 |
| `command_conflict` | 同一 `commandNo` 的原始载荷字节不一致。 |
| `command_result_unavailable` | 同一 `commandNo` 命中墓碑记录，应答正文已被淘汰（原命令可能已执行）。 |
| `command_limits_exceeded`、`command_hash_failed`、`command_capacity_exceeded` | 重放账本准入失败。 |

### 8.4 `voice.announce` 主动播报命令

```json
{"command": "voice.announce", "announceSeq": 17, "priority": "normal"}
```

服务端规则：

- 目标设备停用、离线或已有挂起/已认领的播报时，Rodak 直接跳过下发。
- `announceSeq` 为服务端进程内从 `1` 递增的序号（*说明性：*RodakOS 对超过 `4294967295` 的值返回 `invalid_payload`）。
- Rodak 为播报文本保留 30 秒认领窗口；超时认领会收到 `reason: "announce-expired"` 的 `session.end`，且断线重连或服务端重启后绝不补发过期播报。

设备端规则：

- MQTT 命令正文不携带播报文本，语音内容仅在完成认证的语音会话内传输（见[实时语音 §8](rodak-realtime-voice-contract-v1.md#8-server-initiated-announce)）。
- 参数校验先于处理器可用性检查：非法 `announceSeq` 即使在无语音构建（`voice_unavailable`）上也返回 `invalid_payload`。
- 仅精确字符串 `"urgent"` 视为紧急播报，其余取值或缺省均按 `normal` 处理。
- 本地音乐播放期间拒绝 `normal` 播报并返回 `busy`；`urgent` 播报会暂停音乐并在播报结束后恢复。
- 语音助手空闲时立即排队建连；正在对话时最多保留一条待播请求（新请求覆盖旧请求），无法接纳时返回 `busy`。
- 请求入队或挂起时发送唯一一条 `{"status":"ok"}` ACK（仅确认受理，后续 WebSocket 建连失败不再补发第二条 ACK），本地 30 秒认领窗口超时后自动丢弃（详见[系统架构](architecture.md)）。

### 8.5 重放规则摘要

- 设备在每个授权域内保留最近 64 个 `commandNo`：相同字节直接重放原终态 ACK（含 `busy` 与 `command_timeout`），字节不同返回 `command_conflict`。
- 整机重启、容量淘汰或更换授权域会清除去重记录。
- 服务端每次发送新命令或重试都**必须**分配全新的 `commandNo`，每次新建推流都**必须**分配全新的启动 `commandNo`。
- 完整重放账本与租约规范见 [MQTT 命令语义](mqtt-command-semantics.md)。

<a id="9-shadow-and-telemetry"></a>
## 9. Shadow 与遥测

### 9.1 遥测上报（`telemetry`）

| 字段 | 类型 | 出现条件 |
| --- | --- | --- |
| `firmware` | 字符串 | 始终出现 |
| `wifi_rssi` | 整数（dBm） | WiFi 已关联 |
| `volume` | 0–100 整数 | 存在音频输出能力 |
| `battery` | 0–100 整数 | ADC 采样有效 |
| `charging` | 布尔值 | 充电检测有效 |
| `free_heap`、`minimum_free_heap_size`、`uptime_ms` | 整数 | 始终出现 |
| `ota_slot` | 字符串 | 始终出现 |
| `sensors` | 对象 | 存在环境传感器读数（见下） |

`sensors` 为可选结构化环境数据对象：

- `temperature_c`：`-40` 至 `125`（°C）之间的有限数值，仅在温度读取成功时出现。
- `humidity_rh`：`0` 至 `100`（%RH）之间的有限数值，仅在相对湿度读取成功时出现。
- `temp_humidity`：可选对象 `{status, model?, address?, temperature_c?, humidity_rh?}`，`status` 取 `"ok"`、`"offline"` 或 `"error"`，`model` 为非空传感器型号（如 `"aht20"`、`"sht3x"`），`address` 为 7 位 I2C 十六进制地址（`"0x38"`、`"0x44"`、`"0x45"`），读数与顶层数值保持一致。

ADC 或传感器读取失败/离线时**必须**省略 `battery`、`temperature_c` 与 `humidity_rh`，严禁填入猜测值。*说明性：*Rodak 接受任意遥测对象，读取 `firmware` 或 `firmwareVersion`，对物模型外字段仅记录告警。

### 9.2 上报影子（`shadow/report`）

| 字段 | 内容 |
| --- | --- |
| `firmware` | 当前运行固件版本 |
| `volume` | 已接受的输出音量配置（0–100） |
| `light` | `{id, available, last_error, configurationRevision, application, enabled, brightness, color{r,g,b}}` |
| `battery`、`charging` | 同 §9.1 |
| `appearance` | 外观资源状态，见[外观资源定制](appearance-customization.md) |
| `voice_identity` | §9.4 |
| `sensors` | 可选环境传感器状态，遵守 §9.1 范围与禁填猜测值规则（`status` 为 `"offline"` 或 `"error"` 时**必须**省略数值读数） |
| `capabilities` | 可选节点能力画像 `{profile, ota_mode, features}`（如 `"phone-os"`/`"headless-aiot"`、`"sd-recovery"`/`"direct-ab"` 及去重非空特性数组；BigSmart 默认省略以保持既有报文逐字节兼容） |

Rodak 将整份扁平对象存为最新上报快照、递增影子版本号并特殊合并 `voice_identity`。建连及无关本地变更同样会触发上报影子，因此上报快照本身不构成某次期望写入已执行的证据（§10）。

### 9.3 期望影子（`shadow/desired`）

Rodak 每次下发完整影子快照：

```json
{
  "deviceKey": "aa:bb:cc:dd:ee:ff",
  "shadowVersion": 42, "version": 42,
  "desired":  {"volume": 30},
  "reported": {"firmware": "1.4.0", "volume": 60},
  "state": {"desired": {"volume": 30}, "reported": {"firmware": "1.4.0", "volume": 60}},
  "_meta": {"rodak/shadowWrite": {"dispatchId": "a3bb189e-…"}}
}
```

- `shadowVersion` 与 `version` 相等，新设备初始为 `0`，每次落库上报或期望写入均加 `1`。
- 每条 MQTT 期望消息恰好带一个 `_meta` 条目：`rodak/shadowWrite`（常规同步，含订阅补发）或 `rodak/deviceEffect`（关联操作）；HTTP `GET /shadow/desired` 返回不含 `_meta` 的同一快照。
- Rodak 校验 JSON 结构上限（64 KiB、深度 32、纯对象、禁原型污染键）并专门校验 `voice_identity`。

设备从根级 `desired` 或 `state.desired` 读取字段：

| 字段 | 处理规则 | 详细规范 |
| --- | --- | --- |
| `volume` | 整数，截断至 0–100 | [MQTT 音量操作](mqtt-volume-effects.md) |
| `light` | 板载 RGB 灯补丁（缺 `id` 时选中首盏已发现灯） | [MQTT 灯光补丁](mqtt-light-effects.md) |
| `appearance` | 签名外观资源部署 | [外观资源定制](appearance-customization.md) |
| `voice_identity` | §9.4 | [语音身份与唤醒词](voice-identity-wake-word.md) |

带 `_meta["rodak/deviceEffect"]` 的关联期望消息每次只选择一个能力域：

| `schema` | `operation` | `requested` |
| --- | --- | --- |
| `rodak.mqtt-volume-effect.v1` | `volume.set` | `{volume}` |
| `rodak.mqtt-light-effect.v1` | `light.patch` | `{lightId, patch}`（仅含 `enabled`、`brightness`、`color{r,g,b}`） |

同时携带 `effectId`（音量为 UUIDv4，灯光为 `light:<shadowVersion>:<UUIDv4>`）、64 位十六进制 `parametersHash`、`dispatchId` 与 `shadowVersion`。设备在 `effects/receipt` 上返回回执（不超过 16 KiB，在 `receipt` 与 `errorCode` 之间二选一；`receipt` 固定含 `physicalVerified: false` 与 `persistence: volatile`，`errorCode` 取 `stale-shadow`、`effect-conflict`、`effect-capacity`、`invalid-request` 或 `outcome-unknown`），由 Rodak 核对原始已认证 MQTT 连接后采纳。

### 9.4 语音身份（`voice_identity`）

```json
{"voice_identity": {"name": "罗达克", "wakeWord": "你好达克", "wakeCommand": "ni hao da ke",
                    "mode": "persistent", "revision": 1}}
```

- `mode` 取 `persistent`（省略 `expiresAtMs`，RodakOS 也兼容 `0`）或 `temporary`（新增或变更时**必须**携带未来的正安全整数 Unix 毫秒 `expiresAtMs`；到期后原样重发时设备上报 `expired`）。
- `revision` 为正 `uint32`；文本字段去除空白后非空且不含 C0 控制字符或 DEL，`name` 与 `wakeWord` 各限 32 UTF-8 字节，`wakeCommand` 限 128 字节。
- 上报影子补充 `status`（`applied`、`expired`、`pending`、`pending_clock`、`rejected`、`recovery_failed`）、`runtime`、`model`、`revisionWatermark`、`activeConfirmed` 与可选 `error`。
- 不高于 `revisionWatermark` 的旧版本**不得**重新激活，同版本号内容冲突直接拒绝，且 `voice_identity` 绝不充当音量回执。

## 10. 执行证据分级

每层信号仅证明本层事实，绝不向上隐含更高层保证：

| 等级 | 信号 | 可证明事实 | 不证明事实 |
| --- | --- | --- | --- |
| L0 | 本地 MQTT 发布调用返回 | SDK 已接纳该报文 | Broker 或设备已收到 |
| L1 | 命令 ACK 返回 `ok` | 设备已准入受理该命令 | 异步执行完成、实际播报或物理生效 |
| L2 | 上报影子数值 | 设备当前已接受的软件配置快照 | 该数值由某次特定期望写入触发 |
| L3 | 关联回执（`effects/receipt`） | 单次关联操作已到达声明的软件执行阶段 | 扬声器实际发声或灯珠实际发光 |
| L4 | 硬件实测观测 | 真实物理声光电输出 | – |

当前固件对音量与灯光至多宣称 L3（`physicalVerified: false`）。

## 11. 实时语音衔接

Rodak 在每次引导响应与令牌响应中固定下发符合[实时语音 v1 契约](rodak-realtime-voice-contract-v1.md)的 `realtimeVoice` 描述符（端点 `<ws|wss>://<源站>/api/v1/aiot/devices/realtime-voice`，上行 16 kHz / 下行 24 kHz Opus、60 ms 帧长、8192/65536 字节上限、7 项能力、12 个基础事件、3 种 VAD 策略且首选 `hybrid-fallback`）。RodakOS 将其与 AIoT 令牌同事务持久化，建连时复用同一访问令牌作为 `Authorization: Bearer`，并拒绝任何旧版小智 WebSocket 对象。

## 12. OTA 固件升级

```mermaid
sequenceDiagram
  participant S as Rodak
  participant D as RodakOS
  participant R as Recovery app
  S->>D: MQTT ota/notify {protocolVersion, taskNo, packageCode, fromVersion?, toVersion}
  D->>S: GET /api/v1/ota/check
  S-->>D: {upgradeAvailable, taskNo, packageCode, fromVersion, toVersion}
  D->>S: POST /api/v1/ota/download-ticket {taskNo}
  S-->>D: {taskNo, ticketId (UUID), expiresInSeconds: 600}
  D->>S: GET /api/v1/ota/manifest/{taskNo}?ticketId=...
  D->>S: GET manifest.url, normally /api/v1/ota/artifacts/{taskNo}?ticketId=...
  D-->>S: ota/progress check, prepare, download (QoS 0), staged (QoS 1)
  D->>R: reboot into Recovery, write ota_0
  D->>S: POST /api/v1/ota/tasks/{taskNo}/result {success, detail}
  D-->>S: ota/progress success | failed | result_rejected
```

- 任务号格式为 `ota_<毫秒时间戳>_<8 位十六进制>`，所有 OTA HTTP 请求均使用 `http_base_url` 与 `Authorization: Bearer <访问令牌>`。
- 未附加单任务签名的 `manifestVersion: 2` 任务不会触发 `ota/notify`。
- RodakOS 安装的清单**必须**具备 `manifestVersion: 2`、一致的 `taskNo` 与 `version`、`packageCode`、`fileSize > 0`、64 位小写十六进制 `sha256` `checksumValue`、`signatureType: rsa2048-sha256`、512 位小写十六进制 `signatureValue`，以及可选 `signingKeyId`、`productKey`、`targetSlot`；RSA PKCS#1 v1.5 SHA-256 签名原文为：

```text
rodakos-ota-v2\n<productKey>\n<targetSlot>\nrsa2048-sha256\n<taskNo>\n<version>\n<fileSize>\n<checksumValue>\n
```

- `<productKey>` 默认为 `rymcu-bigsmart`，`<targetSlot>` 取 `"ota_0"`（BigSmart 16 MiB SD 卡暂存 + 出厂 Recovery 单槽布局）或 `"ota_ab"`（4 MiB+ 无 SD 卡开发板的 Direct A/B 双槽布局，详见[模块化 AIoT 设计](modular-aiot-design.md)）。
- 清单错误返回业务码：`403` 票据无效或过期、`404` 非本设备任务、`409` 任务已终态或缺少签名。
- 产物下载正常返回 HTTP `200` 或满足 RFC 9110 单区间的 `206`（越界区间返回 `416`，票据或任务错误以 `403`/`404`/`409` HTTP 状态码返回 JSON 信封；设备**不得**将非 2xx 响应体写入固件分区）。
- SD-Recovery 板型（`ota_0`）在主固件与 Recovery 写入 `ota_0` 前双重校验大小、SHA-256 与签名；Direct A/B 板型（`ota_ab`）在调用 `esp_ota_begin()` 前校验 RSA-2048 签名与备用分区容量，并在 `esp_ota_end()` 与 `esp_ota_set_boot_partition()` 前核对总字节数与 SHA-256。
- 进度上报绝不将任务结单，仅 `POST /tasks/{taskNo}/result`（`success` **必须**为 JSON 布尔值，否则返回业务 `400`）写入 `succeeded` 或 `failed`。
- 失败 `errorCode`、A/B 恢复日志、回滚与启动确认规则见 [MQTT 与 SD Recovery OTA](mqtt-ota-sd-recovery.md)。

## 13. 组件职责归属

| 职责边界 | 固件归属组件 |
| --- | --- |
| 设备身份与凭据事务持久化 | `DeviceCloudConfigService` |
| MQTT 连接、主题、影子、命令、遥测 | `UnifiedMqttService` |
| OTA 下载暂存、恢复日志、Recovery 交接、结果上报 | `OtaUpdateService` 与出厂 Recovery 镜像 |
| 语音身份策略与水位线 | `VoiceWakeService` |
| 实时语音传输层 | `RodakRealtimeVoiceTransport`（`rodak-realtime-voice/v1`） |
| 小智兼容性 | 无（小智不属于 RodakOS 线路或凭据路径） |

## 14. 机器可读契约与验证锚点

[`contracts/rodak-aiot/v1/`](../contracts/rodak-aiot/v1/README.md) 收录 `openapi.yaml`（§4、§12）、`asyncapi.yaml`（§7.3）、`schemas/*.schema.json` 及 `examples/valid/` 与 `examples/invalid/` 正反例夹具（其中签名清单夹具使用测试公钥 `examples/ota-signing-public-key.pem` 验签）。

| 报文方向 | Schema 描述范围 |
| --- | --- |
| Rodak → 设备（HTTP 响应、期望影子、OTA 通知、命令） | Rodak 真实发出的精确结构。 |
| 设备 → Rodak（请求、遥测、上报影子、ACK、回执、进度） | RodakOS 真实发出的结构（服务端兼容更宽旧别名的位置在 Schema 描述中注明）。 |

`python3 -I tools/check_aiot_contract.py` 校验全部夹具、Schema 引用与 OTA 签名；主机测试 `tests/app_model/contract_fixture_test.cc` 将同一批夹具喂给固件生产解析器。

其余固件验证锚点：

- 主机单元测试：`tests/app_model/device_pairing_protocol_test.cc`、`tests/app_model/device_pairing_policy_test.cc`、`tests/app_model/mqtt_credential_refresh_policy_test.cc`、`tests/app_model/voice_identity_test.cc`、`tests/app_model/realtime_voice_contract_test.cc` 与 `tests/mqtt_volume_service/`。
- `tests/voice_volume_service/`：覆盖主动播报准入、挂起替换与 30 秒认领过期。
- 实机烧录与配网验证：[串口配网](serial-provisioning.md)与保留 Recovery 的 `flash_and_test.ps1` 流程。

当前测试计数与构建证据见 [AIoT 固件实现说明](aiot-implementation-notes.md#verification-evidence)。

## 15. 变更记录

| 日期 | 变更内容 |
| --- | --- |
| 2026-12-08 | 支持多产品 `productKey` / `credentialKey`（内置 4 款原型键及匹配 `^[a-z0-9]+(-[a-z0-9]+)+$` 的自定义键，最长 64 字符）与 `GET /bootstrap` 可选 `?productKey=<key>`（§3、§4）；遥测与上报影子新增可选 `sensors` 与 `capabilities`（§9.1、§9.2）；`rodakos-ota-v2` 签名第 2、3 行参数化 `<productKey>` 与 `<targetSlot>`（`ota_0` 或 `ota_ab`，默认保持 `rymcu-bigsmart` 与 `ota_0`，§12）。 |
| 2026-11-30 | 按 Rodak 1.1.1 修正 §7.3：Broker 订阅 ACL 放行本设备 `inbox/changed`，跨设备订阅返回 SUBACK `128`。 |
| 2026-11-27 | 新增消息中心草案（§7.6）：`inbox/changed` 变更通知、`GET /api/v1/aiot/devices/inbox` 快照及带 `opId` 与 `expectedRevision` 的幂等动作接口。 |
| 2026-11-20 | 对齐服务端真实行为：HTTP `200` 业务错误信封、五种绑定状态、秒级 `confirmed` `expiresAt`、`/auth/token` 错误码、完整 `mqttConnectInfo`、整型 `home_enabled`、带 `_meta` 期望影子、`rodak/videoSignal`、RFC 9110 `Range` 与 `/trust` 路由，并拆出 [MQTT 命令语义](mqtt-command-semantics.md)与 [AIoT 固件实现说明](aiot-implementation-notes.md)。 |
| 2026-11-05 | `rymcu-bigsmart` 物模型声明上报灯光属性字段。 |
| 2026-10-26 | 停用服务端内置主机状态采样，保留 `pc_status` 供后续宿主采集器转发。 |
| 2026-10-21 | 移除会话级语音 MCP 调音路径（见[历史归档](archive/2026-10-21-voice-volume-mcp.md)）。 |
| 2026-10-06 | 新增携带 `startCommandNo` 与 `stopOutcome` 的精确流停止（026）。 |
