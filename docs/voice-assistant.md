# 语音助手集成

> 语言：**简体中文** | [English](en/voice-assistant.md)

RodakOS 提供由 Rodak 驱动的多轮语音助手。设备在本地监听唤醒词 **"你好达克"**，仅在本地命中后才建立云端语音会话。单次唤醒可在同一条 WebSocket 连接上连续完成多轮对话，直至收到 `session.end`、追问静默满 30 秒或发生终态故障。已建立的交互遇到可重试故障时按有界退避重连。空闲待机期间绝不保持云端语音会话。线级协议规范见 [Rodak 实时语音协议 v1](rodak-realtime-voice-contract-v1.md)。

## 产品边界

- ESP32-S3 负责本地唤醒检测、麦克风采集、Opus 编解码、音频播放、音频焦点仲裁与设备侧状态机。
- Rodak 负责 ASR、意图与 Agent 执行、LLM 生成、TTS 合成、会话状态与审计记录。
- 空闲唤醒监听完全在本地运行，不得保持 WebSocket 连接、ASR 流或云端会话。
- 语音助手应用（`rodakos_modules/rodakos_apps/apps/assistant/`，由 `rodakos_modules/rodakos_apps/apps/app_features.h` 中的 `RODAKOS_APP_ASSISTANT` 按 `voice` + `audio` 特性门控）仅作为配置与状态面板，不提供按住说话或手动停止交互页。页面展示 `voice_identity` 当前生效的唤醒词、会话阶段、轮次进度以及统一的中文云端诊断标题（`CloudDiagnosticTitleZh`）。修复按钮按故障类型跳转到对应设置页：链路断开时打开 Wi-Fi 页；服务器、凭据、信任或语音服务异常时打开“连接服务”页；内存不足、正在刷新或准备已取消时不显示跳转入口。从该入口进入设置后点击返回可回到语音助手应用。
- 若 NVS 中缺失 `voice_wake/enabled` 偏好项，设备默认置为开启并写入 NVS。此后用户的显式关闭操作在重复打开应用与设备重启后持续生效。
- 设备云、配网、Wi-Fi、MQTT 与 OTA 仍作为系统级服务供语音助手复用，语音助手不重复维护它们的配置或生命周期。
- 唤醒流程使用设备云下发的标准 `realtimeVoice` 描述符与 AIoT 设备 Token。麦克风采集启动后，新唤醒会在现有内部栈唤醒工作线程上检查 Token 新鲜度，并用已配对的设备密钥刷新过期或未核验的凭据。有效 Token 会一直复用到临近 `expiresIn` 前。单调时钟过期时间仅保存在 RAM 中，因此重启后首次唤醒必须重新核验，但不会触发重新配对。重连仅读取已准备好的 RAM 快照，不访问 NVS；快照过期则结束当前交互，由下一次唤醒刷新凭据。HTTP 鉴权拒绝不重试。MQTT 在启动后首次连接前也会刷新一次，使缓存的 Broker 地址跟随配置的引导服务器；瞬时引导失败则保留缓存兜底。凭据准备为等待锁与 HTTP 阶段共享 3 秒预算。该预算采用协作式取消：正在执行的 DNS 或 HTTP 库调用可能晚于预算返回，返回后结果会被丢弃。此类调用期间立即响应停止操作的延迟仍属硬件门禁。
- 一次完整刷新需要两次 HTTPS 请求（先请求 bootstrap，再换取 Token）。在慢速链路上两次请求无法在 3 秒内完成。实测笔记本热点下仅 WebSocket 握手即耗时中位 1.9 秒（路由器下为 0.9 秒），导致 Token 过期后的每次唤醒均在准备阶段超时。为避免该问题，MQTT 工作线程会在后台提前续期 Token。续期在剩余有效期的四分之一处启动（限制在 60 秒至 300 秒之间，且不早于总有效期的一半）。例如 3600 秒的 Token 会提前 300 秒续期，早于唤醒检查触发刷新的 30 秒余量窗口。后台续期仅在 MQTT 已连接、无活跃语音会话且无待执行 MQTT 恢复时运行，并以非阻塞方式尝试获取刷新锁，从而让正在刷新的唤醒、OTA 或 MQTT 恢复优先执行。后台续期预算为 20 秒；若因网络失败，当前 Token 继续有效，续期前的诊断状态与错误提示按原样恢复，并在 15 秒后按指数退避重试（上限 8 分钟）。若遇到凭据被拒或配置变更，后台续期立即停止并保留诊断结果供下次唤醒展示。Rodak 签发续期 Token 时保持相同的 `tokenVersion`，不会吊销仍在使用旧 Token 的活跃会话。续期时序常量定义在 `components/rodakos_cloud/phone_os/cloud_credential_renewal.h`。
- 准备流程在等待刷新锁时，可能遇到其他模块持有该锁（例如外观服务每 5 秒准备一次凭据，或热点环境下后台续期持锁约 3.7 秒）。曾等待过刷新锁的准备请求在自身预算耗尽时不覆盖全局共享诊断与错误，由持锁刷新方写入其诊断结果。若持锁刷新成功留下了新 Token，等待方即使预算耗尽也直接复用该新 Token；否则仅向当前调用方返回失败。未发生锁等待的准备请求仍正常上报自身超时。

## 设备云诊断与恢复

语音助手状态面板区分未配置绑定、凭据被拒、凭据待刷新、刷新失败、服务器不可达、语音能力不可用、服务端信任无效以及设备内存不足。设备内存不足表示在发起任何网络 I/O 之前无法分配语音 WebSocket 客户端或其任务栈，不属于服务端或凭据故障。`DeviceCloudConfigService` 在 RAM 中维护当前强类型诊断结果，UI 轮询不读取 NVS 也不解析证书。刷新失败在常规配置读取期间保持可见，直至后续刷新成功将其替换。已被新配置取代的旧请求不得向新配置发布诊断结果。全局共享 RAM 修订号可在同一毫秒内严格排序云端与语音诊断事件，刷新、拒绝与过期都会推进该修订号。诊断文案与恢复提示均为固定文本，服务端错误响应体、Token 与设备密钥不会显示在界面或写入失败日志。

空闲或失败状态下，仅当所选诊断为就绪时语音助手才显示 **Ready**；凭据准备期间显示 **Preparing**，其余异常诊断均显示 **Needs attention**。连接中、聆听中与播报中直接显示实时交互阶段。这些状态标签不会拨动本地唤醒开关，也不会发起语音会话。若本地唤醒已关闭且云端诊断本身就绪，面板显示 **Disabled**、**Wake disabled** 与 **Enable wake to start.**；重新开启唤醒即恢复就绪提示。凭据、网络与信任异常诊断优先级高于唤醒关闭提示。

