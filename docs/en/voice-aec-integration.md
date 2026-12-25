# Voice AEC and Barge-In Integration

> Language: [简体中文](../voice-aec-integration.md) | **English**

RodakOS keeps microphone capture active while assistant TTS plays. The BigSmart audio path combines the ES7210/ES8311 loopback reference, ESP-SR AFE, and WebRTC VAD to decide whether a speaking-time interruption is real. Wire event schemas and stale-frame rules live in [Rodak Realtime Voice Contract v1](rodak-realtime-voice-contract-v1.md).

## Device Path

The BigSmart ES7210 codec outputs four 16 kHz TDM slots wired to board channels as follows:

- Hardware `MIC1` maps to `ADC_MIC2P/N`.
- Hardware `MIC2` maps to `ADC_MIC1P/N`.
- `MIC3` carries the ES8311 speaker loopback as the AEC reference.

The conversation frontend (`rodakos_modules/rodakos_voice/phone_os/voice_audio_frontend.cc`) reads the four-channel stream from `AudioCodecInput` (`rodakos_modules/rodakos_audio/rodakos_adapters/audio_codec_input.cc`). It picks the active microphone, pairs it with the loopback reference as `M/R`, and feeds ESP-SR AFE (`AEC_MODE_VOIP_HIGH_PERF`) with WebRTC VAD (`VAD_MODE_0`). Recorder uses separate input ownership and uniform default gains. Conversation and wake capture step `MIC3` reference gain by system output volume (`0–68`: 9 dB / `±24,576` trip, `69–81`: 6 dB / `±17,398`, `82–93`: 3 dB / `±12,317`, `94–100`: 0 dB / `±8,720`). `AudioCodecInput` applies per-slot TDM gains only when `is_tdm_4slot_ == true`, leaving ESP32-P4 2-slot ES8311 capture untouched. Four `MIC3` samples past the active band threshold—or two main-mic peaks at `±30,000` during sustained reference energy (`≥ 1024²`)—engage first-stage `24 dB` microphone headroom (`0 dB` reference). Conversation playback latches `24 dB` across 1–2 s inter-clause TTS pauses so the linear AEC path never toggles `24 -> 30 -> 24 dB` mid-reply. Idle wake monitoring adds a second `18 dB` stage under persistent main-mic overload.

