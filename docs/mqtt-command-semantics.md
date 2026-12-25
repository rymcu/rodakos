# MQTT 命令语义

> [English](en/mqtt-command-semantics.md)
>
> 隶属 [Rodak AIoT v1](rodak-aiot-contract-v1.md)，阅读本文前请先读该契约第 8 节。
> 本文规范命令重放账本、精确流停止（Exact Stop）与流结果投递行为。
> 标为*说明性（Informative）*的段落描述当前 RodakOS 实现细节。

主契约定义了命令名、载荷与错误码；本文规定命令何时真正执行、何时重放缓存应答，以及跨断连重连后服务端仍能收到哪些结果。

## 术语定义

| 术语 | 含义 |
| --- | --- |
| 授权域（Authority） | 签发当前凭据的服务端身份。切换授权域会清空重放账本。 |
| 客户端代次（Generation） | MQTT 客户端实例计数器。每次重建客户端递增代次。 |
| 连接纪元（Connection epoch） | 同一客户端代次内的连接计数器。每次重连递增纪元。 |
| 实例随机数（Instance nonce） | 单次流启动分配的不复用编号，用于区分 `sessionId` 相同的先后两次会话。 |
| 流租约（Stream lease） | 客户端代次、连接纪元、实例随机数与会话 ID 的四元组绑定。信令与停止请求必须匹配当前活跃租约。 |
| 清理完成证明（Completed-cleanup proof） | 成功启动的流实例已完成原生停止调用的挥发性记录，用于返回 `already_stopped`。 |
| 墓碑记录（Tombstone） | 应答正文因缓存预算不足被丢弃后保留的已完成命令 ID；重放时返回 `command_result_unavailable`。 |

<a id="command-results-and-replay-boundary"></a>
## 命令结果与重放边界

常规命令失败信封为 `{"status":"error","errorCode":"unsupported_command"}`。相机与画面推流失败使用 `camera_stream_unavailable` / `display_stream_unavailable`、`camera_stream_busy` / `display_stream_busy`、`camera_stream_start_failed` / `display_stream_start_failed`、`camera_stream_not_found` / `display_stream_not_found` 及 `camera_signal_rejected` / `display_signal_rejected`；通用校验错误码为 `invalid_payload`、`missing_session_id`、`invalid_signal` 与 `invalid_signal_encoding`。服务可用性检查先于会话参数校验执行。成功的推流命令返回 `result.sessionId`，启动命令额外返回 `result.transport: webrtc-datachannel` 与原始启动命令号 `result.startCommandNo`。它们属于普通命令应答，不携带关联 `effectId`、参数哈希、配置版本号、持久化保证或硬件执行证据。

<a id="exact-stream-stop-026"></a>
### 精确流停止（026）

新版客户端用原始启动命令号唯一定位目标推流实例：

```json
{"command":"display.stream.stop","sessionId":"preview-session","startCommandNo":"start-command-1"}
```

`camera.stream.stop` 采用相同字段。成功应答包含 `result: {sessionId, startCommandNo, stopOutcome}`：`stopOutcome: stopped` 表示本次请求撤销了匹配的活跃实例且原生停止调用已返回；`already_stopped` 表示在同一 MQTT 代次、同一连接纪元与同一授权域内，最近一次成功启动的匹配实例在此前已完成原生清理。两种结果都不证明物理外设、DMA 或空闲任务已归还资源；原生线程汇合沿用既有阻塞上限，固件不承诺硬实时超时。

每类推流（相机或屏幕）在内存中最多保留一条清理完成证明，仅在成功启动实例的捕获持有者完成原生停止返回后生成；仅撤销租约或收到终态回调不足以生成该证明，启动失败或启动期同步停止的实例也不会生成证明。同类推流的新一轮启动会使旧证明失效，连接纪元或授权域变化会同时清空两类证明，迟到的后台清理绝不回填新作用域。未知会话、`startCommandNo` 不匹配、流类别不符或证明已过期时统一返回对应的 `_stream_not_found`，绝不误停后续新建的替换会话。显式携带的 `startCommandNo` 必须为 1–128 字节非空字符串，否则返回 `invalid_start_command_no`；流请求中出现歧义重复 JSON 键或内嵌 NUL 字节时返回 `invalid_payload`。

