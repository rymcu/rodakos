# Rodak Realtime Voice v1 Contract

> [简体中文](../rodak-realtime-voice-contract-v1.md)
>
> Schema: `rodak-realtime-voice/v1`
> Transport: WebSocket
> Firmware: `components/rodakos_cloud/phone_os/realtime_voice_contract.h`, `components/rodakos_cloud/phone_os/realtime_voice_contract.cc`, `components/rodakos_cloud/phone_os/voice_assistant_transport.cc`, and `rodakos_modules/rodakos_voice/phone_os/realtime_voice_transport.cc`
> Canonical server: Rodak
> Machine-readable form: [`contracts/rodak-realtime-voice/v1/`](../../contracts/rodak-realtime-voice/v1/README.md)
> Source of truth: the Rodak server behavior. When this document and the server disagree, update this document.

This document specifies the canonical RodakOS voice wire contract. It is independent of the legacy XiaoZhi protocol, and Rodak includes no XiaoZhi adapter. RodakOS MUST NOT accept XiaoZhi fields, event names, automatic greetings, or `/xiaozhi` endpoints in a canonical descriptor.

The keywords MUST, MUST NOT, SHOULD, and MAY follow RFC 2119. Text marked *Informative* describes the current RodakOS implementation.

| Reader role | Read |
| --- | --- |
| Implementing the server side | §1–§5, §7, §8 |
| Building a device or simulator | All sections, plus [voice assistant](voice-assistant.md) for firmware timing |
| Checking a wire message | `contracts/rodak-realtime-voice/v1/schemas/` |

## 1. Descriptor from AIoT

Rodak sends `realtimeVoice` in the bootstrap response and in every AIoT token response. *Informative:* RodakOS also accepts the `realtime_voice` alias and treats the descriptor as optional for MQTT-only servers. When present, every field below is required unless marked optional. Rodak's AIoT routes emit this shape ([`realtime-voice-descriptor`](../../contracts/rodak-aiot/v1/schemas/realtime-voice-descriptor.schema.json)):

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

The parser requires `schema`, `protocol`, `protocolVersion`, `websocket` transport, `device-token` auth mode, `endpoint`, audio objects, `limits`, and the three capability arrays. An installed [server trust pin](trusted-server-discovery.md) further enforces `wss://` on the current pinned HTTPS origin with the expected TLS name before sending the Bearer token. That runtime rule is stricter than the parser's plain-scheme check. The endpoint MUST use `ws://` or `wss://` with an authority and path, and firmware rejects query strings, fragments, userinfo, and legacy XiaoZhi paths.

Uplink audio is fixed at Opus, 16 kHz, mono, 60 ms. Downlink audio uses Opus, mono, at 8, 12, 16, 24, or 48 kHz with a 5, 10, 20, 40, or 60 ms frame duration. Negotiated `maxAudioFrameBytes` allows at most 64 KiB for the Opus payload, and `maxControlBytes` allows at most 256 KiB. Current defaults are 8 KiB and 64 KiB. The firmware WebSocket frame accumulator caps inbound text at 64 KiB even if a descriptor advertises a larger control limit. Each RAV1 binary message therefore spans 12 header bytes plus at most the negotiated Opus payload limit.

Allowed capability names are `session`, `audio-input`, `audio-output`, `speech-boundaries`, `interrupt`, `assistant-events`, and `mcp`. Allowed event names are the twelve strings listed above. `features` is an array of server-defined strings without legacy markers. Rodak retains the `mcp` capability and event name for schema compatibility, sending `mcp` events only when `session.open` sets `features.mcp: true` (never sent by RodakOS).

Draft `turn.accepted` and `turn.progress` events (§6.1) negotiate inside `session.open` rather than the descriptor. A server supporting draft `output.caption` (§6.2) includes `"output_caption"` in the descriptor `features` array so the device requests it in `session.open`. Because released firmware rejects unknown names in the descriptor `events` list, the descriptor keeps the twelve base event names.

Supported VAD strategies:

| Strategy | Meaning |
| --- | --- |
| `device-authoritative` | Device VAD boundaries are authoritative. |
| `server-authoritative` | Uplink audio streams continuously while device VAD control events stay suppressed. |
| `hybrid-fallback` | Device VAD boundaries may transmit when server boundaries do not arrive. |

When `vadStrategies` is omitted, the safe fallback is `server-authoritative` only. `preferredVadStrategy` MUST appear in `vadStrategies`.

