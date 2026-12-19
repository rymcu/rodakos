# Voice Assistant Integration

RodakOS provides a multi-turn voice assistant backed by Rodak. The device performs local wake
monitoring for **"你好达克"** and opens the cloud voice session only after a successful local
detection. One wake continues across replies on the same WebSocket until `session.end`, 30 seconds of
follow-up silence, or a terminal failure ends the session. A retryable failure in an established
interaction recovers with bounded backoff. Idle standby never keeps a cloud voice session open.
The normative wire details live in [Rodak realtime voice v1](rodak-realtime-voice-contract-v1.md).

## Product Boundaries

- ESP32-S3 owns wake detection, microphone capture, Opus encode/decode, playback, audio focus, and
  the device-side state machine.
- Rodak owns ASR, intent/agent execution, LLM generation, TTS, conversation state, and audit data.
- Idle wake monitoring is local. It must not keep a WebSocket, ASR stream, or cloud session alive.
- The Assistant app (`rodakos_modules/rodakos_apps/apps/assistant/`, gated by
  `RODAKOS_APP_ASSISTANT` for `voice` + `audio` in
  `rodakos_modules/rodakos_apps/apps/app_features.h`) is a configuration and status surface. It is
  not a Talk/Stop interaction page. It shows the active wake word from `voice_identity`, the
  session phase and turn progress, and the cloud diagnosis in the shared Chinese text
  (`CloudDiagnosticTitleZh`). A fix button opens Settings on the right page: Wi-Fi when the link
  is down, 连接服务 for server, credential, trust, and voice-service problems, and none for low
  memory, refreshing, or a cancelled preparation. Settings opened this way returns to Assistant on
  back.
- If the `voice_wake/enabled` preference is missing, the device sets it to enabled and commits it
  to NVS. A subsequent explicit disable remains authoritative across app opens and device restarts.
- Device Cloud, provisioning, WiFi, MQTT, and OTA remain system services consumed by the assistant.
  The assistant does not duplicate their configuration or lifecycle.
- Wake handling uses the canonical `realtimeVoice` descriptor and the AIoT device token from
  Device Cloud. After microphone capture starts, a new wake checks token freshness on the existing
  internal-stack wake worker and refreshes expired or unverified credentials with the paired device
  secret. A valid token stays in use until shortly before its advertised `expiresIn`. Monotonic
  expiry stays only in RAM, so a reboot requires a fresh check. This does not create a new pairing.
  Reconnect uses the prepared RAM snapshot without NVS access. An expired snapshot ends that
  interaction, and the next wake refreshes credentials. HTTP authentication rejection is not retried.
  MQTT also refreshes once before its first connection after boot so cached broker addresses can
  follow the configured bootstrap server. A transient bootstrap failure retains the cached fallback.
  Credential preparation uses a shared three-second budget for lock waiting and HTTP stages.
  This is cooperative: an in-flight DNS or HTTP library call can return later, after which its
  result is rejected. Immediate Stop cancellation during those calls remains a hardware gate.
- A refresh needs two new HTTPS requests (bootstrap, then token). On a slow link these do not fit
  in three seconds. On a laptop hotspot one WebSocket connect took a median of 1.9 s (0.9 s on the
  router), and every wake after the token expired failed in preparation. To prevent this, the MQTT
  worker renews the token in the background before it expires. Renewal starts a quarter of the token
  lifetime before expiry, between 60 s and 300 s, and never earlier than half the lifetime. A
  3600 s token renews 300 s early, before the 30 s margin at which a wake would refresh it. Renewal
  runs only while MQTT is connected, no voice session is active, and no MQTT recovery is pending. It
  takes the refresh lock without waiting, so a wake, OTA, or MQTT recovery that is already
  refreshing goes first. Renewal has a 20 s budget. If it fails on the network, the current token
  stays in use, the diagnosis and error shown before the renewal are restored, and renewal retries
  after 15 s, doubling to at most 8 minutes. A credential rejection or a configuration change stops
  renewal and keeps its diagnosis for the next wake. Rodak issues the renewed token with the same
  token version, so a session that uses the previous token is not revoked. The renewal timing is in
  `components/rodakos_cloud/phone_os/cloud_credential_renewal.h`.
- A preparation can wait for the refresh lock while another refresh holds it. Appearance, for
  example, prepares credentials every 5 s, and a background renewal holds the lock for about 3.7 s
  on a hotspot. A preparation that waited for the lock does not write the shared diagnosis or error
  when its budget runs out. The refresh that held the lock writes its own. If that refresh left a
  fresh token, the preparation uses it even though its budget is spent. Otherwise it fails for its
  caller only. A preparation that did not wait for the lock still reports its own timeout.

## Device Cloud Diagnosis and Recovery