精确停止命令的缓存成功应答仅在原保存的代次、纪元与实例随机数仍匹配当前连接及最新清理完成证明时才允许重放；否则本次重投递返回 `_stream_not_found`，同时既不覆写账本中的原始终态记录，也不重复执行原生清理。已缓存的失败结果仍按原失败重放，原始载荷字节变化仍返回 `command_conflict`。这一规则只收紧精确停止的应答重放作用域，不会为已过期租约续期。

为兼容旧版客户端，不带 `startCommandNo` 的停止请求仍可按 `sessionId` 停止当前匹配实例，返回真实启动命令号与 `stopOutcome: stopped`，但不启用 `already_stopped` 语义，缓存重放行为也保持旧逻辑。由于无 `startCommandNo` 的请求无法区分同名新旧会话，新客户端必须为每次推流分配全新的启动 `commandNo` 并随会话保存。64 条命令重放窗口及重启/淘汰边界同样适用，刻意复用已被淘汰的启动命令号无法获得无界恰好一次语义。

### 服务端结果冻结

Rodak 将固件返回的 `status: error` 记为 `failed`，保存首条 ACK 正文、时间戳与错误详情，并冻结首个终态命令结果：重复或冲突应答以及迟到的发布完成/失败回调都无法覆写首条终态结果。HTTP 通道应答采用相同分类规则，两种传输都将命令号绑定到当前已认证设备。服务端终态冻结与下文固件侧结果投递队列彼此独立。

### ACK 主题上的推流旁路回调

相机与屏幕推流回调复用启动命令的 `/ack` 主题，在 `result.cameraStream` 或 `result.displayStream` 中携带 `event: signal` / `state`、会话 ID、对端状态或 SDP/ICE 候选数据。Rodak 将此类消息视为旁路信令：转发合法视频信令不会将启动命令结单，后续状态回调也不会覆盖启动命令的首条结果。收到 `closed`、`disconnected` 或 `failed` 时，Rodak 按主题中的启动命令号查找已持久化的启动请求，核对会话 ID、当前在线设备与流类别：`closed` 正常结束预览，`disconnected` 与 `failed` 标记预览失败。每次新建预览都分配全新 `sessionId`，因此旧会话迟到事件不会误关新预览。

## 重放账本

固件在同一授权域内维护最近 64 个已准入命令号的内存窗口（`components/rodakos_cloud/phone_os/mqtt_command_ledger.h` 与 `components/rodakos_cloud/phone_os/mqtt_command_ledger.cc`）。每条记录准入时处于 `EntryState::kInFlight`（重复投递命中 `Disposition::kInFlight`，可通过 `IsInFlight(Ticket)` 查询），写入最终 ACK 后转为 `EntryState::kCompleted`。原始载荷字节（SHA-256）完全一致的重投递直接重放最终 ACK，不再进入业务处理器；任何字节差异（含 JSON 空白变化）都返回 `command_conflict`。执行中收到相同载荷的重复包既不重跑处理器，也不额外发送第二条应答，等待原请求自然完成即可。

已完成的账本记录不可篡改，包含 `busy`（如 Actor 命令队列或 `UserAppRuntime` 用户在途命令上限饱和）与 `command_timeout` 等失败结果：重投递同一 `commandNo` 只会重放已缓存的 `busy` 或 `command_timeout` ACK，不会重跑命令，因此应用层重试**必须**分配全新的 `commandNo`。同一服务实例上的断线重连、常规令牌刷新与服务启停均保留账本窗口；切换授权域会清空账本，旧授权域的完成凭据无法写入新授权域。精确停止的缓存成功记录在此基础上额外执行上文的作用域核对。

### 容量上限与淘汰规则

