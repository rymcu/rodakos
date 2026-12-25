# Rodak 实时语音 v1 契约

> [English](en/rodak-realtime-voice-contract-v1.md)
>
> Schema：`rodak-realtime-voice/v1`
> 传输层：WebSocket
> 固件实现：`components/rodakos_cloud/phone_os/realtime_voice_contract.h`、`components/rodakos_cloud/phone_os/realtime_voice_contract.cc`、`components/rodakos_cloud/phone_os/voice_assistant_transport.cc` 与 `rodakos_modules/rodakos_voice/phone_os/realtime_voice_transport.cc`
> 标准服务端：Rodak
> 机器可读契约：[`contracts/rodak-realtime-voice/v1/`](../contracts/rodak-realtime-voice/v1/README.md)
> 权威准则：以 Rodak 服务端实际行为为准；本文与服务端行为不一致时更新本文。

本文定义 RodakOS 标准实时语音线路契约。本协议独立于旧版小智（XiaoZhi）协议，Rodak 不包含小智兼容层；RodakOS 在标准描述符下**不得**接受小智字段、事件名、自动问候语或 `/xiaozhi` 端点。

文中的**必须（MUST）**、**不得（MUST NOT）**、**应当（SHOULD）**与**可以（MAY）**按 RFC 2119 解释。标为*说明性（Informative）*的段落描述当前 RodakOS 实现细节。

| 读者角色 | 必读章节 |
| --- | --- |
| 实现服务端 | §1–§5、§7、§8 |
| 实现设备或模拟器 | 全部章节，另读[语音助手](voice-assistant.md)了解固件时序 |
| 校验线路报文 | `contracts/rodak-realtime-voice/v1/schemas/` |

## 1. 来自 AIoT 的语音描述符

Rodak 在引导（bootstrap）响应和每次 AIoT 令牌响应中下发 `realtimeVoice`。*说明性：*RodakOS 同时兼容 `realtime_voice` 别名，并为纯 MQTT 服务端将该描述符视为可选项。一旦出现该描述符，除标明可选外以下字段均为必填。Rodak AIoT 路由下发的标准结构如下（对应 [`realtime-voice-descriptor`](../contracts/rodak-aiot/v1/schemas/realtime-voice-descriptor.schema.json)）：

```json
{
  "schema": "rodak-realtime-voice/v1",
  "protocol": "rodak-realtime-voice",
  "protocolVersion": 1,
  "transport": "websocket",
  "endpoint": "wss://voice.example/api/v1/aiot/devices/realtime-voice",
  "authMode": "device-token",
  "uplink": {
    "codec": "opus",
    "sampleRateHz": 16000,
    "channels": 1,
    "frameDurationMs": 60
  },
  "downlink": {
    "codec": "opus",
    "sampleRateHz": 24000,
    "channels": 1,
    "frameDurationMs": 60
  },
  "limits": {
    "maxAudioFrameBytes": 8192,
    "maxControlBytes": 65536
  },
  "features": ["output_caption"],
  "capabilities": ["session", "audio-input", "audio-output", "speech-boundaries",
                   "interrupt", "assistant-events", "mcp"],
  "events": [
    "session.open", "session.ready", "input.start", "input.stop",
    "wake.detected", "playback.abort", "vad", "output.start",
    "output.stop", "session.end", "mcp", "error"
  ],
  "vadStrategies": ["device-authoritative", "server-authoritative", "hybrid-fallback"],
  "preferredVadStrategy": "hybrid-fallback"
}
```

解析器要求同时具备 `schema`、`protocol`、`protocolVersion`、`websocket` 传输、`device-token` 认证模式、`endpoint`、上下行音频对象、`limits` 及三个能力数组。若设备已安装[服务器信任固定（server trust pin）](trusted-server-discovery.md)，运行时在发送设备 Bearer 令牌前还进一步要求连接当前固定 HTTPS 源站上的 `wss://` 端点并核对固定 TLS 名称，该约束严于解析器对普通协议头的语法兼容。`endpoint` **必须**为带主机与路径的 `ws://` 或 `wss://` URL；设备拒绝查询串、片段、用户信息及旧版小智路径。