## 2. WebSocket connection and generations

RodakOS opens the WebSocket endpoint only after local MultiNet detects the configured wake word or after MQTT admits a `voice.announce` command for a playback-only session (§8). Idle wake listening never holds a cloud WebSocket open. The handshake sends the AIoT access token and headers:

```text
Authorization: Bearer <AIoT access token>
Protocol-Version: 1
Device-Id: <WiFi STA MAC>
Client-Id: <persisted RodakOS client UUID>
```

If the stored token string already begins with an authorization scheme, the transport sends it verbatim. Generation `0` means "not established". Every active connection generation starts at `1` or higher and wraps from `UINT32_MAX` back to `1`.

Firmware also tracks an interaction generation and a reconnect-policy generation. The interaction generation identifies one local wake lifecycle, while the policy generation records the failed transport generation awaiting recovery. A retry opens a fresh transport generation, and callbacks or errors from any older generation drop immediately. During session restoration, firmware binds the new generation provisionally to buffer callbacks and activates it only after the full restore handshake commits.

The client sends exactly one `session.open` per connection generation, and the server MUST reply with one matching `session.ready`. A duplicate or late `session.ready` is a protocol error and MUST NOT reset session playback or audio counters.

`session.open` uses this payload (RodakOS always sets compatibility flag `features.mcp: false`):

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

In `session.open`, `features` is an object of boolean or numeric flags, distinct from the descriptor's string-array `features`. Setting `features.turn_accepted: 1` opts into draft `turn.accepted`, and `features.turn_progress: 1` opts into draft `turn.progress` (§6.1). `turn_progress: 1` requires `turn_accepted: 1`, while headless devices may request `turn_accepted` alone. Omitting a flag or setting `0` forbids the server from sending that event. Setting `features.output_caption: 1` requests draft `output.caption` (§6.2) whenever the descriptor `features` array lists `"output_caption"`, on both regular and announce sessions. A server-initiated announce session also sets `"announce": true` and `"announceSeq": <N>` (§8), while wake sessions omit both keys.

`session.ready` MUST carry `event`, `protocol`, `protocolVersion`, the matching `generation`, `transport: "websocket"`, a non-empty `sessionId`, and a valid mono Opus `downlink` object. `vadStrategy` defaults to `server-authoritative` when omitted and MUST match one of the offered strategies when present.

## 3. Control events

Every JSON control message is a UTF-8 object containing `event`. Post-handshake events carry the negotiated `sessionId` (non-blank after trim). Each event has a schema under [`contracts/rodak-realtime-voice/v1/schemas/`](../../contracts/rodak-realtime-voice/v1/README.md).

| Direction | Event | Required or meaningful fields |
| --- | --- | --- |
| device → server | `wake.detected` | `sessionId`, `text` (configured wake phrase) |
| device → server | `input.start` | `sessionId`, optional `mode`: `auto-stop`, `manual-stop`, or `realtime` |
| device → server | `input.stop` | `sessionId` |
| device → server | `playback.abort` | `sessionId`, `reason`: `user`, `wake-word`, or `vad_detected`, optional `playbackEpoch` |
| device → server | `vad` | `sessionId`, `state` (`start` or `end`), `source`, positive `sequence`, `triggerMs`, optional epoch |
| server → device | `turn.accepted` (draft, §6.1) | `sessionId`, positive `turnId` |
| server → device | `turn.progress` (draft, §6.1) | `sessionId`, `turnId`, positive `seq`, `stage`: `thinking`, `tool`, or `composing`, optional `label` |
| server → device | `output.start` | `sessionId`, optional `text` and `playbackEpoch` |
| server → device | `output.caption` (draft, §6.2) | `sessionId`, `playbackEpoch`, `captionSeq`, `firstAudioSeq`, `lastAudioSeq`, `text` |
| server → device | `output.stop` | `sessionId`, optional `reason` and `playbackEpoch` |
| either direction | `session.end` | `sessionId`, optional `reason` |
| server → device | `error` | optional `sessionId`, non-empty `code`, non-empty `message`, boolean `retryable` |

The opening wake turn sends `wake.detected` followed by `input.start` with `mode: "realtime"`. Follow-up turns on the same session send a new `input.start` without repeating `wake.detected`.