命令号上限为 128 字节，输入载荷上限为 256 KiB，已缓存应答正文共享 64 KiB 内存预算。若某条已完成命令的应答正文超出剩余缓存预算，账本将其保留为无正文的墓碑记录，后续重放直接返回 `command_result_unavailable` 且不重新执行；该错误码不代表原命令未生效。账本满 64 条时按首次准入顺序淘汰最早的已完成记录：命中缓存不刷新淘汰顺序，执行中的 `kInFlight` 记录绝不被淘汰。已被淘汰的命令与整机重启不具备去重保证；已缓存的流启动成功应答仅作历史回执，绝不会重新拉起已停止的流。其余账本准入拒绝码为 `command_limits_exceeded`、`command_hash_failed` 与 `command_capacity_exceeded`。

## 跨重连结果投递

MQTT 工作线程在进入命令处理器前先丢弃旧代次或旧纪元的消息。命令 ACK 及相机/屏幕异步信令与状态回调都会捕获初始代次、初始纪元和目标 ACK 主题。有界结果队列会拒绝过期回调，并在连接纪元切换时整队清空。SDK 自定义事件回调在服务锁外复核作用域，通过关闭保留标志的直接 QoS 0 发布接口发送，保证同步断连回调可安全重入；该路径不写入 SDK 发送箱，也不回退到普通 `Publish`，发送失败直接丢弃且不重放。

结果队列上限为 8 条记录、单条载荷 64 KiB、总载荷 128 KiB、主题长度 512 字节；队列满或 SDK 事件通道不可用时打印告警并丢弃结果。已获准入的发送仅允许在原 SDK 连接上完成，本地发送返回成功不等同于 Broker 已确认收到，队列上限也不证明未获确认的命令未曾执行。

## 流租约与并发隔离

流租约同时绑定客户端代次、连接纪元、不复用的实例随机数与 `sessionId`。启动、停止与远端信令共用同一把操作互斥锁；连接纪元切换时立即撤销租约，并在 MQTT 互斥锁外异步调度工作线程清理，因此 SDK 与 WebRTC 对端回调绝不阻塞等待该操作互斥锁。服务 `Stop` 先关闭准入再等待在途操作退出；若某次启动在租约撤销后才返回，会立即自行停止刚创建的实例，旧实例回调无法清掉同 `sessionId` 的新实例。准入过期返回 `command_scope_expired`，实例随机数耗尽返回 `stream_instance_capacity_exceeded`。撤销前已获准入的动作可能执行完毕后再进入清理，租约边界与重放缓存都不会对已执行的硬件动作做物理回滚。

信令发布要求持有当前活跃租约；同纪元的终态事件仅在其实例随机数仍是该类推流最新实例时才允许在清理后发出，一旦被新启动替换即丢弃旧终态事件。数据通道关闭与断连分别映射为既有的 `closed` 与 `disconnected` 线路状态。

### 编译期推流对端裁剪

*说明性。*`components/rodakos_cloud/CMakeLists.txt` 仅在完整 BigSmart 接线或启用 `rtc` Stage A 特性的配方中编译原生推流对端命令分发（`components/rodakos_cloud/phone_os/mqtt_stream_peer_commands.cc`，定义 `RODAKOS_CLOUD_STREAM_PEERS=1`）。未包含推流对端的裁剪配方仍由 `components/rodakos_cloud/phone_os/mqtt_stream_handler.cc` 完整执行作用域、账本与重放检查，并统一返回 `camera_stream_unavailable` 或 `display_stream_unavailable`；对端注入符号在裁剪构建中不予编译，防止无推流构建静默挂载对端。

### 远端输入授权

*说明性。*远端输入保留显式启停开关、序号校验与速率限制。文本、快捷键、指针与延迟导航事件同时携带流租约和独立的启用授权令牌，并在最终触发 LVGL 动作前再次核验：关闭后再开启不会复活旧授权，过期清理不会释放新持有者的按下指针，控制器销毁会使延迟导航立即失效。延迟控制 ACK 还额外持有不透明的对端实例令牌，在对端 API 锁内由实际发送方核对，仅凭序号复用无法在替换后的新对端上伪造授权应答。

### 其他发布通道

常规遥测、影子 `Publish` 与关联操作回执保留各自的 SDK 发送箱路径；服务端仍须将关联回执与发起下发时的原始已认证连接做绑定核验。

## 验证锚点

主机夹具与覆盖边界见 [AIoT 实现说明](aiot-implementation-notes.md)。