`VoiceInputPowerHistory` normalizes settled `24 dB` reads onto the `30 dB` power scale at ingest and scales once to the target frame gain. `VoicePcmAssembler` flags `gain_transition` across the 64 ms RX DMA settling window plus 200 ms AFE delay and mixed-gain sub-chunks. Transitional frames stream normal Opus and VAD uplink without confirming local barge-in. Idle wake monitoring runs its synchronous canceller ahead of MultiNet, detailed in [Wake Word Evaluation](voice-wake-evaluation.md#wake-frontend-aec-and-agc).

Fetched AFE PCM—including silence—feeds the continuous Opus uplink with sample-weighted VAD metadata and a sample-clock timestamp. The frontend never appends AFE `vad_cache` buffers because those onset samples already exist in the continuous stream.

The sample clock anchors on the first AFE fetch and shifts backward whenever a later fetch implies a timestamp ahead of current device time. Before this anchor adjustment, a delayed initial fetch placed frames 30–85 ms into the future for the entire session, tripping the 30 ms barge-in freshness ceiling.

## Interruption Policy

Once speaker output begins, `VoiceBargeInPolicy` (`rodakos_modules/rodakos_voice/phone_os/voice_barge_in_policy.h`) ignores the first 400 ms while AEC converges on the new reply. It then requires at least 180 ms of fresh silence followed by at least 360 ms of continuous VAD speech. Across the latest 360 ms of speech, frames totaling at least 180 ms must pass two energy gates:

- DC-removed AFE output RMS of at least 256 (about -42.1 dBFS).
- AFE output power of at least 1/32 (-15 dB) of peak gain-normalized raw mic power over the prior 200 ms. A -3 dB / -6 dB room-reverb decay tail extends that window across 200–320 ms. For strong output (RMS at least 512), the required ratio relaxes to 1/96. When every qualifying frame in the 360 ms window shows loud or marginal echo-residual traits, `VoiceBargeInPolicy` raises required evidence from 180 ms to 240 ms. It requires the full 360 ms when every passing frame stays below `kVeryStrongSpeechPower = 1024²` with at least 48x input-to-output attenuation. Required evidence returns to 180 ms as soon as a clear speech frame arrives. Frames tagged `gain_transition` skip local barge-in confirmation while continuing PCM uplink.

Brief transients, invalid VAD metadata, dropped frames, and stale queued PCM cannot trigger barge-in. A single VAD silence frame resets the speech run and clears accumulated energy evidence. A speech frame that misses an energy gate keeps the run alive across inter-syllable dips.

Each `output.stop` logs `Barge-in gate stats: vad_speech_ms=… quiet_rejected_ms=… echo_rejected_ms=…`, and `AFE VAD confirmed:` prints `input_power` alongside the same counters.

### Hardware Calibration (BigSmart, 2026-11-24)

These measurements ran over USB serial on one BigSmart at volume 40 while the board speaker played live Rodak TTS. `tools/run_serial_voice_test.py` drove `--barge-in` for injected speech and `--live-mic-playback` in a quiet room for echo-only runs without a human talker.

| Signal after AEC+NS | Measured value |
| --- | --- |
| Injected speech: input/output ratio on loud speech frames | 4–29 dB, median 12 dB |
| Injected speech: frames passing both gates per 360 ms VAD run | 3–4 of 6 frames |
| Echo only: longest continuous VAD speech run | 480 ms |
| Echo only: frames passing both gates at -15 dB | at most 1 per run |

| Policy rule on hardware | Injected interruptions detected | Echo-only false interruptions |
| --- | --- | --- |
| Every frame passes, -9 dB (initial #57 rule) | 0 of 5 | 0 of 7 |
| 180 ms in window, -12 dB | 6 of 9 | not run |
| 180 ms in window, -15 dB (baseline) | 9 of 10 | 0 of 6 |

In the single missed trial, VAD labeled zero frames as speech during replay, so neither energy gate ran. Across echo-only trials at -15 dB, VAD labeled 1.3–2.0 s per reply as speech, with the quiet floor rejecting 87%–100% and the echo ratio rejecting the remainder. This calibration did not test live human talkers, higher volume steps, or other rooms.

Whenever the ES8311 loopback carries active playback (mean square above 1024, about -60 dBFS) and for 1 s afterward, `VoiceMicSelector` locks the active channel. Freezing `MIC1` / `MIC2` prevents a mid-reply channel switch from disturbing a converged AEC filter.

Once `VoiceBargeInPolicy` confirms barge-in speech, `VoiceAssistantService`:

1. Sends `vad` (`state: "start"`, `source: "esp-sr"`, positive sequence, active playback epoch) whenever the negotiated VAD strategy permits device VAD events.
2. Sends `playback.abort` (`reason: "vad_detected"`) on the active session and playback epoch.
3. Closes the local Opus decoder and DAC output while keeping the WebSocket, recorder, AFE, and Opus uplink active.
4. Drops late downlink TTS packets until the next `output.start`.
5. Sends one matching `vad` (`state: "end"`) after 600 ms of fresh silence so inter-word pauses do not cut an utterance short.

Epoch-tagged barge-in never invokes the local wake service, opens a second WebSocket, or sends a duplicate `input.start`. Manual wake interruption sends `reason: "wake-word"` and restarts same-session input normally. A pending `vad:end` retains its original sequence and epoch until cleanup so later local events cannot overwrite it.

`features.device_vad_epoch: 1` in `session.open` advertises epoch-correlated VAD support. Under `server-authoritative`, the device streams audio while suppressing device VAD messages. Under `hybrid-fallback`, the device emits local VAD boundaries when server boundaries do not arrive.

Uplink latency note (2026-10-24, COM3): moving reply playback onto `assistant_play` and removing a 1-tick sleep after full I2S reads stopped RX ring buffer overflows. Previously, uplink frame age drifted to ~4.7 s after 70 s of playback. Frame age now stays at 0 ms.

## Audio Ownership and Memory

Active sessions claim `AudioCodecInput` at priority 30 under `voice-conversation-frontend` (above Recorder at 20 and idle wake monitoring at 10). `StopRecorderForPlayback()` remains a no-op so capture stays alive for AEC/VAD barge-in and onset pre-roll throughout TTS playback.

AFE capture, fetch buffers, and cleanup tasks allocate from PSRAM wherever ESP-SR and the WebSocket client allow. Provisioning and wake-notification tasks keep internal SRAM stacks for NVS access. The MQTT worker reserves its own 8 KiB internal stack (see [MQTT, OTA, and SD Recovery](mqtt-ota-sd-recovery.md)).

The wake pre-roll recorder buffers the newest 80 frames (about 4.8 s at 60 ms per frame). It drops the oldest frames if DNS, TLS, and WebSocket handshake exceeds 4.8 s.

## USB Diagnostics

The `RODAK_VOICE_TEST_V1` serial fixture exercises the full AFE, Opus, WebSocket, and TTS lifecycle without altering persisted settings:

```text
audio_begin <sample_count>
audio_chunk <sample_offset> <PCM16LE_hex>
wake
stop
audio_clear
```

The fixture stages up to 10 s of 16 kHz PCM in PSRAM (up to 256 samples per sequential upload chunk). It replaces microphone channels while keeping the live electrical loopback reference connected. It verifies transport framing, lifecycle gates, playback drain, repeated cleanup, and event correlation, without proving human wake recall, acoustic echo loss, double-talk clarity, or room-noise rejection.

For raw four-slot TDM plus AFE capture, prefix each command below with `RODAK_VOICE_TEST_V1 ` on the serial console. The device emits `RODAK_AEC_DATA {...}` lines followed by `RODAK_VOICE_TEST_RESULT {"ok":...}`:

```text
aec_arm <milliseconds>
aec_stop
aec_status
aec_read <channel> <sample-offset> <sample-count>
aec_clear
```

Diagnostic capture buffers up to 6 s of four-channel TDM plus AFE output in PSRAM and unlocks 256-sample chunk readback once capture stops. Captured streams carry no hardware cross-channel sync timestamps and do not by themselves establish acoustic ERLE certification.

`tools/capture_aec_diagnostics.py` automates waiting for playback, arming capture, reading all channels, and writing per-channel WAVs plus `metadata.json`. `tools/analyze_aec_diagnostics.py <directory>` then computes levels, clipping ratios, and lag correlation against the `tdm-slot-1` reference:

```powershell
python tools/capture_aec_diagnostics.py --port COM3 --output build/logs/aec-<stamp>
python tools/analyze_aec_diagnostics.py build/logs/aec-<stamp>
```

## Live Microphone Volume Sweep on BigSmart, 2026-11-25

To investigate [issue #63](https://github.com/rymcu/rodakos/issues/63), one BigSmart running 0.1.5 on COM4 executed three voice requests at volumes 60, 80, and 100. Each trial woke via an injected prompt requesting a one-minute story, then switched to `audio_live` at the first playback marker to expose live hardware microphones with zero injected barge-in speech. Desired and reported shadow volumes matched before and after every trial.

| Volume | Replies completed | Device AFE abort | Server ASR interruption |
| ---: | ---: | ---: | ---: |
| 60 | 3/3 | 0/3 | 0/3 |
| 80 | 1/3 | 0/3 | 2/3 (at 15.10 s and 23.08 s) |
| 100 | 1/3 | 1/3 (at 3.72 s) | 1/3 (at 2.30 s) |

Elapsed times reference the device playback-start marker. Across all three server-side cuts, streaming server ASR transcribed residual echo as a short filler vocalization (pinyin `"en en"`), stopped TTS early, and returned the device to follow-up listening. Completed trials matched server segment counts against received device packets.

In volume 100 trial 3, local VAD confirmed speech at 3.65 s (`frame_age_ms=52`, `pcm_power=206001`, `input_power=182884`) and logged `TTS interrupted` (`vad_sent=yes`, `abort_sent=yes`, `source=esp-sr`) at 3.72 s, delivering `playback.abort` (`reason: "vad_detected"`). Volume returned to 30 after the sweep.

### High-Level Capture and Delayed AFE Input-Power Comparison

Package `20261125-193609` (`e7f924c` plus ADC headroom and 200 ms input-power history, 0.1.5, app SHA-256 `ba8716079b910d993ed3525c37857f12c459c1e335fe0aaece8c23a652215e40`) ran against stock 0.1.5. Both builds recorded 6 s captures at volume 100 (96,000 samples per channel, zero drops, zero mic switches). Clipping at or beyond `±32,760` dropped from 5.67% (`MIC3` reference) and 0.77% (selected mic) on stock to 0.057% and 0.143% on the updated build.

Cross-correlation on stock captures peaked near 140 ms of microphone-to-AFE RMS delay (10 ms blocks). The old 80 ms (four-read) peak window could compare delayed echo against quiet post-burst input. In one 60 ms slice, AFE power hit `1,932,486` against an 80 ms peak of `1,532,522`, while the 200 ms peak reached `415,736,931`. Expanding the history window to 200 ms—and resetting it on session stop and AFE resync—rejected those delayed residuals under the existing ratio gate:

| Volume | Complete replies on updated build | Device AFE aborts | Server ASR interruptions | Injected speech interrupted and next reply finished |
| ---: | ---: | ---: | ---: | ---: |
| 60 | 3/3 | 0 | 0 | 1/1 |
| 80 | 5/5 | 0 | 0 | 1/1 |
| 100 | 6/6 | 0 | 0 | 1/1 |

All 14 live-microphone trials matched server packet totals with zero codec write errors. Four volume-80 replies lasted 39–47 s alongside one 2.76 s reply, and six volume-100 replies lasted 29–70 s. Dedicated barge-in trials confirmed local detection, `playback.abort`, `vad:end`, the next playback epoch, and natural follow-up return. Flashing back restored volume 30 and passed Recovery handoff, local OTA confirmation, and Home startup.

## High-Volume AEC and Ducking Acceptance on BigSmart, 2026-12-22

One BigSmart on `COM6` (device `4de63b8e-3ceb-4fac-bca4-df5c84c33fd7`) ran high-volume conversation stability, multi-clause barge-in, and concurrent ES8311/GT911 I2C stress suites. Tests used development-signed package `20261222-165908` (`ota-20261222-aec-r11`, version `0.1.7`, `rodakos.bin` `7,735,504 B`, app SHA-256 `8721f10730f867ff9270a0a52cdaaf8f35871d02eb45af487b8f30eaa24474bf`, Recovery SHA-256 `5c82add6004da4f629f029dc2699fbaae9050952726f262d3ba008145e657919`).

### Live-Microphone Conversation Stability

Each trial triggered a multi-clause TTS reply (`barge_count.wav`) and switched to `audio_live` at the first `Playback started` marker. Hardware `MIC1`/`MIC2` captured full open-room enclosure echo while the harness recorded completion, `24 dB` headroom latching, and codec write health:

| Volume | Completed without device AFE self-interruption | Device AFE self-interruptions | Server preview ASR filler (`"en en"`) `output.stop` aborts | Entered 24 dB headroom | Codec write failures |
| ---: | ---: | ---: | ---: | ---: | ---: |
| 90 | 9/10 (90.0% device-side, 7/10 end-to-end, 30/30 device-side on `r7`) | 1 | 2/10 | 10/10 | 0 |
| 100 | 28/30 (93.3% device-side, 16/30 end-to-end, 29/30 device-side on `r10`) | 2 (at 27.32 s and 7.22 s) | 12/30 | 30/30 | 0 |

Latching `24 dB` gain across inter-clause TTS pauses eliminated mid-reply `24 -> 30 -> 24 dB` device self-interruptions. Package `20261222-165908` logged `0` server aborts on device before `output.stop` reason logging landed. Current firmware logs `Realtime voice output.stop: epoch=<n> reason=interrupted` via `VoiceOutputStopLabel`, counted as `server_interruptions` by `tools/run_serial_voice_test.py`. Cross-checked server traces showed uncalibrated streaming preview ASR hallucinating a filler token (pinyin `"en en"`) on `-41.4` to `-32.3 dBFS` echo peaks. Those false transcripts triggered early server `output.stop` on `2/10` volume-90 and `12/30` volume-100 runs.

Adding the `200–320 ms` room-reverberation decay tail to `VoiceInputPowerHistory` eliminated late `>200 ms` post-burst reverb aborts (`pcm_power=18829` after `input_power=366684`). One remaining open-room volume-100 device abort occurred at 27.32 s of continuous speech (`pcm_power=76715`, `input_power=2411273`, `31.4x` ratio near the `32x` gate). The second occurred during an open-room acoustic transient (`pcm_power=350441`, `input_power=5778536`, `16.5x` ratio above live barge-in speech power). Diagnostic 2.5 s four-channel captures at volumes 94–100 (`0 dB` stepped reference gain) measured `0` `MIC3` reference clips at `±32,760`. Main-to-AFE RMS attenuation reached `22.4–25.1 dB`.

### Barge-In During High-Volume Playback

Using conversation-EOF diagnostic clip replacement after waking on `story.wav` so each barge-in clip overlapped active TTS playback:

| Volume | Single-clause USB (`barge_single`) | Two-clause 500 ms pause (`barge_two_clause_500ms`) | Two-clause 700 ms pause (`barge_two_clause_700ms`, active overlap) | Live room speaker (`acoustic_room_single`) |
| ---: | ---: | ---: | ---: | ---: |
| 90 | 2/2 (`next_reply=2/2`) | 2/2 (`next_reply=2/2`) | 2/2 (`vad_ends=2`, `next_reply=2/2`) | 2/2 (`next_reply=2/2`) |
| 100 | 2/2 (`next_reply=2/2`) | 2/2 (`next_reply=2/2`) | 2/2 (`next_reply=1/2`, rep 1 hit server `voice-turn-no-reply`) | 2/2 (`next_reply=2/2`) |

All `16/16` (`100%`) high-volume barge-in trials interrupted active TTS within a single WebSocket session, sent `playback.abort` (`reason: "vad_detected"`), and re-armed local wake monitoring (`Always-on wake monitoring armed`).

### Concurrent Diagnostic Ducking and GT911 I2C Stress

At volume 100, `wake_echo 540 12 duck` sustained one continuous `282,240 ms` playback stream across **105/105** `Wake duck attack` / `Wake duck release` cycles. That run executed `945` serialized ES8311 ceiling writes via `SetOutputVolumeCeiling` alongside cached GT911 touch polling (`19` `Touch poll alive` intervals, `errors=0`):

- `output_lost_due_to_volume_write = 0`
- `i2c_error_count = 0`, `control_failures = 0`, `unapplied_attacks = 0`, `restore_failures = 0`
- A subsequent 3-cycle `tools/run_serial_camera_smoke.py` run passed `3/3` camera open, preview, and close recoveries (`internal_heap_median_drop = 0`, `internal_free_min = 45,247 B`, `internal_largest_min = 12,800 B`, `supervisor_stack_min_free = 5,992 B`, `error = 0`), and restored baseline volume 80 (`shadow=(80, 80, 567, 1)`).

**Evidence boundary**: These `2026-12-22` suites ran on one BigSmart (`COM6`) in one room against live TTS and a calibrated desktop loudspeaker. Multi-board checks and live human double-talk across rooms and SNR tiers remain open.

## Acceptance Boundary

Host tests cover barge-in windowing, `vad:end` ownership, playback epochs, stale audio rejection, PCM continuity across AFE fetch timeouts, and session cleanup. Hardware qualification must further verify:

- Zero false interruptions during controlled silent-room TTS playback.
- Proper microphone and reference gain stepping with zero reference clipping.
- Complete post-barge-in utterance capture including trailing syllables.
- Repeated same-session barge-ins without opening a second WebSocket or resetting.
- Clean return to local wake monitoring after `session.end`, timeout, or transport error.
- Controlled human talker testing across quiet, overlapping speech, fan/ambient noise, and reverberation.

USB-injected protocol runs verify software lifecycle behavior only and never substitute for physical acoustic acceptance.