After `output.start`, the device decodes incoming binary Opus frames until `output.stop` marks the end of that utterance. Firmware drains the local TTS playback buffer before sending the next `input.start`. When a user speaks a goodbye phrase, application logic on the server ends the conversation with `session.end`. `goodbye` is never a wire event in this contract.

When the device exits an established realtime conversation locally, it sends `session.end` with `reason: "local-stop"` before closing the WebSocket. That signal closes the conversation without submitting trailing microphone audio for speech recognition, whereas `input.stop` submits an utterance. A peer receiving `session.end` closes locally without echoing `session.end`.

The server may set `reason: "interrupted"` on an early `output.stop`. Count a device-initiated interruption and its server acknowledgement for the same `playbackEpoch` once. Omitting `reason` stays compatible with older senders and does not prove by itself that the full reply played out.

`session.end.reason` is informational, and firmware treats every value as a normal session close that re-arms local wake. Rodak currently emits `goodbye-intent`, `wake-arbitration-lost` (§6), `announce-finished`, and `announce-expired` (§8). Adding new reason strings MUST NOT require firmware changes.

Firmware bounds outer control JSON to twelve nesting levels before parsing. An `error` event missing `code`, `message`, or `retryable` is rejected. Control frames exceeding the transport accumulator or negotiated `maxControlBytes` limit drop before reaching the voice state machine.

## 4. RAV1 audio envelope

Every binary WebSocket audio frame uses the 12-byte RAV1 header:

```text
offset  size  field
0       4     ASCII magic: RAV1
4       4     unsigned sequence, big-endian, non-zero
8       4     unsigned payload length, big-endian
12      N     one Opus packet
```

The 32-bit payload length MUST equal the remaining message byte count and MUST NOT exceed `maxAudioFrameBytes`. Sequence numbers increase strictly within the active generation and session. Downlink audio uses raw binary RAV1 frames without JSON wrapping.

## 5. Stale-result and playback isolation

The transport filters every inbound frame and callback against four state guards:

- Connection `generation` MUST match the active WebSocket instance.
- `sessionId` MUST match the active negotiated session.
- `playbackEpoch` MUST increase on each explicit `output.start` and match its paired `output.stop`.
- RAV1 sequence numbers MUST increase strictly above the previous frame.

Before the first explicit `playbackEpoch` arrives, epoch `0` may be omitted for compatibility. Once an explicit epoch is observed, firmware rejects any later `output.start` without `playbackEpoch`. Late control events, audio frames, errors, and socket callbacks from older generations drop silently and MUST NOT reopen playback, overwrite the active session, or open a second WebSocket.

## 6. Session lifecycle

The standard conversation lifecycle runs as follows:

```text
local wake → connect → session.open/ready → wake.detected → input.start
→ output.start + RAV1 audio → output.stop and drain
→ input.start (same session) or session.end
```

Shared lifecycle invariants:

- An interaction becomes established only after `session.ready`, `wake.detected`, and the initial `input.start` all succeed. Any earlier failure aborts the wake attempt.
- Firmware MAY reconnect an established interaction only after a retryable fault: network drop, connect or `session.ready` timeout, send error, WebSocket close `1011`/`1012`/`1013`, or a server `error` with `retryable: true`. Firmware MUST NOT retry config or auth errors, protocol errors, WebSocket `1002`/`4001`, `session.end`, local user stop, or service shutdown.
- Every reconnect executes `session.open/session.ready → wake.detected → input.start` on a fresh generation and commits only when the full sequence succeeds, dropping all old-generation events.
- During a reply, the server MUST keep inter-frame gaps below 20 s or emit `output.stop`. Firmware terminates a session whose reply stalls for 20 s.
- A confirmed barge-in sends `vad` and `playback.abort` for the current session and `playbackEpoch`, discarding late downlink audio until the next `output.start`.

*Informative:* RodakOS timing parameters (30 s follow-up window, three reconnect retries with 250 ms–8 s backoff, recorder pre-roll, and AEC/VAD gating) appear in [voice assistant](voice-assistant.md).

### 6.1 Turn acceptance and progress (draft)

> Status: draft. RodakOS implements `turn.accepted` and `turn.progress`. The wire shape may still evolve.

Under `server-authoritative` VAD, the device emits no speech-end event (§1) and cannot distinguish slow answer generation from lost uplink audio. `turn.accepted` marks the instant the server commits to answering an utterance:

```json
{"event": "turn.accepted", "sessionId": "rv-7f3c2a9e1b4d4c6a", "turnId": 1}
```

Rules:

- The server sends `turn.accepted` only when `session.open` set `features.turn_accepted: 1`, because older firmware treats unknown events as session errors.
- The server emits one `turn.accepted` per answered user utterance prior to `output.start`. Discarded audio (silence, empty ASR, or suppressed echo) emits nothing and leaves the follow-up window running.
- `turnId` starts at `1` per session and increments by one per accepted turn. A reconnect opens a new session and restarts `turnId` at `1`.
- Within 120 s after `turn.accepted`, the server MUST emit `output.start`, `error`, or `session.end` for that session.
- Firmware silently drops `turn.accepted` messages from another generation or session, with a non-increasing `turnId`, or arriving during active reply playback.
- Barge-in (`playback.abort`), `session.end`, reconnect, or local stop cancels the active accepted turn and ignores late events for it.
- If the server accepts a newer utterance before the prior reply starts, the higher `turnId` supersedes the prior turn without raising `voice-turn-no-reply`. A rejected speech candidate leaves the current turn active.
- `output.start` without a prior `turn.accepted` remains valid and transitions straight from listening to speaking.
- Announce sessions (§8) have no user turns and never send `turn.accepted`.

`turn.accepted` is not a transport heartbeat and never extends the 20 s playback-stall timer, which resets only on RAV1 audio frames.

#### Progress

`turn.progress` reports the active server execution stage of an accepted turn for on-screen display:

```json
{"event": "turn.progress", "sessionId": "rv-7f3c2a9e1b4d4c6a", "turnId": 1, "seq": 2,
 "stage": "tool", "label": "正在查询天气"}
```

| `stage` | Trigger |
| --- | --- |
| `thinking` | A model inference step begins. |
| `tool` | A tool invocation begins. |
| `composing` | Final answer synthesis begins. |

Rules:

- The server sends `turn.progress` only when `session.open` set `features.turn_progress: 1`.
- It is valid solely between `turn.accepted` and the turn's first `output.start`. No progress events follow `output.start`, even if mid-stream tool calls occur.
- `seq` starts at `1` per turn and increments by one for each transmitted `turn.progress`.
- Progress fires only on stage entry, never from a periodic timer. Stages starting within 500 ms MAY coalesce to the latest stage without leaving gaps in `seq`.
- Optional `label` carries at most 32 Unicode code points from a fixed server phrase list and MUST NOT leak tool names, arguments, or user transcripts. When `label` is absent, the device renders its built-in stage label.
- Firmware silently drops `turn.progress` events with a mismatched generation, session, or `turnId`, a non-increasing `seq`, or arrival after `output.start`.

`turn.progress` is purely visual and never extends the 120 s deadline to `output.start`.

#### Step time limits

Because hung server steps emit no progress, the server enforces per-step deadlines alongside the 120 s turn ceiling:

- Every execution step has a bounded timeout, and the turn's first `output.start` MUST arrive within 120 s of `turn.accepted` (after which the 20 s reply-stall rule governs).
- When a step or the 120 s ceiling expires before `output.start`, the server cancels in-flight turn work, drops late outputs, and sends one `error` with `code: "voice-turn-timeout"` and `retryable: false`.
- Work handed off to an asynchronous background task (below) detaches from the turn and is not cancelled by turn limits.
- As with any non-retryable `error` (§6), the device closes the interaction without reconnecting and re-arms local wake.

*Informative:* Planned server step budgets give ASR 20 s (including retry) and intent routing 3 s. Model first chunk gets 90 s (20 s inter-chunk). Device tools get 15 s (30 s with MQTT receipt), web tools get 8 s, and external MCP tools get 30 s. The remaining 120 s turn budget caps every step.

#### Long-running tasks

Operations exceeding interactive turn budgets—such as remote computer jobs, large transfers, or multi-step plans—detach from the voice turn:

- The server hands the operation to a background task, replies verbally that the task started, and closes the turn normally with `output.start`, RAV1 audio, and `output.stop`.
- When step duration is unknown upfront, the server MAY wait briefly inside the turn and detach without cancelling if the window expires.
- Detached tasks survive barge-in, `session.end`, reconnect, or local stop under their own timeout and cancellation policies.
- When a detached task finishes, the server MAY announce the outcome via `voice.announce` (§8) using a fresh MQTT `commandNo` and `announceSeq` per attempt. Unannounced results remain queryable in later turns.
- This draft adds no background-task wire event or device-visible task ID. Users query or cancel tasks verbally in ordinary turns.