上行固定为 Opus、16 kHz、单声道、60 ms 帧长；下行固定为 Opus、单声道，采样率取 8/12/16/24/48 kHz 之一，帧长取 5/10/20/40/60 ms 之一。协商的 `maxAudioFrameBytes` 上限为 64 KiB（作用于 Opus 载荷），`maxControlBytes` 上限为 256 KiB，当前默认值分别为 8 KiB 与 64 KiB。即使描述符宣告更大的控制帧上限，当前固件 WebSocket 帧重组器仍将入站文本帧限制在 64 KiB 以内；单条 RAV1 二进制消息因此固定占用 12 字节帧头加不超过协商上限的 Opus 载荷。

允许的能力名为 `session`、`audio-input`、`audio-output`、`speech-boundaries`、`interrupt`、`assistant-events` 与 `mcp`；允许的事件名为上方列出的 12 个名称。`features` 为服务端自定义字符串数组，**不得**包含旧版协议标记。Rodak 为保持 schema 兼容仍列出 `mcp` 能力与事件名，但仅在 `session.open` 显式携带 `features.mcp: true` 时才下发 `mcp` 事件（因此不会向 RodakOS 发送）。

草案事件 `turn.accepted` 与 `turn.progress`（§6.1）在 `session.open` 中协商，不写入描述符 `events` 列表；支持草案事件 `output.caption`（§6.2）的服务端在描述符 `features` 数组中列出 `"output_caption"`，设备随后在 `session.open` 中按需请求。由于已发布固件会拒绝 `events` 列表中含未知名称的描述符，描述符固定保留上述 12 个基础事件名。

三种 VAD 策略定义如下：

| 策略 | 含义 |
| --- | --- |
| `device-authoritative` | 以设备端 VAD 语音边界为准。 |
| `server-authoritative` | 上行音频持续发送，抑制设备端 VAD 控制事件。 |
| `hybrid-fallback` | 服务端边界未及时到达时，可由设备端补发边界事件。 |

缺省 `vadStrategies` 时安全默认值为仅启用 `server-authoritative`；`preferredVadStrategy` **必须**出现在候选列表中。

## 2. WebSocket 连接与代次隔离

RodakOS 仅在本地 MultiNet 检出已配置唤醒词，或接受 MQTT `voice.announce` 命令发起纯播报会话（§8）后才建立 WebSocket 连接；待机唤醒监听期间绝不常驻保持云端 WebSocket。握手请求复用 AIoT 访问令牌并携带以下请求头：

```text
Authorization: Bearer <AIoT access token>
Protocol-Version: 1
Device-Id: <WiFi STA MAC>
Client-Id: <persisted RodakOS client UUID>
```

若配置令牌本身已带认证方案前缀，传输层直接原样发送。代次 `0` 保留表示“未建立连接”；每次实际建连的代次从非零值递增，到达 `UINT32_MAX` 后回绕至 `1`。

设备端同时维护交互代次（interaction generation）与重连策略代次（reconnect-policy generation）：交互代次标识一次完整的本地唤醒生命周期，重连策略代次记录发生故障的当前已提交传输代次。重试建连会分配全新的传输代次，任何非当前代次的回调或错误均视为过期事件直接丢弃。恢复命令序列执行期间，新代次仅临时绑定以缓存回调，直至整套恢复握手全部完成后才正式激活。

客户端在每个连接代次只发送一次 `session.open`，服务端**必须**回复唯一一条同代次的 `session.ready`。重复或迟到的 `session.ready` 属于协议错误，**不得**重置当前会话的播报纪元或音频序号。

`session.open` 结构如下（设备固定发送兼容标志 `features.mcp: false`）：

```json
{
  "event": "session.open",
  "protocol": "rodak-realtime-voice",
  "protocolVersion": 1,
  "generation": 7,
  "vadStrategies": ["server-authoritative"],
  "preferredVadStrategy": "server-authoritative",
  "features": {"mcp": false, "device_vad_epoch": 0},
  "uplink": {"codec":"opus","sampleRateHz":16000,"channels":1,"frameDurationMs":60},
  "downlink": {"codec":"opus","sampleRateHz":24000,"channels":1,"frameDurationMs":60}
}
```