The Assistant status distinguishes an unconfigured binding, rejected credentials, credentials that
need refresh, a failed refresh, an unreachable server, unavailable voice capability, invalid
server trust, and low device memory. Low device memory means the voice WebSocket client or its task
could not be allocated, before any network I/O. It is not a server or credential fault. `DeviceCloudConfigService` holds the current typed diagnosis in RAM. UI polling does
not read NVS or parse certificates. Refresh failures remain visible across ordinary configuration
reads, while a later successful refresh replaces them. Superseded configuration requests cannot
publish a diagnosis for the new configuration. A shared RAM revision orders cloud and voice
diagnoses even within one millisecond. Refresh, rejection and expiry each advance it. Diagnostic
messages and recovery hints are fixed text. Server error bodies, tokens, and device secrets are
not shown or included in failure logs.

An idle or failed Assistant shows **Ready** only when the selected diagnosis is ready.
credential preparation shows **Preparing**, and a remaining diagnosis shows **Needs attention**.
Connecting, listening and speaking keep their actual interaction phase. These labels do not change
the local wake switch or start a voice session. When wake is disabled and the inactive Assistant's
diagnosis is otherwise ready, it shows **Disabled**, **Wake disabled** and **Enable wake to start.**
Re-enabling wake restores the ready guidance. Credential, network and trust diagnoses still take
priority over this disabled guidance.

The bottom **Settings > Device Cloud** control opens the existing Settings app. Select its
**连接与云服务** page to retry or fix provisioning. This is a two-step route, not a new provisioning
surface. A bound device keeps its binding when its token or voice capability needs attention. The
page exposes **重试连接** separately from the existing explicit-unbind action. Rejected
credentials on an already bound legacy server are also retried without creating a new pairing
request. Initial enrollment still uses the existing explicit pairing flow. Missing voice
capability does not invalidate working MQTT credentials or the shared credential preparation used
by Appearance. A later successful cloud refresh clears the Assistant's stale error presentation.

