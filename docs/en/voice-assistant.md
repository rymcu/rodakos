# Voice Assistant Integration

> Language: [简体中文](../voice-assistant.md) | **English**

RodakOS provides a multi-turn voice assistant backed by Rodak. The device monitors local wake audio for `"你好达克"` (`ni hao da ke`) and opens a cloud voice session only after a local match. One wake continues across multiple turns on the same WebSocket until `session.end`, 30 seconds of follow-up silence, or a terminal failure ends the session. A retryable failure in an established interaction recovers with bounded backoff. Idle standby never keeps a cloud voice session open. For normative wire rules, see [Rodak Realtime Voice Contract v1](rodak-realtime-voice-contract-v1.md).

## Product Boundaries

- ESP32-S3 owns wake detection, microphone capture, Opus encode/decode, playback, audio focus, and the device state machine.
- Rodak owns ASR, intent and Agent execution, LLM generation, TTS, conversation state, and audit logs.
- Idle wake monitoring stays local. It must not keep a WebSocket, ASR stream, or cloud session open.
- The Assistant app (`rodakos_modules/rodakos_apps/apps/assistant/`, gated by `RODAKOS_APP_ASSISTANT` for `voice` + `audio` in `rodakos_modules/rodakos_apps/apps/app_features.h`) is a configuration and status surface. It is not a push-to-talk or manual stop page. It displays the active wake word from `voice_identity`, the session phase, turn progress, and the shared cloud diagnostic title (`CloudDiagnosticTitleZh`). A repair button opens Settings on the matching page: Wi-Fi when the link is down, or Connection & Cloud Service for server, credential, trust, and voice-service faults. Low memory, active refresh, and cancelled preparation show no repair button. Opening Settings from this button returns to Assistant on back navigation.
- If the `voice_wake/enabled` preference is absent, the device enables it and commits it to NVS. A later explicit disable remains authoritative across app launches and device restarts.
- Device Cloud, provisioning, Wi-Fi, MQTT, and OTA remain system services consumed by the assistant. The assistant does not duplicate their configuration or lifecycle.
- Wake handling uses the canonical `realtimeVoice` descriptor and the AIoT device token from Device Cloud. After microphone capture starts, a new wake checks token freshness on the internal-stack wake worker. It refreshes expired or unverified credentials with the paired device secret. A valid token stays in use until shortly before its advertised `expiresIn`. Monotonic expiry lives only in RAM, so a reboot triggers a fresh check without creating a new pairing. Reconnect uses the prepared RAM snapshot without NVS reads. An expired snapshot ends that interaction, and the next wake refreshes credentials. The client does not retry HTTP authentication rejections. MQTT also refreshes once before its first boot connection so cached broker addresses follow the configured bootstrap server. A transient bootstrap failure retains the cached fallback. Credential preparation shares a three-second budget across lock waiting and HTTP calls. Cancellation is cooperative: an in-flight DNS or HTTP library call may return late, and the caller then discards its result. Immediate stop latency during blocking DNS or HTTP calls remains a hardware gate.
- One full refresh sends two HTTPS requests (bootstrap, then token). On a slow link, two requests exceed three seconds. On a laptop hotspot, one WebSocket connect took a median of 1.9 s (0.9 s on a router), so wakes after token expiry timed out during preparation. To avoid this timeout, the MQTT worker renews the token in the background before expiry. Renewal starts one quarter of the lifetime before expiry, clamped between 60 s and 300 s, and never earlier than half the lifetime. A 3600 s token renews 300 s early, well ahead of the 30 s wake refresh margin. Renewal runs only while MQTT is connected, no voice session is active, and no MQTT recovery is pending. It tries the refresh lock without blocking so an active wake, OTA check, or MQTT recovery runs first. Renewal has a 20 s budget. On a network failure, the current token remains active, the prior diagnosis and error text are restored, and renewal retries after 15 s with exponential backoff up to 8 minutes. Credential rejection or a configuration change stops background renewal and keeps the diagnosis for the next wake. Rodak keeps the same `tokenVersion` on renewed tokens so active sessions stay valid. Renewal timing constants live in `components/rodakos_cloud/phone_os/cloud_credential_renewal.h`.
- Credential preparation can wait on the refresh lock while another caller holds it. For example, Appearance prepares credentials every 5 s, and hotspot background renewal holds the lock for about 3.7 s. A preparation call that waited on the lock does not overwrite the shared diagnosis or error when its own budget expires. The lock holder writes its own result instead. If that refresh produced a fresh token, the waiting caller uses it even after budget expiry. Otherwise, the call fails for that caller alone. A preparation call that did not wait on the lock still reports its own timeout.

## Device Cloud Diagnosis and Recovery

The Assistant status view distinguishes an unconfigured binding, rejected credentials, credentials needing refresh, a failed refresh, an unreachable server, unavailable voice capability, invalid server trust, and low device memory. Low device memory means allocation of the voice WebSocket client or its task failed before any network I/O. It is not a server or credential fault. `DeviceCloudConfigService` stores the current typed diagnosis in RAM. UI polling does not read NVS or parse certificates. Refresh failures stay visible across ordinary configuration reads until a later refresh succeeds. Superseded configuration requests cannot publish a diagnosis into a newer configuration. A shared RAM revision orders cloud and voice diagnoses even within the same millisecond. Refresh, rejection, and expiry each advance that revision. Diagnostic titles and recovery hints use fixed strings. Logs and UI views never expose server error bodies, tokens, or device secrets.

An idle or failed Assistant displays **Ready** only when the active diagnosis is ready. Credential preparation displays **Preparing**, and any other diagnosis displays **Needs attention**. Connecting, listening, and speaking display the live interaction phase. These status labels never toggle the local wake switch or start a voice session. When local wake is disabled and the cloud diagnosis is ready, the view displays **Disabled**, **Wake disabled**, and **Enable wake to start.** Re-enabling wake restores the ready prompt. Credential, network, and trust diagnoses take priority over the wake-disabled prompt.