`session.open` 中的 `features` 是仅取值布尔或数值的标志对象，与描述符中的字符串数组 `features` 不同：`features.turn_accepted: 1` 请求启用草案事件 `turn.accepted`，`features.turn_progress: 1` 请求启用草案事件 `turn.progress`（§6.1）。启用 `turn_progress: 1` 前**必须**同时启用 `turn_accepted: 1`，无屏设备可以单独请求 `turn_accepted`；缺省或取 `0` 时服务端**不得**发送对应事件。当描述符 `features` 数组包含 `"output_caption"` 时，设备在普通会话与播报会话中均携带 `features.output_caption: 1` 以请求 `output.caption`（§6.2）。服务端主动播报会话额外携带 `"announce": true` 与 `"announceSeq": <N>`（§8），普通唤醒会话省略这两个键。

`session.ready` **必须**包含 `event`、`protocol`、`protocolVersion`、匹配的 `generation`、`transport: "websocket"`、非空 `sessionId` 及协商后的单声道 Opus `downlink` 对象。`vadStrategy` 可选，缺省按 `server-authoritative` 处理；显式给出时**必须**属于候选策略之一。

## 3. 控制事件

所有 JSON 控制消息均为含 `event` 字段的 UTF-8 对象；握手完成后的事件均须携带去除空白后非空的 `sessionId`。各事件的机器可读定义位于 [`contracts/rodak-realtime-voice/v1/schemas/`](../contracts/rodak-realtime-voice/v1/README.md)。

| 方向 | 事件名 | 必填或关键字段 |
| --- | --- | --- |
| 设备 → 服务端 | `wake.detected` | `sessionId`、`text`（当前配置的唤醒词文本） |
| 设备 → 服务端 | `input.start` | `sessionId`，可选 `mode`：`auto-stop`、`manual-stop` 或 `realtime` |
| 设备 → 服务端 | `input.stop` | `sessionId` |
| 设备 → 服务端 | `playback.abort` | `sessionId`、`reason`（`user`、`wake-word` 或 `vad_detected`），可选 `playbackEpoch` |
| 设备 → 服务端 | `vad` | `sessionId`、`state`（`start`/`end`）、`source`、正整数 `sequence`、`triggerMs`、可选 epoch |
| 服务端 → 设备 | `turn.accepted`（草案，§6.1） | `sessionId`、正整数 `turnId` |
| 服务端 → 设备 | `turn.progress`（草案，§6.1） | `sessionId`、`turnId`、正整数 `seq`、`stage`（`thinking`、`tool` 或 `composing`）、可选 `label` |
| 服务端 → 设备 | `output.start` | `sessionId`，可选 `text` 与 `playbackEpoch` |
| 服务端 → 设备 | `output.caption`（草案，§6.2） | `sessionId`、`playbackEpoch`、`captionSeq`、`firstAudioSeq`、`lastAudioSeq`、`text` |
| 服务端 → 设备 | `output.stop` | `sessionId`，可选 `reason` 与 `playbackEpoch` |
| 双向 | `session.end` | `sessionId`，可选 `reason` |
| 服务端 → 设备 | `error` | 可选 `sessionId`、非空 `code`、非空 `message`、布尔 `retryable` |

首轮唤醒依次发送 `wake.detected` 与 `mode: "realtime"` 的 `input.start`；同一会话内的后续追问直接发送新的 `input.start`，不再重复发送 `wake.detected`。

收到 `output.start` 后设备开始解码下行二进制 Opus 帧，`output.stop` 表示当前回复音频发送完毕；设备排空本地 TTS 播放尾部缓冲后再发送下一轮 `input.start`。用户说出“再见”属于应用层意图，由服务端下发 `session.end` 结束会话，本契约不存在 `goodbye` 线路事件。

当设备在本地主动退出已建立的实时对话时，会在关闭传输连接前先发送 `reason: "local-stop"` 的 `session.end`；该动作直接结束会话，不会把麦克风尾音提交做语音识别（提交语音输入仍使用 `input.stop`）。任一端收到对端发来的 `session.end` 后直接在本地关闭会话，不再回显 `session.end`。