Settings keeps task-start and completion-delivery failures in its own UI state. **Refresh could
not start** means that no refresh worker started. **Refresh result unavailable** means the worker's
result could not be delivered to the page, even if the cloud operation itself succeeded. Fixed
guidance and an enabled retry control remain visible across page navigation and theme rebuilding,
until another explicit retry is admitted. These failures stop automatic pairing polling and do not
overwrite the shared cloud diagnosis or clear the binding. They do not establish that concurrent
screen, voice, and TLS resource pressure has been resolved. That remains a separate hardware gate
under [RodakOS #28](https://github.com/rymcu/rodakos/issues/28).

Opening these pages does not open a voice WebSocket. Local wake still owns voice startup and
cooperative cancellation. Disabling wake or stopping a preparation cannot publish its late result
into a later interaction. The three-second preparation budget is cooperative, not a hard interrupt
of an active DNS/HTTP library call.

Host coverage uses the production cloud service with controlled HTTP/NVS fakes, the real voice
service and its task/queue lifecycle, and [real LVGL Assistant/Device Cloud pages](../tests/assistant_ui/README.md).
It covers failure classes, recovery, stale generations, delayed callbacks after destruction and
the separate retry/unbind hit regions. Device text readability, physical touches, real network
cancellation latency and low-memory concurrent audio remain hardware gates under
[RodakOS #24](https://github.com/rymcu/rodakos/issues/24).

## State Flow

```mermaid
stateDiagram-v2
  [*] --> Disabled
  Disabled --> WakeOnly: Enable "你好达克"
  WakeOnly --> Connecting: Local MultiNet match
  Connecting --> Listening: session.open/ready + wake.detected + input.start
  Listening --> Speaking: output.start + Opus audio
  Speaking --> Draining: output.stop
  Draining --> Listening: Drain audio + input.start
  Listening --> WakeOnly: 30 s follow-up silence
  Listening --> WakeOnly: terminal failure
  Speaking --> WakeOnly: session.end/terminal failure
  Connecting --> WakeOnly: Failure/timeout
  Listening --> Reconnecting: Retryable transport failure
  Speaking --> Reconnecting: Retryable transport failure
  Reconnecting --> Listening: session.open/ready + wake.detected + input.start
  Reconnecting --> WakeOnly: Retry budget exhausted/terminal failure
  WakeOnly --> Disabled: Disable wake monitoring
```

The wake callback runs outside the ADC capture task so DNS, TLS, and WebSocket setup cannot block
audio sampling. A supervisor observes the assistant state and re-arms local monitoring after the
interaction reaches idle.

## Status Light

> Status: implemented. "Waiting for a reply" needs a server that sends `turn.accepted`
> (contract §6.1).

The Home screen gives no clear sign of what the assistant is doing after a wake. The board RGB
light shows it. BigSmart has one WS2812 (`board_rgb`, GPIO43), so each state uses a color and a
motion. A user who cannot tell the colors apart can still tell the motions apart.

| State | Color | Motion | Source |
| --- | --- | --- | --- |
| Wake monitoring | off | the user's own light setting | `kIdle` |
| Wake detected | white | one 150 ms flash | wake callback |
| Connecting | blue | slow blink, 2 Hz | `kConnecting` |
| Reconnecting | amber | slow blink | reconnect pending |
| Listening | cyan | steady, brighter while device VAD hears speech | `kListening` + VAD |
| Waiting for a reply | purple | breathing, about 1.5 s per cycle | `turn.accepted` until `output.start` |
| Speaking | green | brightness follows the playback level | `kSpeaking` + playback level |
| Follow-up window, last 5 s | cyan | fades out | follow-up deadline |
| Barge-in | white | one short flash | `playback.abort` sent |
| Error | red | three blinks, then off | `kError` |
| Session end | — | 500 ms fade, then the user's light setting | back to `kIdle` |

Rules:

- The light reads only a local state snapshot of `VoiceAssistantService`: phase, "waiting for a
  reply", reconnect, VAD and playback level. It does not subscribe to server events. The deadlines
  in `VoiceConversationPolicy` read the same snapshot, so the light never shows "waiting" for a turn
  that the device has already given up.
- "Waiting for a reply" needs `turn.accepted` (contract §6.1). The device asks for it in every
  ordinary `session.open`. With a server that does not send it, the light goes from listening to
  speaking directly. `turn.progress` stages are not shown on the
  light: a single LED cannot make "thinking" and "calling a tool" useful to tell apart. The Shell
  voice bar shows them instead (see [captions](#reply-captions-and-turn-progress)).
- There is no light state for a slow server. A timer-based warning would fire on a late but healthy
  turn, and the device deadlines already end a dead one.
- A background task (contract §6.1, long-running tasks) has no light state. The turn ends normally
  and the light returns to the user's setting.
- The light is an overlay on `LightService`. It does not change the user configuration, its
  `configuration_revision` or the MQTT report. The overlay is above MQTT light effects during a
  voice interaction. When the overlay ends, the light shows the latest user configuration, and an
  MQTT effect that is still running continues.
- A separate low-priority task computes the animation at about 30 Hz and writes the LED through
  `LightService`. The LVGL task and the assistant I/O task never write the LED. It writes only
  when the color changes.
- A patch that arrives during the overlay (Smart app or MQTT) is written to the driver, so its
  receipt stays `driver-applied`, and is covered again under the same lock. If writing the user
  setting back fails, the light reports `available: false` and `application: unverified`.
- Settings > 设备 has a switch for the voice status light and its maximum brightness (30 % by
  default, gated by `RODAKOS_SETTINGS_VOICE_LIGHT` in
  `rodakos_modules/rodakos_apps/apps/app_features.h`). Both are stored in NVS namespace
  `voice_light`.

Code: `rodakos_modules/rodakos_voice/phone_os/voice_status_light_model.*` (pure state-to-color
model), `rodakos_modules/rodakos_voice/phone_os/voice_status_light_service.*` (task and settings),
`LightService::SetOverlay` (`components/rodakos_core/phone_os/light_service.h`), and
`VoiceAssistantService::GetStatusLightSnapshot`. Host tests:
`tests/app_model/voice_status_light_model_test.cc` and the overlay cases in `tests/light_service`.

Risk to check on hardware: GPIO43 is also UART0 TXD. The console uses USB-Serial-JTAG, so there is
no conflict at run time, but ROM boot output on UART0 can flash the LED at power-on. If it does,
disable the ROM boot log.

## Reply Captions and Turn Progress

> Status: implemented. Progress needs a server that sends `turn.progress` (contract §6.1).
> Captions need `output.caption` (contract §6.2) or a short `output.start` `text`.

One Shell bar at the bottom of the screen shows the voice turn in every app. Before the reply it is
a one-line progress text. While the reply plays it shows the active caption: multi-frame cues wider
than two lines split across natural clause boundaries in `VoiceCaptionTimeline`, and the Shell bar
expands across full lines (up to five lines before ellipsis fallback) so longer cues or whole-reply
fallbacks never clip mid-glyph. Both modes use centred text on the same glass with no icon, so the
bar only changes its words when the reply starts. It replaces the earlier progress label in the Home status bar,
which now shows only a red unread dot after the clock.

The bar is styled as frosted glass without a real backdrop blur, which LVGL 9.3 does not provide
and which would cost a full-strip render during playback: a translucent fill tinted from the theme
background with a lighter top, a white hairline edge and a soft shadow. Light themes get lighter
glass and dark themes smoked glass.

| What the device has | Text |
| --- | --- |
| `turn.accepted`, no progress yet | 已收到 |
| `stage: thinking` | 正在思考 |
| `stage: tool` | 正在处理 |
| `stage: composing` | 正在组织回答 |
| A `label` | the label, which replaces the stage text |
| Reply audio playing | the caption of the sentence whose frame the speaker is playing |

Rules:

- Progress shows 450 ms after `turn.accepted` and only while `VoiceConversationPolicy` waits for a
  reply. A fast reply (output.start within 450 ms) never shows it. The device gives up on the turn
  after 130 s. An interrupt, an error, or the end of the session hides it at once.
- A caption shows without delay when the `assistant_play` task writes the first frame of its RAV1
  range to the codec, so the text follows the speaker, not the network. It stays until the next
  range starts and clears when the reply drains, on a barge-in, a local stop, an error or a
  reconnect. Every `ClearPlaybackLocked` clears it.
- With a negotiated `output.caption` the device never shows `output.start` `text`. Without it, an
  `output.start` `text` of at most 48 code points shows from the first written frame. A longer one
  is not shown.
- The transport drops a `turn.progress` for another session or turn, with a `seq` that is not
  greater than the last one, before `turn.accepted` or after `output.start`. It drops a caption for
  another session or epoch, with an old `captionSeq` or an overlapping range. A dropped event is not
  an error. A malformed one is a protocol error, as for other control events.
- Labels and caption text are trimmed, control characters become spaces, and neither is written to
  the log. `Caption shown: epoch=… seq=… bytes=…` records each switch with the RAV1 sequence of the
  written frame and the text length only.
- The bar yields, in this order, to the Lock Screen and Control Center, a soft keyboard, an app
  that asks for the bottom area (Camera, Home Arrange, an open Home folder), a visible toast, and
  any WebRTC screen share, and any other visible clickable `lv_layer_top()` surface such as an
  app's confirmation dialog. A share captures the composed screen including `lv_layer_top()`, so
  the bar hides for view-only and screen-control shares alike. When the blocker goes, only the
  current sentence returns.
- The bar takes its own taps so a covered Home icon is never opened through it. A tap hides the bar
  until its text changes. It never scrolls text, to keep SPI traffic away from audio.

Hardware evidence (2026-11-27, BigSmart on COM4, development package, Rodak with `output_caption`):
one injected-PCM turn produced a four-sentence reply of 180 frames. The serial log showed four
caption switches at written frames 1, 28, 69 and 132 of epoch 1, no playback write failure and a
passing session gate. Not measured yet: the audible offset between speech and text, barge-in
clearing, a screen share during a caption, and long streamed replies.
- The Shell reads `GetVoiceDisplayRevision()` on a 100 ms LVGL timer and copies the strings only
  when the revision changed. The assistant bumps the revision on progress, captions, and phase
  changes. Its own mutex is never held while the LVGL lock is taken.
- The Assistant app keeps its own status title from `VoiceAssistantState`.

Code: `ParseRealtimeVoiceCaption`, `RealtimeVoiceSessionGate::AcceptCaption`,
`VoiceCaptionTimeline` (`rodakos_modules/rodakos_voice/phone_os/voice_caption_timeline.*`),
`VoiceOverlayModel` (`rodakos_modules/rodakos_ui/phone_os/voice_overlay_model.*`), and
`PhoneShell::UpdateVoiceOverlay` (`rodakos_modules/rodakos_ui/phone_os/phone_shell.cc`). Host
tests: `tests/app_model` (contract, gate, timeline and overlay cases),
`tests/voice_volume_service` (captions through the real playback task), and `tests/home_ui`.

Hardware check (BigSmart, injected speech over USB serial, 2026-11-24):

- An open question against a Rodak test build that sends `turn.progress`: `turn.accepted`, then
  `thinking` (seq 1) 390 ms later, `composing` (seq 2) 790 ms later and `output.start` 1650 ms
  later. The device dropped none of them and the reply played normally.
- A device command and a server that plays a short sound right after acceptance: `output.start`
  arrives about 20 ms after `turn.accepted` and no progress is sent, so the Home line does not show.
- The Home line itself was not inspected on the screen, and no `tool` step was observed. That
  line no longer exists. The Shell bar that replaced it, and captions, had no hardware record on
  2026-11-24 (see the 2026-11-27 caption check above).

## Audio Ownership

`AudioCodecInput` arbitrates the shared ADC by owner and priority:

| Consumer | Owner | Priority | Behavior |
| --- | --- | ---: | --- |
| Local wake monitor | `voice-wake-frontend` | 10 | Runs while enabled and idle |
| Recorder app | `recording-service` | 20 | Temporarily preempts wake monitoring |
| Assistant session | `voice-conversation-frontend` | 30 | Preempts wake monitoring while the session is active |

Wake and conversation use distinct owners so a stale wake capture iteration cannot lower the active
conversation priority. A failed initial open rolls the frontend back to idle instead of retrying
outside a valid session.

Assistant playback requests exclusive focus. Active music reaches a clean pause boundary and
releases the DAC. After TTS drains, music reopens its original format and resumes from its retained
decode position. Recorder and camera requests intentionally keep their existing non-resuming focus
policy.

Each reply's `Playback audio stats` log line also reports `pcm_peak_dbfs` and `pcm_rms_dbfs`, measured
on decoded PCM before the DAC volume stage, plus the shared output `volume`. Use them to tell a
quiet TTS source (low RMS) apart from a low device volume when a reply is hard to hear.

## Wire behavior

The device uses `rodak-realtime-voice/v1` over the endpoint supplied by the AIoT
descriptor. It sends `session.open`, checks one matching `session.ready`, then
sends `wake.detected` and `input.start` before uploading RAV1-wrapped Opus. The
uplink is fixed at 16 kHz mono/60 ms. The device and server negotiate the downlink format. Audio
and control messages use the descriptor's negotiated limits, with defaults of 8 KiB and 64 KiB.
The device caps audio payloads at 64 KiB and currently buffers inbound text at 64 KiB. See the canonical
[voice contract](rodak-realtime-voice-contract-v1.md) for event schemas,
generation/session/epoch gates, error handling, and the complete RAV1 layout.

Device control for Rodak's models goes through MQTT shadow effects ([volume](mqtt-volume-effects.md),
[light](mqtt-light-effects.md)), not the voice session. The archive keeps the removed
session-scoped volume tools as a [historical contract](archive/2026-10-21-voice-volume-mcp.md).

VAD authority is negotiated with `vadStrategies` and `preferredVadStrategy`.
When the server selects `server-authoritative`, the device keeps streaming audio
but suppresses device VAD events. `hybrid-fallback` permits device boundaries
when server-side boundaries do not arrive.

Under `hybrid-fallback`, a barge-in during a reply sends `vad:start` and `playback.abort` on that
reply's epoch. It does not send `input.start`, because that would flush the server's pre-roll. After
600 ms of silence the device sends the matching `vad:end`. The device then listens without an
active `input.start`. The server can drop that utterance as an empty recognition, with no
`turn.accepted` and no `output.start` (contract §6.1). In that case, the next speech gets its own
`vad:start` and `vad:end` pair with epoch `0`. This fallback ends when `turn.accepted` or
`output.start` arrives, or when a regular follow-up turn sends `input.start`. While an accepted turn
waits for its reply, the device sends no new `vad:start`. Then speech or noise cannot flush a slow
recognition.

Loud playback lowers the ES7210 microphone gain from 30 dB to 24 dB. Each frame captured at the
lower gain has the `adc_headroom` flag set. The assistant then uses power floors that are 6 dB lower
(one quarter): the barge-in floor, the listening speech floor and the `vad:start` floor. The echo
ratios do not change. Host tests cover this scaling. It has no acoustic hardware validation yet.

Each later non-terminal reply starts another `input.start` on the same session
without repeating `wake.detected`. `output.start` marks a playback epoch and
the device decodes binary Opus frames and queues them for the DAC. `output.stop` drains the
estimated playback tail before the next turn. Capture remains available during
TTS so the AEC/VAD frontend can detect barge-in. `StopRecorderForPlayback()` is
intentionally a no-op in the current service.

Reply playback runs on its own task. The `assistant_io` task decodes each TTS frame and puts it in
`VoicePlaybackQueue`. The queue holds at most 50 frames (about 3 s). The `assistant_play` task
(core 1, priority 5, 6 KiB PSRAM stack) takes frames from the queue and writes them to the codec.
It opens the output at the decoded sample rate of the first frame. Before this change, one 60 ms
cycle of the I/O task included a blocking speaker write (about 43 ms) and the uplink encode (about
14 ms). The uplink frames then fell behind the 300 ms freshness window of the barge-in check. A
barge-in clears the queue, waits for the frame in progress, and then closes the output. After
`output.stop`, the playback task plays the queued tail, closes the output and re-arms the
follow-up window. Session end, reconnect and cleanup clear the queue and join the playback task
before they close the output and release audio focus. A failed speaker write ends the session
through the I/O task.

The MQTT command `voice.announce` requests a playback-only session. If a conversation is in
progress, the assistant can defer the latest request. An `ok` ACK confirms acceptance only.
The device does not open the microphone and does not start a follow-up turn. It
does not reconnect. A local wake word ends the announcement. See
[realtime voice §8](rodak-realtime-voice-contract-v1.md#8-server-initiated-announce) for the
sequence and the [AIoT contract](rodak-aiot-contract-v1.md) for the command and its `busy` rules.
Host tests in `tests/voice_volume_service/` exercise the state machine and
[admission rules](architecture.md#server-initiated-announce-admission). No hardware run is recorded.

The follow-up window is 30 seconds and is re-armed when capture restarts. A new
`output.start` proves the next turn progressed and clears that deadline. `turn.accepted`
(contract §6.1) also clears it and starts a 130 s deadline for `output.start` instead. A capture
restart does not bring the follow-up window back while that deadline runs. If it passes, the device
logs `Accepted turn got no output.start` and ends the session like a follow-up timeout. The device
drops a `turn.accepted` from another session, with a `turnId` that is not greater than the last
one, or while a reply plays, and on an announce session. The wake supervisor's 120 s session
watchdog pauses while the device waits for an accepted reply, as it does during playback, so the
130 s deadline decides.

Hardware check (BigSmart, injected speech over USB serial, 2026-11-23):

- Three turns in one session against a server that sends `turn.accepted`: `turnId` 1, 2 and 3,
  each 30–40 ms before its `output.start`, all replies played, no error.
- A Rodak test build that sends `turn.accepted` and then nothing: the device logged
  `Accepted turn got no output.start` 130.0 s later and re-armed local wake 0.6 s after that.
  Before the watchdog change the wake supervisor ended the same session after 117.6 s.
- A Rodak test build that sends a non-retryable `voice-turn-timeout` 5 s after `turn.accepted`:
  the device did not reconnect, ended the session and re-armed local wake 2.1 s later. Silence,
a terminal error, a connection/listening watchdog, or Rodak's explicit `session.end`
ends the session and restores local wake monitoring. Active TTS playback is not
stopped by that watchdog.

A reply can also stop without ending. In the six-hour soak, Rodak once sent `output.start` and then
no audio and no `output.stop`. The follow-up window does not run while a reply is active, so the
device stayed in that session for 17 min 45 s and rejected the next five wakes. The reply-stall
watchdog now covers this. `output.start` and every reply audio frame set a deadline 20 s ahead.
`output.stop` clears it. If the deadline passes, the device logs `Reply stalled` and ends the
session like a follow-up timeout. It measures the gap between frames, not the reply length: a
reply of any length that keeps sending frames never trips it, and a reply that stops mid-way trips
it 20 s after its last frame. Rodak's own turn timeout is 120 s. The timing is in
`rodakos_modules/rodakos_voice/phone_os/voice_conversation_policy.h`.

Hardware check: Rodak was started with `RODAK_VOICE_FAULT_STALL_AFTER_OUTPUT_START=1`, which sends
the first `output.start` of a session and then withholds its audio and `output.stop`. The device
logged `Reply stalled` 20.0 s after `output.start`, closed the WebSocket, re-armed wake monitoring
within 0.7 s, and the next wake reached `session.ready`. With the switch off, 16 spoken sessions with
TTS replies (53–274 packets, 4.6–19.1 s of playback) all finished, and the watchdog never fired.
Evidence: `.codex-temp/gain-host/stall-check.log` (SHA-256
`23afdc0b88bb6f9d5dd37478e449e63cd9a26ce211e05587bab8e86c6b8e4613`) and `reply-check.log`
(`2dba1d4485f6557c5a273ee67844090dc3d0e6f1e19b1c1eef9ab23abe7a0973`).

## Reconnect Policy

An initial interaction becomes established only after `session.ready`, `wake.detected`, and the first
`input.start` all succeed. `session.open` is a prerequisite of `session.ready`. A failure before that
point ends the wake interaction. Once those commands complete, a retryable failure remains eligible
for reconnect even when the first `output.start` has not arrived. The device does not create a cloud
connection while idle.

For an established interaction, the I/O task retries network disconnects, server `retryable: true`,
WebSocket `1011`, `1012`, or `1013`, connect/session-ready timeouts, and failed sends. It does not
retry `session.end`, normal WebSocket close `1000`, user stop or deinitialization, close `1002` or
`4001`, authentication/configuration failures, protocol violations, or server `retryable: false`.
The policy permits three attempts with exponential backoff starting at 250 ms and capped at 8 s.

Within one transport generation, the first transport failure or terminal result wins. Once an
inbound `session.end`, WebSocket close, server error, or protocol error is accepted, later outbound
failures cannot replace it. Outbound calls return success when they observe that already-latched
inbound result. If a retryable local send failure is accepted first, it remains authoritative and
the service follows the bounded reconnect path.

Each retry closes and waits for the previous transport, opens a new connection, receives
`session.ready`, restores `wake.detected`, and starts realtime input. Only after that sequence is the
new transport active. The temporary generation binding used while restoring commands only queues
new-generation callbacks. It cannot deliver audio or TTS before the retry commits. Recorder frames,
queued inbound events, playback state, and the Opus decoder are discarded at the recovery boundary, so
audio from the old session never crosses into the new one. Stop and deinitialization close the
transport before waiting for the I/O task, which releases a blocked open attempt.

The service also exposes a speaking-time interruption path for an AEC/VAD frontend. A detected
barge-in sends `playback.abort` with `reason: "vad_detected"` on the existing session, closes local TTS output, and
discards late audio until the next `output.start`. The wake service routes this detection to the
existing interaction instead of opening a second session. This remains gated by tested echo
cancellation or voice activity detection. The built-in wake runtime still runs only in normal
listening mode.

The recorder starts before cloud setup and retains the newest 80 frames (about 4.8 seconds) so speech
that follows the wake phrase can survive normal DNS/TLS/WebSocket setup latency. If setup exceeds the
buffer, the recorder discards the oldest frames.

## Local Model Packaging

RodakOS uses:

- `espressif/esp-sr` 2.2.2
- Chinese MultiNet5 quant8
- custom command `ni hao da ke`, shown and sent as `你好达克`
- a detection window that restarts during silence, echo cancellation while the speaker plays,
  gain control, and a wake chime. See [wake word evaluation](voice-wake-evaluation.md)
- `78/esp-opus-encoder` 2.4.1

The Recovery partition table is immutable and has no model partition. During the build,
ESP-SR's `movemodel.py` generates `<build_dir>/srmodels/srmodels.bin` (`build/srmodels/srmodels.bin`
or `build/<target>/srmodels/srmodels.bin`). CMake embeds it in
`rodakos.bin` as `_binary_rodakos_voice_models_start/end`. Model scripts and model data are explicit
build dependencies, so component updates regenerate the bundle.

ESP-SR 2.2.x still requests the ESP-IDF 5 component name `json`. The local `components/json/` shim
maps that name to IDF 6's managed `espressif__cjson` without editing `managed_components/`.
Its prebuilt FST library also references newlib's legacy `_ctype_` byte table. On IDF 6, the project
defines that link symbol as picolibc's equivalent `_ctype_b + 127`. This is a link-time alias, not a
runtime pointer object. ESP-DSP 1.6.0 receives `<cmath>` through a target-local compile option for
the GCC 15 transition. Both compatibility fixes and model embedding live in
`rodakos_modules/rodakos_voice/CMakeLists.txt`.

## Verification Gates

### BigSmart full-length RAV1 TTS playback, 2026-11-25

One BigSmart on COM4 ran four normal realtime voice conversations. USB supplied the same
2.69 s spoken request, “朗诵滕王阁序”. The device uploaded it to Rodak for ASR, agent response
generation and TTS, then played the RAV1 reply. For this test the server was configured to
answer this board with a fixed public-domain text. The server's reply text matched the seven prose paragraphs and eight
closing lines in order in all four sessions. The reference was [Wang Bo's 滕王阁序,
revision 12697774](https://zh.wikisource.org/w/index.php?title=滕王閣序&oldid=12697774).

Both arms used the same diagnostic firmware, a 64-byte-aligned 4,096-byte buffer, the same
PCM packing loop and the same codec write. The firmware checked the buffer address before
each session. Only the active output staging buffer changed location. The ordinary staging
buffer and a common PSRAM timing array remained allocated in both arms. The experiment
measured time from the first driver write beginning through the last driver write returning.
Packing P99 is per 60 ms decoded packet and excludes the blocking codec write.

| Run | Staging | ASR transcript | Opus packets | Audio (s) | Driver playback window (s) | Pack P99 (µs) | ASR complete to first send (s) | Lowest sampled largest internal block (KiB) |
| --- | --- | --- | ---: | ---: | ---: | ---: | ---: | ---: |
| 1 | PSRAM | 朗诵滕王阁序 | 4,438 | 266.28 | 266.260464 | 258 | 2.337 | 22 |
| 2 | SRAM | 朗诵滕王阁序 | 4,438 | 266.28 | 266.260817 | 97 | 2.171 | 16 |
| 3 | SRAM | 朗诵滕王阁序 | 4,438 | 266.28 | 266.500986 | 102 | 2.440 | 16 |
| 4 | PSRAM | 滕王阁去 | 4,564 | 273.84 | 273.925807 | 222 | 3.131 | 22 |

The first three runs delivered the same 79 TTS segments and the same length-delimited
Opus payload fingerprint (`299fd9f51af4d5ca`). Their codec-write P99s were 60.379,
60.599 and 60.745 ms in run order. On the server, generating the whole reply took 35.490,
35.321 and 37.897 s from the start of first-sentence synthesis. This interval includes
overlapping text generation, synthesis and encoding. The server sent the first and last
packets about 265.86 s apart in each run. The fourth reply added an introduction before
the complete text, generating 82 segments. Its audio duration is reported separately.

All 17,878 packets were decoded, queued and written, with zero queue drops or reported codec
write failures. Inter-write gaps longer than 60 ms occurred 0, 0, 3 and 1 times respectively.
The longest was 194.749 ms. The observations end at the driver and do not measure physical
speaker onset or acoustic gaps. For this workload PSRAM preserved more contiguous internal
memory and delivered the same audio at real-time speed. These results cover the playback
staging buffer only.

The development-signed test used `e7f924c` with the measurement patch, package
`20261125-170539`, app SHA-256
`152eb9331df5fda7f6deb46c85947ced575c5569b76e3ed99cc735bd9f7a5537`.
The board returned to its original 0.1.5 package `20261125-094038` with a checked write,
Home startup and local OTA confirmation. The server configuration for the board was restored.

### TEST 固件的准备阶段优先级快照

`RODAKOS_RELEASE_TESTS=ON` 时，`PrepareInteraction` 只在当前任务采四个有效优先级端点：
开始准备、取得外层 open mutex、完整 `PrepareVoiceConfig` 返回、外层锁释放后。
Start/取锁失败以 `exit_no_open` 结束；取得锁后提前取消可只有三点。普通 OFF 固件不编译
观察模块和串口读取命令。此诊断不增加任务、轮询或实时日志，不改变优先级、亲和性、
音频缓冲、100 ms 调度合同、凭据 TTL 或 AEC 配置。

单槽最多四条；active 和未读取的 ready 均不覆盖。完成后显式发送：

```text
RODAK_RELEASE_TEST_V1 voice_prepare_take
```

成功读取会消费 ready 诊断记录；active/empty 返回 `unavailable`。`voice_cycle` 忙碌时
沿用串口互斥限制。读取不修改业务配置，但输出失败或 UART 丢行后无法重读原记录。
`RODAK_VOICE_PREPARE_TRACE` 的 `ok` 只表示读取结果，不能充当有效性或验收结论。
接收端必须在同一 boot/固件/捕获窗口中核对 snapshot、全部连续 index 的 sample、complete
三部分的 scope/count/self，并检查 flags、阶段顺序和单调时间；单独一行 complete 不足以
证明完整快照。任务名按字节 hex 编码，记录的 handle 仅为身份标量，不能解引用其它 TCB。

每个优先级值只代表其 `before_us` 与 `after_us` 包络内的一次自身查询；即使四点均为相同
优先级，也不排除区间中间发生继承。释放锁与退出采样之间仍可能被抢占，不能由端点推断
持续 CPU 使用、具体 waiter、锁归属或 stall 根因。软件测试分别见
[observer](../tests/voice_prepare_priority_observer/README.md)、
[真实 transport 接线](../tests/voice_prepare_priority_transport/README.md) 和
[串口输出](../tests/voice_prepare_priority_diagnostic/README.md)。它们不替代目标栈余量、
真实 RTOS 调度或声学验收。

### 构建与设备门禁

Before hardware testing:

1. `idf.py build` (or `.\build_rodakos.ps1 -Board rymcu_bigsmart`) succeeds with ESP-IDF 6.0.2.
2. `srmodels/srmodels.bin` exists in the build directory and the ELF contains
   `_binary_rodakos_voice_models_start/end`.
3. `rodakos.bin` fits `ota_0`. Do not use the Recovery size warning as the main-image target.
4. `flash_and_test.ps1 -Port COM3 -VerifyOnly` checks the installed partition table and immutable
   Recovery hash before any write.
5. Run app-model tests for the realtime contract, reconnect coordinator and audio stack.
   The separate `tests/voice_volume_service` target instantiates production
   `VoiceAssistantService` and exercises its I/O task, queue, startup/Stop and reconnect boundaries.
   Real FreeRTOS/WebSocket timing, DNS/HTTP cancellation, decoder/audio behavior and hardware
   volume application still require firmware and device verification.

On hardware, check:

- idle startup has no realtime voice WebSocket connection.
- enabling the switch loads MultiNet and opens the ADC locally.
- one utterance of "你好达克" creates exactly one wake-triggered session.
- `session.open`, `session.ready`, `wake.detected`, and `input.start` appear only after the local match.
- at least six consecutive questions work without repeating the wake phrase and retain one WebSocket and
  session id, with one new `input.start` after each non-terminal `output.stop`.
- Rodak receives valid Opus and returns audible TTS without a clipped final syllable.
- no intermediate turn releases focus, closes the WebSocket, or re-arms MultiNet.
- saying "再见" produces `output.stop`, then `session.end` and normal close `1000`, one cleanup, no
  `audio_channel_closed` reconnect, and local wake re-arm.
- 30 seconds of follow-up silence closes the session safely after any completed reply.
- a forced network loss during an established interaction, including before its first `output.start`,
  retries at the bounded backoff, restores `session.ready`, `wake.detected`, and `input.start` in
  that order, and never replays pre-failure microphone or TTS data.
- server `retryable: false`, close `1000`/`1002`/`4001`, explicit stop, and deinitialization do not
  retry, while close `1011`/`1012`/`1013` retries only after the interaction is established.
- music pauses and resumes, while Recorder can temporarily preempt wake monitoring. Music
  playback itself releases wake capture, because the shared I2S bus cannot run 16 kHz capture and
  44.1 kHz playback at once. Wake re-arms when music pauses or stops (see
  [music playback](music-playback.md)).
- disabling wake monitoring closes the ADC owner and does not reconnect to the cloud.

Normal refresh must write only `otadata` and `ota_0` after `-VerifyOnly` passes. Never wipe or
overwrite NVS, Recovery, the partition table, or the OTA journal during routine assistant testing.

The synthetic USB helper `tools/run_serial_voice_test.py` owns its serial port. Do not run it
alongside another capture or monitor. `--cycles` checks each upload/wake window separately:
session identity, matching focus token, non-empty playback, successful transport cleanup,
interaction stop and wake rearm must belong to that cycle. Barge-in interruption, AFE confirmation
and VAD-end counts must also match `--interruptions` in each cycle. Extra evidence in an earlier
cycle cannot compensate for a later failure. `--turns` retains its separate same-session trace
contract. The host validator runs with `python -m unittest discover -s tests/voice_serial_tool -v`.
passing it establishes software evidence handling, not physical/acoustic acceptance.
