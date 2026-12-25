# 语音 AEC 与打断集成

> 语言：**简体中文** | [English](en/voice-aec-integration.md)

RodakOS 在语音助手播放 TTS 回复期间保持麦克风采集链路常开。BigSmart 音频通路结合 ES7210/ES8311 硬件回采参考、ESP-SR AFE 与 WebRTC VAD 判定播报期人声打断是否真实发生。线级消息格式与过期事件丢弃规则定义在 [Rodak 实时语音协议 v1](rodak-realtime-voice-contract-v1.md)。

## 设备端音频链路

BigSmart 板载 ES7210 输出四路 16 kHz TDM 时隙，板级走线与实体麦克风对应关系如下：

- 实体 `MIC1` 接 `ADC_MIC2P/N`。
- 实体 `MIC2` 接 `ADC_MIC1P/N`。
- `MIC3` 接 ES8311 扬声器回采信号，充当 AEC 参考通道。

对话前端（`rodakos_modules/rodakos_voice/phone_os/voice_audio_frontend.cc`）从 `AudioCodecInput`（`rodakos_modules/rodakos_audio/rodakos_adapters/audio_codec_input.cc`）读取四通道音频流，选出当前主麦克风并将回采参考排成 `M/R` 双通道送入 ESP-SR AFE（配置 `AEC_MODE_VOIP_HIGH_PERF` 与 WebRTC VAD `VAD_MODE_0`）。录音机应用使用独立的输入所有权与默认统一增益。对话与唤醒采集则按系统输出音量分档步进 `MIC3` 参考增益（音量 `0–68` 为 9 dB / 触发门限 `±24,576`；`69–81` 为 6 dB / `±17,398`；`82–93` 为 3 dB / `±12,317`；`94–100` 为 0 dB / `±8,720`，仅在 `AudioCodecInput::is_tdm_4slot_ == true` 的四时隙板卡上启用，不影响 ESP32-P4 双时隙 ES8311 采集）。当出现 4 个超出当前音量档位门限的 `MIC3` 采样点，或在参考能量持续活跃（`≥ 1024²`）时出现 2 个达到 `±30,000` 的主麦克风峰值，对话链路即切入第一级 `24 dB` 麦克风余量档（参考增益 `0 dB`）。对话播放期间在 1–2 秒的分句停顿内保持 `24 dB` 增益锁存，避免线性 AEC 回声路径在单条回复中途反复发生 `24 -> 30 -> 24 dB` 跳变；空闲唤醒监听则在主麦持续过载时进一步提供第二级 `18 dB` 保护档。