服务端可在提前终止的 `output.stop` 上标注 `reason: "interrupted"`；设备主动打断与服务端针对同一 `playbackEpoch` 返回的中断确认只计为同一次打断。缺省 `reason` 仍与旧版发送端兼容，但缺省本身不能单独证明整段回复已完整播完。

`session.end.reason` 仅作信息标注，设备将所有取值统一按正常会话结束处理并重新武装本地唤醒。Rodak 当前会发送 `goodbye-intent`（用户道别）、`wake-arbitration-lost`（§6 多设备唤醒仲裁落败）、`announce-finished` 与 `announce-expired`（§8）；新增原因值**不得**要求修改固件。

外层控制 JSON 在解析前限制不超过 12 层嵌套；缺少三个必填错误字段之一的 `error` 事件直接拒绝；超出传输重组上限或协商控制帧上限的消息在进入语音状态机前直接丢弃。

## 4. RAV1 音频帧信封

每条二进制 WebSocket 音频消息固定为一帧 RAV1：

```text
offset  size  field
0       4     ASCII magic: RAV1
4       4     unsigned sequence, big-endian, non-zero
8       4     unsigned payload length, big-endian
12      N     one Opus packet
```

帧头声明的载荷字节数**必须**精确等于消息剩余长度且**不得**超过 `maxAudioFrameBytes`。在同一活跃代次与会话内，序号严格递增。RAV1 二进制帧专用于下行音频，外层不包裹 JSON 信封。

## 5. 过期结果与播报隔离

传输层按四项状态门禁过滤每条下行报文与回调：

- 连接 `generation` **必须**等于当前活跃 WebSocket 代次。
- `sessionId` **必须**等于当前已协商会话 ID。
- `playbackEpoch` **必须**随每次显式 `output.start` 递增，并与对应的 `output.stop` 匹配。
- RAV1 音频帧序号**必须**严格大于上一帧序号。

尚未出现显式 `playbackEpoch` 前允许省略纪元（兼容 `0`）；一旦观察到显式纪元，后续不带 `playbackEpoch` 的迟到 `output.start` 一律拒绝。来自旧代次的迟到控制事件、音频帧、错误与生命周期回调**必须**全部丢弃，绝不允许重新拉起播放、替换当前会话或额外开启第二条 WebSocket。

## 6. 会话生命周期

标准对话主流程如下：

```text
local wake → connect → session.open/ready → wake.detected → input.start
→ output.start + RAV1 audio → output.stop and drain
→ input.start (same session) or session.end
```

双端共同遵守的生命周期规则：

- 只有 `session.ready`、`wake.detected` 与首条 `input.start` 全部成功后，交互才算正式建立；在此之前的任何失败都会直接结束本次唤醒交互。
- 设备仅允许在已建立交互遭遇可重试故障时重连：网络中断、建连或 `session.ready` 超时、发送失败、WebSocket 关闭码 `1011`/`1012`/`1013`，或服务端返回 `retryable: true` 的 `error`。配置错误、认证拒绝、协议错误、WebSocket `1002`/`4001`、`session.end`、用户主动停止或服务反初始化**不得**重试。
- 每次重连都在全新代次上完整执行 `session.open/session.ready → wake.detected → input.start`，仅在整套序列完成后提交切换，并丢弃旧代次的所有残留结果。
- 服务端在同一段回复内的相邻音频帧间隔**必须**小于 20 秒，否则应发送 `output.stop`；回复停滞满 20 秒时设备主动结束会话。
- 确认本地打断（barge-in）后，设备在当前会话与当前 `playbackEpoch` 上发送 `vad` 与 `playback.abort`，并在下一条 `output.start` 到来前丢弃迟到下行音频。

*说明性：*RodakOS 具体时序参数（30 秒追问窗口、250 ms–8 s 退避的最多 3 次重连、录音预卷缓冲及 AEC/VAD 门控）见[语音助手](voice-assistant.md)。

<a id="61-turn-acceptance-and-progress-draft"></a>
### 6.1 轮次受理与进度事件（草案）

> 状态：草案。RodakOS 已实现 `turn.accepted` 与 `turn.progress`，线路结构仍可能演进。