底部的 **Settings > Device Cloud** 按钮会打开系统设置应用，进入 **连接与云服务** 页面重试或修复配网。这是两步跳转路径，而非独立的配网入口。已绑定设备在 Token 或语音能力异常时保留既有绑定关系，页面将 **重试连接** 与显式解绑操作分开提供。旧版已绑定服务器返回凭据被拒时也可直接重试连接，无需重新发起配对请求；首次入网仍走既有显式配对流程。缺少语音能力不会使正常工作的 MQTT 凭据或外观模块复用的共享凭据失效。后续云端刷新成功后会自动清除语音助手上的旧错误提示。

设置页在自身 UI 状态中单独记录任务启动失败与结果投递失败。**Refresh could not start** 表示未能拉起刷新工作线程；**Refresh result unavailable** 表示即使云端操作本身成功，工作线程结果也未能投递回页面。固定引导文案与可点击的重试按钮在页面切换及主题重建后保持可见，直至下一次显式重试获准执行。此类失败会停止自动配对轮询，不会覆盖全局云端诊断或清空绑定，也不代表屏幕、语音与 TLS 并发资源压力已经解决（该问题仍由 [RodakOS #28](https://github.com/rymcu/rodakos/issues/28) 硬件门禁单独跟踪）。

打开上述页面不会建立语音 WebSocket 连接。本地唤醒仍独占语音启动与协作式取消控制权。关闭唤醒或停止准备流程后，迟到的返回结果不得写入后续新交互。3 秒准备预算属于协作式超时，不会强行中断正在阻塞的 DNS 或 HTTP 库调用。

宿主测试结合受控 HTTP/NVS 替身运行真实云服务、真实语音服务及其任务/队列生命周期，并驱动[真实 LVGL 语音助手与设备云页面](../tests/assistant_ui/README.md)，覆盖故障分类、恢复、过期代次、销毁后延迟回调以及重试与解绑独立点击热区。真机文字可读性、实体触控、真实网络取消延迟与低内存并发音频仍属 [RodakOS #24](https://github.com/rymcu/rodakos/issues/24) 跟踪的硬件门禁。

## 状态流转

```mermaid
stateDiagram-v2
  [*] --> Disabled
  Disabled --> WakeOnly: 开启 "你好达克" 监听
  WakeOnly --> Connecting: 本地 MultiNet 命中
  Connecting --> Listening: session.open/ready + wake.detected + input.start
  Listening --> Speaking: output.start + Opus 音频
  Speaking --> Draining: output.stop
  Draining --> Listening: 排空尾部音频 + input.start
  Listening --> WakeOnly: 30 秒追问静默超时
  Listening --> WakeOnly: 终态故障
  Speaking --> WakeOnly: session.end / 终态故障
  Connecting --> WakeOnly: 连接失败 / 超时
  Listening --> Reconnecting: 可重试传输故障
  Speaking --> Reconnecting: 可重试传输故障
  Reconnecting --> Listening: session.open/ready + wake.detected + input.start
  Reconnecting --> WakeOnly: 重试耗尽 / 终态故障
  WakeOnly --> Disabled: 关闭唤醒监听
```

唤醒回调在 ADC 采集任务之外执行，避免 DNS、TLS 与 WebSocket 建连阻塞音频采样。唤醒监管线程观察语音助手状态，在交互回到空闲后重新武装本地监听。

## 状态指示灯

> 状态：已实现。“等待回复”灯效要求服务端发送 `turn.accepted`（协议契约 §6.1）。

唤醒后主屏幕本身不易在远场看清语音助手当前阶段，因此由板载 RGB 灯展示交互状态。BigSmart 板载一颗 WS2812（`board_rgb`，GPIO43），每种状态同时绑定颜色与动态节律，便于色觉受限用户直接按动态区分状态。

| 状态 | 颜色 | 动态效果 | 触发源 |
| --- | --- | --- | --- |
| 唤醒监听待机 | 关闭覆盖层 | 恢复用户自身灯光配置 | `kIdle` |
| 命中唤醒词 | 白色 | 单次 150 ms 闪烁 | 唤醒回调 |
| 建连中 | 蓝色 | 2 Hz 慢闪 | `kConnecting` |
| 重连中 | 琥珀色 | 慢闪 | 等待重连 |
| 聆听中 | 青色 | 常亮，设备端 VAD 检出人声时增亮 | `kListening` + VAD |
| 等待回复 | 紫色 | 呼吸灯，每周期约 1.5 s | `turn.accepted` 至 `output.start` 之间 |
| 播报中 | 绿色 | 亮度随播放电平起伏 | `kSpeaking` + 播放电平 |
| 追问窗口最后 5 秒 | 青色 | 渐暗淡出 | 追问截止计时 |
| 打断（Barge-in） | 白色 | 单次短闪 | 已发送 `playback.abort` |
| 错误 | 红色 | 闪烁三次后熄灭 | `kError` |
| 会话结束 | — | 500 ms 渐隐后恢复用户灯光配置 | 回到 `kIdle` |

行为规则：

- 指示灯仅读取 `VoiceAssistantService` 的本地状态快照（阶段、等待回复标志、重连标志、VAD 与播放电平），不直接订阅服务端事件。`VoiceConversationPolicy` 中的超时判定读取同一份快照，因此设备已放弃的轮次绝不会继续显示“等待回复”。
- “等待回复”状态依赖 `turn.accepted`（协议契约 §6.1）。设备在每次常规 `session.open` 中都会声明该特性；若服务端未发送 `turn.accepted`，灯效直接从聆听切到播报。单颗 LED 无法有效区分“正在思考”与“调用工具”，因此 `turn.progress` 子阶段不在指示灯上展示，改由 Shell 底部语音条呈现（见[回复字幕与轮次进度](#回复字幕与轮次进度)）。
- 不设慢响应告警灯效。基于定时器的告警会在耗时较长但正常的轮次上误报，而真正卡死的轮次会由设备超时门限直接收口。
- 后台长耗时任务（协议契约 §6.1）不占用特殊灯效，当前轮次正常结束后指示灯立即回到用户配置。
- 语音灯效作为 `LightService` 的覆盖层运行，不修改用户灯光配置、`configuration_revision` 或 MQTT 上报状态。语音交互期间该覆盖层优先级高于 MQTT 灯效；覆盖层结束后恢复最新用户配置，仍在有效期内的 MQTT 灯效继续运行。
- 独立的低优先级任务以约 30 Hz 计算动画并通过 `LightService` 写灯，LVGL 线程与语音助手 I/O 线程绝不直接写灯，且仅在颜色变化时下发驱动写入。
- 覆盖层生效期间到达的灯光配置补丁（来自智能家居应用或 MQTT）仍会先写入底层驱动以保证回执保持 `driver-applied`，随后在同一把锁内重新盖回覆盖层颜色。若恢复用户配置写回失败，灯光服务上报 `available: false` 与 `application: unverified`。
- 设置 > 设备 页面提供语音状态灯开关与最大亮度滑杆（默认 30%，由 `rodakos_modules/rodakos_apps/apps/app_features.h` 中的 `RODAKOS_SETTINGS_VOICE_LIGHT` 门控），持久化于 NVS 命名空间 `voice_light`。

实现源码：`rodakos_modules/rodakos_voice/phone_os/voice_status_light_model.h` 与 `rodakos_modules/rodakos_voice/phone_os/voice_status_light_model.cc`（纯状态到颜色映射模型）、`rodakos_modules/rodakos_voice/phone_os/voice_status_light_service.h` 与 `rodakos_modules/rodakos_voice/phone_os/voice_status_light_service.cc`（动画任务与持久化配置）、`LightService::SetOverlay`（`components/rodakos_core/phone_os/light_service.h`）以及 `VoiceAssistantService::GetStatusLightSnapshot`。宿主测试位于 `tests/app_model/voice_status_light_model_test.cc` 与 `tests/light_service`。

硬件排查项：GPIO43 同时复用为 UART0 TXD。运行期控制台走 USB-Serial-JTAG 因而不冲突，但上电瞬间的 ROM 启动日志可能通过 UART0 让 LED 闪动；若实测出现闪动，应关闭 ROM 启动日志输出。

## 回复字幕与轮次进度

> 状态：已实现。轮次进度要求服务端发送 `turn.progress`（协议契约 §6.1）；字幕要求服务端发送 `output.caption`（协议契约 §6.2）或简短的 `output.start` `text`。

屏幕底部的统一 Shell 语音条在所有应用上方展示当前语音轮次。回复开始前显示单行阶段进度；回复播报期间显示当前句字幕：超过两行的多帧长句由 `VoiceCaptionTimeline` 按自然分句边界切分，Shell 语音条按整行高度自适应展开（最多五行，超出后末尾省略），避免多行字幕或整段回退文本在字形中间被裁切。两种模式共用同一无图标居中毛玻璃底板，回复开始时仅切换文字。该组件取代了早期主屏幕状态栏中的进度文字（状态栏时钟右侧现仅保留红色未读圆点）。

由于 LVGL 9.3 不支持实时背景高斯模糊且播放期整条重绘开销过高，语音条采用免模糊毛玻璃样式：以主题背景色混合半透明填充、顶部微亮渐变、白色细描边与柔和阴影，浅色主题呈浅透玻璃，深色主题呈烟熏玻璃。

| 设备收到的状态 | 显示文本 |
| --- | --- |
| 已收到 `turn.accepted`，尚无 `turn.progress` | 已收到 |
| `stage: thinking` | 正在思考 |
| `stage: tool` | 正在处理 |
| `stage: composing` | 正在组织回答 |
| 携带自定义 `label` | 直接显示该 `label`，覆盖默认阶段文案 |
| 正在播放回复音频 | 扬声器当前写出帧所属句子的字幕文本 |

行为规则：

- 进度提示在收到 `turn.accepted` 满 450 ms 后且 `VoiceConversationPolicy` 仍在等待回复时才显示；450 ms 内即到达 `output.start` 的快速回复不闪出进度条。设备等待回复的上限为 130 秒；发生打断、报错或会话结束时立即隐藏进度条。
- 字幕在 `assistant_play` 播放线程将该句 RAV1 帧区间的首帧写入音频编解码器时立即切换，使字幕严格跟随扬声器发声而非网络到达时刻。字幕保持显示至下一句帧区间开始，并在回复排空、打断、本地停止、报错或重连时清空（每次 `ClearPlaybackLocked` 均会清空字幕）。
- 已协商 `output.caption` 时，设备忽略 `output.start` 中的 `text`；未协商 `output.caption` 时，若 `output.start` 的 `text` 不超过 48 个码点，则从首帧写出时起显示该文本，超过 48 个码点则不显示。
- 传输层自动丢弃非当前会话或非当前轮次、`seq` 未严格递增、早于 `turn.accepted` 或晚于 `output.start` 的 `turn.progress` 事件；同时丢弃非当前会话或播报代次（epoch）、`captionSeq` 倒退或帧区间重叠的字幕事件。被丢弃的过期事件不视为错误，但字段格式非法的事件仍按控制协议错误处理。
- 阶段标签与字幕文本会去除首尾空白并将控制字符替换为空格，正文内容不写入串口日志；每次切句仅记录 `Caption shown: epoch=… seq=… bytes=…`（含当前写出帧的 RAV1 序号与文本字节长度）。
- 语音条按以下顺序主动避让顶层交互面：锁屏与控制中心、软键盘、申请底部区域的应用（相机、桌面编排模式、展开的桌面文件夹）、可见 Toast、任何 WebRTC 屏幕共享会话，以及 `lv_layer_top()` 上任何可见可点击弹窗（如确认对话框）。屏幕共享会采集含 `lv_layer_top()` 在内的合成画面，因此纯观看与远程控屏模式都会隐藏语音条。遮挡解除后仅恢复当前正在播报的那一句字幕。
- 语音条自行消费点击事件，防止误触被遮挡的桌面图标；轻触语音条会暂时隐藏当前文本，直至文本更新。为避免占用音频播放期的 SPI 刷屏带宽，语音条绝不滚动长文本。
- Shell 通过 100 ms LVGL 定时器读取 `GetVoiceDisplayRevision()`，仅在修订号变化时拷贝字符串；语音助手在进度、字幕与阶段变化时递增修订号，且绝不在持有自身互斥锁的同时获取 LVGL 锁。
- 语音助手应用页面继续独立展示来自 `VoiceAssistantState` 的状态标题。

硬件取证（2026-11-27，COM4 上的 BigSmart，开发签名包，连接启用 `output_caption` 的 Rodak）：单轮注入 PCM 触发 180 帧共四句回复，串口记录到代次 1 在写出第 1、28、69、132 帧时完成四次字幕切换，播放写入零失败且会话门禁通过。人耳听感与字幕显示的精确偏差、打断清空、字幕期间开启屏幕共享及超长流式回复尚未单独实测。

实现源码：`ParseRealtimeVoiceCaption`、`RealtimeVoiceSessionGate::AcceptCaption`、`VoiceCaptionTimeline`（`rodakos_modules/rodakos_voice/phone_os/voice_caption_timeline.h` 与 `rodakos_modules/rodakos_voice/phone_os/voice_caption_timeline.cc`）、`VoiceOverlayModel`（`rodakos_modules/rodakos_ui/phone_os/voice_overlay_model.h` 与 `rodakos_modules/rodakos_ui/phone_os/voice_overlay_model.cc`）与 `PhoneShell::UpdateVoiceOverlay`（`rodakos_modules/rodakos_ui/phone_os/phone_shell.cc`）。宿主测试覆盖 `tests/app_model`（协议契约、门禁、时间轴与覆盖层用例）、`tests/voice_volume_service`（经真实播放线程驱动字幕）与 `tests/home_ui`。

早期进度硬件核验（2026-11-24，BigSmart，USB 串口注入语音）：

- 向发送 `turn.progress` 的 Rodak 测试服提问：依次收到 `turn.accepted`、390 ms 后的 `thinking`（seq 1）、790 ms 后的 `composing`（seq 2）以及 1650 ms 后的 `output.start`，零丢包且正常播报回复。
- 执行设备控制指令且服务端在受理后立即返回短提示音：`output.start` 在 `turn.accepted` 后约 20 ms 到达，未发送进度事件，界面不闪出进度提示。
- 当日仅验证串口与协议事件，未观察到 `tool` 阶段；早期主屏幕状态栏进度行现已移除并统一替换为底部 Shell 语音条（见上文 2026-11-27 字幕取证）。

## 音频所有权

`AudioCodecInput` 按所有者名称与优先级仲裁共享 ADC 输入：

| 使用方 | 所有者标识 | 优先级 | 行为 |
| --- | --- | ---: | --- |
| 本地唤醒监听 | `voice-wake-frontend` | 10 | 开启且空闲时常驻运行 |
| 录音机应用 | `recording-service` | 20 | 临时抢占本地唤醒监听 |
| 语音助手会话 | `voice-conversation-frontend` | 30 | 会话活跃期间抢占唤醒监听 |

唤醒前端与对话前端使用独立所有者标识，防止过期的唤醒采集循环拉低活跃对话的采集优先级。首次打开输入失败会将前端回滚至空闲态，不会在有效会话之外盲目重试。

语音助手播放申请独占音频焦点。正在播放的音乐会停在干净的暂停边界并释放 DAC；待 TTS 排空后，音乐按原采样格式重开输出并从保留的解码位置续播。录音机与相机保持既有的非自动续播焦点策略。

每轮回复结束时的 `Playback audio stats` 日志还会输出解码后、进入 DAC 音量级之前的 `pcm_peak_dbfs` 与 `pcm_rms_dbfs`，并附带当前共享输出 `volume`，用于区分 TTS 音源偏小（低 RMS）与设备音量偏低。

## 线级协议行为

设备通过 AIoT 描述符提供的端点运行 `rodak-realtime-voice/v1` 协议：先发送 `session.open` 并校验匹配的 `session.ready`，随后依次发送 `wake.detected` 与 `input.start`，再上传 RAV1 封装的 Opus 音频帧。上行固定为 16 kHz 单声道 60 ms 帧，下行采样格式由设备与服务端协商。音频与控制消息遵守描述符协商上限（默认分别为 8 KiB 与 64 KiB），设备侧将音频载荷上限设为 64 KiB 并为入站文本分配 64 KiB 缓冲。事件 Schema、代次/会话/播报代次门禁、错误处理及完整 RAV1 帧布局见 [Rodak 实时语音协议 v1](rodak-realtime-voice-contract-v1.md)。

大模型触发的设备硬件控制统一走 MQTT 影子效果（[音量控制](mqtt-volume-effects.md)、[灯光控制](mqtt-light-effects.md)），不经过语音会话通道。已移除的会话内音量工具归档在[历史契约](archive/2026-10-21-voice-volume-mcp.md)。

VAD 裁决权通过 `vadStrategies` 与 `preferredVadStrategy` 协商：服务端选定 `server-authoritative` 时，设备持续上传音频但抑制设备端 VAD 控制事件；选定 `hybrid-fallback` 时，若服务端边界未到达则允许设备端发送语音边界。

在 `hybrid-fallback` 模式下，回复播报期间检出打断会在该回复的播报代次上发送 `vad:start` 与 `playback.abort`，不发送 `input.start`（避免冲掉服务端预卷缓冲）。静默满 600 ms 后设备发送配对的 `vad:end`，随后在无活跃 `input.start` 的状态下继续聆听。若服务端将该段语音判为空识别而不返回 `turn.accepted` 或 `output.start`（协议契约 §6.1），下一段人声会以代次 `0` 发送新的 `vad:start` 与 `vad:end`。收到 `turn.accepted`、`output.start` 或常规追问轮次发送 `input.start` 后退出该回退态。已受理轮次等待回复期间，设备不再发送新的 `vad:start`，避免环境噪声或尾音冲掉较慢的识别结果。

在此回退态下，跨越两帧的短噪声也可能在 `turn.accepted` 到达前抢占正在进行的识别。
设备要求连续、新鲜且达到聆听门限的 VAD 语音累计满 180 ms，才会再次发送 `vad:start`。
其中至少一帧须达到起音门限。相邻帧的结束时间须递增，间隔不得超过后一帧时长加 30 ms。
设备仅累计音频帧的时长。起音时间取首帧开始时间，最多回溯 360 ms。等待期间音频继续上行。
`device-authoritative` 模式仍在第一帧达到起音门限时发送边界。

大音量播放会将 ES7210 麦克风增益从 30 dB 降至 24 dB，期间采集的每帧携带 `adc_headroom` 标志，语音助手同步将打断底噪门限、聆听人声门限与 `vad:start` 门限下调 6 dB（功率降至四分之一），回声功率比保持不变。宿主测试已覆盖该缩放逻辑（24 dB 余量锁存与高音量硬件实测见 [语音 AEC 与打断集成](voice-aec-integration.md)）。

同一会话内后续非终态回复结束后直接发送新的 `input.start`，不重复发送 `wake.detected`。`output.start` 开启新的播报代次，设备解码二进制 Opus 帧并送入播放队列。`output.stop` 在排空预估尾部音频后开启下一轮追问；收到 `output.stop` 时，设备通过 `VoiceOutputStopLabel()` 将线级 `reason` 归类为 `completed`（缺省或 `"completed"`）、`interrupted`（服务端打断）或 `unknown`，并在 `Playback audio stats` 之前记录 `Realtime voice output.stop: epoch=<n> reason=<label>`。TTS 播报期间麦克风采集保持常开以供 AEC/VAD 前端检测打断，`StopRecorderForPlayback()` 在当前服务中保留为空操作。

当设备在本地主动退出已建立的常规实时语音会话（包括显式调用 `StopInteraction` / `StopInteractionIfCurrent`、追问静默超时、受理轮次超时、回复卡顿看门狗超时或关闭唤醒监听）时，`FinishInteraction(..., local_stop=true)` 会在关闭传输层前发送携带 `reason: "local-stop"` 的 `session.end`，而非 `input.stop`，从而直接结束会话而不把末尾静音提交给服务端识别。收到服务端下发的 `session.end` 时，设备仅在本地收口（`local_stop=false`），不会回显 `session.end`。

回复播放运行在独立线程上：`assistant_io` 线程解码每帧 TTS 并推入最多容纳 50 帧（约 3 秒）的 `VoicePlaybackQueue`；`assistant_play` 线程（core 1、优先级 5、6 KiB PSRAM 栈）从队列取帧并按首帧解码采样率打开并写入编解码器。拆分前，I/O 线程单个 60 ms 周期内串行执行阻塞式扬声器写入（约 43 ms）与上行 Opus 编码（约 14 ms），导致上行帧落后于打断判定的 300 ms 新鲜度窗口。拆分后，打断发生时立即清空队列并等待当前单帧写完后关闭输出；收到 `output.stop` 后排空队列尾部、关闭输出并重置追问窗口；会话结束、重连与清理流程均先清空队列并汇合播放线程，再关闭输出与释放音频焦点；扬声器写入失败则通知 I/O 线程终止会话。

若已解码的 50 帧占满队列，`assistant_io` 会将下一包音频暂留在原有压缩队列中。
同一次满载期间，最多推迟解码 120 ms。任务仍会发送麦克风音频并处理打断。
若压缩队列已满，或队列中有会话结束或错误事件，任务不会推迟解码。
超过时限后若仍无空位，固件记录丢帧，串口测试会报告失败。

MQTT 命令 `voice.announce` 用于请求纯播报会话。若当前正处于对话中，语音助手可暂存最新一条播报请求；返回 `ok` 回执仅代表受理成功。纯播报会话不打开麦克风、不进入追问轮次、断线不重连，且可被本地唤醒词直接打断终止。消息时序见 [Rodak 实时语音协议 v1](rodak-realtime-voice-contract-v1.md) 第 8 节，命令与 `busy` 规则见 [Rodak AIoT 协议契约 v1](rodak-aiot-contract-v1.md)。`tests/voice_volume_service/` 中的宿主测试覆盖了纯播报状态机与[准入规则](architecture.md)，目前尚无独立硬件播报专项记录。

追问静默窗口为 30 秒，在采集恢复时重新计时；收到新的 `output.start` 证明下一轮已推进并清除该截止时间。收到 `turn.accepted`（协议契约 §6.1）同样会清除追问窗口，改为启动 130 秒的 `output.start` 等待时限；该时限运行期间即使重启采集也不会恢复 30 秒追问窗口。若满 130 秒仍未收到 `output.start`，设备记录 `Accepted turn got no output.start` 并按追问超时结束会话。设备会丢弃跨会话、`turnId` 未递增、播报期间到达或纯播报会话上的 `turn.accepted`。唤醒监管线程的 120 秒会话看门狗在等待已受理回复期间与播报期间一样暂停计时，交由 130 秒时限裁决。

硬件核验（2026-11-23，BigSmart，USB 串口注入语音）：

- 连接发送 `turn.accepted` 的服务端连续对话三轮：`turnId` 1、2、3 均在对应 `output.start` 前 30–40 ms 到达，三轮回复完整播报且零报错。
- 连接发送 `turn.accepted` 后静默不发音频的 Rodak 测试服：设备在 130.0 s 后记录 `Accepted turn got no output.start`，0.6 s 后重新武装本地唤醒（看门狗暂停逻辑调整前会在 117.6 s 被唤醒监管线程提前截断）。
- 连接在 `turn.accepted` 后 5 s 下发不可重试 `voice-turn-timeout` 的 Rodak 测试服：设备不发起重连，立即结束会话并在 2.1 s 后重新武装本地唤醒。静默超时、终态错误、连接或聆听看门狗以及服务端显式 `session.end` 均会结束会话并恢复本地唤醒监听；活跃的 TTS 播放不会被连接看门狗误停。

回复也可能在中途断流而不发送结束事件。在一次 6 小时浸泡测试中，服务端曾下发 `output.start` 后既无音频帧也无 `output.stop`；由于播报期不运行追问静默窗口，设备停留在该会话长达 17 分 45 秒并拒绝了随后 5 次唤醒。为此新增回复断流看门狗：`output.start` 及每帧回复音频都会将截止时间向后推迟 20 秒，`output.stop` 清除该计时；一旦超过 20 秒无新帧到达，设备记录 `Reply stalled` 并按超时结束会话。该机制测量帧间空隙而非回复总时长，持续送帧的长回复绝不会误触发，中途断流的回复则在最后一帧后 20 秒准时收口（服务端自身轮次超时为 120 秒）。时序常量定义在 `rodakos_modules/rodakos_voice/phone_os/voice_conversation_policy.h`。

硬件核验：服务端开启 `RODAK_VOICE_FAULT_STALL_AFTER_OUTPUT_START=1`（发送首个 `output.start` 后扣留全部音频与 `output.stop`），设备在 `output.start` 后 20.0 s 准时记录 `Reply stalled`、关闭 WebSocket 并在 0.7 s 内重新武装唤醒，下一次唤醒顺利到达 `session.ready`。关闭故障开关后连续执行 16 次真实语音会话（53–274 个包，播放时长 4.6–19.1 s）全部自然完成，看门狗零误触发。本地日志哈希：`stall-check.log`（SHA-256 `23afdc0b88bb6f9d5dd37478e449e63cd9a26ce211e05587bab8e86c6b8e4613`）与 `reply-check.log`（`2dba1d4485f6557c5a273ee67844090dc3d0e6f1e19b1c1eef9ab23abe7a0973`）。

## 重连策略

初始交互仅在 `session.ready`、`wake.detected` 与首个 `input.start` 全部成功后才进入“已建立”状态（`session.open` 是 `session.ready` 的前置步骤）。在此之前发生的任何失败都会直接结束本次唤醒交互；一旦上述三步完成，即使首个 `output.start` 尚未到达，遇到可重试故障仍可走重连恢复。设备空闲时绝不主动连接云端。

对于已建立的交互，I/O 线程会对网络断开、服务端 `retryable: true`、WebSocket 关闭码 `1011` / `1012` / `1013`、建连或 `session.ready` 超时以及发送失败执行重连；对 `session.end`、正常关闭码 `1000`、用户停止或反初始化、关闭码 `1002` / `4001`、鉴权或配置错误、协议违规以及服务端 `retryable: false` 不予重连。重连最多尝试 3 次，采用 250 ms 起步、上限 8 s 的指数退避。

在同一个传输代次（transport generation）内，首个传输故障或终态结果具有最终裁决权。一旦受理了入站 `session.end`、WebSocket 关闭、服务端错误或协议错误，后续出站发送失败不得覆盖该结果，观察到已锁存终态的出站调用直接按成功返回；若可重试的本地发送失败先被受理，则保持该裁决并进入有界重连流程。

每次重连都会先关闭并等待上一代传输实例退出，再打开新连接、接收 `session.ready`、补发 `wake.detected` 并开启实时输入；仅当全套恢复序列完成后新传输代次才正式激活。恢复命令执行期间绑定的临时代次仅缓存新一代回调，在重连提交前不得投递音频或 TTS。录音缓冲帧、排队中的入站事件、播放状态与 Opus 解码器在恢复边界全部丢弃，确保旧会话残留音频绝不混入新会话。停止与反初始化会先关闭传输层再汇合 I/O 线程，从而唤醒阻塞在建连阶段的重连请求。

服务同时向 AEC/VAD 前端提供播报期打断路径：检出打断后在当前会话发送 `reason: "vad_detected"` 的 `playback.abort`，关闭本地 TTS 输出并丢弃迟到音频直至下一个 `output.start`。唤醒服务会将该事件路由至当前活跃会话，不会开启第二条会话。内置 MultiNet 唤醒识别器仅在常规空闲监听模式下运行。

录音缓冲在云端建连前即启动采集，环形保留最新 80 帧（约 4.8 秒），使紧跟唤醒词的指令语音能够跨过常规 DNS/TLS/WebSocket 握手延迟；若建连耗时超出缓冲容量，录音器自动丢弃最早的旧帧。

## 本地模型打包与裁剪

RodakOS 语音模块采用以下组件与配置：

- `espressif/esp-sr` 2.2.2
- 中文 MultiNet5 量化模型（`mn5q8_cn`）
- 自定义拼音命令 `ni hao da ke`，界面显示与上报字面量为 `你好达克`
- 静音与纯回声双路径检测窗重对齐、播放期回声消除、自动增益控制及唤醒提示音，评测数据见[唤醒词评测](voice-wake-evaluation.md)
- `78/esp-opus-encoder` 2.4.1（搭配 `78/esp-opus`）

由于 Recovery 分区表不可变且未设独立模型分区，构建期间由 ESP-SR 的 `movemodel.py` 生成 `<build_dir>/srmodels/srmodels.bin`（如 `build/srmodels/srmodels.bin` 或 `build/<target>/srmodels/srmodels.bin`），再由 CMake 以 `_binary_rodakos_voice_models_start/end` 符号直接嵌入 `rodakos.bin`。模型打包脚本与模型数据文件均声明为显式构建依赖，组件升级时自动重新生成模型包。

Stage B Kconfig 叶子裁剪通过 `rodakos_modules/rodakos_voice/Kconfig.projbuild` 与 `rodakos_modules/rodakos_voice/CMakeLists.txt` 控制：`CONFIG_RODAKOS_VOICE_LOCAL_WAKE` 门控 `srmodels.bin` 嵌入、`VoiceWakeService`、`VoiceWakeSettings` 与 `VoiceWakeFrontend`（无本地唤醒的按键说话或纯播报产品可关闭以省去约 2.1 MiB 模型）；`CONFIG_RODAKOS_VOICE_LOCAL_WAKE && CONFIG_RODAKOS_WAKE_AEC` 门控 `wake_echo_filter.cc` 编译与 `espressif__esp-dsp` 链接；`CONFIG_RODAKOS_VOICE_DIAGNOSTICS` 门控 USB 串口语音、AEC 抓取与唤醒评测诊断编译单元（`wake_echo_onset.cc` 需三项同时开启）。

兼容性适配同样集中在 `rodakos_modules/rodakos_voice/CMakeLists.txt`：ESP-SR 2.2.x 仍请求 ESP-IDF 5 时代的组件名 `json`，仓内 `components/json/` 垫片在不改动 `managed_components/` 的前提下将其映射到 IDF 6 的 `espressif__cjson`；预编译 FST 库引用了 newlib 遗留的 `_ctype_` 字节表符号，IDF 6 切换至 picolibc 后通过链接选项 `--defsym=_ctype_=_ctype_b+127` 建立链接期符号别名（非运行期指针对象）；ESP-DSP 1.6.0 则通过目标私有编译选项注入 `<cmath>` 以兼容 GCC 15。

## 验证门禁

### 查看启动耗时和离线回放结果

启用 `CONFIG_RODAKOS_VOICE_DIAGNOSTICS=y`，再通过 USB 串口逐行发送命令。离线回放会从扬声器播放测试音。先调低音量。

| 串口命令 | 作用 |
| --- | --- |
| `RODAK_VOICE_TEST_V1 voice_diag startup` | 读取最近一次会话或回放的 `RODAK_VOICE_STARTUP` 快照。 |
| `RODAK_VOICE_TEST_V1 voice_diag jitter` | 每秒延迟 4 帧，80 ms 后连同准时到达的 1 帧一起入队。 |
| `RODAK_VOICE_TEST_V1 voice_diag burst` | 每秒延迟 24 帧，480 ms 后一次入队 25 帧。 |

快照以请求受理时刻为零点。七个 `*_ms` 字段依次记录受理、采集就绪、凭据就绪、WSS 连接、`session.ready`、首帧入队和首帧 PCM 写入成功的时间。未到达或不适用的阶段显示 `4294967295`。用相邻阶段的差值定位延迟。

`credential_path` 的 `cached` 表示命中缓存，`waited` 表示等待已有刷新，`refreshed` 表示本次请求刷新了凭据。未取得凭据时显示 `unknown`。重连时，会话保留原有的 `generation` 和受理时间。设备按新的 `transport_generation` 覆写 WSS 建连及后续阶段的时间。会话结束或失败后仍可读取快照。下一次会话或离线回放受理时才会重置快照。

两种回放均不需要 Wi-Fi 或云端会话。设备先在临时 PSRAM 中备好 300 帧 Opus 测试音，每帧 20 ms。随后，设备按表中时序送入接收队列，经正常解码路径交给 `assistant_play`。已有会话或回放占用服务时，设备返回 `busy`。发送 `RODAK_VOICE_TEST_V1 stop` 可中止回放。

查看 `RODAK_VOICE_DIAG_RESULT` 的 `status` 判断回放结果。设备拒绝请求时立即返回结果。设备受理回放后，等扬声器写入结束并清理本轮资源，再返回一次结果。`RODAK_VOICE_TEST_RESULT` 只确认命令受理情况。对照 `submitted`、`written`、`rx_drops` 和 `playback_drops` 检查收发帧数。若空队列在预计播放截止时间后才补入新帧，`underruns` 加一。随后首次成功写入时，`reprimes` 加一。这两项是软件估算值，无法直接反映 I2S 硬件中断。查看 `rx_queue_age_max_us`、`decode_max_us` 和 `speaker_write_max_us`，分别核对接收队列驻留、解码和扬声器写入的峰值耗时。

检查内存回收时，先在设备空闲时发送 `voice_diag startup`。回放结束后，等工作任务退出，再发送同一命令。比较两次查询时的 `internal_free_bytes` 和 `psram_free_bytes`。保持其他应用和网络状态不变，以免后台任务影响读数。

使用 ESP-IDF 的 Python 环境，运行 `python tools/run_serial_voice_replay.py --port COM8 --rounds 2`。将 `COM8` 换成设备端口。每轮依次播放 `jitter` 和 `burst`。脚本先读取空闲快照。每次播放结束后，脚本等两次连续采样的内存读数相同，再与上一次空闲快照比较。若丢帧、会话代次未更新或任一内存读数未恢复，脚本返回非零退出码。

#### BigSmart 离线回放实测（2026-12-26）

测试板运行 0.1.7 固件。测试版本临时跳过 Wi-Fi 自动连接，延后启动唤醒监听，保留已保存的凭据。设备每次重启后空闲 32 秒，再从 `generation=0` 开始测量。两次独立启动各跑两轮，均未加 `--warmup`。从第一次回放起，8 次回放前后的可用内部 SRAM 均为 77,087 字节，可用 PSRAM 均为 4,614,268 字节。

| 模式 | 四轮写入 / 提交（帧） | 丢帧 | 每轮欠载 / 重预充 | 队列驻留峰值（µs） | 解码峰值（µs） | 扬声器写入峰值（µs） |
| --- | --- | --- | --- | --- | --- | --- |
| `jitter` | 1,200 / 1,200 | 0 | 1–2 / 1–2 | 5,061 | 1,692 | 29,931 |
| `burst` | 1,200 / 1,200 | 0 | 1–2 / 1–2 | 25,719 | 1,677 | 29,941 |

表中各峰值取四轮中的最大值。另一次在启动后约 10 秒就开始采样，首次回放后可用 PSRAM 增加了 8 字节，脚本判定失败。复测时请等后台任务稳定，再读取初始快照。`--warmup` 会额外播放一次 `jitter`，把首次开销单列在 JSON 的 `warmup` 字段中。检查冷启动时请省略这个选项。

旧版 `919894c` 首次回放后，可用内部 SRAM 减少 5,792 字节，PSRAM 减少 452 字节。现在 BigSmart 在启动时就为两个 32 位发送槽预留 I2S DMA 缓冲区，任务回收表也常驻 PSRAM。这样会提前占用内存。编解码器仍按需打开。驱动先检查通道状态，避免重复禁用通道，也无需修改全局 I2S 日志级别。

旧版另一次测试保留了本地唤醒监听，仍跳过 Wi-Fi 自动连接。通过 USB 注入静音并触发两次唤醒，采集分别在 47 ms 和 50 ms 就绪。两次会话启动期间分别请求 `burst` 和 `jitter`，设备均返回 `busy`，并保留原会话的快照。两次会话均未连接云端。

### BigSmart 全长 RAV1 TTS 播放对照（2026-11-25）

COM4 上的一台 BigSmart 连续运行四轮常规实时语音对话，经 USB 注入同一段 2.69 秒语音请求“朗诵滕王阁序”。设备将音频上传至 Rodak 完成 ASR、Agent 生成与 TTS 合成，并完整播放 RAV1 回复。测试期间服务端对该设备固定返回公有领域文本，四轮回复正文均按顺序完整匹配七段散文与八句结语（参照[王勃《滕王阁序》维基文库修订版 12697774](https://zh.wikisource.org/w/index.php?title=%E6%BB%95%E7%8E%8B%E9%96%A3%E5%BA%8F&oldid=12697774)）。

两组对照运行同一份诊断固件、64 字节对齐的 4,096 字节缓冲、相同的 PCM 打包循环与相同的编解码器写入路径，并在每轮会话前校验缓冲区地址，仅切换活跃输出暂存缓冲所在的内存池（常规暂存缓冲与公共 PSRAM 计时数组在两组中均保持分配）。实验测量从首次驱动写入开始到末次驱动写入返回的总耗时；打包 P99 按每个 60 ms 解码包统计，不含阻塞式编解码器写入。

| 轮次 | 暂存池 | ASR 识别文本 | Opus 包数 | 音频时长 (s) | 驱动播放窗口 (s) | 打包 P99 (µs) | ASR 完成至首包下发 (s) | 采样最低最大连续内部块 (KiB) |
| --- | --- | --- | ---: | ---: | ---: | ---: | ---: | ---: |
| 1 | PSRAM | 朗诵滕王阁序 | 4,438 | 266.28 | 266.260464 | 258 | 2.337 | 22 |
| 2 | SRAM | 朗诵滕王阁序 | 4,438 | 266.28 | 266.260817 | 97 | 2.171 | 16 |
| 3 | SRAM | 朗诵滕王阁序 | 4,438 | 266.28 | 266.500986 | 102 | 2.440 | 16 |
| 4 | PSRAM | 滕王阁去 | 4,564 | 273.84 | 273.925807 | 222 | 3.131 | 22 |

前三轮均下发相同的 79 个 TTS 分段与完全一致的长度前缀 Opus 载荷指纹（`299fd9f51af4d5ca`），编解码器写入 P99 依次为 60.379、60.599 与 60.745 ms；服务端从首句合成启动到整篇生成完毕分别耗时 35.490、35.321 与 37.897 s（含重叠的文本生成、语音合成与编码），首末包下发间隔约 265.86 s。第四轮在全文前多生成了一句导语（共 82 个分段），因此音频时长单独列出。

总计 17,878 个音频包全部完成解码、入队与驱动写入，零队列丢包、零写入报错；超过 60 ms 的写间空隙在四轮中分别出现 0、0、3、1 次，最大空隙为 194.749 ms。该观测止于驱动写入返回，不直接测量扬声器声学起振或听感断续。在此负载下，PSRAM 暂存池多保留了 6 KiB 连续内部内存，且同样维持实时播放速率（结论仅适用于播放暂存缓冲）。

该开发签名测试基于 `e7f924c` 叠加测量补丁构建，包号 `20261125-170539`，应用 SHA-256 为 `152eb9331df5fda7f6deb46c85947ced575c5569b76e3ed99cc735bd9f7a5537`。测试结束后板卡已受控刷回原 0.1.5 包 `20261125-094038`，通过写入校验、桌面启动与本地 OTA 确认，并恢复服务端配置。

### TEST 固件的准备阶段优先级快照

启用 `RODAKOS_RELEASE_TESTS=ON` 时，`PrepareInteraction` 仅在当前任务采集四个有效优先级端点：开始准备、取得外层 open 互斥锁、完整 `PrepareVoiceConfig` 返回以及外层锁释放后。启动或取锁失败以 `exit_no_open` 结束；取锁后提前取消可只记录三个端点。常规 OFF 固件不编译观察模块与串口读取命令。该诊断不新增任务、轮询或实时日志，也不改变任务优先级、核亲和性、音频缓冲、100 ms 调度合同、凭据 TTL 或 AEC 配置。

单槽缓冲区最多记录四个采样点，活跃中或未读取的就绪记录均不会被覆盖。采样完成后通过串口显式发送：

```text
RODAK_RELEASE_TEST_V1 voice_prepare_take
```

成功读取会消费就绪诊断记录；处于活跃或空状态时返回 `unavailable`；`voice_cycle` 忙碌时沿用串口互斥限制。读取操作不修改业务配置，但输出失败或 UART 丢行后无法重读同一条记录。`RODAK_VOICE_PREPARE_TRACE` 返回 `ok` 仅代表读取动作完成，不能直接充当有效性或验收结论。接收端必须在同一启动周期、同一固件与捕获窗口内完整核对 snapshot、全部连续下标的 sample 与 complete 三段记录的 `scope/count/self`，并检查标志位、阶段顺序与单调时间戳；单独一行 complete 不足以证明完整快照。任务名按字节十六进制编码，记录的句柄仅作身份标量，不得解引用其他 TCB。

每个优先级数值仅代表其 `before_us` 至 `after_us` 时间包络内的一次自身查询；即使四点优先级完全一致，也不排除区间中途发生过优先级继承。释放锁与退出采样之间仍可能被抢占，不能由端点反推持续 CPU 占用、具体等待者、锁归属或卡顿根因。软件测试分别见 [observer 测试](../tests/voice_prepare_priority_observer/README.md)、[真实传输层接线测试](../tests/voice_prepare_priority_transport/README.md) 与[串口输出测试](../tests/voice_prepare_priority_diagnostic/README.md)，它们不替代目标板栈余量、真实 RTOS 调度或声学验收。

### 构建与设备门禁

硬件实测前必须通过以下构建与宿主检查：

1. 使用 ESP-IDF 6.0.2 执行 `idf.py build`（或 `.\build_rodakos.ps1 -Board rymcu_bigsmart`）构建成功。
2. 构建目录生成 `srmodels/srmodels.bin`，且 ELF 包含 `_binary_rodakos_voice_models_start/end` 符号（开启 `CONFIG_RODAKOS_VOICE_LOCAL_WAKE` 时）。
3. `rodakos.bin` 大小适配 `ota_0` 分区（勿将 Recovery 分区体积提示误当作主镜像上限）。
4. 刷写前先执行 `flash_and_test.ps1 -Port COM3 -VerifyOnly`，校验板载分区表与不可变 Recovery 哈希。
5. 运行 `tests/app_model` 中的实时语音契约、重连协调器与音频栈测试；独立目标 `tests/voice_volume_service` 实例化真实 `VoiceAssistantService` 并检验其 I/O 任务、播放队列、启动/停止（含本地 `session.end` 与 `output.stop` 原因分类）及重连边界。真实 FreeRTOS/WebSocket 时序、DNS/HTTP 取消、解码器/音频硬件行为与硬件音量写入仍需真机固件核验。

真机验收需逐项确认：

- 空闲启动后无实时语音 WebSocket 连接。
- 开启唤醒开关后在本地加载 MultiNet 并打开 ADC 输入。
- 说出一次“你好达克”仅建立一条由唤醒触发的会话。
- `session.open`、`session.ready`、`wake.detected` 与 `input.start` 仅在本地命中后依次出现。
- 无需重复唤醒词即可连续追问至少六轮，全程复用同一条 WebSocket 与 `sessionId`，并在每次非终态 `output.stop` 后发送新的 `input.start`。
- Rodak 收到合法 Opus 音频并返回清晰可闻、尾音无截断的 TTS 回复。
- 中间轮次不释放音频焦点、不关闭 WebSocket、不重新武装 MultiNet。
- 说出“再见”后依次收到 `output.stop`、`session.end` 与正常关闭码 `1000`，仅执行一次清理，不触发 `audio_channel_closed` 重连，且本地唤醒重新武装。
- 任意一轮回复播放完毕后静默满 30 秒，设备发送 `session.end`（`reason: "local-stop"`）并安全关闭会话。
- 已建立交互期间（含首个 `output.start` 到达前）人为断网，设备按有界退避重连，严格按序恢复 `session.ready`、`wake.detected` 与 `input.start`，且绝不重放断网前的麦克风或 TTS 残留音频。
- 服务端 `retryable: false`、关闭码 `1000`/`1002`/`4001`、显式停止与反初始化均不触发重连；关闭码 `1011`/`1012`/`1013` 仅在交互建立后才重连。
- 语音播报可暂停并恢复音乐播放，录音机可临时抢占唤醒监听；由于共享 I2S 总线无法同时运行 16 kHz 采集与 44.1 kHz 播放，音乐播放期间会释放唤醒采集，待音乐暂停或停止后重新武装唤醒（见[音乐播放](music-playback.md)）。
- 关闭唤醒监听会释放 ADC 所有权，且不会向云端发起重连。

常规迭代刷写必须在 `-VerifyOnly` 通过后仅增量写入 `otadata` 与 `ota_0`，日常语音测试期间严禁擦除或覆盖 NVS、Recovery、分区表或 OTA 日志分区。

合成 USB 语音测试脚本 `tools/run_serial_voice_test.py` 独占串口，运行时不得并行挂载其他串口监视器。`--cycles` 按轮独立核验每个上传与唤醒窗口：会话标识、匹配的焦点令牌、非空播放统计、传输层清理、交互停止与唤醒重武装均须归属同一轮次；每轮设备端打断次数、AFE 确认次数与 VAD 结束次数须严格等于 `--interruptions`，且工具通过 `Realtime voice output.stop: epoch=<n> reason=<label>` 将服务端主动打断（`server_interruptions`）与设备端 VAD 打断分开统计，一旦出现非预期服务端打断即判定该轮或 `--turns` 同会话测试失败；前一轮的多余计数不得抵扣后一轮的缺失。宿主校验器可通过 `python -m unittest discover -s tests/voice_serial_tool -v` 运行，通过仅证明日志取证逻辑正确，不替代真机声学验收。