*Informative:* Initial server rollout detaches long tools at submission time, enforces speaker identity plus verbal confirmation for side-effecting tasks, and caps household-visible result announcements at three tries per 24 hours.

*Informative:* On RodakOS, ordinary `session.open` frames set `features.turn_accepted: 1` and `features.turn_progress: 1`, whereas announce sessions omit both. `turn.accepted` stops the 30 s follow-up timer and starts a 130 s device watchdog (10 s above the server's 120 s timeout). Between `turn.accepted` and `output.start`, the status light indicates waiting. The Shell voice bar renders `turn.progress` after a 450 ms delay (see [voice assistant](voice-assistant.md)). Firmware replaces control characters with spaces and rejects invalid UTF-8 labels.

### 6.2 Reply captions (draft)

> Status: draft. Both RodakOS and Rodak implement `output.caption`. The wire shape may still evolve.

Because firmware buffers roughly 3 s of decoded audio, displaying full sentence text on arrival would outrun speaker playback. `output.caption` binds each spoken clause to an exact RAV1 sequence range so the screen switches text when the first frame of that range reaches the codec:

```json
{"event": "output.caption", "sessionId": "rv-7f3c2a9e1b4d4c6a", "playbackEpoch": 1,
 "captionSeq": 1, "firstAudioSeq": 1, "lastAudioSeq": 32, "text": "明天北京晴，气温 6 到 18 度。"}
```

Rules:

- Servers supporting captions advertise `"output_caption"` in the descriptor `features` array and emit `output.caption` only when `session.open` set `features.output_caption: 1`.
- Captions are valid only between an explicit-epoch `output.start` and its matching `output.stop`. Epoch-less replies carry no captions.
- `captionSeq` starts at `1` per `playbackEpoch` and increments strictly. `firstAudioSeq` and `lastAudioSeq` reference RAV1 sequences (§4) with `firstAudioSeq <= lastAudioSeq` in non-overlapping ascending order.
- The server sends each caption ahead of `firstAudioSeq`. A late caption is not a protocol error, though firmware may skip it.
- `text` holds at most 48 Unicode code points and 192 UTF-8 bytes (non-blank after trim) representing spoken reply text only. Longer sentences split across multiple captions.
- Firmware silently drops captions with a wrong session or epoch, a non-increasing `captionSeq`, or an overlapping frame range.
- When `output.caption` is negotiated, firmware ignores `output.start.text` so a dropped caption never flashes the entire reply at once.

*Informative:* RodakOS queues up to 12 lookahead captions and switches the bottom Shell voice bar when writing `firstAudioSeq` to the codec. It clears the bar immediately on barge-in, local stop, error, reconnect, or playback drain. The bar hides behind the Lock Screen, Control Center, soft keyboard, toast, camera, or WebRTC display share (see [voice assistant](voice-assistant.md)).

### Multi-device wake arbitration (server side)

When multiple devices bound to one Rodak server send `wake.detected` within 1.5 s, the server arbitrates them as a single wake and keeps the winning device. It sends `session.end` with `reason: "wake-arbitration-lost"` to the others before closing their sockets. Losing devices treat it as a normal session end and re-arm local wake.

The server also tracks in-flight reply transcripts across devices and suppresses recognition results that strongly match concurrent playback (`echoSuppression`). Barge-in probes compare against self and peer playback, while full turns compare against peer playback without changing the wire protocol.

## 7. Security and compatibility

AIoT provisioning is the sole authority for the voice endpoint and Bearer token. Serial provisioning never accepts voice tokens or URLs. Firmware MUST NOT log tokens, secrets, or raw `Authorization` headers. Canonical parsers reject all XiaoZhi legacy markers (`hello`, `listen`, `tts`, `goodbye`, legacy `type`/`session_id`, and legacy WebSocket blocks). The voice runtime keeps its own protocol-neutral controller without reusing retired `xiaozhiSessionMachine` code.

## 8. Server-initiated announce

Because idle devices keep the voice WebSocket closed, proactive household alerts and due reminders use a two-step MQTT-to-WebSocket handoff:

```text
MQTT voice.announce {announceSeq, priority} → device ACK ok | busy
→ connect → session.open {features.announce: true, announceSeq}
→ session.ready → output.start + RAV1 audio → output.stop
→ session.end (announce-finished)
```

1. Rodak dispatches MQTT `voice.announce` carrying `announceSeq` and `priority` without spoken text. Spoken audio travels exclusively inside the authenticated WSS or WS session. Admission, `busy` rules, and ACK semantics follow the [AIoT contract](rodak-aiot-contract-v1.md#9-shadow-and-telemetry).
2. The device connects with standard headers, sends one `session.open` containing `features.announce: true` and `announceSeq`, and clears `announceSeq` immediately so later sessions never reuse it.
3. Announce sessions are playback-only: the device leaves the microphone closed, sends no `wake.detected`, `input.start`, `vad`, or uplink Opus frames, and waits directly for `output.start` after `session.ready`.
4. Downlink playback obeys all §5 generation, session, epoch, and RAV1 sequence guards and opens no follow-up turn after draining.
5. Rodak closes normal playback with `session.end` (`announce-finished`), or sends `announce-expired` without audio when `announceSeq` is unknown or past the 30 s claim window.

Device-side termination and failure rules:

- Local wake or manual stop during an announce closes the WebSocket immediately without sending `playback.abort` or `input.stop`, never converting an announce into an interactive turn.
- The 20 s reply-stall watchdog (§6) starts as soon as the session commits, before `output.start`. If `session.end` does not follow `output.stop`, the 30 s follow-up timer closes the socket.
- Announce sessions never auto-reconnect on transport errors because a retry without the cleared `announceSeq` would open an ordinary wake session.
- Every announce acquires exclusive audio focus. An `urgent` announce pauses active local music and resumes it after releasing focus.

Rodak records no user turn or chat history for announce sessions and never replays `announceSeq` across restarts or reconnects. It treats `played` status strictly as completed software downlink rather than physical speaker proof.

## 9. Machine-readable contract and verification

[`contracts/rodak-realtime-voice/v1/`](../../contracts/rodak-realtime-voice/v1/README.md) provides JSON Schemas for each control event, the `control-message` union rejecting legacy XiaoZhi keys, and hex-encoded RAV1 frame fixtures. `python3 -I tools/check_aiot_contract.py` validates both contracts together. `tests/app_model/voice_contract_fixture_test.cc` exercises firmware parsers and compares device-emitted `session.open`, `wake.detected`, `input.start`, and `playback.abort` payloads byte for byte as JSON.

Additional host suites live in `tests/app_model/realtime_voice_contract_test.cc` (descriptor checks, VAD negotiation, RAV1 framing, generation isolation, playback epochs, reconnect policy, and announce flags) and `tests/app_model/voice_assistant_reconnect_coordinator_test.cc`. Full `VoiceAssistantService` announce transitions, `Stop`/`Deinit` teardown, and hardware Opus decoding require on-device verification. See [voice assistant](voice-assistant.md) and [voice AEC integration](voice-aec-integration.md).

## 10. Changelog

| Date | Change |
| --- | --- |
| 2026-12-22 | Documented device `session.end` (`reason: "local-stop"`) on local realtime exit, `output.stop` (`reason: "interrupted"`), and superseding a pending reply with a newer accepted turn. |
| 2026-11-27 | Added draft `output.caption` (§6.2) negotiated via descriptor `features: ["output_caption"]` and `session.open` `features.output_caption: 1`, rendering progress and sentence-synced captions in one Shell voice bar. |
| 2026-11-24 | RodakOS implemented `turn.progress` (`features.turn_progress: 1`), dropping out-of-turn or non-increasing `seq` events. |
| 2026-11-23 | RodakOS implemented `turn.accepted` (`features.turn_accepted: 1`) with a 130 s device deadline to `output.start`, alongside the §6.1 draft specification for step timeouts and background task hand-off. |
| 2026-11-21 | Removed active `mcp` event rows, schemas, and fixtures, keeping `mcp` solely as a compatibility flag. |
| 2026-11-20 | Added reading guide, `contracts/rodak-realtime-voice/v1/`, trimmed §6 shared invariants, and aligned `session.end` reasons (`goodbye-intent`). |
| 2026-11-05 | Added server-initiated announce (§8). |
| 2026-10-21 | Retired session-scoped voice MCP volume tools ([archive](../archive/2026-10-21-voice-volume-mcp.md)). |