在 `server-authoritative` VAD 模式下设备不发送语音结束边界（§1），无法区分“服务端正在慢速推理”与“上行语音丢失”。`turn.accepted` 用于标记服务端已停止收音并正式受理本轮回答：

```json
{"event": "turn.accepted", "sessionId": "rv-7f3c2a9e1b4d4c6a", "turnId": 1}
```

规则：

- 仅当 `session.open` 携带 `features.turn_accepted: 1` 时服务端才发送 `turn.accepted`（旧固件会将未知控制事件判为会话错误）。
- 服务端决定回答某段用户语音时，在该回复的 `output.start` 之前发送唯一一次 `turn.accepted`；被丢弃的静音、空识别或回声抑制片段不发送该事件，追问计时窗口继续运行。
- `turnId` 在每个会话内从 `1` 开始，每受理一轮递增 `1`；重连会建立新会话，`turnId` 重新从 `1` 计数。
- 发送 `turn.accepted` 后，服务端**必须**在 120 秒内为该会话发送 `output.start`、`error` 或 `session.end`。
- 设备静默丢弃代次或会话不符、`turnId` 未严格递增或在回复播报期间到达的 `turn.accepted`，不视作协议错误。
- 打断（`playback.abort`）、`session.end`、重连或本地停止都会取消当前已受理轮次，并按上条规则忽略迟到事件。
- 若服务端在上一轮回复尚未发出 `output.start` 前又受理了更新的一段语音，更大的 `turnId` 直接替换前一轮次，被替换轮次不触发 `voice-turn-no-reply` 错误；未通过判定的语音候选则保留原轮次继续有效。
- 不经 `turn.accepted` 直接收到 `output.start` 仍然合法，设备直接从聆听态切入播报态。
- 主动播报会话（§8）不含用户轮次，绝不发送 `turn.accepted`。

`turn.accepted` 不是连接保活帧，不会延长播报期的 20 秒停滞门限（播报期仅 RAV1 音频帧重置 20 秒计时）。

#### 轮次进度（`turn.progress`）

`turn.progress` 向带屏设备通告已受理轮次当前所处的服务端执行阶段：

```json
{"event": "turn.progress", "sessionId": "rv-7f3c2a9e1b4d4c6a", "turnId": 1, "seq": 2,
 "stage": "tool", "label": "正在查询天气"}
```

| `stage` | 触发时机 |
| --- | --- |
| `thinking` | 本轮模型推理请求开始。 |
| `tool` | 本轮工具调用开始。 |
| `composing` | 服务端已确定最终答复并开始生成回复内容。 |

规则：

- 仅当 `session.open` 携带 `features.turn_progress: 1` 时服务端才发送 `turn.progress`。
- 仅在当轮 `turn.accepted` 与首条 `output.start` 之间有效；一旦发出 `output.start`，即便边播边调工具也**不得**再发 `turn.progress`。
- `seq` 在每轮内从 `1` 开始，按实际发出的 `turn.progress` 消息逐条加 `1`。
- 仅在步骤启动时触发，**不得**由定时器周期性发送；相邻步骤启动间隔小于 500 ms 时服务端**可以**只发最新一条，`seq` 按实发条数连续编号，不留空洞。
- 可选 `label` 为不超过 32 个 Unicode 码点的展示短语，由服务端从固定短语表选取，**不得**拼入工具内部名称、调用参数或用户原话；未带 `label` 时设备按 `stage` 显示内置文案。
- 设备静默丢弃代次、会话或 `turnId` 不匹配、`seq` 未递增或在 `output.start` 之后到达的 `turn.progress`。

`turn.progress` 仅供界面展示，不延长首条 `output.start` 的 120 秒上限。

#### 步骤超时门限

由于卡死的请求不会继续产生进度事件，服务端对单步耗时与整轮 120 秒总预算同时设限：