The bottom **Settings > Device Cloud** button opens the Settings app on the **Connection & Cloud Service** page to retry or repair provisioning. This route reuses the existing Settings page rather than adding a second provisioning screen. A bound device keeps its binding when its token or voice capability needs attention. The page provides a **Retry Connection** action separate from explicit unbinding. Rejected credentials on a bound legacy server also retry without creating a new pairing request. Initial enrollment still uses the explicit pairing flow. Missing voice capability does not invalidate working MQTT credentials or shared Appearance credential preparation. A later successful cloud refresh clears stale error text in Assistant.

Settings tracks task-start and result-delivery failures in its own page state. **Refresh could not start** means no refresh worker task launched. **Refresh result unavailable** means the worker result could not reach the page, even if the cloud request succeeded. Fixed guidance text and an enabled retry button persist across page navigation and theme rebuilds until a new explicit retry starts. These UI delivery failures stop automatic pairing polling without overwriting the shared cloud diagnosis or clearing the binding. Concurrent screen, voice, and TLS memory pressure remains a separate hardware gate under [RodakOS #28](https://github.com/rymcu/rodakos/issues/28).

Opening Assistant or Settings never opens a voice WebSocket. Local wake retains exclusive control over voice startup and cooperative cancellation. Disabling wake or stopping preparation prevents late results from entering a newer interaction. The three-second preparation budget is cooperative and cannot interrupt an active blocking DNS or HTTP call.

Host tests run the production cloud service with controlled HTTP/NVS fakes, the production voice service with its task and queue lifecycle, and [real LVGL Assistant and Device Cloud pages](../../tests/assistant_ui/README.md). They cover failure classes, recovery, stale generations, delayed callbacks after destruction, and separate retry and unbind hit regions. On-screen text readability, physical touch accuracy, live network cancellation latency, and low-memory concurrent audio remain hardware gates under [RodakOS #24](https://github.com/rymcu/rodakos/issues/24).

## State Flow

```mermaid
stateDiagram-v2
  [*] --> Disabled
  Disabled --> WakeOnly: Enable wake ("ni hao da ke")
  WakeOnly --> Connecting: Local MultiNet match
  Connecting --> Listening: session.open/ready + wake.detected + input.start
  Listening --> Speaking: output.start + Opus audio
  Speaking --> Draining: output.stop
  Draining --> Listening: Drain audio + input.start
  Listening --> WakeOnly: 30 s follow-up silence
  Listening --> WakeOnly: Terminal failure
  Speaking --> WakeOnly: session.end / terminal failure
  Connecting --> WakeOnly: Failure / timeout
  Listening --> Reconnecting: Retryable transport failure
  Speaking --> Reconnecting: Retryable transport failure
  Reconnecting --> Listening: session.open/ready + wake.detected + input.start
  Reconnecting --> WakeOnly: Retry budget exhausted / terminal failure
  WakeOnly --> Disabled: Disable wake monitoring
```

The wake callback runs outside the ADC capture task so DNS, TLS, and WebSocket setup never block audio sampling. The wake supervisor observes assistant state and re-arms local wake monitoring once the interaction returns to idle.

## Status Light

> Status: implemented. The "waiting for a reply" pattern requires a server that sends `turn.accepted` (contract §6.1).

The Home screen alone does not make post-wake assistant phases obvious across a room. The board RGB LED provides a clear hardware cue. BigSmart has one WS2812 (`board_rgb`, GPIO43), so every phase combines a distinct color and motion pattern. Users who do not distinguish colors can still read the motion pattern.

| State | Color | Motion | Source |
| --- | --- | --- | --- |
| Wake monitoring | off | user light setting | `kIdle` |
| Wake detected | white | one 150 ms flash | wake callback |
| Connecting | blue | 2 Hz slow blink | `kConnecting` |
| Reconnecting | amber | slow blink | reconnect pending |
| Listening | cyan | steady, brighter while device VAD hears speech | `kListening` + VAD |
| Waiting for a reply | purple | breathing, about 1.5 s per cycle | `turn.accepted` until `output.start` |
| Speaking | green | brightness tracks playback level | `kSpeaking` + playback level |
| Follow-up window, last 5 s | cyan | fades out | follow-up deadline |
| Barge-in | white | one short flash | `playback.abort` sent |
| Error | red | three blinks, then off | `kError` |
| Session end | — | 500 ms fade to user light setting | return to `kIdle` |

Rules:

- The light reads only a local state snapshot from `VoiceAssistantService`: phase, waiting-for-reply flag, reconnect flag, VAD state, and playback level. It never subscribes to server events directly. `VoiceConversationPolicy` deadlines read the same snapshot, so the LED never shows "waiting" after the device drops a turn.
- The "waiting for a reply" pattern requires `turn.accepted` (contract §6.1). The device requests this feature in every ordinary `session.open`. Against a server that omits `turn.accepted`, the LED transitions directly from listening to speaking. A single LED cannot separate "thinking" from "tool execution" clearly, so `turn.progress` sub-stages appear on the Shell voice bar instead (see [Reply Captions and Turn Progress](#reply-captions-and-turn-progress)).
- No separate slow-server warning pattern exists. A timer warning would fire on long but healthy turns, while device deadlines already close stalled turns.
- Background long-running tasks (contract §6.1) do not hold a voice light state. The turn ends normally and the LED restores the user setting.
- The voice indicator runs as an overlay on `LightService`. It never alters user light configuration, `configuration_revision`, or MQTT reported state. During a voice session, the overlay sits above MQTT light effects. When the overlay clears, `LightService` restores the latest user configuration, and any active MQTT effect resumes.
- A dedicated low-priority task computes LED frames at about 30 Hz and writes through `LightService`. Neither the LVGL task nor the assistant I/O task touches the LED driver, and `LightService` writes hardware only when the RGB value changes.
- Any light patch arriving during an active overlay (Smart Home app or MQTT) writes to the driver first so its receipt stays `driver-applied`. `LightService` then reapplies the overlay under the same lock. If restoring the user setting fails on exit, `LightService` reports `available: false` and `application: unverified`.
- **Settings > Device** exposes a voice status light toggle and maximum brightness slider (30% default, gated by `RODAKOS_SETTINGS_VOICE_LIGHT` in `rodakos_modules/rodakos_apps/apps/app_features.h`). Both values persist in NVS namespace `voice_light`.

Implementation files: `rodakos_modules/rodakos_voice/phone_os/voice_status_light_model.h` and `rodakos_modules/rodakos_voice/phone_os/voice_status_light_model.cc` (pure state-to-color model), `rodakos_modules/rodakos_voice/phone_os/voice_status_light_service.h` and `rodakos_modules/rodakos_voice/phone_os/voice_status_light_service.cc` (animation task and NVS settings), `LightService::SetOverlay` (`components/rodakos_core/phone_os/light_service.h`), and `VoiceAssistantService::GetStatusLightSnapshot`. Host tests live in `tests/app_model/voice_status_light_model_test.cc` and `tests/light_service`.

Hardware check item: GPIO43 also serves as UART0 TXD. Runtime console output uses USB-Serial-JTAG without conflict, but power-on ROM boot logs on UART0 can flash the LED briefly. Disable ROM boot UART output if power-on flashing appears on target hardware.

## Reply Captions and Turn Progress

> Status: implemented. Turn progress requires `turn.progress` (contract §6.1). Captions require `output.caption` (contract §6.2) or a short `output.start` `text`.

A unified Shell bar at the bottom of the screen shows the active voice turn across all apps. Before audio playback starts, it shows one-line progress text. During reply playback, it shows the active sentence caption. `VoiceCaptionTimeline` splits multi-frame cues wider than two lines at natural clause boundaries. The Shell bar expands across full lines (up to five lines before trailing ellipsis) so multi-line captions and whole-reply fallbacks never clip mid-glyph. Both modes render centered text on the same icon-free frosted bar, changing only the words when reply audio starts. This bar replaces the old Home status-bar progress label, leaving only a red unread dot beside the status-bar clock.

LVGL 9.3 has no real-time backdrop blur, and blurring a full bottom strip during audio playback would add heavy SPI render cost. Instead, the bar uses a translucent theme-tinted fill, a brighter top edge, a 1 px white border, and a soft drop shadow. Light themes render pale frosted glass, and dark themes render smoked glass.

| Device state | Displayed UI text |
| --- | --- |
| `turn.accepted` received, no `turn.progress` yet | Chinese localized label for "Received" |
| `stage: thinking` | Chinese localized label for "Thinking" |
| `stage: tool` | Chinese localized label for "Processing" |
| `stage: composing` | Chinese localized label for "Composing reply" |
| Custom `label` provided | The trimmed `label` string, replacing the default stage text |
| Reply audio playing | The sentence caption matching the RAV1 frame written to the speaker |

Rules:

- Turn progress appears 450 ms after `turn.accepted` while `VoiceConversationPolicy` waits for a reply. A fast reply (`output.start` within 450 ms) never flashes the progress bar. The device aborts waiting after 130 s. Any interruption, error, or session end hides the bar immediately.
- Each caption appears as soon as `assistant_play` writes the first RAV1 frame of its range to the codec, synchronizing text with speaker output rather than network arrival. The caption stays visible until the next frame range starts and clears on playback drain, barge-in, local stop, error, or reconnect. Every `ClearPlaybackLocked` call clears active captions.
- When `output.caption` is negotiated, the device ignores `output.start` `text`. Without `output.caption`, an `output.start` `text` up to 48 code points displays from the first written audio frame. Longer `output.start` strings are suppressed.
- The transport drops `turn.progress` events from another session or turn, events whose `seq` does not increase, and events arriving before `turn.accepted` or after `output.start`. It also drops captions from another session or playback epoch, captions with a non-increasing `captionSeq`, and overlapping frame ranges. Dropped stale events are not errors, whereas malformed payloads fail as protocol errors.
- The parser trims stage labels and captions, replaces control characters with spaces, and omits spoken text from serial logs. Each switch logs `Caption shown: epoch=… seq=… bytes=…` with the written RAV1 frame sequence and byte count only.
- The bar yields in priority order to Lock Screen, Control Center, the soft keyboard, and bottom-strip apps (Camera, Home Arrange, open Home folders). It also yields to visible toasts, active WebRTC screen shares, and any visible clickable `lv_layer_top()` dialog. Screen sharing captures `lv_layer_top()`, so both view-only and remote-control shares hide the bar. Once the blocking surface closes, only the currently playing sentence reappears.
- The bar consumes touch hits so taps never pass through to covered Home icons. Tapping the bar hides it until the displayed text changes. Text never scrolls, keeping SPI display traffic low during audio playback.
- `PhoneShell` polls `GetVoiceDisplayRevision()` on a 100 ms LVGL timer and copies strings only when the revision advances. `VoiceAssistantService` bumps the revision on progress, caption, and phase updates, and never acquires the LVGL lock while holding its own mutex.
- The Assistant app page continues displaying its own status title from `VoiceAssistantState`.

Hardware evidence (2026-11-27, BigSmart on COM4, development-signed package, Rodak with `output_caption` enabled): one USB-injected PCM turn produced a 180-frame, four-sentence reply. Serial logs recorded four caption switches at written frames 1, 28, 69, and 132 of epoch 1, zero codec write errors, and a passing session gate. Audible speech-to-caption offset, barge-in clearing, screen-share hiding during active captions, and long streaming replies remain open for physical measurement.

Implementation files: `ParseRealtimeVoiceCaption`, `RealtimeVoiceSessionGate::AcceptCaption`, `VoiceCaptionTimeline` (`rodakos_modules/rodakos_voice/phone_os/voice_caption_timeline.h` and `rodakos_modules/rodakos_voice/phone_os/voice_caption_timeline.cc`), `VoiceOverlayModel` (`rodakos_modules/rodakos_ui/phone_os/voice_overlay_model.h` and `rodakos_modules/rodakos_ui/phone_os/voice_overlay_model.cc`), and `PhoneShell::UpdateVoiceOverlay` (`rodakos_modules/rodakos_ui/phone_os/phone_shell.cc`). Host tests run in `tests/app_model` (contract, gate, timeline, and overlay suites), `tests/voice_volume_service` (captions driven by the real playback task), and `tests/home_ui`.

Earlier progress hardware check (BigSmart, USB-injected speech, 2026-11-24):

- An open question against a Rodak test build sending `turn.progress` delivered `turn.accepted`, `thinking` (`seq 1`) at 390 ms, `composing` (`seq 2`) at 790 ms, and `output.start` at 1650 ms. Zero events dropped and TTS played normally.
- A short command where the server played a confirmation sound 20 ms after `turn.accepted` sent no progress events and flashed no progress UI.
- No `tool` stage ran in that check, and the old Home status-bar text was later replaced by the unified Shell bar verified on 2026-11-27.

## Audio Ownership

`AudioCodecInput` arbitrates the shared ADC by owner string and numeric priority:

| Consumer | Owner | Priority | Behavior |
| --- | --- | ---: | --- |
| Local wake monitor | `voice-wake-frontend` | 10 | Runs while enabled and idle |
| Recorder app | `recording-service` | 20 | Temporarily preempts wake monitoring |
| Assistant session | `voice-conversation-frontend` | 30 | Preempts wake monitoring during active sessions |

Wake monitoring and conversation capture use distinct owner IDs so a stale wake loop iteration cannot lower active conversation priority. A failed initial input open rolls the frontend back to idle instead of retrying outside a valid session.

Assistant playback requests exclusive audio focus. Active music pauses at a clean decode boundary and releases the DAC. After TTS drains, music reopens its original sample format and resumes from its saved decode offset. Recorder and Camera retain their non-resuming focus policy.

Every reply logs `Playback audio stats` with `pcm_peak_dbfs`, `pcm_rms_dbfs` (measured on decoded PCM before DAC volume scaling), and the shared output `volume`. These fields separate a quiet TTS source (low RMS) from a low device volume setting.

## Wire Behavior

The device speaks `rodak-realtime-voice/v1` over the WebSocket endpoint from the AIoT descriptor. It sends `session.open`, verifies one matching `session.ready`, and sends `wake.detected` plus `input.start` before streaming RAV1-wrapped Opus packets. Uplink audio uses 16 kHz mono 60 ms frames. The device and server negotiate the downlink sample rate. Audio and control payloads follow the descriptor limits (8 KiB and 64 KiB defaults), capped on device at 64 KiB for binary frames and 64 KiB for inbound JSON text. For schemas, generation/session/epoch gates, error codes, and the RAV1 header layout, see [Rodak Realtime Voice Contract v1](rodak-realtime-voice-contract-v1.md).

Model-driven hardware control runs over MQTT shadow effects ([volume effects](mqtt-volume-effects.md) and [light effects](mqtt-light-effects.md)), not over the voice WebSocket. The archive preserves the retired session-scoped volume MCP tools as a [historical contract](../archive/2026-10-21-voice-volume-mcp.md).

The session negotiates VAD authority via `vadStrategies` and `preferredVadStrategy`. Under `server-authoritative`, the device streams continuous audio while suppressing device VAD control messages. Under `hybrid-fallback`, the device emits local speech boundaries whenever server boundaries have not arrived.

In `hybrid-fallback` mode, a speaking-time barge-in sends `vad:start` and `playback.abort` on the active playback epoch. It omits `input.start` to preserve server pre-roll audio. After 600 ms of silence, the device sends the matching `vad:end` and keeps listening without an active `input.start`. If the server drops that utterance as empty without sending `turn.accepted` or `output.start` (contract §6.1), the next spoken utterance emits a fresh `vad:start` and `vad:end` pair at epoch `0`. This fallback state clears when `turn.accepted` or `output.start` arrives, or when a normal follow-up turn sends `input.start`. While an accepted turn awaits its reply, the device suppresses new `vad:start` events so noise cannot flush a slow recognition result.

In this fallback state, a short noise burst across two frames can cancel recognition before `turn.accepted` arrives.
The device waits for 180 ms of consecutive, fresh VAD speech frames that meet the listening threshold before sending another `vad:start`.
At least one frame must reach the onset threshold. Frame end times must increase, with a gap no greater than the later frame duration plus 30 ms.
Only audio frame durations count. The onset time points to the first frame, up to 360 ms back. Audio transmission continues during the wait.
In `device-authoritative` mode, the first frame that reaches the onset threshold still starts the event.

High-volume playback steps ES7210 microphone gain down from 30 dB to 24 dB and tags captured frames with `adc_headroom`. The assistant scales its barge-in floor, listening speech floor, and `vad:start` floor down by 6 dB (one quarter in power) while keeping echo ratios unchanged. Host tests and hardware sweeps cover this scaling (see [Voice AEC and Barge-In Integration](voice-aec-integration.md)).

Each non-terminal reply starts the next turn with `input.start` on the same session without repeating `wake.detected`. `output.start` opens a new playback epoch, and the device queues decoded Opus frames for the DAC. When `output.stop` arrives, `VoiceOutputStopLabel()` classifies its wire `reason` into `completed` (empty or `"completed"`), `interrupted`, or `unknown`, logging `Realtime voice output.stop: epoch=<n> reason=<label>` before `Playback audio stats` and draining the queued tail. Microphone capture stays open throughout TTS playback for AEC/VAD barge-in, so `StopRecorderForPlayback()` is an intentional no-op.

When the device exits an established ordinary conversation locally (explicit `StopInteraction` / `StopInteractionIfCurrent`, silence timeout, accepted-turn timeout, reply-stall timeout, or wake disable), `FinishInteraction(..., local_stop=true)` runs. It sends `session.end` (`reason: "local-stop"`) before closing the transport instead of sending `input.stop`. This ends the conversation cleanly without submitting trailing silence for recognition. When an inbound `session.end` arrives from the server, `ProcessInbound` calls `FinishInteraction` with `local_stop=false` so the device closes locally without echoing `session.end`.

Reply playback runs on a dedicated task. `assistant_io` decodes incoming TTS packets into `VoicePlaybackQueue` (up to 50 frames, about 3 s). `assistant_play` (core 1, priority 5, 6 KiB PSRAM stack) dequeues frames, opens `AudioOutputService` at the first frame's decoded rate, and writes PCM to the codec. Before this split, one 60 ms `assistant_io` cycle ran both a blocking speaker write (~43 ms) and uplink Opus encode (~14 ms). That delay pushed uplink frame age past the 300 ms barge-in freshness window. On barge-in, the service clears the queue, waits for the active frame write, and closes audio output. On `output.stop`, `assistant_play` drains queued frames, closes output, and re-arms the 30 s follow-up window. Session end, reconnect, and cleanup clear the queue and join `assistant_play` before releasing output and audio focus. Any speaker write failure terminates the session via `assistant_io`.

When the 50 decoded frames fill the queue, `assistant_io` can keep the next audio packet in the existing compressed queue.
It defers decoding for up to 120 ms while the queue stays full. It continues to send microphone audio and process interruptions.
The task skips this delay if the compressed queue is full or contains a session end or error event.
If no space becomes available before the deadline, the firmware logs the dropped frame and the serial test reports a failure.

The MQTT command `voice.announce` opens a playback-only session. If a conversation is active, the assistant can defer the latest request, and an `ok` ACK confirms admission only. Announce sessions never open the microphone, start follow-up turns, or reconnect on drop, and a local wake word aborts the announcement immediately. See [Rodak Realtime Voice Contract v1](rodak-realtime-voice-contract-v1.md) (§8) for wire sequencing and [Rodak AIoT Contract v1](rodak-aiot-contract-v1.md) for `busy` rules. Host tests in `tests/voice_volume_service/` verify announce state transitions and [admission rules](architecture.md).

The 30 s follow-up window starts whenever post-reply capture resumes. A new `output.start` clears that deadline. `turn.accepted` (contract §6.1) also clears the follow-up window and starts a 130 s deadline for `output.start`. Restarting capture does not restore the 30 s window while the 130 s deadline is active. If 130 s elapse without `output.start`, the device logs `Accepted turn got no output.start` and closes the session like a follow-up timeout. The service ignores `turn.accepted` from another session, with a non-increasing `turnId`, during active playback, or inside an announce session. The wake supervisor's 120 s session watchdog pauses while awaiting an accepted reply, matching its playback pause so the 130 s timer governs.

Hardware check (BigSmart, USB-injected speech, 2026-11-23):

- Three consecutive turns in one session with `turn.accepted`: `turnId` 1, 2, and 3 arrived 30–40 ms before `output.start`, playing all replies with zero errors.
- A test server sending `turn.accepted` and withholding `output.start`: the device logged `Accepted turn got no output.start` at 130.0 s and re-armed wake 0.6 s later. Before the watchdog pause fix, the supervisor cut that session at 117.6 s.
- A test server sending non-retryable `voice-turn-timeout` 5 s after `turn.accepted`: the device skipped reconnect, closed the session, and re-armed wake 2.1 s later. Silence timeouts, terminal errors, connect/listen watchdogs, and server `session.end` all restore local wake monitoring without cutting active TTS playback.

A reply stream can also stall mid-playback without sending `output.stop`. During a six-hour soak, a server sent `output.start` with zero audio packets and no `output.stop`, stranding the session for 17 min 45 s and rejecting five wakes. The reply-stall watchdog closes this gap: `output.start` and each inbound audio packet push a 20 s deadline forward, and `output.stop` clears it. If 20 s pass without a frame, the device logs `Reply stalled` and closes the session. Because the timer measures inter-frame gaps rather than total duration, continuous replies never trip it. Stalled replies close 20 s after the last packet (Rodak's server turn timeout is 120 s). Constants live in `rodakos_modules/rodakos_voice/phone_os/voice_conversation_policy.h`.

Hardware check: running Rodak with `RODAK_VOICE_FAULT_STALL_AFTER_OUTPUT_START=1` withheld audio and `output.stop` after the first `output.start`. The device logged `Reply stalled` at 20.0 s, closed the WebSocket, and re-armed wake within 0.7 s so the next wake reached `session.ready`. With the fault flag disabled, 16 spoken sessions (53–274 packets, 4.6–19.1 s playback) completed naturally with zero watchdog trips (`stall-check.log` SHA-256 `23afdc0b88bb6f9d5dd37478e449e63cd9a26ce211e05587bab8e86c6b8e4613`, `reply-check.log` SHA-256 `2dba1d4485f6557c5a273ee67844090dc3d0e6f1e19b1c1eef9ab23abe7a0973`).

## Reconnect Policy

An interaction becomes established only after `session.ready` (following `session.open`), `wake.detected`, and the first `input.start` all succeed. Any failure before that point terminates the wake attempt. Once established, retryable transport drops recover even if the first `output.start` has not arrived yet. Idle devices never open cloud connections.

For established interactions, `assistant_io` retries network drops, server `retryable: true`, WebSocket close codes `1011`, `1012`, and `1013`, connect or `session.ready` timeouts, and outbound send failures. It never retries `session.end`, normal close `1000`, user stop or deinitialization, close `1002` or `4001`, authentication or configuration errors, protocol violations, or server `retryable: false`. Reconnect allows at most three attempts with exponential backoff from 250 ms up to 8 s.

Within a single transport generation, the first accepted failure or terminal event wins. Once an inbound `session.end`, WebSocket close, server error, or protocol error latches, later outbound send errors cannot overwrite it, and outbound callers return cleanly after observing the latched state. Conversely, if a retryable local send error latches first, the service enters bounded reconnect.

Each retry closes and joins the old transport, opens a fresh WebSocket, awaits `session.ready`, resends `wake.detected`, and sends `input.start` before marking the new transport active. Temporary generation bindings during handshake queue new-generation callbacks without delivering audio or TTS early. The recovery boundary flushes recorder frames, queued inbound events, playback state, and the Opus decoder so pre-drop audio never leaks into the recovered session. Stop and deinitialization close the transport before joining `assistant_io`, unblocking any pending connection attempt.

Speaking-time barge-in sends `playback.abort` (`reason: "vad_detected"`) on the active session, closes local TTS output, and drops late downlink packets until the next `output.start`. The wake service routes active-session interruptions into the running interaction rather than opening a second session. Local MultiNet command recognition runs only during idle wake monitoring.

The pre-roll recorder starts before cloud handshake and keeps the latest 80 frames (about 4.8 s). Speech right after the wake phrase thus survives DNS, TLS, and WebSocket latency. If handshake exceeds 4.8 s, the ring buffer drops the oldest frames first.

## Local Model Packaging

RodakOS integrates:

- `espressif/esp-sr` 2.2.2
- Chinese MultiNet5 quantized model (`mn5q8_cn`)
- Custom pinyin command `ni hao da ke`, displayed and sent as `"你好达克"`
- Silence and pure-echo detection-window realignment, playback AEC, AGC, and a wake chime (see [Wake Word Evaluation](voice-wake-evaluation.md))
- `78/esp-opus-encoder` 2.4.1 (with `78/esp-opus`)

Because the immutable Recovery layout has no dedicated model partition, ESP-SR's `movemodel.py` generates `<build_dir>/srmodels/srmodels.bin` (`build/srmodels/srmodels.bin` or `build/<target>/srmodels/srmodels.bin`) at build time, and CMake embeds it into `rodakos.bin` under `_binary_rodakos_voice_models_start/end`. Model scripts and assets are explicit CMake dependencies so component updates rebuild the bundle automatically.

Stage B Kconfig leaf trimming in `rodakos_modules/rodakos_voice/Kconfig.projbuild` and `rodakos_modules/rodakos_voice/CMakeLists.txt` controls optional voice units: `CONFIG_RODAKOS_VOICE_LOCAL_WAKE` gates `srmodels.bin` embedding, `VoiceWakeService`, `VoiceWakeSettings`, and `VoiceWakeFrontend` (omitting ~2.1 MiB on push-to-talk or announce-only products). `CONFIG_RODAKOS_VOICE_LOCAL_WAKE && CONFIG_RODAKOS_WAKE_AEC` gates `wake_echo_filter.cc` and `espressif__esp-dsp` linking. `CONFIG_RODAKOS_VOICE_DIAGNOSTICS` gates USB serial voice, AEC capture, and wake-evaluation diagnostic sources (`wake_echo_onset.cc` requires all three flags).

`rodakos_modules/rodakos_voice/CMakeLists.txt` also defines three ESP-IDF 6.0.2 / GCC 15 compatibility shims without editing `managed_components/`. Local `components/json/` maps ESP-SR's legacy `json` dependency name to `espressif__cjson`. `--defsym=_ctype_=_ctype_b+127` aliases newlib's legacy `_ctype_` symbol to picolibc's `_ctype_b + 127` for ESP-SR's FST archive. Target-private `-include cmath` supplies `<cmath>` declarations for ESP-DSP 1.6.0 under GCC 15.

## Verification Gates

### Check startup latency and offline playback

Enable `CONFIG_RODAKOS_VOICE_DIAGNOSTICS=y` and send one command per line over USB serial. Lower the volume before playing the test tone.

| Serial command | Action |
| --- | --- |
| `RODAK_VOICE_TEST_V1 voice_diag startup` | Read the latest session or replay snapshot from `RODAK_VOICE_STARTUP`. |
| `RODAK_VOICE_TEST_V1 voice_diag jitter` | Hold four frames each second. After 80 ms, enqueue them with the next frame. |
| `RODAK_VOICE_TEST_V1 voice_diag burst` | Hold 24 frames each second. After 480 ms, enqueue all 25 frames together. |

The seven `*_ms` fields measure time from request acceptance through capture, credentials, WSS connection, `session.ready`, first audio enqueue, and first successful PCM write. A missing or inapplicable stage reads `4294967295`. Subtract adjacent timestamps to locate the delay.

The `credential_path` field reports a cache hit (`cached`), a wait for an existing refresh (`waited`), or a refresh by this request (`refreshed`). It reads `unknown` until credentials are ready. Reconnection keeps the session `generation` and the original acceptance time. The new `transport_generation` replaces the WSS connection timestamp and all subsequent timestamps. The snapshot survives termination or failure until the service accepts another session or replay.

Neither replay requires Wi-Fi or a cloud session. The device pre-encodes 300 Opus frames of 20 ms each in temporary PSRAM. It feeds the receive queue on the selected schedule and uses the normal decoder and `assistant_play` worker. An active session or replay returns `busy`. Send `RODAK_VOICE_TEST_V1 stop` to cancel playback.

Read `status` in `RODAK_VOICE_DIAG_RESULT` for the outcome. The device reports a refusal immediately. For an accepted replay, it reports the result once after the last speaker write returns and cleanup finishes. The separate `RODAK_VOICE_TEST_RESULT` only acknowledges the command. Compare `submitted`, `written`, `rx_drops`, and `playback_drops` to account for frames. Refilling an empty queue after its estimated playback deadline increments `underruns`. The next successful write increments `reprimes`. Both counters estimate starvation in software without observing I2S interrupts. Check `rx_queue_age_max_us`, `decode_max_us`, and `speaker_write_max_us` for peak receive queue residence, decode time, and speaker write time.

To check memory recovery, query `voice_diag startup` while the device is idle. After playback, wait for both workers to exit and repeat the query. Compare `internal_free_bytes` and `psram_free_bytes` at query time. Keep other apps and network activity unchanged to limit background variation.

In the ESP-IDF Python environment, run `python tools/run_serial_voice_replay.py --port COM8 --rounds 2`. Replace `COM8` with your device port. Each round plays `jitter` and then `burst`. The script reads an initial idle snapshot. After each replay, it waits for two consecutive matching memory samples and compares them with the previous idle snapshot. It exits with a nonzero code if frames drop, the generation stays unchanged, or either memory reading fails to recover.

#### BigSmart offline playback results, 2026-12-26

The board ran firmware 0.1.7. A temporary test build skipped Wi-Fi auto-connect and deferred wake monitoring. It kept the saved credentials. After each of two independent restarts, the board idled for 32 seconds before measurement began at `generation=0`. Each test ran two rounds without `--warmup`. Free internal SRAM measured 77,087 bytes and free PSRAM measured 4,614,268 bytes before and after all eight replays, including the first replay on each boot.

| Mode | Frames written / submitted in four rounds | Drops | Underruns / reprimes per round | Peak queue age (µs) | Peak decode time (µs) | Peak speaker write time (µs) |
| --- | --- | --- | --- | --- | --- | --- |
| `jitter` | 1,200 / 1,200 | 0 | 1–2 / 1–2 | 5,061 | 1,692 | 29,931 |
| `burst` | 1,200 / 1,200 | 0 | 1–2 / 1–2 | 25,719 | 1,677 | 29,941 |

Each peak is the maximum across four rounds. A separate test started sampling about 10 seconds after boot. Free PSRAM increased by 8 bytes after the first replay, so the script reported a failure. Wait for background activity to settle before taking the initial snapshot. The optional `--warmup` flag plays an extra `jitter` tone and reports first-use costs separately in the JSON `warmup` field. Omit it when testing cold starts.

On revision `919894c`, the first replay reduced free internal SRAM by 5,792 bytes and free PSRAM by 452 bytes. BigSmart now reserves I2S DMA buffers for two 32-bit TX slots at boot and keeps the task retirement table in PSRAM. This uses memory earlier. The codec still opens on demand. The driver checks channel state to avoid redundant disables and leaves the global I2S log level unchanged.

A separate test on the earlier revision kept local wake monitoring active with Wi-Fi auto-connect disabled. Two simulated wakes with USB silence reached capture readiness in 47 ms and 50 ms. The board rejected `burst` during the first startup and `jitter` during the second. Both requests returned `busy` and preserved the session snapshot. Neither session connected to the cloud.

### BigSmart Full-Length RAV1 TTS Playback, 2026-11-25

One BigSmart on COM4 ran four realtime voice conversations using the same 2.69 s USB-injected request asking to recite *Preface to the Prince of Teng's Pavilion* (pinyin `lang song teng wang ge xu`). The device streamed Opus uplink to Rodak for ASR, Agent response generation, and TTS, then played the full RAV1 reply. For this benchmark, the server returned a fixed public-domain text matching all seven prose paragraphs and eight closing verse lines in order ([Wang Bo's classical text, Wikisource revision 12697774](https://zh.wikisource.org/w/index.php?title=%E6%BB%95%E7%8E%8B%E9%96%A3%E5%BA%8F&oldid=12697774)).

Both arms ran identical diagnostic firmware, a 64-byte-aligned 4,096 B buffer, the same PCM packing loop, and the same codec write path, verifying buffer addresses before each session. Only the active output staging buffer switched between PSRAM and internal SRAM while keeping baseline allocations fixed. Timing spans from the first driver write entry to the final driver write return. Pack P99 measures per-60-ms packet packing excluding blocking codec writes.

| Run | Staging | ASR transcript (pinyin) | Opus packets | Audio (s) | Driver playback window (s) | Pack P99 (µs) | ASR complete to first send (s) | Lowest sampled largest internal block (KiB) |
| --- | --- | --- | ---: | ---: | ---: | ---: | ---: | ---: |
| 1 | PSRAM | `lang song teng wang ge xu` (exact) | 4,438 | 266.28 | 266.260464 | 258 | 2.337 | 22 |
| 2 | SRAM | `lang song teng wang ge xu` (exact) | 4,438 | 266.28 | 266.260817 | 97 | 2.171 | 16 |
| 3 | SRAM | `lang song teng wang ge xu` (exact) | 4,438 | 266.28 | 266.500986 | 102 | 2.440 | 16 |
| 4 | PSRAM | `teng wang ge qu` (near-homophone) | 4,564 | 273.84 | 273.925807 | 222 | 3.131 | 22 |

Runs 1–3 produced the exact same 79 TTS segments and length-delimited Opus payload digest (`299fd9f51af4d5ca`), with codec-write P99s of 60.379, 60.599, and 60.745 ms. Server generation completed in 35.490, 35.321, and 37.897 s from first-sentence synthesis start, spanning ~265.86 s between first and last packets. Run 4 prepended a short spoken introduction (82 segments), so its duration is listed separately.

All 17,878 packets decoded, queued, and wrote with zero drops and zero codec errors. Inter-write gaps above 60 ms occurred 0, 0, 3, and 1 times across runs 1–4 (194.749 ms max). Measurements end at the codec driver and do not capture acoustic speaker onset. PSRAM staging retained 6 KiB more contiguous internal RAM while sustaining real-time playback.

The test ran development-signed build `20261125-170539` (`e7f924c` plus timing instrumentation, app SHA-256 `152eb9331df5fda7f6deb46c85947ced575c5569b76e3ed99cc735bd9f7a5537`), then restored 0.1.5 package `20261125-094038` with verified flashing, Home boot, local OTA confirmation, and server config restoration.

### Prepare-Stage Priority Snapshot in TEST Firmware

When `RODAKOS_RELEASE_TESTS=ON`, `PrepareInteraction` samples four effective task-priority endpoints on the calling task: preparation entry, outer open-mutex acquisition, `PrepareVoiceConfig` return, and outer mutex release. Failed startup or lock acquisition records `exit_no_open`, and early post-lock cancellation records three points. Standard OFF builds omit both the observer module and the serial readout command. The probe adds zero tasks, polling loops, or live logs, and leaves task priorities, core affinity, audio buffers, 100 ms scheduling contracts, credential TTLs, and AEC settings untouched.

The single-slot observer holds up to four points and never overwrites an active or unread ready record. Read and consume a completed record over serial with:

```text
RODAK_RELEASE_TEST_V1 voice_prepare_take
```

A successful read consumes the ready snapshot, whereas active or empty states return `unavailable`. Busy `voice_cycle` runs share the serial mutex guard. Reading never mutates runtime config, though UART line loss prevents re-reading a consumed record. An `ok` status on `RODAK_VOICE_PREPARE_TRACE` confirms readout only, not acceptance. The host parser must match `scope/count/self` across `snapshot`, all contiguous `sample` lines, and `complete` within one boot and capture window, checking flags, stage order, and monotonic timestamps. Task names use hex byte encoding, and recorded handles act strictly as opaque scalars that must never dereference another TCB.

Each sampled priority reflects one self-query inside its `before_us` to `after_us` envelope. Four identical endpoint priorities do not rule out transient priority inheritance between endpoints, nor do they identify continuous CPU load, specific waiters, lock owners, or stall root causes. Host coverage lives in [observer tests](../../tests/voice_prepare_priority_observer/README.md), [transport wiring tests](../../tests/voice_prepare_priority_transport/README.md), and [serial diagnostic tests](../../tests/voice_prepare_priority_diagnostic/README.md), complementing target stack-headroom and acoustic hardware gates.

### Build and Device Gates

Before hardware testing:

1. Build cleanly under ESP-IDF 6.0.2 with `idf.py build` (or `.\build_rodakos.ps1 -Board rymcu_bigsmart`).
2. Confirm `srmodels/srmodels.bin` exists in the build directory and the ELF exports `_binary_rodakos_voice_models_start/end` when `CONFIG_RODAKOS_VOICE_LOCAL_WAKE` is enabled.
3. Confirm `rodakos.bin` fits `ota_0` (do not confuse Recovery partition size warnings with the main app limit).
4. Run `flash_and_test.ps1 -Port COM3 -VerifyOnly` to verify the installed partition table and immutable Recovery hash before writing flash.
5. Run `tests/app_model` suites for the realtime contract, reconnect coordinator, and audio stack. Also run `tests/voice_volume_service` against production `VoiceAssistantService` to check I/O tasks, playback queues, local-stop `session.end`, `output.stop` labels, and reconnects. Target FreeRTOS/WebSocket timing, DNS/HTTP cancellation, and acoustic behavior still require on-device verification.

On hardware, verify that:

- Idle boot opens zero realtime voice WebSocket connections.
- Enabling wake loads MultiNet and opens local ADC capture.
- Speaking `"你好达克"` (`ni hao da ke`) once opens exactly one wake-triggered session.
- `session.open`, `session.ready`, `wake.detected`, and `input.start` appear only after the local wake match.
- At least six consecutive follow-up questions succeed on one WebSocket and `sessionId` without repeating the wake phrase, sending a fresh `input.start` after each non-terminal `output.stop`.
- Rodak receives valid Opus audio and returns clear TTS without clipping the final syllable.
- Intermediate turns keep audio focus, keep the WebSocket open, and do not re-arm MultiNet.
- Saying `"goodbye"` (pinyin `zai jian`) produces `output.stop`, `session.end`, normal close `1000`, a single cleanup pass, zero `audio_channel_closed` reconnects, and local wake re-arm.
- Thirty seconds of follow-up silence after any completed reply sends `session.end` (`reason: "local-stop"`) and closes the session cleanly.
- Forced network loss during an established interaction (including before the first `output.start`) retries with bounded backoff, restores `session.ready`, `wake.detected`, and `input.start` in order, and never replays stale pre-drop audio.
- Server `retryable: false`, close codes `1000`/`1002`/`4001`, explicit stop, and deinitialization never retry, whereas `1011`/`1012`/`1013` retry only after session establishment.
- Assistant TTS pauses and resumes music playback, and Recorder temporarily preempts wake monitoring. Because the shared I2S bus cannot run 16 kHz capture and 44.1 kHz playback simultaneously, music playback releases wake capture until music pauses or stops (see [Music Playback](music-playback.md)).
- Disabling wake monitoring releases ADC ownership without reconnecting to Device Cloud.

Routine flashing after `-VerifyOnly` must write only `otadata` and `ota_0`. Never erase or overwrite NVS, Recovery, the partition table, or the OTA journal during assistant testing.

The synthetic USB harness `tools/run_serial_voice_test.py` requires exclusive serial-port access. `--cycles` validates each upload and wake window independently: session ID, matching focus token, non-empty playback stats, transport cleanup, interaction stop, and wake re-arm must all complete inside that cycle. Device barge-in interruptions, AFE confirmations, and VAD-end counts must match `--interruptions` per cycle, and `output_stop_counts` parses `Realtime voice output.stop: epoch=<n> reason=<label>` separately so any unexpected `server_interruptions` fails both `--cycles` and `--turns` runs. Run host tool unit tests via `python -m unittest discover -s tests/voice_serial_tool -v`. Passing host or USB-injected checks validates software lifecycle handling, not physical acoustic acceptance.