`VoiceInputPowerHistory` 在摄入已稳定的 `24 dB` 采样时将其统一折算回 `30 dB` 功率标尺，并在比对时按目标帧增益单次缩放；`VoicePcmAssembler` 在 64 ms RX DMA 稳定窗口加 200 ms AFE 群延迟期间（或跨增益混合子块上）标记 `gain_transition`，使增益切换过渡帧正常维持 Opus 与 VAD 上行，但豁免触发设备本地打断确认。空闲唤醒监听在 MultiNet 前端运行同步回声消除器，详见[唤醒词评测](voice-wake-evaluation.md#唤醒前端aec-与-agc)。

包含静音帧在内的连续 AFE 输出 PCM 直接作为 Opus 持续上行源，每帧携带按样本加权的 VAD 元数据与样本时钟时间戳。由于起音样本本就存在于连续流中，服务不再重复拼接 AFE `vad_cache` 样本。

样本时钟锚定在首次 fetch 时刻；若后续某次 fetch 推算出的时间戳超前于当前系统时间，锚点自动回移校正。加入该校正前，首次 fetch 偏晚会导致整场会话大多数帧时间戳超前系统时钟 30–85 ms，而打断策略会拒绝超前超过 30 ms 的帧，曾导致大部分会话无法进入本地打断判定。

## 打断策略

实际扬声器播放启动后，`VoiceBargeInPolicy`（`rodakos_modules/rodakos_voice/phone_os/voice_barge_in_policy.h`）忽略前 400 ms 以等待 AEC 收敛到新回复，随后要求先观察到至少 180 ms 的新鲜静音，再连续出现至少 360 ms 的 VAD 人声。在该段人声最近 360 ms 窗口内，累计至少 180 ms 的帧必须同时通过两道能量门限：

- 去除直流分量后的 AFE 输出 RMS 不低于 256（约 -42.1 dBFS）。
- AFE 输出功率不低于最近 200 ms（外加 200–320 ms 区间内按 -3 dB / -6 dB 折算的房间混响衰减尾）内同增益标尺最高麦克风原始输入功率的 1/32（-15 dB）；当输出较强（RMS 不低于 512）时，比例放宽至 1/96。若 360 ms 语音窗口内的达标帧全部呈现高音量或临界回声残余特征，`VoiceBargeInPolicy` 会将所需达标累计时长从 180 ms 提高到 240 ms（若所有达标帧功率均低于 `kVeryStrongSpeechPower = 1024²` 且输入到输出衰减达 48 倍以上，则要求跑满全部 360 ms）；一旦出现清晰人声帧则立即恢复 180 ms 门限。带有 `gain_transition` 标志的过渡帧豁免本地打断确认，但不中断 PCM 上行。

短促杂音、无效 VAD、丢帧与积压过期 PCM 均不会触发打断。出现一帧 VAD 静音即终止当前连续段并清空能量计数；单帧人声未过能量门限则不打断连续段计时（覆盖音节之间的正常能量波谷）。

每次 `output.stop` 都会记录 `Barge-in gate stats: vad_speech_ms=… quiet_rejected_ms=… echo_rejected_ms=…`，`AFE VAD confirmed:` 日志也会同步输出 `input_power` 与上述统计计数。

### 硬件标定（BigSmart，2026-11-24）

以下数据采自音量 40 下的一台 BigSmart，扬声器外放本地服务端合成的真实 TTS，通过 `tools/run_serial_voice_test.py` 驱动：`--barge-in` 注入打断人声，`--live-mic-playback` 在安静房间内采集纯回声对照，测试全程无真人发声。

| AEC+NS 后的信号指标 | 实测值 |
| --- | --- |
| 注入人声：响亮语音帧的输入/输出功率比 | 4–29 dB，中位数 12 dB |
| 注入人声：单个 360 ms VAD 窗口内双门限通过帧数 | 每 6 帧通过 3–4 帧 |
| 纯扬声器回声：最长连续 VAD 语音判定时长 | 480 ms |
| 纯扬声器回声：-15 dB 门限下每次连续段通过帧数 | 最多 1 帧 |

| 真机判定规则版本 | 注入打断检出次数 | 纯回声误打断次数 |
| --- | --- | --- |
| 要求窗口内每帧均通过、-9 dB（早期 #57 首版） | 0 / 5 | 0 / 7 |
| 窗口内累计 180 ms 通过、-12 dB | 6 / 9 | 未跑 |
| 窗口内累计 180 ms 通过、-15 dB（现行基线） | 9 / 10 | 0 / 6 |

唯一漏检的那一轮中，重放期间 VAD 未将任何帧标为语音，因而未走到能量门限。在 -15 dB 纯回声对照中，每轮回复有 1.3–2.0 秒被 VAD 标为语音，其中 87%–100% 被静音底噪门限拦截，其余全部被回声功率比门限拦截。该轮标定未覆盖真人双讲、更高音量档位或其他房间声学环境。

当 ES8311 回采通道存在播放能量（均方值高于 1024，约 -60 dBFS）及其后 1 秒拖尾期内，`VoiceMicSelector` 锁定当前麦克风，禁止在 `MIC1` 与 `MIC2` 之间切换，以免突变回声路径破坏已收敛的 AEC 滤波器。

打断策略确认人声后，服务按序执行：

1. 若协商的 VAD 策略允许设备上报边界，发送 `state: "start"`、`source: "esp-sr"`、正递增序号且绑定当前播报代次的 `vad` 事件。
2. 在当前会话与播报代次上发送 `reason: "vad_detected"` 的 `playback.abort`。
3. 关闭本地 Opus 解码器与 DAC 输出，同时保留 WebSocket、录音缓冲、AFE 与 Opus 上行流。
4. 丢弃迟到的下行 TTS 音频帧，直至下一个 `output.start` 到达。
5. 在观察到连续 600 ms 新鲜静音后发送配对的 `vad`（`state: "end"`），避免词语间短暂停顿提前截断整句语音。

带播报代次的打断不会调用本地唤醒服务，也不会新建第二条会话或补发 `input.start`。手动唤醒打断则携带 `reason: "wake-word"` 并走常规同会话输入重启。待发送的 `vad:end` 独占其原始序号与播报代次直至清理完成，后续本地事件不得将其覆盖。

`session.open` 中的 `features.device_vad_epoch: 1` 用于声明设备具备关联 VAD 与播报代次的能力。服务端选定 `server-authoritative` 时设备仅上传音频而不发设备端 VAD 事件；选定 `hybrid-fallback` 时在服务端边界缺席时由设备端补发边界。

早期上行延迟修复记录（2026-10-24，COM3）：通过将回复播放拆入独立线程，并取消采集循环每次满读后的 1 tick 休眠，彻底消除了播放期 I2S RX 环形缓冲溢出（修复前播放 70 秒后上行帧龄滞后达 4.7 秒，修复后稳定保持 0 ms）。

## 音频所有权与内存布局

语音助手对话期间通过 `voice-conversation-frontend` 以优先级 30 独占 ADC（空闲唤醒监听优先级为 10，录音机应用优先级为 20）。`StopRecorderForPlayback()` 保持为空操作：播报期间维持采集常开既是 AEC/VAD 打断的前提，也能保留打断起音预卷帧。

在 ESP-SR 与 WebSocket 组件允许的范围内，AFE 采集/拉取与清理路径优先使用 PSRAM；配网与唤醒通知任务因需访问 NVS 仍保留内部 SRAM 栈；MQTT 工作线程独立保留 8 KiB 内部栈，资源说明见 [MQTT、OTA 与 SD 恢复](mqtt-ota-sd-recovery.md)。

唤醒至云端建连期间的录音缓冲保留最新 80 帧（每帧 60 ms，约 4.8 秒）；若 DNS/TLS/WebSocket 握手超出该窗口，录音器自动淘汰最早的旧帧。

## USB 串口诊断

本地 `RODAK_VOICE_TEST_V1` 串口夹具可在不改动持久化设置的前提下演练完整的 AFE/Opus/WebSocket/TTS 生命周期：

```text
audio_begin <sample_count>
audio_chunk <sample_offset> <PCM16LE_hex>
wake
stop
audio_clear
```

夹具将注入音频存入 PSRAM，单次顺序上传块最多 256 个样本，总长上限 10 秒。注入信号仅替换麦克风通道，硬件电回采参考仍保持真实连接。该夹具用于检验传输层、会话生命周期、播放门控、重复清理与云端事件关联，不能证明真人唤醒率、真实声学回声衰减、双讲表现或环境抗噪能力。

声学通道抓取可通过以下串口命令执行（每条命令前加 `RODAK_VOICE_TEST_V1 ` 前缀，设备返回多行 `RODAK_AEC_DATA {...}` 并以一行 `RODAK_VOICE_TEST_RESULT {"ok":...}` 收尾）：

```text
aec_arm <milliseconds>
aec_stop
aec_status
aec_read <channel> <sample-offset> <sample-count>
aec_clear
```

单次最多在 PSRAM 中抓取 6 秒的四通道 TDM 原始流加 AFE 输出流，仅在停止抓取后开放分段回读（每次最多 256 个样本）。回读样本不含硬件级跨通道同步时间戳，单独使用不构成标准 ERLE 声学验收结论。

`tools/capture_aec_diagnostics.py` 自动串联等待播放、触发抓取、全通道回读并落盘每通道 WAV 与 `metadata.json`；随后可运行 `tools/analyze_aec_diagnostics.py <目录>` 输出电平、削顶率以及相对 `tdm-slot-1` 参考通道的延迟相关性分析：

```powershell
python tools/capture_aec_diagnostics.py --port COM3 --output build/logs/aec-<stamp>
python tools/analyze_aec_diagnostics.py build/logs/aec-<stamp>
```

## BigSmart 实体麦克风音量扫频（2026-11-25）

针对 [issue #63](https://github.com/rymcu/rodakos/issues/63)，COM4 上运行 0.1.5 固件的一台 BigSmart 在三档音量下各执行三次常规语音请求：先通过同一段注入录音请求讲一段一分钟故事，在出现首个播放标记时立即下发 `audio_live` 切回实体麦克风，全程不注入打断语音；每轮前后均校验影子期望音量与上报音量一致。

| 音量档位 | 完整播完轮数 | 设备端 AFE 打断 | 服务端 ASR 打断 |
| ---: | ---: | ---: | ---: |
| 60 | 3/3 | 0/3 | 0/3 |
| 80 | 1/3 | 0/3 | 2/3（分别在 15.10 s 与 23.08 s） |
| 100 | 1/3 | 1/3（3.72 s） | 1/3（2.30 s） |

表中时间均相对设备播放启动标记计算；三次服务端打断均因服务端流式 ASR 将残余回声误识为语气词“嗯嗯”而提前结束播放并切回追问聆听。完整播完的轮次均核对了服务端下发分段数与设备实收包数一致。

在音量 100 第 3 轮中，设备于 3.65 s 检出本地 VAD（`frame_age_ms=52`、`pcm_power=206001`、`input_power=182884`），于 3.72 s 记录 `TTS interrupted`（`vad_sent=yes`、`abort_sent=yes`、`source=esp-sr`），服务端同步收到同一会话 `reason: "vad_detected"` 的 `playback.abort`。测试结束后设备期望与上报音量均恢复为 30。

### 高电平削顶抓取与延迟 AFE 输入功率窗口对比

基于 `e7f924c` 叠加 ADC 余量降增益与输入功率历史窗口扩展构建包 `20261125-193609`（0.1.5，应用 SHA-256 `ba8716079b910d993ed3525c37857f12c459c1e335fe0aaece8c23a652215e40`）。音量 100 下抓取 6 秒（每通道 96,000 样本，零断流、零麦克风切换）：旧基线中 `MIC3` 参考通道与主麦克风达到 `±32,760` 削顶的比例分别为 5.67% 与 0.77%，新固件分别降至 0.057% 与 0.143%。

旧基线抓取数据显示，麦克风原始包络与 AFE 输出 RMS 包络在约 140 ms 延迟处（10 ms 分块）相关性最强；原先仅看 4 次读取（80 ms）的输入峰值，会把延后到达的回声残余去和扬声器爆发结束后的安静输入作比对（例如某 60 ms 切片 AFE 输出功率达 `1,932,486`，最近 80 ms 输入峰值仅 `1,532,522`，而 200 ms 窗口内真实输入峰值达 `415,736,931`）。将历史峰值窗口扩至 200 ms 并在会话停止与 AFE 重同步时清零后，原有功率比门限即可稳定拦截该延迟残余：

| 音量档位 | 修复包完整播完轮数 | 设备端 AFE 自打断 | 服务端 ASR 打断 | 注入人声成功打断且下一轮完整播完 |
| ---: | ---: | ---: | ---: | ---: |
| 60 | 3/3 | 0 | 0 | 1/1 |
| 80 | 5/5 | 0 | 0 | 1/1 |
| 100 | 6/6 | 0 | 0 | 1/1 |

14 轮实体麦克风测试中服务端分段包数与设备实收包数全部吻合，编解码器零写入失败（音量 80 四轮长回复持续 39–47 s、一轮短回复 2.76 s；音量 100 六轮持续 29–70 s）。独立打断轮次均验证了本地确认、`playback.abort`、`vad:end`、下一播报代次以及自然回到追问聆听。测试完成后设备恢复至音量 30，并通过 Recovery 交接、本地 OTA 确认与桌面启动核验。

## BigSmart 高音量 AEC 与压限验收（2026-12-22）

`COM6` 上的一台 BigSmart（设备 `4de63b8e-3ceb-4fac-bca4-df5c84c33fd7`）刷入开发签名量产配置包 `20261222-165908`（`ota-20261222-aec-r11`，版本 `0.1.7`，`rodakos.bin` `7,735,504 B`，应用 SHA-256 `8721f10730f867ff9270a0a52cdaaf8f35871d02eb45af487b8f30eaa24474bf`，不可变 Recovery SHA-256 `5c82add6004da4f629f029dc2699fbaae9050952726f262d3ba008145e657919`），依次执行高音量对话稳定性、多分句打断与并发 ES8311/GT911 I2C 压力套件。

### 实体麦克风高音量对话稳定性

每轮通过 `barge_count.wav` 触发多句 TTS 回复，并在首个 `Playback started` 标记处调用 `audio_live` 让实体 `MIC1`/`MIC2` 在开放房间内拾取完整腔体声学回声，记录完播率、`24 dB` 余量锁存与编解码器写入健康度：

| 音量档位 | 无设备端 AFE 自打断完播数 | 设备端 AFE 自打断 | 服务端流式预览 ASR 误识 `"嗯嗯"` 提前下发 `output.stop` | 进入 24 dB 余量档 | 编解码器写入失败 |
| ---: | ---: | ---: | ---: | ---: | ---: |
| 90 | 9/10（设备侧 90.0%；端到端 7/10；`r7` 轮次设备侧 30/30） | 1 | 2/10 | 10/10 | 0 |
| 100 | 28/30（设备侧 93.3%；端到端 16/30；`r10` 轮次设备侧 29/30） | 2（27.32 s 与 7.22 s） | 12/30 | 30/30 | 0 |

在 TTS 分句停顿期间保持 `24 dB` 增益锁存，消除了回复中途 `24 -> 30 -> 24 dB` 跳变诱发的设备端自打断。交叉核对服务端事件日志可见：当日 `0.1.7` 测试固件尚未按原因分类打印 `output.stop`（现行固件已通过 `VoiceOutputStopLabel` 输出 `Realtime voice output.stop: epoch=<n> reason=interrupted`，由 `tools/run_serial_voice_test.py` 独立统计 `server_interruptions`），而服务端未针对高音量回声校准的流式预览 ASR 在 `-41.4` 至 `-32.3 dBFS` 残余回声波峰上仍会幻觉出语气词 `"嗯嗯"` 并主动下发 `output.stop`（音量 90 出现 `2/10`，音量 100 出现 `12/30`）。

在 `VoiceInputPowerHistory` 中加入 `200–320 ms` 房间混响衰减尾后，消除了爆发音结束 200 ms 之后的晚到混响误打断（如 `input_power=366684` 后的 `pcm_power=18829`）；音量 100 仅剩的两次开放房间设备自打断分别发生在一段 27.3 s 连续长播报中（`pcm_power=76715`、`input_power=2411273`，`31.4×` 比值恰好贴近 `32×` 边界）以及一次开放房间环境瞬态声（`pcm_power=350441`、`input_power=5778536`，`16.5×` 比值已高于真实声学打断人声电平）。2.5 秒四通道诊断抓取显示音量 94–100 下 `0 dB` 步进参考增益实现 `MIC3` 参考通道 `±32,760` 削顶数为 `0`，主麦到 AFE 输出的 RMS 回声抑制达 `22.4–25.1 dB`。

### 高音量播放期间的语音打断

先以 `story.wav` 唤醒进入长播报，再利用对话流 EOF 诊断片段替换机制使每次回放均与活跃 TTS 播放重叠：

| 音量档位 | 单句 USB 注入（`barge_single`） | 双句 500 ms 停顿（`barge_two_clause_500ms`） | 双句 700 ms 停顿重叠播放（`barge_two_clause_700ms`） | 房间外放音箱真声（`acoustic_room_single`） |
| ---: | ---: | ---: | ---: | ---: |
| 90 | 2/2（`next_reply=2/2`） | 2/2（`next_reply=2/2`） | 2/2（`vad_ends=2`，`next_reply=2/2`） | 2/2（`next_reply=2/2`） |
| 100 | 2/2（`next_reply=2/2`） | 2/2（`next_reply=2/2`） | 2/2（`next_reply=1/2`；第 1 次遇服务端 `voice-turn-no-reply`） | 2/2（`next_reply=2/2`） |

全部 `16/16`（`100%`）高音量打断轮次均在同一条 WebSocket 会话内成功打断活跃 TTS、发出 `playback.abort`（`reason: "vad_detected"`），并在会话收口后重新武装本地唤醒监听（`Always-on wake monitoring armed`）。

### 并发诊断压限与 GT911 I2C 总线压力

音量 100 下运行 `wake_echo 540 12 duck`，在长达 `282,240 ms` 的连续外放流中完成 **105/105** 轮 `Wake duck attack` / `Wake duck release` 循环（经 `SetOutputVolumeCeiling` 串行下发 `945` 次 ES8311 音量上限写入），同时并行运行带缓存的 GT911 触控轮询（`19` 个 `Touch poll alive` 周期，`errors=0`）：

- `output_lost_due_to_volume_write = 0`
- `i2c_error_count = 0`、`control_failures = 0`、`unapplied_attacks = 0`、`restore_failures = 0`
- 连续语音与唤醒测试结束后紧接着运行 3 轮 `tools/run_serial_camera_smoke.py`，`3/3` 轮相机打开、预览与关闭回收全部通过（`internal_heap_median_drop = 0`、`internal_free_min = 45,247 B`、`internal_largest_min = 12,800 B`、`supervisor_stack_min_free = 5,992 B`、`error = 0`），设备最终恢复至基线音量 80（`shadow=(80, 80, 567, 1)`）。

**证据边界**：上述 `2026-12-22` 结果采自单一房间内的一台 BigSmart（`COM6`），搭配真实服务端 TTS 与经校准的桌面外放音箱；多板卡一致性以及多房间、多信噪比下的真人自然双讲仍待扩充核验。

## 验收边界

宿主测试已覆盖打断窗口时序、`vad:end` 所有权、播报代次隔离、过期音频丢弃、跨 AFE fetch 超时的 PCM 连续性以及资源清理。真机硬件门禁还须证明：

- 受控安静环境持续播报期间零误打断。
- 麦克风与参考通道增益分档合理且参考通道零削顶。
- 打断触发后完整保留后续指令人声及句尾尾音。
- 同一会话内连续多次打断不新建第二条 WebSocket，也不触发意外复位。
- 收到 `session.end`、超时或报错后可靠恢复本地唤醒监听。
- 覆盖安静、人声重叠、风扇/底噪与房间混响场景的受控真人双讲验收。

经 USB 串口注入通过的协议轮次仅构成软件生命周期证据，不能替代真机声学门禁。