- 每个执行步骤各有超时上限，且自 `turn.accepted` 起至首条 `output.start` 不得超过 120 秒（发出 `output.start` 后改按 §6 的 20 秒音频停滞规则计时）。
- 单步超时或 120 秒总限耗尽仍未发出 `output.start` 时，服务端取消当轮在途任务、丢弃迟到结果，并发送一条 `code: "voice-turn-timeout"`、`retryable: false` 的 `error`。
- 已转交后台异步任务（见下文）的步骤脱离当前语音轮次，不受当轮超时取消影响。
- 与所有不可重试 `error`（§6）一致，设备收到后结束本次交互且不重连，重新武装本地唤醒。

*说明性：*服务端规划单步预算为语音识别 20 秒（含重试）、意图分流 3 秒、模型首包 90 秒（分块间隔 20 秒）、设备控制工具 15 秒（等待 MQTT 软件回执时 30 秒）、联网检索工具 8 秒、外部 MCP 工具 30 秒，实际预算取单步上限、配置上限与 120 秒剩余时间中的最小值。

#### 长耗时后台任务转交

云主机命令、大文件传输或多步自治任务耗时超出单轮语音等待窗口，不应阻塞当前语音轮次：

- 服务端将此类步骤转交后台任务，当轮语音直接口头告知“任务已提交/已启动”，并正常以 `output.start`、RAV1 音频与 `output.stop` 收尾。
- 对耗时事先未知的步骤，服务端**可以**先在轮次内短时等待，若超时仍未完成再无损转交后台且不取消任务。
- 已转交的后台任务独立于原语音轮次：打断、`session.end`、断线重连或本地停止都不会中断后台任务，任务沿用自身的超时与取消策略。
- 后台任务完成后，服务端**可以**通过主动语音播报（§8）播报结果，每次尝试分配全新的 MQTT 命令号与 `announceSeq`；未播报或设备返回 `busy` 的结果保留在服务端，供用户在后续对话中查询。
- 本草案不为后台任务新增专用线路事件，设备端不感知任务 ID；用户在新一轮语音中查询进度或取消任务，服务端按普通语音回复作答。

*说明性：*服务端首版在提交时直接转交长耗时工具，带副作用的任务在启动前要求核验说话人身份并取得口头确认；全屋可见结果在 24 小时内最多尝试主动播报 3 次，其余结果待用户主动询问时播报。

*说明性：*RodakOS 行为。普通唤醒的 `session.open` 携带 `features.turn_accepted: 1` 与 `features.turn_progress: 1`，主动播报会话两者均不携带。收到 `turn.accepted` 后设备停止 30 秒追问计时并启动 130 秒首包保护计时（比服务端 120 秒多留 10 秒余量，正常由服务端先发 `voice-turn-timeout`）。在 `turn.accepted` 至 `output.start` 期间，状态灯切为等待回复灯效，Shell 底部语音栏在 450 ms 后显示最新 `turn.progress` 文案或阶段默认文案（详见[语音助手](voice-assistant.md)），同时拒绝非法 UTF-8 标签并将控制字符替换为空格。

### 6.2 回复字幕同步（草案）

> 状态：草案。RodakOS 与 Rodak 均已实现 `output.caption`，线路结构仍可能演进。

一段语音回复通常由服务端按句依次合成下发，而设备端最多缓冲约 3 秒已解码音频；若收到事件立刻上屏，字幕会明显快于扬声器发声。`output.caption` 为每句字幕绑定对应的 RAV1 音频帧序号区间，设备在该区间首帧写入音频编解码器时才切换显示对应字幕：

```json
{"event": "output.caption", "sessionId": "rv-7f3c2a9e1b4d4c6a", "playbackEpoch": 1,
 "captionSeq": 1, "firstAudioSeq": 1, "lastAudioSeq": 32, "text": "明天北京晴，气温 6 到 18 度。"}
```

规则：

- 支持该事件的服务端在描述符 `features` 数组中列出 `"output_caption"`，且仅当 `session.open` 携带 `features.output_caption: 1` 时才下发 `output.caption`。
- 仅在带显式 `playbackEpoch` 的 `output.start` 与对应 `output.stop` 之间有效；未带显式 `playbackEpoch` 的回复不下发字幕。
- `captionSeq` 在每个 `playbackEpoch` 内从 `1` 开始严格递增；`firstAudioSeq` 与 `lastAudioSeq` 为该纪元内的 RAV1 序号（§4），满足 `firstAudioSeq <= lastAudioSeq`，且同一纪元内各区间单调递增、互不重叠。
- 服务端应在区间首帧发出前先发对应字幕；若对应音频帧已先发出，迟到字幕不判为协议错误，但设备可以跳过不显示。
- `text` 为去除首尾空白后非空的展示文本，上限为 48 个 Unicode 码点且不超过 192 UTF-8 字节，仅承载实际播报的回复句子，不含用户原话、工具名或参数；超长句由服务端拆成多条字幕下发。
- 会话或播报纪元不符、`captionSeq` 未递增或帧区间与前一条重叠的字幕由设备静默丢弃。
- 启用 `output.caption` 后设备不再回退显示 `output.start` 的 `text`，避免漏掉单条字幕时整段回复一次性刷屏。

*说明性：*RodakOS 最多前瞻缓存 12 条待播字幕，超出时丢弃最旧一条；播放线程在将区间首帧写入编解码器时切换底部 Shell 语音栏文本并保持至下一区间开始，遇到打断、本地停止、错误、重连或播放排空立即清空；锁屏、控制中心、软键盘、Toast、相机及任何 WebRTC 屏幕共享激活时自动隐藏该语音栏（详见[语音助手](voice-assistant.md)）。

### 多设备唤醒仲裁（服务端行为）

同一 Rodak 服务端下的多台设备在 1.5 秒窗口内先后上报 `wake.detected` 时，服务端将其合并为同一次唤醒，仅保留首台设备继续对话，向其余落败设备发送 `reason: "wake-arbitration-lost"` 的 `session.end` 并关闭连接。RodakOS 无需特殊分支，按常规会话结束重新武装本地唤醒即可。

服务端同时记录各设备在途播报文本：采集窗口内的识别结果若与并发播放高度重合，则按 `echoSuppression` 开关与阈值作为回声丢弃（打断探测同时比对本机与其他设备播报，整轮识别仅比对其他设备播报），线路格式保持不变。

## 7. 安全与兼容性边界

AIoT 配网与令牌接口是语音端点与 Bearer 令牌的唯一授权来源；串口配网协议绝不接受语音令牌或语音端点。固件**不得**将令牌、密钥或原始 `Authorization` 头写入日志。标准解析器拒绝所有小智遗留标记（`hello`、`listen`、`tts`、`goodbye`、旧版 `type`/`session_id` 及旧版 WebSocket 描述符），运行时保持协议中立的会话控制器，不复用已退役的 `xiaozhiSessionMachine`。

<a id="8-server-initiated-announce"></a>
## 8. 服务端主动播报（`voice.announce`）

设备空闲时语音 WebSocket 处于关闭态，服务端无法直接推流发声。家庭提醒与到期通知采用“MQTT 唤醒信号 → 设备回拨认证语音会话”的两段式流程：

```text
MQTT voice.announce {announceSeq, priority} → device ACK ok | busy
→ connect → session.open {features.announce: true, announceSeq}
→ session.ready → output.start + RAV1 audio → output.stop
→ session.end (announce-finished)
```

1. Rodak 下发仅含 `announceSeq` 与 `priority` 的 MQTT `voice.announce` 命令，命令正文不携带播报文本；实际语音内容只在完成认证的语音会话内下发。命令校验、`busy` 规则与 ACK 语义见 [AIoT 契约](rodak-aiot-contract-v1.md#9-shadow-and-telemetry)。
2. 设备使用标准握手头建立连接，在唯一一条 `session.open` 中携带 `features.announce: true` 与同一 `announceSeq`，发送后立即清除本地暂存序号，后续任何会话绝不复用。
3. 播报会话为纯下行播放模式：设备不打开麦克风，不发送 `wake.detected`、`input.start`、`vad` 或上行音频；收到 `session.ready` 后直接进入等待播报态接收 `output.start`。
4. 下行播放同样受 §5 的代次、会话、纪元与序号门禁保护；音频排空后不开启追问轮次。
5. 播报完成后 Rodak 发送 `reason: "announce-finished"` 的 `session.end`；若 `announceSeq` 未知或已超过 30 秒认领窗口，Rodak 立即返回 `announce-expired` 且不下发音频。

设备侧终止与故障规则：

- 播报期间若触发本地唤醒词或手动停止，设备立即关闭会话与 WebSocket，不发送 `playback.abort` 或 `input.stop`，也不会把播报直接转为多轮对话。
- 20 秒回复停滞看门狗（§6）在会话提交时即启动（早于 `output.start`）：服务端静默满 20 秒即结束播报；收到 `output.stop` 后若未收到 `session.end`，则由 30 秒超时关闭会话。
- 播报会话绝不自动重连：一旦传输失败即终止，避免清空 `announceSeq` 后的重试误开成普通唤醒对话；是否重排通知由服务端决定。
- 每次播报都会申请独占音频焦点；`urgent` 级播报在本地音乐播放期间会暂停音乐，播报结束释放焦点后再恢复音乐播放。

Rodak 不为播报会话创建用户对话轮次或聊天历史，`announceSeq` 也不跨服务端重启或设备重连重放（重试通知分配新序号）；服务端的 `played` 状态仅代表原认证连接上的非空下行音频已在软件层发完，不代表扬声器实际发声的物理证据。

## 9. 机器可读契约与验证锚点

[`contracts/rodak-realtime-voice/v1/`](../contracts/rodak-realtime-voice/v1/README.md) 包含各控制事件的独立 JSON Schema、拒绝小智遗留键的 `control-message` 联合 Schema，以及十六进制编码的 RAV1 二进制帧夹具。`python3 -I tools/check_aiot_contract.py` 将其与 AIoT 契约一并校验；`tests/app_model/voice_contract_fixture_test.cc` 用固件生产解析器验证全部服务端事件与 RAV1 夹具，并将固件生成的 `session.open`、`wake.detected`、`input.start` 与 `playback.abort` 与夹具按 JSON 逐字节比对。

其余主机测试锚点包括 `tests/app_model/realtime_voice_contract_test.cc`（描述符校验、VAD 协商、RAV1 解析、代次隔离、播报纪元、重连策略与主动播报标志）与 `tests/app_model/voice_assistant_reconnect_coordinator_test.cc`。这两套主机测试不实例化完整的 `VoiceAssistantService` 或 ESP/FreeRTOS 传输层；完整主动播报状态机、`Stop`/`Deinit` 取消与硬件解码复位需在实机上验证，详见[语音助手](voice-assistant.md)与[语音 AEC 集成](voice-aec-integration.md)。

## 10. 变更记录

| 日期 | 变更内容 |
| --- | --- |
| 2026-12-22 | 补充设备本地退出实时对话时发送 `session.end`（`reason: "local-stop"`）、提前中断播报的 `output.stop`（`reason: "interrupted"`），以及新受理轮次替换未开播旧轮次的规则。 |
| 2026-11-27 | 新增草案事件 `output.caption`（§6.2）：描述符 `features` 列出 `output_caption`，`session.open` 以 `features.output_caption: 1` 请求按 RAV1 帧区间同步的单句字幕；RodakOS 在同一底部 Shell 语音栏统一展示轮次进度与同步字幕。 |
| 2026-11-24 | RodakOS 实现 `turn.progress`（普通 `session.open` 发送 `features.turn_progress: 1`），丢弃非当前受理轮次或 `seq` 未递增的事件。 |
| 2026-11-23 | RodakOS 实现 `turn.accepted`（普通 `session.open` 发送 `features.turn_accepted: 1`，等待 `output.start` 上限 130 秒），并写入 §6.1 步骤超时与长任务后台转交草案。 |
| 2026-11-21 | 移除 `mcp` 事件表项、载荷规则、Schema 与夹具，仅保留描述符与 `session.open` 中的兼容标记。 |
| 2026-11-20 | 增加阅读指南与 `contracts/rodak-realtime-voice/v1/`，精简 §6 双端共享不变量，修正标准描述符示例与 `session.end` 原因值（`goodbye-intent`）。 |
| 2026-11-05 | 新增服务端主动播报章节（§8）。 |
| 2026-10-21 | 移除会话级语音 MCP 音量工具（见[历史归档](archive/2026-10-21-voice-volume-mcp.md)）。 |
