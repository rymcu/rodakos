# Voice AEC and Barge-In Integration

> Language: [简体中文](../voice-aec-integration.md) | **English**

RodakOS keeps microphone capture active while assistant TTS plays. The BigSmart audio path combines the ES7210/ES8311 loopback reference, ESP-SR AFE, and WebRTC VAD to decide whether a speaking-time interruption is real. Wire event schemas and stale-frame rules live in [Rodak Realtime Voice Contract v1](rodak-realtime-voice-contract-v1.md).

## Device Path

The BigSmart ES7210 codec outputs four 16 kHz TDM slots wired to board channels as follows:

- Hardware `MIC1` maps to `ADC_MIC2P/N`.
- Hardware `MIC2` maps to `ADC_MIC1P/N`.
- `MIC3` carries the ES8311 speaker loopback as the AEC reference.

The conversation frontend (`rodakos_modules/rodakos_voice/phone_os/voice_audio_frontend.cc`) reads the four-channel stream from `AudioCodecInput` (`rodakos_modules/rodakos_audio/rodakos_adapters/audio_codec_input.cc`). It picks the active microphone, pairs it with the loopback reference as `M/R`, and feeds ESP-SR AFE (`AEC_MODE_VOIP_HIGH_PERF`) with WebRTC VAD (`VAD_MODE_0`). Recorder uses separate input ownership and uniform default gains. Conversation and wake capture step `MIC3` reference gain by system output volume (`0–68`: 9 dB / `±24,576` trip, `69–81`: 6 dB / `±17,398`, `82–93`: 3 dB / `±12,317`, `94–100`: 0 dB / `±8,720`). `AudioCodecInput` applies per-slot TDM gains only when `is_tdm_4slot_ == true`, leaving ESP32-P4 2-slot ES8311 capture untouched. At volume 85 or above, conversation playback pre-engages `24 dB` microphone headroom (`0 dB` reference) when TTS starts. Below volume 85, four `MIC3` samples past the band threshold engage `24 dB` headroom. Two main-microphone peaks at `±30,000` during active reference energy (`≥ 1024²`) also engage `24 dB` headroom. Conversation playback latches `24 dB` across 1–2 s inter-clause TTS pauses so the linear AEC path never steps mid-reply. Idle wake monitoring adds a second `18 dB` stage under persistent main-microphone overload. Above volume 85 at sample rates from 8 kHz upward, `AudioCodecOutput` (`rodakos_modules/rodakos_audio/rodakos_adapters/audio_codec_output.cc`) conditions downlink PCM before `ES8311`. It cascades `880 Hz` (Q=2.0) and `1,680 Hz` (Q=1.3) peaking cuts, a `1,400 Hz` high-shelf cut, and a `5:1` smooth peak limiter. Volumes at or below 85 keep bit-exact integer passthrough. Conditioning upstream of `ES8311` attenuates enclosure resonance and amplifier crest compression while keeping the `MIC3` loopback linearly coherent.

`VoiceInputPowerHistory` normalizes settled `24 dB` reads onto the `30 dB` power scale at ingest and scales once to the target frame gain. `VoicePcmAssembler` flags `gain_transition` across the 64 ms RX DMA settling window plus 200 ms AFE delay and mixed-gain sub-chunks. Transitional frames stream normal Opus and VAD uplink without triggering local barge-in. Idle wake monitoring runs its synchronous canceller ahead of MultiNet, detailed in [Wake Word Evaluation](voice-wake-evaluation.md#wake-frontend-aec-and-agc).

Fetched AFE PCM—including silence—feeds the continuous Opus uplink with sample-weighted VAD metadata and a sample-clock timestamp. The frontend never appends AFE `vad_cache` buffers because those onset samples already exist in the continuous stream.

The sample clock anchors on the first AFE fetch and shifts backward whenever a later fetch implies a timestamp ahead of current device time. Before this anchor adjustment, a delayed initial fetch placed frames 30–85 ms into the future for the entire session, tripping the 30 ms barge-in freshness ceiling.

## Interruption Policy

`VoiceBargeInPolicy` ignores the first 400 ms of speaker playback while AEC adapts.
It then requires 180 ms of consecutive valid VAD silence before it can interrupt.
The policy checks energy and echo over the last 360 ms.
See `rodakos_modules/rodakos_voice/phone_os/voice_barge_in_policy.h`.

The ratio is microphone input power divided by AFE output power.
The input is the highest microphone power at the same gain over the previous 200 ms.
Two decay steps of 3 dB and 6 dB cover the reverberation tail from 200 to 320 ms.
The output RMS excludes DC.

| Microphone gain | Minimum RMS | Strong RMS | Maximum strong ratio | Loud residual (both conditions) | Deep residual |
| --- | ---: | ---: | ---: | --- | --- |
| 30 dB | 256 | ≥512 | 96× | Input ≥16,777,216 and ratio ≥8× | Ratio ≥48× and PCM power <1,048,576 |
| 24 dB | 128 | ≥256 | 64× | Input ≥3,000,000 and ratio ≥5× | Ratio ≥48× at any PCM power |

Weak output has a 32× limit and counts as residual at 16× or more.
At 24 dB, strong signals also count as residual if input power reaches 2,600,000 and the ratio reaches 16×.
If the ratio exceeds the applicable limit at 24 dB, neither that frame nor its quiet tail can trigger an interruption.
At the same gain, frames below the PCM floor also suspend confirmation if input power reaches 2,600,000.
Earlier evidence stays in the window until it expires. A new frame must pass the energy checks before the policy can act.
At 24 dB, the minimum PCM power drops to `3,072` for VAD speech with `0 < input_power <= 200,000` and a ratio below 16×.
For a frame to count as low attenuation, the ratio must stay below 4× at PCM power from `16,384` to `32,767`.
At PCM power of `32,768` or higher, the ratio must stay below 8×.
Two weak frames with only a moderate power ratio can still support other clear speech without triggering an interruption on their own.
That quiet-reference floor applies only during VAD speech and never enters the pre-onset silence buffer.
Unknown input power skips the ratio check but cannot establish measured clear speech.
At 24 dB, such a frame can add evidence time but cannot lower the threshold by itself.
At 30 dB, the policy still counts a frame with unknown input as non-residual if its energy reaches the minimum.
A gain transition contributes no evidence and cannot trigger a local interruption. PCM transmission continues.

The normal decision requires a speech run of at least 360 ms.
The table shows how long frames must pass both energy checks in the last 360 ms.

| Gain | At least one clear frame | No clear frame | All frames deep |
| --- | --- | --- | --- |
| 30 dB | 180 ms | 240 ms | 360 ms |
| 24 dB | 180 ms excluding deep frames | 300 ms excluding deep frames | 360 ms |

At 24 dB, deep frames count only toward the full 360 ms.
Shorter decisions also ignore leading deep frames when they select the onset.
At 24 dB, the 180 ms threshold requires a low-attenuation frame, 120 ms of clear speech, or clear speech in the decision frame.
Otherwise, mixed windows require 300 ms of non-deep evidence and a decision frame that passes both checks.
At 24 dB, a window without a low-attenuation frame cannot trigger early confirmation on either of these tails or the silence that follows.

- Residual frames with evidence power of at least 3,072. Below 3,000,000 input power, the restriction applies to all such residual frames.
  At or above 3,000,000 input power, it applies only if evidence power falls below 65,536 or the ratio reaches 32×.
- Frames with input power from 1 to 200,000 and evidence power below 6,144.
  Before 360 ms of continuous speech, the same restriction applies if input power is nonzero and both powers fall below 16,384.
  When both levels fall together, the ratio can resemble speech.

The device can still confirm an interruption with 300 ms of non-deep evidence or 360 ms of total evidence.
If input power is nonzero and the AFE evidence power falls below 192, the policy waits for a new passing frame.
This prevents an interruption during silence based on earlier evidence.
A 240 ms run can trigger an early interruption with 180 ms of measured clear speech.
Each frame must pass both checks. Its input power must be known, and the frame must show no residual echo.
During a playback pause, a frame may pass only because the floor drops to 3,072.
If its power ratio reaches 4×, early confirmation also requires a strong, clear frame in the window.
VAD must report speech for that frame, and its evidence power must reach 65,536. Pre-onset frames do not qualify.
Otherwise the device waits for fresh evidence. The rules above still apply after 300 ms of non-deep evidence or a 360 ms speech run.

At 24 dB, a measured clear frame with input power of at least 16,777,216 and a ratio of at most 2× counts as a loud peak.
The device checks for windows with no low-attenuation frame, less than 180 ms of measured clear speech and less than 360 ms of total evidence.
In these windows, an isolated peak cannot use earlier residual echo to confirm speech.
The usual rules apply when two consecutive peaks span at least 120 ms.
If the next frame after a peak has nonzero input power and a ratio of at least 8×, the device still waits for fresh evidence in this short window.

Sometimes only a few speech frames pass the energy checks after echo cancellation.
This decision normally requires stable gain at 24 dB and at least 360 ms of continuous VAD speech.
At least two measured clear speech frames in the last 360 ms must meet these conditions.

- Input power must be below 3,000,000 and the power ratio must be below 32×.
- These frames must total at least 120 ms. Low-attenuation frames must contribute at least 60 ms.
- The current frame must meet the first condition. Prefix frames and gain transitions cannot contribute to these durations.

The last two frames can qualify after 300 ms of continuous speech if both have low attenuation and together cover at least 120 ms.
At least one of them must have PCM power of 65,536 or more and a ratio below 4×.
This lets the device detect a short phrase before the next playback burst masks it.

The prefix buffer starts only after initial arming at a stable 24 dB.
It holds at most two consecutive, measured clear frames immediately before the VAD speech edge, up to 120 ms in total.
The frame that completes initial silence cannot also enter this buffer.
A separate VAD-positive frame in the same run must qualify as measured clear speech.
Only then can the prefix change the onset, duration and evidence within the 360 ms window.
Two extra slots let the firmware insert the prefix later without overwriting 20 ms speech frames in the window.
A quiet first speech frame can wait for a later clear frame.
New silence, invalid VAD, missing frames or a gain transition discard a pending prefix.

One VAD silence frame ends the run and clears accumulated evidence.
After initial 180 ms arming, a shorter silence or 24 dB gain transition leaves 24 dB armed. The 30 dB policy requires another 180 ms of silence.
A low-energy speech frame between syllables does not end the run.
Brief noise, invalid VAD, missing frames and stale PCM cannot trigger an interruption.

Each `output.stop` logs `Barge-in gate stats: vad_speech_ms=… quiet_rejected_ms=… echo_rejected_ms=…`.
The `AFE VAD confirmed:` log includes `input_power` and the same counters.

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

When `VoiceBargeInPolicy` detects an interruption, `VoiceAssistantService` takes these steps.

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

The `RODAK_VOICE_TEST_V1` serial fixture exercises the full AFE, Opus, WebSocket, and TTS lifecycle without changing saved settings.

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

In volume 100 trial 3, local VAD detected speech at 3.65 s (`frame_age_ms=52`, `pcm_power=206001`, `input_power=182884`) and logged `TTS interrupted` (`vad_sent=yes`, `abort_sent=yes`, `source=esp-sr`) at 3.72 s, delivering `playback.abort` (`reason: "vad_detected"`). Volume returned to 30 after the sweep.

### High-Level Capture and Delayed AFE Input-Power Comparison

Package `20261125-193609` (`e7f924c` plus ADC headroom and 200 ms input-power history, 0.1.5, app SHA-256 `ba8716079b910d993ed3525c37857f12c459c1e335fe0aaece8c23a652215e40`) ran against stock 0.1.5. Both builds recorded 6 s captures at volume 100 (96,000 samples per channel, zero drops, zero mic switches). Clipping at or beyond `±32,760` dropped from 5.67% (`MIC3` reference) and 0.77% (selected mic) on stock to 0.057% and 0.143% on the updated build.

Cross-correlation on stock captures peaked near 140 ms of microphone-to-AFE RMS delay (10 ms blocks). The old 80 ms (four-read) peak window could compare delayed echo against quiet post-burst input. In one 60 ms slice, AFE power hit `1,932,486` against an 80 ms peak of `1,532,522`, while the 200 ms peak reached `415,736,931`. Expanding the history window to 200 ms—and resetting it on session stop and AFE resync—rejected those delayed residuals under the existing ratio gate:

| Volume | Complete replies on updated build | Device AFE aborts | Server ASR interruptions | Injected speech interrupted and next reply finished |
| ---: | ---: | ---: | ---: | ---: |
| 60 | 3/3 | 0 | 0 | 1/1 |
| 80 | 5/5 | 0 | 0 | 1/1 |
| 100 | 6/6 | 0 | 0 | 1/1 |

All 14 live-microphone trials matched server packet totals with zero codec write errors. Four volume-80 replies lasted 39–47 s alongside one 2.76 s reply, and six volume-100 replies lasted 29–70 s. Dedicated barge-in trials showed local detection, `playback.abort`, `vad:end`, the next playback epoch, and natural follow-up return. Flashing back restored volume 30 and passed Recovery handoff, local OTA confirmation, and Home startup.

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

## High-Volume Counting Regression (#110)

The COM6 baseline after the server interruption changes had 15/30 local
interruptions at volume 90 and 16/30 at 100. Of these, 26 occurred 11.9–12.6 s
into the reply. MIC3 samples the ES8311 output before the amplifier. Distortion
introduced after that tap can leave strong AFE peaks even when the input
is 56–64 times stronger. The policy uses no timer or transcript rule for counting.

### Offline comparison

The last six 60 ms AFE frames of capture `5015a3a1` include a 408,965-power
peak against an estimated 22,995,099 input. The last frame matches the logged
254,782 / 4,179,120 output and input powers. The old policy counted three
passing frames, including the deep peak. The two remaining frames alone
cannot trigger an interruption. The new input threshold is 3,000,000.
It exceeds the 2.32–2.52 million far-field examples but stays below the 3.1 million echo samples.
A 5× lower bound includes the observed 5.5–7.7× low-attenuation bursts.

The following stress test holds VAD at speech after arming and runs the C++
policy at each of 960 possible sample offsets. Each run uses 13 frames starting
seven frames before AFE sample 78,400 (volume 90) or 64,023 (volume 100),
plus the offset. Reconstruct MIC1 peaks from DC-removed 320-sample reads ending
at or before the AFE frame end. The decay boundaries are 200, 260 and 320 ms.
Shift the last read by −2, 0 or +1 blocks to test timing sensitivity.

| Capture | Policy | −40 ms | 0 ms | +20 ms |
| --- | --- | ---: | ---: | ---: |
| Volume 90 | #109 | 677/960 | 677/960 | 682/960 |
| Volume 90 | #110 | 0/960 | 0/960 | 0/960 |
| Volume 100 | #109 | 0/960 | 0/960 | 55/960 |
| Volume 100 | #110 | 0/960 | 0/960 | 0/960 |

These counts describe overlapping alignments of two recordings. They do not
estimate the probability of a live interruption or measure ESP-SR VAD recall.

### Downlink damping estimate

For a first estimate, cascade two −2 dB peaking filters (925 Hz, Q=6 and
1,700 Hz, Q=4) on the DC-removed 16 kHz MIC3 loopback. Compare the first
83,200 samples of the volume-90 capture (before interruption) and all 96,000
samples of the volume-100 capture. Sum squared FFT magnitudes over 960-sample
Hann windows with a 320-sample hop, including both band edges.

| Volume | Full-band power change | Peak level change | 850–1,000 Hz | 1,500–1,900 Hz |
| ---: | ---: | ---: | ---: | ---: |
| 90 | −0.28 dB | −0.67 dB | −1.54 dB | −1.54 dB |
| 100 | −0.38 dB | −0.76 dB | −1.66 dB | −1.63 dB |

The calculation only estimates the change at the electrical reference.
That earlier build left the playback path unchanged. Measuring acoustic distortion and perceived
loudness requires a speaker test with and without the filters. These measurements
do not separate the effects of the enclosure and amplifier.

### Build and host checks

WSL Debian ASan/UBSan passed the 41 policy tests within the 478-test app
model, 111 frontend tests with four negative-control groups, and 108 voice
service tests. ESP-IDF 6.0.2 built the default signed BigSmart application
(7,662,368 B in 13,959,168 B) with immutable Recovery (338,864 B in 2,621,440 B).
The separate 5,249,584 B Stage B build omits local wake, wake AEC, AGC,
chime and voice diagnostics. Its source list retains the interruption policy
and excludes the wake service, serial diagnostics and AEC capture. Camera
teardown and screen JPEG link checks passed in both configurations.

### COM6 results, 2026-12-23

BigSmart ran the development-signed production flavor `20261223-123246`
from `0d86f4e` (application SHA-256
`6a83fc79ecbc819fe502a0692613926b9fe6113f093c46439ec9374cabd7c99e`).
The device passed the read-only bootloader, partition and Recovery comparison
and all nine boot markers after the NVS-preserving update.

For each `barge_count.wav` prompt, switch to physical microphones at the first
playback marker. Match each device log to the server by session ID. All 60
sessions entered 24 dB headroom, retained the expected prompt digest, logged
one completed output, closed normally and had zero codec write failures.

| Volume | Local interruptions before | Local interruptions after | Server interruptions after |
| ---: | ---: | ---: | ---: |
| 90 | 15/30 | 0/30 | 0/30 |
| 100 | 16/30 | 0/30 | 0/30 |

The 11.9–12.6 s cluster disappeared in this run. Active interruption results
were less consistent. Each USB case below used two replays per volume during
an active story. Each room case played the single-clause clip through the
PC speaker with physical microphones enabled. Counts show local confirmations
and completed replies on the original connection, respectively.

| Stimulus | Volume 90 | Volume 100 |
| --- | --- | --- |
| USB single clause | 2/2, 2/2 | 2/2, 2/2 |
| USB two clauses, 500 ms | 2/2, 2/2 | 2/2, 2/2 |
| USB two clauses, 700 ms | 2/2, 2/2 | 2/2, 2/2 |
| Room, AEC capture armed, nominal +1.2 s | 2/2, 2/2 | 2/2, 1/2 |

There were no duplicate local abort / interrupted `output.stop` counts.
For the last volume-100 trial the server received the device abort and
completed ASR on 4,240 ms of audio with an empty transcript. The device timed
out without a second playback. A short-packet diagnostic in that trace
describes a single packet. Only three of the four armed trials produced
saved waveforms because the last run exited while waiting for a reply.

Replaying the three saved room recordings through both policies gave
identical decisions, confirmation frames and onset times for each sample
offset. The two volume-90 clips triggered at 960/960 and 673/960 offsets,
and the volume-100 clip at 960/960. This uses the same forced-speech test
as above, with zero input shift and 30 frames starting at sample 9,600 plus
the offset. All three captures came from successful interruptions. They
cannot explain misses in the separate trials below.

**This run did not establish reliable interruption.** The comparison without recording
excluded two initial volume-90 trials with muted PC output. The first
two unmuted attempts at +1.2 s both missed. Starting 850 ms after the 24 dB
gain log gave 2/2 local interruptions with replies at 90 and 0/2 at 100.
The table below keeps a separate fixed-delay comparison with no recording,
using +1.2 s from the switch to live microphones. A miss ended the trial after
15 s. The test counted server stops separately from local hits.

| Policy and conversation VAD | Additional counting interruptions | Room local hits (90, 100) | Same-session replies (90, 100) |
| --- | --- | --- | --- |
| #109 control, mode 0 | Not repeated | 1/2, 1/2 | 1/2, 1/2 |
| #110, mode 0 | See 60 trials above | 0/2, 1/2 | 0/2, 1/2 |
| #110, mode 1 | 0/4 | 1/1, 1/1 | 1/1, 0/1 |
| #110, mode 2 | 0/4 | 0/1, 0/1 | 0/1, 0/1 |

One #110 mode-0 volume-90 trial had a server interruption during the
stimulus. The harness ended that trial on return to listening, so there is
no evidence of a subsequent answer. Each alternate mode ran two counting
trials per volume. The small samples and varying story audio cannot establish
equivalent recall or isolate a gain-transition effect. Keep mode 0 pending
matched speaker and live 0.5 m / 1.5 m human tests.

During voice tests the largest free internal and DMA blocks both stayed
at or above 12,800 B, also seen on the #109 control. The post-voice
Camera smoke test passed 3/3 preview and close cycles with zero errors and zero
median internal heap drop. Main-task health samples had at least 46,499 B
internal and 38,299 B DMA free. During Camera the MQTT task observed the
largest free block fall to 7,936 B for both heaps. Sampling does not establish
continuous peak usage. The final flash restored the exact mode-0
application above, with reported and desired volume both 80.

### Follow-up on missed room interruptions and empty ASR, 2026-12-23

On the same COM6 board, start a story and switch to live microphones at playback start.
Start a 5.5 s diagnostic capture about 220 ms later.
Play `barge_single.wav` on the PC speaker 1.2–1.95 s after playback starts.
Stop and export even on a miss or reply timeout. All 16 trials yielded four
TDM channels and AFE output at 16 kHz (88,000 samples per channel, zero
reported discontinuities or mic switches). Keep recordings local.

| Build | Volume | Trials | Local interrupt | Server interrupt only | Neither |
| --- | ---: | ---: | ---: | ---: | ---: |
| #111 ordinary | 90 | 1 | 1 | 0 | 0 |
| #111 ordinary | 100 | 2 | 1 | 0 | 1 |
| #111 with temporary frame logging | 90 | 2 | 2 | 0 | 0 |
| #111 with temporary frame logging | 100 | 11 | 3 | 2 | 6 |

The diagnostic build logged playback start and each call to
`VoiceBargeInPolicy::Observe`. Replay the original frame timestamps, duration,
VAD validity and speech, PCM and input power, headroom and gain transition
through both C++ versions (`afa3a69`, `0d86f4e`). Align each AFE recording
by matching DC-removed power over 960 samples. All 938 complete aligned frames
in the first playback matched the device power exactly. Both policies agreed on all 13 traces. The five local hits had identical
confirmation and onset times. The following trials illustrate the failure modes.

- At volume 100, 120 ms of VAD silence cleared the evidence without satisfying
  the 180 ms rearm. The next run had PCM powers 70,691, 25,556 and 96,912
  against input 1,591,748. With a 120 ms rearm the middle frame still failed
  the weak 32× gate. Only 120 ms passed in the window.
- In another miss the policy had enough initial silence, but only two residual frames passed
  together (120 ms of the required 240 ms). Even bypassing rearm at 24 dB
  offline did not recover any of the six trials missed by both sides. It
  advanced local detection in the two server-only trials. These results alone did not justify a shorter arming interval.
- On one ordinary volume-100 miss, the forced-speech phase scan did show a
  sensitivity difference. Start 40 frames at the measured speaker command
  delay minus 220 ms plus each sample offset. At zero input shift #109
  triggered on 872/960 offsets and #111 on 780/960. Restoring both the 96×
  cap and deep evidence in short windows recovered the 92 offsets. Either
  change alone recovered none. The actual VAD flags were unavailable in that
  build. The 13 exact replays do not establish general recall equivalence.

The follow-up did not produce a new empty second ASR result. For the earlier
volume-100 timeout the server retained the original 64-packet Ogg but the
four TDM channels were unavailable. Decode at 16 kHz and prepend the service's
400 ms silence. Chinese SenseVoice INT8 greedy decoding reproduced the empty
result (4,240 ms) and the successful control (4,420 ms). Varying the pad from
0 to 400 ms in 100 ms steps preserved both outcomes.

Align the uplinks to the speaker clip by cross-correlation. At 1.75–2.00 s the failed sample had higher RMS than the control (209 vs 38).
Absolute correlation with the stimulus was lower (0.018 vs 0.469, peak within ±90 samples).
Exchange 500 ms between the recordings starting at 1.50 or
1.75 s, using 10 ms ramps. The failed sample gained the time-query keyword
and the control lost it, including after matching interval RMS and shifting
the exchange by ±10 or ±20 ms. This implicates the acoustic content of the
middle syllables. It does not identify where the masking originated or prove
an encoder fault. No production threshold, VAD mode or EQ changed.

The diagnostic build also completed four live-mic counting trials at each
volume with no local or server interruptions. Both policies rejected all
eight recorded traces. These small controls do not replace the ordinary
60-trial gate. Restore the verified ordinary image before that gate.

### Adaptive playback ducking A/B on COM6, 2026-12-23

An experimental build (`20261223-165252`) ran both arms. A logged the
candidate and left the samples unchanged. B reduced the amplitude linearly to 25% (−12.04 dB) in 10 ms.
The hold lasted 1,000 ms. New evidence could extend it to 1,600 ms after the attack began.
Release took four playback
frames. The detector blocked new attacks for 650 ms after the hold. The experiment
only affected the first playback. It kept the configured volume, VAD mode
and interruption policy unchanged.

The candidate detector required fresh valid VAD, settled 24 dB gain, at
least 650 ms of playback and input power in (0, 2,600,000]. A speech frame
qualified at PCM power ≥16,384 and input/PCM ≤24×. A frame with PCM power
≥65,536 and input/PCM ≤10× also qualified without a speech label. In a
screen of eight earlier counting traces, a 6,000,000 input ceiling produced
six false duck requests. The selected ceiling produced none and retained
candidates in 12 of 13 earlier room traces. These traces informed tuning.

Each volume had 12 pairs. Play the same 3.115 s room clip during a live
story at delays of 1,200, 1,450, 1,750 and 1,950 ms, three pairs per delay.
Alternate arm order and enable paired MIC3/AFE capture for the first four
pairs per volume. The story audio varied. A USB disconnect interrupted
volume 100 pair 2 arm B. A separate log preserves the partial trial.
The test repeated B after reconnection. This pair spans a board reset.

| Volume | Arm | Local triggers | Local within clip | Server only | Completed second reply | Empty ASR / recorded second ASR |
| ---: | --- | ---: | ---: | ---: | ---: | ---: |
| 90 | A | 9/12 | 8/12 | 0/12 | 4/12 | 1/8 |
| 90 | B | 9/12 | 9/12 | 1/12 | 8/12 | 0/10 |
| 100 | A | 5/12 | 5/12 | 0/12 | 1/12 | 0/3 |
| 100 | B | 8/12 | 7/12 | 1/12 | 5/12 | 1/7 |

The within-clip column is a post hoc timing check from the PC playback
command. One local trigger per arm fell outside that interval. Three A and
two B interruptions lacked a second ASR result. Both arms had one
empty transcript. Replaying the respective 5,260 ms and 2,920 ms inputs with
Chinese SenseVoice INT8 reproduced both empty results. The test never
counted a first playback as both a local and a server interruption.

Of the 24 pairs, 11 completed a second reply only with B and three only
with A. Local triggers favored B in six pairs and A in three. B requested
ducking in 23 trials, but only 15 attenuated a frame whose original PCM
peak exceeded 128. In nine of the 17 local hits that happened before
confirmation. Natural pauses and late cues limit attribution. The stock `20261223-123246` counting controls had 0/30 local self-interruptions at volume 90 and 3/30 at volume 100.
Those three occurred 7.43, 11.95 and 11.93 s after playback started.
The server had 0/60 false interruptions. B had 0/30 at each volume. The interleaved A control had 0/10.
The server never interrupted either arm during counting.
B activated ducking in 20/60 trials and attenuated non-quiet frames in 15/60.
The ordinary image leaves this experiment disabled.

### Onset buffering and the 300 ms residual threshold at 24 dB, 2026-12-23

Three observations motivated the changes in `e16e550`.

- Brief 60–120 ms `vad=0` dips immediately before user speech disarmed an
  already-armed 24 dB policy (`tx05`, `tx08`).
- Two clear 60 ms frames preceded the VAD rising edge in `tx02`, `tx03`,
  `room-90-01-A` and `room-90-02-A`. This is consistent with the configured
  ESP-SR `vad_min_speech_ms = 128 ms`. The traces do not isolate its effect
  on recognition of the second clause.
- Four stock counting leaks across 180 trials (`prod-count-90-15`,
  `stock-100-11`, `stock-100-24`, `stock-100-30`) ended on loud or marginal
  residual frames. Their logs provide final-frame powers and cumulative
  statistics, not the last six frame classifications. A four-frame residual
  trigger is a hypothesis. The synthetic four-frame tests cover that risk
  without claiming to reproduce the exact historical windows.

Commit `e16e550` kept the 30 dB behavior unchanged.
At 24 dB, silence shorter than 180 ms cleared the speech run and evidence but kept the policy armed.
The policy retained two measured clear frames before the VAD speech edge.
It added an early decision for clear speech and increased the residual threshold from 240 ms to 300 ms.
The next section describes the revised prefix criteria.

The WSL ASan/UBSan run passed 481/481 app model cases, including 44 policy cases.
Voice identity integration passed 4/4. The voice service passed 108/108.
All six forced-speech echo sweeps had 0/960 false triggers at the three offsets per volume.
The three room captures retained 960/960, 673/960 and 960/960 hits.
Counting traces had 0/8 false triggers in the failure study and 0/70 in the paired study.
Room hits rose from 5/13 to 8/13 in the failure study.
The changes recovered `tx03`, `tx05` and `tx08` and advanced `tx06` and `tx07` by 120–180 ms.
Arm A rose from 13/24 to 15/24 with a median latency of 1,751 ms, down from 1,933 ms.

ESP-IDF 6.0.2 built signed BigSmart package `20261223-205835` for task `ota-20261223-voice110-v2`.
The application used 7,663,728 B of the 13,959,168 B slot.
Its SHA-256 was `5a83b338afe287a59bf204e8ea78f43ac95bf95683ebe914ab49fff0baf78871`.
Immutable Recovery used 338,864 B. The Stage B trimmed build used 5,250,768 B.
Both builds passed the JPEG allocator and Camera teardown link checks.
The COM6 update preserved NVS. Read-only partition and Recovery checks passed. All nine boot markers appeared.

| COM6 suite (`20261223-205835`) | Volume 90 | Volume 100 |
| --- | --- | --- |
| Live-mic pure-playback counting (`barge_count.wav`) | 0/30 local, 0/30 server | 0/30 local, 0/30 server |
| USB barge-in (`single`, `500 ms`, `700 ms`, 2 reps each) | 6/6 local, 6/6 replies | 6/6 local, 6/6 replies |
| Live room speaker (`barge_single.wav`, 4 delays × 2) | 6/8 local, 3/8 replies (0 server-only) | 6/8 local, 3/8 replies (1 server-only) |

All 60 counting trials completed with zero codec write failures.
Local interruptions occurred in 12/16 room trials. One server-only interruption at volume 100 brought the total to 13/16.
Four early interruptions occurred in the first clause at 1,012–1,219 ms. No trial had duplicate interruption counts.
In six local hits without a second reply, the server received the speech start, playback abort and speech end.
Each session stopped at `vad-interrupt-started` without a second ASR turn.

The Camera test passed 3/3 cycles with zero errors and no median internal heap drop.
Free internal memory stayed at or above 45,363 B. Free DMA memory stayed at or above 37,119 B.
The largest internal block was at least 20,480 B. The supervisor stack had at least 5,992 B free.
The device returned to volume 80. Controlled live-human tests at 0.5 m and 1.5 m remained open.

### Review follow-up: separate arming and pre-onset evidence, 2026-12-24

The review found two ways to count unverified speech. The initial silence
could also supply the first two speech frames. Later, the prefix could
shorten the residual gate without any measured clear VAD-positive frame.
The revised policy separates arming from buffering and waits for that
independent confirmation. Two 120 ms input frames can no longer supply
240 ms of prefix credit. The ordinary device frame remains 60 ms.

Replay the same recorded frame inputs through `e16e550` and `55675fb`
using WSL ASan/UBSan. The room A/B rows count first-playback confirmations
within 3,115 ms of the PC stimulus command. The failure-study row keeps
its original first-playback criterion.

| Recorded inputs | Before | After |
| --- | ---: | ---: |
| Room failure study | 8/13 | 8/13 |
| Room A, no ducking | 15/24 | 15/24 |
| Room B, with experimental ducking | 20/24 | 20/24 |
| Counting false triggers, failure study | 0/8 | 0/8 |
| Counting false triggers, A/B study | 0/70 | 0/70 |

Only `room-100-09-A` changed timing. Two VAD-negative frames followed by
one marginal pass no longer trigger an interruption at 3,106 ms from playback start.
The next clear onset triggers at 3,706 ms, still within the stimulus.
Median stimulus-to-confirmation time changed from 1,751 to 1,753 ms in A
and remained 1,756 ms in B. The six forced-speech counting sweeps each had 0/960 false triggers. The three room sweeps retained 960/960, 673/960 and 960/960.
The sweeps vary alignment within recordings and do not measure independent
trials. The historical ducking input does not enable ducking in this build.

#### COM6 retest with the reviewed changes

Seven new cases cover initial arming, missing clear speech, residual-only confirmation, mixed frame sizes and 120 ms frames.
They also cover prefix replacement, a delayed second onset and a gain transition at clock rollover.
Six failed against `e16e550`. All 51 policy cases passed
against `55675fb` under ASan/UBSan.

ESP-IDF 6.0.2 produced the development-signed production flavor
`20261224-070502` (7,663,872 B, SHA-256
`55c1c124444ea2287efd70124cecfa5135668aeb23f3f6bba82d3bb5e95f7c60`),
using the same 338,864 B immutable Recovery. The Stage B trimmed build was
5,250,928 B. Both builds passed the camera teardown and JPEG allocator link
checks. The incremental flash retained NVS and passed all nine startup checks.

| COM6, ordinary image | Volume 90 | Volume 100 |
| --- | ---: | ---: |
| Counting, local / server false interruptions | 0/30, 0/30 | 0/30, 0/30 |
| USB, local / completed same-session replies | 6/6, 6/6 | 6/6, 6/6 |
| Room speaker, local / completed same-session replies | 4/8, 1/8 | 5/8, 2/8 |

All 60 counting prompts matched the expected digest. There were no codec
write failures or duplicate local/server interruptions of the first playback.
The room test repeated the four PC speaker delays twice per volume. Local
confirmations fell from 12/16 to 9/16 and completed replies from 6/16 to
3/16 between live batches. The six local hits without a reply each had a
server-side speech end but no second ASR start. This differs from a completed
ASR call returning empty text. Seven other trials had no interruption.
The live stories and room input differed between batches. The fixed-input replay cannot establish live recall.
This run left room recall and reply reliability open.
The post-voice Camera test passed 3/3 cycles with zero errors and no median internal heap drop.

### Joint COM6 regression, 2026-12-26

The same BigSmart ran the ordinary image from package `20261224-070502`.
Read-only comparisons matched the bootloader, partition table, Recovery and application to the package.
The test used the installed firmware without reflashing the board.
A normal reset started the application directly. All nine main system boot markers appeared.
The first-flash tool also expects a Recovery handoff, which this normal reset skipped.
The original first-boot log for this package includes that handoff.

The server used the mainline revision for the test date and `rodak-realtime-voice/v1`.
The startup record indicated local changes.
A clean rebuild with the same startup metadata matched all 161 JavaScript files in the running main process.
The dependency lockfiles also matched.
The selected local Qwen3-ASR 0.6B model was unavailable during setup. Three volume requests failed at ASR before formal trials started.
The regression used SenseVoice, Silero and Kokoro as in the previous run.

Each trial matched device and server events by session ID and checked the first transcript digest.
Counting trials switched to live microphones at playback start.
Each volume had two USB trials per stimulus, with a single clause or two clauses separated by 500 or 700 ms.
The desktop speaker played the same 3.115 s single clause at delays of 1,200, 1,450, 1,750 and 1,950 ms.
Each volume had two trials per delay.

#### Counting with live microphones

| Volume | Device self-interruptions | Limit in #110 | Server false interruptions | Completed playback |
| ---: | ---: | ---: | ---: | ---: |
| 90 | 1/30 | 1/30 | 0/30 | 29/30 |
| 100 | 2/30 | 2/30 | 0/30 | 28/30 |

All 60 initial transcript digests matched.
Device self-interruptions fell from 31/60 in the historical baseline to 3/60 in this batch.
Each volume reached its allowed limit.
Times below measure milliseconds from playback start to the `AFE VAD confirmed:` log entry. Frame age is also in milliseconds.

| Volume | Trial | Time to decision | Final PCM power | Input power | Frame age |
| ---: | ---: | ---: | ---: | ---: | ---: |
| 90 | 23 | 12,550 | 3,283 | 2,697,899 | 47 |
| 100 | 2 | 4,060 | 901 | 1,838,839 | 228 |
| 100 | 18 | 4,060 | 1,624 | 2,385,295 | 57 |

The device sent `playback.abort` in all three trials. The server did not duplicate these interruptions.
One event remained in the original 11.9–12.6 s interval. Both events at volume 100 occurred at 4.06 s.
The policy uses evidence from the last 360 ms. Final-frame power cannot reconstruct the window or identify the cause.
All 57 completed playbacks reported zero write failures. The three interrupted trials lacked final playback statistics.

#### Active interruptions and same-session replies

Each USB stimulus passed 4/4 trials. The stimuli were a single clause and two clauses with a 500 or 700 ms gap.
All 12 interrupted the first playback locally and completed the reply on the original connection.
In three 700 ms trials, the second clause interrupted provisional playback at epoch 2. Epoch 3 then completed.
The other trial went directly to epoch 3. None counted the first interruption twice.

| Volume | Speaker trials | Local triggers | Within 3,115 ms | ASR started after abort | Same-session replies |
| ---: | ---: | ---: | ---: | ---: | ---: |
| 90 | 8 | 6/8 | 5/8 | 6/8 | 5/8 |
| 100 | 8 | 3/8 | 3/8 | 3/8 | 2/8 |
| Total | 16 | 9/16 | 8/16 | 9/16 | 7/16 |

The timing check uses the PC playback command as the start of the stimulus.
All 16 trials switched to live microphones during playback.
The PC used 100% volume only for the single-clause clip. Readback showed 50% after each clip.
The device reported both actual and desired volume at 80 after the test.

- Neither side interrupted in trials 1 and 4 at volume 90 or trials 3–7 at volume 100.
  The device sent no `playback.abort` in those seven trials. The test ended each session after the timeout.
- At volume 90, trial 7 triggered 10,080 ms after the cue, outside the clip.
  The second ASR result contained one character. The device received no reply.
- At volume 100, trial 1 triggered 1,922 ms after the cue.
  The server received the speech end. The second ASR processed 4,240 ms of audio and returned empty text.

Each of the nine local aborts led to one additional ASR start.
Two used the delayed speech-end fallback. ASR started 766 ms and 796 ms after the respective end events.
No speech end after a local abort lacked an ASR start in this run.
No speaker trial had a server-only interruption or a duplicate first-playback count.

Seven of the nine aborts had a unique uplink recording that matched the segment timing and ASR input duration.
The replay decoded each Ogg at 16 kHz and prepended 400 ms of silence.
Chinese greedy decoding with the matching SenseVoice INT8 model reproduced all seven transcript digests.
These included the empty result at volume 100 in trial 1 and the single character at volume 90 in trial 7.
The other two lacked a unique duration match. Replay does not measure word accuracy.

#### Resources and acceptance decision

Across the 88 voice trials, the largest free internal and DMA blocks each measured at least 12,800 B at the sampling points.
All three Camera preview and close cycles returned to Home.
The software smoke test reported zero errors and a median internal heap drop of 0 B.
These samples and short tests do not measure continuous peaks, image quality or long-term reliability.

**Active interruption did not meet the acceptance criteria in #110.**
Counting reached both allowed limits. The USB cases passed.
Only 8/16 speaker trials triggered within the clip, and 7/16 completed a same-session reply. The target was 16/16.
Story content and room acoustics varied across batches, so these results cannot isolate the effect of one revision.
This run did not cover controlled human double-talk at 0.5 m and 1.5 m.

### Prefix and sparse speech tests (2026-12-27)

The prefix test uses the same 19 speech frames of 20 ms each.
Previously, a delayed insert of one or two prefix frames overwrote the second speech frame too early.
The revised policy triggers on frame 19 with zero, one or two prefix frames.
A second test uses two residual frames, one unknown input and three low-energy frames.
At 24 dB, this sequence no longer interrupts playback. Replacing the unknown input with measured clear speech permits an interruption.

All 58 C++ policy tests passed under ASan and UBSan in WSL.
The table compares `bcc408c` and the revised policy on 155 recorded traces with the original VAD flags.
Speaker trials count only interruptions within 3,115 ms of the clip start.

| Input | Before | After |
| --- | ---: | ---: |
| False interruptions during playback only | 0/78 | 0/78 |
| Speaker trials from the missed interruption study | 8/13 | 8/13 |
| Speaker group A without attenuation | 15/24 | 15/24 |
| Speaker group B with experimental attenuation | 20/24 | 21/24 |
| Separate speaker trials with frame logs | 10/16 | 14/16 |

Each of six counting scans with forced VAD speech had 0/960 false interruptions.
The three speaker recordings yielded 960/960, 955/960 and 960/960 detections.
Some traces informed threshold selection. Replay cannot establish same-session reply completion or estimate the live success rate.
The 16 traces came from a different batch than the December 26 joint regression.

At session start and end, the firmware logs `internal_min` and `dma_min`.
These fields report minimum free internal memory and minimum free DMA-capable internal memory since boot.
Individual heaps can reach their minima at different times. These values cannot give an exact peak for a single session.

### COM6 joint regression (2026-12-27)

The BigSmart ran development package `20261227-110852` with the firmware changes in `241853c`.
The main image used 7,663,888 of 13,959,168 B. Its SHA-256 was `42e5ab968c0e77c614934c31c65b59321d832cd74e6bd0a39a109c330d02652a`.
Read-only Recovery used 338,864 of 2,621,440 B. The Stage B build used 5,251,056 B.
The previous main image, bootloader, partition table and Recovery matched their reference images before the incremental flash.
The device retained NVS and the OTA journal. The Recovery handoff and all nine main system startup tests passed.

The test process used local SenseVoice, Silero and Kokoro.
Three preliminary volume requests had no effect because the test process had not registered the device control tools.
After registration, reported and requested volumes matched.
At volume 90, the first attempt at trial 9 failed during reply generation before playback.
The operator retained that record and repeated the trial. The table includes 88 trials that reached playback.

| Test | Volume 90 | Volume 100 |
| --- | ---: | ---: |
| Device false interruptions during playback only | 0/30 | 2/30 |
| Server false interruptions during playback only | 0/30 | 0/30 |
| USB interruptions with completed replies on the same connection | 6/6 | 6/6 |
| Speaker interruptions within 3,115 ms | 7/8 | 6/8 |
| Completed speaker replies on the same connection | 7/8 | 6/8 |

Volume 100 trials 4 and 17 triggered at 4,430 and 4,080 ms after playback started.
The final output/input power pairs were 20,342/618,715 and 511/2,103,126.
The first frame had marginal residual echo. The second was below the energy floor. Neither qualified for the sparse speech decision.
No false interruption occurred from 11.9 to 12.6 seconds. The standard package did not log power and VAD flags for every frame.

The single USB sentence and the two clauses with 500 ms and 700 ms gaps each passed 4/4.
The speaker trials missed volume 90 trial 2 and volume 100 trials 6 and 8.
All three switched to live microphones without AFE resynchronization.
Neither side interrupted playback. The server received no speech start event or `playback.abort`.
Recognition probes during playback returned empty transcripts for 2,880, 4,080 and 2,460 ms of audio, respectively.
None of these trials started second-turn recognition.
The other 13 trials interrupted within the clip and completed a reply. No first playback interruption counted twice.
The PC returned to its original volume of 60% after each clip. The device returned to volume 80 after the tests.

Across 88 trials, minimum free internal memory was 12,403 B, the same as in the previous batch.
Minimum free DMA-capable internal memory was 12,399 B. The previous batch did not record this value.
The largest free block in each memory class measured at least 12,800 B at the sampling points.
All three Camera preview and close cycles passed. The median internal heap drop was 0 B.

**Speaker interruptions and completed replies on the same connection each reached 13/16. Issue #110 requires 16/16.**
Different stories and room acoustics prevent attribution to the policy alone.
This batch did not include controlled human double-talk at 0.5 m or 1.5 m.

### COM6 joint regression (2026-12-28)

This run tested upstream high-volume speaker conditioning, playback-start `24 dB` pre-engagement, and the `24 dB` clear-confirmation rules on `COM6`.
WSL Debian ASan and UBSan checks passed all 515 app-model tests, 112 frontend identity tests, 39 wake tests, and `voice_volume_service`.
Header isolation passed 10/10 checks, and `check_dependency_pins.py` verified all 21 dependency pins.
Recorded trace replays kept 0/78 pure-playback false triggers and 0/960 across all six forced-VAD echo scans.
The three saved speaker sweeps detected 955/960, 960/960, and 960/960 alignments.

ESP-IDF 6.0.2 built development-signed production package `20261228-104148` (`ota-20261227-voice110-ag111v4`, version `0.1.7`).
The main `rodakos.bin` image used 7,680,016 of 13,959,168 B (SHA-256 `efca0b84c40a67c6ccff94a57d7d8af41620ac11e24122cd33f11a3c44ce2912`).
Read-only Recovery used 338,864 of 2,621,440 B (SHA-256 `5c82add6004da4f629f029dc2699fbaae9050952726f262d3ba008145e657919`).
The Stage B voice-trimmed image used 5,258,640 B (SHA-256 `77e647a12a630f21c03fb7f55810ce240246fbbea4c0ebc1bf34009d4fa336aa`).
Camera teardown, screen JPEG allocator, and Stage B symbol link audits passed on both builds.
Read-only bootloader, partition table, and Recovery verification passed on `COM6` before the incremental NVS-preserving flash.
The first boot log showed the Recovery handoff and all nine main-system startup markers.

The 88-trial regression ran against local SenseVoice, Silero, and Kokoro over `rodak-realtime-voice/v1`.

| Test | Volume 90 | Volume 100 |
| --- | ---: | ---: |
| Device false interruptions during playback only | 0/30 | 0/30 |
| Server false interruptions during playback only | 0/30 | 0/30 |
| USB interruptions with completed replies on the same connection | 6/6 | 6/6 |
| Speaker interruptions within 3,115 ms | 7/8 | 6/8 |
| Completed speaker replies on the same connection | 7/8 | 6/8 |

All 60 live-microphone counting trials pre-engaged `24 dB` headroom at playback start and completed with zero codec write errors.
Neither the device nor the server triggered any false interruption, including in the historical 11.9–12.6 s window.
All 12 USB trials interrupted active playback locally and completed a reply on the same WebSocket connection.
In four 700 ms two-clause trials, the second clause interrupted provisional epoch 2 before the final reply completed.
No trial double-counted the first playback interruption.

Desktop-speaker confirmations occurred at 1,041, 2,331, 2,543, 1,099, 1,799, 1,833, and 1,065 ms after stimulus start at volume 90.
At volume 100, confirmations occurred at 1,275, 1,099, 1,705, 1,019, 1,970, and 986 ms.
Across both volumes, 7 of the 13 confirmations occurred during the first phrase.
Every detected speaker interruption completed a same-session reply with zero server-first races, zero duplicate stops, and zero empty ASR transcripts.
Three speaker trials missed: volume 90 trial 6 (1,450 ms delay) and volume 100 trials 3 (1,750 ms) and 5 (1,200 ms).
In both missed volume-100 trials, the continuous post-AEC Opus uplink produced only the initial wake segment on the server.
Even server-side Silero VAD observed no speech during the 3.115 s external clip.
When continuous loud TTS overlaps far-field speech, ESP-SR `AEC_MODE_VOIP_HIGH_PERF` nonlinear suppression attenuates the utterance before `VoiceAudioFrontend` receives AFE output.

Across all 88 voice trials, `internal_min` stayed at 15,935 B and `dma_min` stayed at 15,931 B.
Largest free internal and DMA blocks both stayed at or above 16,384 B.
The post-voice 3-cycle Camera smoke test passed 3/3 preview and close cycles with zero errors and 0 B median heap drop.
Free internal memory stayed at or above 45,879 B, DMA memory at or above 38,919 B, and supervisor stack at 5,988 B.
The harness restored PC output settings and verified device shadow volume at 80/80.

**Speaker active interruptions reached 13/16 against the 16/16 target in #110.**
Counting false interruptions dropped to 0/60, USB active interruptions passed 12/12, and detected speaker trials achieved 13/13 reply completion.
Controlled human double-talk at 0.5 m and 1.5 m was not tested in this batch.

## Dual-microphone analysis and playback ducking

The four BigSmart slots carry `MIC2`, the `MIC3` loopback, `MIC1`, and an unused channel, in that order.
The selector checks each microphone when the AC power of the loopback signal falls below `1,024`.
This can also occur during pauses in playback.
The check requires microphone power of at least `4,000` and a sample count divisible by `16`.
The selector discounts slow drift and interference near `4 kHz` only in the power estimate for microphone selection.
It still uses the original samples to detect overload and playback.
The AFE still receives the main microphone and the reference in the same order. The device sends a continuous Opus stream.
Only `VoiceBargeInPolicy` decides when to interrupt playback locally. The detector cannot send `playback.abort`.

With ADC headroom active and gain stable during playback, the policy checks `16 kHz` mono frames for single tones, narrowband ringing, and low-frequency vibration.
Frames must contain `320` to `16,000` samples in multiples of `16`. The minimum PCM power is `3,072`.
When the microphone reports nonzero input power, the policy checks for a single tone first.
For each center sample `x`, the sum `y` includes the samples four positions before and after it.
After removing DC, the policy estimates the tone coefficient as `a = cov(x, y) / var(x)`.
The policy considers the power of the residual `y − a x` only if `a` is between `1` and `1.875`.
For input power up to `200,000`, residual power must fall below both `3,072` and `1/32` of the center sample power.
At higher input power, residual power must fall below both `16,384` and `1/64` of the center sample power.
Estimating the coefficient for each frame helps identify sustained tones at different frequencies while preserving speech with independent harmonics.

If the single-tone check leaves the power unchanged, the policy checks for narrowband ringing.
The ringing check requires input power of at least `1,500,000`, PCM power of at least `16,384`, and a ratio of at least 8×.
The policy calculates AC power after a three-tap filter with coefficients `[2, -3, 2]` and a notch near `1.84 kHz`.
The policy uses the filtered power if it falls below one eighth of the original power.
A lower frequency can accompany the ringing.
At a power ratio of at least 16×, the policy also uses the filtered power if it falls below both one third of the original power and `65,536`.
The encoder receives the original samples.

If the ringing check leaves the power unchanged, the policy checks for low-frequency vibration.
For `16 kHz` mono frames with a new VAD result, it averages the AC power of `2 ms` windows spaced `1 ms` apart.
The check applies only if the power of the entire frame reaches `3,072`.
The policy uses the average as evidence only if it falls below both `3,072` and `7.5%` of the frame power.
Strong low-frequency vibration can raise the average to `3,072` or more.
The table shows when the policy fits a straight line to each window.
The policy calculates the mean squared deviation from each line and averages the results across all windows.
The last column shows when this result replaces the frame power.

| Frame | When to fit a line | When to use the result |
| --- | --- | --- |
| Input power above `200,000` and PCM power at least `65,536` | Average window power below one twelfth of the frame power | Result below both `16,384` and `1%` of the frame power |
| Other frames | Average window power below `5%` of the frame power | Result below `192` |

The check preserves the samples, VAD results, uplink audio, and required confirmation durations.
The interruption log shows the original `pcm_power` and the `evidence_power` used for the decision.
The fields `window_pass_ms`, `window_clear_ms`, and `window_low_loss_ms` show the durations of passing, measured clear, and low-attenuation frames in the last `360 ms`.
The `vad_speech_ms` counter covers the entire reply.

`VoiceDualMicSidechannel` reads the four channels from the existing capture task under Stage B option `CONFIG_RODAKOS_VOICE_DUAL_MIC_DUCK`.
Disabling this option removes `rodakos_modules/rodakos_voice/phone_os/voice_dual_mic_sidechannel.cc` and its symbols at compile time.
The frontend skips detector allocation when you set `RODAKOS_VOICE_DUCK_DB=0` and disable `CONFIG_RODAKOS_VOICE_DIAGNOSTICS`.
Read-only lookup tables stay in static DRAM (`704 B`).
At conversation start, the frontend checks for at least `16 KiB` of free internal SRAM and a contiguous block of at least `13 KiB`.
If both conditions hold, it first requests internal DRAM for the detector state.
The state uses `3,920 B` on ESP32-S3. Voice diagnostics add `16 B` for the first candidate, for a total of `3,936 B`.
If internal heap lacks enough free or contiguous space, the full state falls back to PSRAM.
In that fallback, the frontend keeps `HotWorkspace` (adaptive echo history and FFT buffer) in internal DRAM only if the largest remaining internal block stays at least `12 KiB`.
The frontend releases this memory when the conversation ends so Camera memory stays intact.
Two-slot boards and sessions without enough memory skip analysis. Disabling local wake detection does not disable the detector.

A half-band filter precedes downsampling to `8 kHz` on both microphones and the reference.
The detector skips silent samples only after the loopback signal decays in the filter.
To suppress low-frequency vibration, the detector averages the microphone samples from `3` and `4` sample periods earlier.
It subtracts this average from the current sample on each microphone copy.
This step leaves the loopback and AFE inputs unchanged.
Two `64`-tap normalized least mean squares filters subtract linear echo. Each filter updates its coefficients every `4` samples.
On the ESP32-S3, PIE instructions process the `Q15` half-band filter, `Q14` echo path coefficients, and fixed-point FFT.
Hot functions (`Process`, `Hop`, `Analyze`, `QuietQuad`, `Advance`, and `ResetPlayback`) reside in IRAM, and constant lookup tables reside in static DRAM.
The hot path makes no external Flash calls and does not call `dsps_dotprod_f32`. Sliding integer sums compute reference energy directly.
The detector uses floating-point arithmetic for spatial statistics.
Every `10 ms` (`80` samples at `8 kHz`), one `128`-point complex FFT gives both residual spectra at `65` frequencies spaced `62.5 Hz` apart.
Each `20 ms` read executes strictly `2` hops, which removes three-hop CPU spikes.
The detector tracks both residual powers and their complex cross-covariance. It slows adaptation during energy bursts to avoid learning external speech as echo.
It predicts each microphone spectrum from the other and evaluates both prediction errors at each frequency.

Evidence accumulation requires a volume of at least `85` and `440 ms` of playback.
For each hop, the AC component of the loopback must measure at least `64` counts RMS.
The detector first needs `20` active hops to learn the speaker response.
A gain change or a weak reference clears the consecutive count.
A hop does not count if its residual energy from DC to `187.5 Hz` exceeds the residual energy in the speech band.
The detector requires separate spectral peaks in the `250–3,200 Hz` band for `5` consecutive hops.
Both prediction errors and the phase changes between microphones must meet their thresholds.
In at least `3` hops, the third strongest peak must exceed `6.25%` of the strongest candidate peak power.
It must also exceed `1.25%` of the total speech-band power in those hops.
The detector measures the fraction of speech-band energy in bins with a phase difference of less than a quarter cycle.
Only bins at or below `1,750 Hz` that pass both prediction error checks contribute to the numerator.
The detector multiplies this fraction by the number of qualifying bins, up to `12`.
This limit reduces the effect of a single strong peak.
When the AC component of the loopback falls below `512` counts RMS, the score increases as the reference power decreases.
The score can at most double.
Each hop contributes at most `3` bins with a direction change and `2` bins with a large power increase between `250` and `1,000 Hz`.
Across five hops, the two counts must reach at least `1` and `2`, respectively. The combined score must exceed `56`.
If all five hops reach their caps (`15` direction bins and `10` low-band bins), the score must exceed `18`.
For scores up to `24`, the first hop must also reach `75%` of the peak in-phase energy in the window.
In a volume-90 playback-only trial on COM6, one window reached both count limits and scored `18.29`.
In-phase energy started at `52%` of the peak and peaked on the final hop, so the decay check alone allowed a false request.
In a speech control after a loopback pause, the score reached `19.96` and the first hop reached `98.6%` of the peak.
The detector still issued a request.
A broadband transient that lasts one hop cannot meet the `50 ms` duration requirement.
To exclude fading impacts, the final hop must retain at least `20%` of the peak in-phase energy across the five hops.
This limit rises to `62.5%` if more than `32` bins pass the error checks in each of at least two hops.
The same limit applies if the five-hop score is below `36` and in-phase energy falls from the fourth hop to the fifth.
This check rejects fading speaker harmonics that reach both count limits while their in-phase energy falls rapidly.

One hop can contribute up to `3` bins with a direction change.
If the five-hop total is at most `3` and the last hop retains less than `75%` of the peak in-phase energy, the detector excludes two more cases.

- A sustained tone accompanies fading playback. At least one hop lacks a qualifying third peak, the score is below `90`, and the final in-phase energy is below the initial value.
- A broadband impulse occurs late in the window. More than `32` bins pass the error checks in each of at least two hops. In-phase energy peaks on the fourth hop and starts below `25%` of that peak.

`fading_windows` counts windows that fail the low-score decay check or either of these two checks.
`rising_windows` counts windows that fail the first-hop energy check. Adjacent windows can overlap.
With voice diagnostics on, the frontend logs the first candidate at session end if the detector found one.
The log includes the hop number, score, counts, and in-phase energy percentages.
`first_pct`, `previous_pct`, and `last_pct` give the energy in hops one, four, and five as percentages of the five-hop peak.
The playback-only check fails if the first candidate appears in the log, even when the summary reports zero candidates.

A request lasts `640 ms`. New evidence can extend it to `1,200 ms`. A cooldown of at least `650 ms` follows.
During ducking, the playback task can extend the attenuation if AFE VAD reports speech within the last `300 ms`.
A unified `1,400 ms` wall-clock cap bounds both direct requests and VAD renewal.
Detector requests expire `250 ms` after capture. The `300 ms` VAD limit includes queue time.
Capture errors, dropped AFE frames, AFE resynchronization, gain changes, and new replies cancel requests and stop renewal.
Requests also expire if the effective volume falls to `85` or less and rises again between reads.
Successful AFE resynchronization preserves the active playback epoch so analysis resumes for the same reply after baseline rebuild.
`AudioCodecOutput` serializes ES8311 I²C0 control with transient retry.
If the output fails to open, `VoiceAssistantService` waits at least `20 ms` and retries the same frame once.
If playback stops or the queue clears during the wait or the open operation, the player discards that frame.
An old write error cannot fail a new reply.

The build setting `RODAKOS_VOICE_DUCK_DB` accepts `0`, `6`, or `9`.
New build directories use `9` by default.
Use `0` to count candidates only. The other values request `6 dB` or `9 dB` of attenuation.
After you configure BigSmart, run `idf.py -DRODAKOS_VOICE_DUCK_DB=0 build` to observe candidates without reducing the gain.
CMake keeps this value in the build directory. To compare the two levels, replace `0` with `6` and then with `9`.
This setting controls only the playback gain. Enable `CONFIG_RODAKOS_VOICE_DIAGNOSTICS` to read the serial counters.
The output applies requests only during assistant conversations at playback volumes above `85`.
The gain follows the three equalizer stages and the `5:1` peak limiter. It precedes PCM16 quantization.
The attack and release time constants are `15 ms` and `160 ms`. Hardware volume stays unchanged.
Closing the output, changing owners, stopping the conversation, or lowering the volume to `85` or below resets the gain to `1` immediately.

At volumes up to `85`, PCM16 samples pass through unchanged.
From `85` to `90`, the limiter weight follows `t²(3 − 2t)`, where `t = (volume − 85) / 5`.
At `90` and above, the limiter uses its original gain. Ducking does not affect the limiter envelope.

To test loud playback without interruptions, set the device volume to `90`. Use the following command to run `30` cycles.
Set `PORT`, `COUNT_WAV`, and `LOG` to the serial port, recorded prompt, and local log file.
Then set the device volume and the command argument to `100`. Use a different log file.

```sh
python3 -B tools/run_serial_voice_test.py --port "$PORT" --wav "$COUNT_WAV" --log "$LOG" \
    --live-mic-playback --verify-no-duck 90 --verify-cpu-budget --cycles 30 --seconds 45
```

The tool reads the volume without changing it. It switches to the physical microphones when playback starts.
It checks the detector counters, output counters, and playback completion for each cycle.
Any candidate, attenuated frame, interruption, or missing report causes a failure.
Each cycle must also have at least one valid reference window (`reference_windows`).
After convergence, each window requires stable gain and an active `MIC3` signal for five consecutive hops.
`wall_ge_350us` counts reads that take at least `350 µs` of elapsed wall time, including interrupts and scheduling delays.
With diagnostics enabled, ESP32-S3 saves and restores the PMU counters on the core that processes each block.
If another task uses the PMU, the detector skips that measurement.
It leaves `PM1` unused with `CONFIG_APPTRACE_DEST_JTAG` or `CONFIG_APPTRACE_DEST_ALL`.
`--verify-cpu-budget` requires at least one interrupt-free measurement per cycle. Each measured block must take less than `350 µs`.
The tool checks `cpu_blocks`, `mean_cpu_us`, `max_cpu_us`, and `cpu_ge_350us`.
Omit `--verify-cpu-budget` to check only the acoustic result.
The serial command `voice_diag dual_mic_bench` runs only while idle.
It trains on loopback and distortion, then adds independent speech.
It measures `64` blocks with each cache state and reports `in_dram`, `hot_in_dram`, and `evidence_hops`.
Each summary includes the minimum free internal and DMA memory. The largest contiguous free block in each must stay at or above `8,192 B`.

To check candidates on the host, keep the four raw WAV files and `metadata.json` from one capture on the local computer.
Install the project dependencies first. Set `IDF_PATH` to the ESP-IDF 6.0.2 directory and `CAPTURE_DIR` to the capture directory. The example assumes volume `100`, stable gain, and playback from the first raw sample.
Set `--start-sample` to the playback start position. Set `--gain-settling-ms` to the time the gain takes to stabilize after playback starts.

```sh
cmake -S tests/voice_audio_frontend_identity -B build/voice-host
cmake --build build/voice-host --target rodakos_dual_mic_replay
python3 -B tools/replay_dual_mic.py "$CAPTURE_DIR" --runner build/voice-host/rodakos_dual_mic_replay --volume 100
```

The tool processes `20 ms` blocks. It gives the end time of each block with a new candidate, relative to the raw capture start.
It rejects gaps and unequal channel lengths. It ignores the AFE recording because that recording has a separate time origin.
It does not decide whether to interrupt playback.

To compare thresholds, label each recording in a local JSON file. Include `speech_ms` in every entry.
For playback alone, use `null`. For speech, give the start and end of the first phrase in milliseconds from the start of the raw capture.
Use directory names relative to the JSON file. The times below are examples.

```json
[
  {"directory": "playback", "volume": 90, "speech_ms": null},
  {"directory": "speech", "volume": 100, "speech_ms": [1450, 2600]}
]
```

```sh
python3 -B tools/score_dual_mic.py trials.json --runner build/voice-host/rodakos_dual_mic_replay
```

The tool measures the false trigger rate and first-phrase recall across recordings. Only a first request within the first phrase counts as a hit.
The tool reports early requests separately. The `inactive_negatives` field counts playback recordings with no active reference window.
The tool excludes these recordings from the false trigger rate. It includes all labelled speech recordings when it calculates recall.
Each rate is `null` if its denominator is zero.

Vary the playback start in one recording to check the effect of block boundaries. Count each independent recording only once in the measured false trigger rate.
You can add simulated speech to both microphone channels to compare thresholds. Use an external sound source to test far-field double-talk.

### Comparison of dual-microphone thresholds

We recorded five channels on a different BigSmart board.
We checked 18 playback recordings at each threshold, eight at volume 90 and ten at volume 100.
All recordings had an active reference. None caused a false request at any of the five thresholds.

We also tested 72,000 starting positions in one recording that caused a false request. We moved the start by one sample each time.
We used five recordings, four speech onset times, five delays between the microphones, eight signal-to-interference ratios and three read offsets.
We used `−24`, `−18`, `−15`, `−12`, `−9`, `−6`, `0` and `6 dB`. We calculated the ratios from the speech-band power at `MIC1` during the first phrase.
All 2,400 conditions used the same added speech. We counted a detection only if the first request occurred within the specified time.

| Innovation threshold | False requests at shifted starts in one recording | Detections within 1,150 ms | Detections within 3,115 ms |
| ---: | ---: | ---: | ---: |
| 1.8 | 4 | 1,495 | 2,200 |
| 2.4 | 0 | 1,469 | 2,186 |
| 3.0 | 0 | 1,444 | 2,166 |
| 3.6 | 0 | 1,420 | 2,140 |
| 4.2 | 0 | 1,406 | 2,121 |

We kept the threshold at `3.0`. When we varied frequency and decay time, 52 of 22,820 valid interference tests caused a request.
Sustained tones caused 12 requests. Decaying signals with multiple frequencies caused 40. Another 700 tests had no active reference.
The detector missed the first phrase in 956 simulated conditions. In 178, multiple peaks did not persist. The other 778 failed the historical pre-`84c1779` `8 ms` six-step checks.
Use these results to compare thresholds. A measured far-field recall rate still requires independent recordings with an external speaker.

With the threshold fixed at `3.0`, we repeated the 2,400 single-utterance simulations on five different playback recordings.
The detector identified 1,607 cases within the first phrase and 2,211 within the full utterance.
For playback alone, we tested 128 starting positions per recording.
All 640 positions had an active loopback signal and none caused a request.
The test tool also inserted pauses of 500 ms and 700 ms between the same two speech segments.
Neither version clipped in 2,385 cases.
Both versions detected 1,781 of these cases during the first segment.
The complete samples yielded 2,216 and 2,262 detections, respectively.
The first segments were identical, so do not add their detection counts.

### Playback tests with live microphones on another BigSmart

The tests used COM8 and new speech samples.
After the initial flash, subsequent updates kept the Recovery image and network settings on that device.
The first test used firmware that only counted candidates.
The tool switched to the live microphones after playback started.
Each trial included checks of the event order on the board and the session record on the server.

| Volume | Trials | Active loopback windows | Candidates | False interrupts on the board | False interrupts on the server | Attenuated frames / written frames |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 90 | 30 | 34,027 | 0 | 0 | 0 | 0 / 9,679 |
| 100 | 30 | 39,297 | 0 | 0 | 0 | 0 / 10,477 |

The 60 trials had no write errors.
The minimum free space was 16,483 B for internal memory and 16,479 B for DMA memory.
The largest free block in each pool stayed at or above 17,408 B.
In six trials on the same board, the baseline firmware had minimum free space of 16,047 B and 16,043 B, respectively.
The largest free block in each pool was 16,384 B.
All six baseline trials had an early interruption and a shorter playback time.
All 47 AFE input delays ended at least 7.18 seconds before playback started.
During playback, there were no input delays or AFE resynchronizations.

The 61,104 input blocks took about 262 µs each on average, including interrupts and scheduling.
Of those blocks, 16,361 took at least 350 µs.
A separate timing build used the same dual-microphone code in six earlier trials.
The hardware counter recorded no interrupts during 4,957 blocks.
For those blocks, CPU time averaged 230.2 µs and reached 598 µs.
Of these, 1,090 took at least 350 µs.
The code did not meet the time limit for each block.

### Paired tests of the playback gain

We tested both attenuation settings at volumes 90 and 100.
Measurements of the `MIC3` loopback signal showed a steady attenuation within 0.01 dB of each target.
The attack time constant ranged from 14.95 to 15.05 ms.
The release time constant ranged from 159.8 to 160.6 ms.

A diagnostic build added 3,115 ms of speech to both live microphone signals and kept the loopback signal intact.
Speech started 1,200, 1,450, 1,750, or 1,950 ms after playback began.
Each microphone led the other by three samples in one of two test directions.
We rotated the three gain settings for each combination of volume, start time and direction.
We used the original speech amplitude and half that amplitude.
The board played the reply and requested a follow-up over the network.
The reply audio and ambient noise could vary between trials.

The board had to interrupt playback exactly once within 3,115 ms of speech onset.
The server could not interrupt first.
Both turns needed a transcript and the follow-up had to finish on the same connection.
The latency calculation only used trials with complete timing and follow-up records.
The transcript comparison included every trial and ignored punctuation and spaces.

| Simulated speech amplitude | Target gain | Passed | Trials with attenuation | Median interrupt latency | Exact transcript matches |
| --- | ---: | ---: | ---: | ---: | ---: |
| Original | 0 dB | 16/16 | 0 | 636.0 ms | 16/16 |
| Original | −6 dB | 15/16 | 13 | 647.7 ms | 11/16 |
| Original | −9 dB | 16/16 | 13 | 662.1 ms | 15/16 |
| Half | 0 dB | 15/16 | 0 | 1,198.6 ms | 5/16 |
| Half | −6 dB | 15/16 | 12 | 1,146.5 ms | 9/16 |
| Half | −9 dB | 16/16 | 13 | 1,179.2 ms | 3/16 |

In one trial at the original amplitude and −6 dB, the board interrupted playback.
An I²C operation timed out while the board set the volume after it reopened the output.
The follow-up did not play.
This event alone cannot link the timeout to the attenuation setting.
The serial tool checks for codec control errors and PCM write errors in each trial.

At half amplitude, the server stopped playback first in one trial at 0 dB and one at −6 dB.
Both trials lacked the second turn record.
We could not determine whether the transcript was empty.
We counted both trials as failures.

We gave priority to timely interruption and follow-up on the same connection.
We selected −9 dB for further tests because it passed 32 of 32 trials.
The detector issued a request during the first phrase in 26 trials.
The board reduced the gain in 26 trials.
For each matched pair, we subtracted the latency at 0 dB from the latency at −9 dB.
The median difference was +10.0 ms at the original amplitude and −64.6 ms at half amplitude.
We tested each condition only once.
These results cannot establish a consistent decrease in latency.

At half amplitude, the first five characters matched the prompt in 10 of 16 trials at −6 dB and 3 of 16 trials at −9 dB.
All follow-ups finished at −9 dB, but some transcripts had omissions or errors.
The simulations do not replace tests with an external loudspeaker or a person speaking during playback.

### Tests of the signed candidate on COM8

We used the production configuration with a development signature and a target gain of −9 dB.
We kept the NVS contents and the Recovery for this board. The board passed all nine startup checks.
We regenerated the speech samples for these tests. For playback-only trials, the tool switched to the physical microphones when playback started.
For USB trials, the tool supplied a single sentence or two phrases with a 500 ms or 700 ms pause.

| Input | Volume | Passed | Local interruptions | Server interruptions | Follow-ups on the same connection | Attenuated frames / frames written |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Playback only | 90 | 30/30 | 0 | 0 | — | 0 / 10,125 |
| Playback only | 100 | 30/30 | 0 | 0 | — | 0 / 10,425 |
| USB single sentence | 90 | 2/2 | 2 | 0 | 2 | 0 / 409 |
| USB 500 ms | 90 | 2/2 | 2 | 0 | 2 | 0 / 403 |
| USB 700 ms | 90 | 2/2 | 2 | 0 | 2 | 0 / 421 |
| USB single sentence | 100 | 2/2 | 2 | 0 | 2 | 0 / 413 |
| USB 500 ms | 100 | 2/2 | 2 | 0 | 2 | 0 / 402 |
| USB 700 ms | 100 | 2/2 | 2 | 0 | 2 | 0 / 456 |

Across 72 trials, the largest free blocks in internal and DMA memory were both at least 17,408 B.
The detector processed 61,937 playback-only blocks. Elapsed time reached or exceeded 350 µs for 21,127 blocks.
The longest block took 17,495 µs, including interrupts and scheduling.
The detector issued no requests during playback-only trials.
The board wrote 20,550 frames across both volumes and reduced the gain on zero frames.
All 37 AFE input waits ended at least 7.36 seconds before playback.
All 72 trials had transcripts. The playback queue never filled up. We saw no codec control errors or PCM write failures.
In 11 of 12 USB interruptions, the transcript matched the prompt exactly.
At volume 100, one transcript omitted the first five characters of the prompt with a 700 ms pause.
The board still completed the follow-up on the same connection.

The same firmware then passed all three camera software smoke tests.
The median drop in internal heap was 0 B.
The serial log contained 10 warnings about default settings, the shared bus and card timing. It contained no errors.
We verified that the computer output and the board volume were both at 80.

This computer had no working loudspeaker.
We could not run the 16 external loudspeaker trials or live speech tests at 0.5 m and 1.5 m.
We still need to measure first-phrase recall with a real external source and complete the 88 trials.

### Live loudspeaker and CPU acceptance on COM6, 2026-12-30

The optimized `2-hop / 20 ms` architecture completed real-loudspeaker waveform calibration, paired attenuation selection, and signed candidate verification on `COM6`.
We recorded `12` five-channel captures at volumes 90 and 100 (`6` pure-playback and `6` desktop-loudspeaker double-talk captures).
Scanning five innovation thresholds (`1.8` to `4.2`) with `tools/score_dual_mic.py` produced `0/4` false triggers across every threshold.
Threshold `3.0` retained a first-phrase hit while higher thresholds dropped to zero, so we kept `3.0`.
We concatenated pure-playback captures into `24 s` streams and ran `80` evenly spaced phase shifts across one `160`-sample hop (`64` minutes total).
Branch 1 (`spatial >= 15` and `low_count >= 10`) peaked at `0.00`.
Branch 2 (`spatial >= 1` and `low_count >= 2`) peaked at `48.75` at volume 90 and `48.00` at volume 100.
Raising the Branch 2 threshold from `48` to `56` yielded `0/80` false triggers at both volumes while retaining `45/48` simulated double-talk detections and the recorded speaker hit.

Paired live desktop-loudspeaker trials (`8` trials per volume, `16` total per depth) compared `−6 dB` against `−9 dB`:

| Target attenuation | Passed trials | Same-session replies | Volume 90 median latency | Volume 100 median latency | Codec errors | `cpu_ge_350us` |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| −6 dB | 16/16 | 16/16 | 1,281 ms | 1,344 ms | 0 | 0 (max 269 µs) |
| −9 dB | 16/16 | 16/16 | 1,235 ms | 1,391 ms | 0 | 0 (max 262 µs) |

Both settings achieved `16/16` local barge-in and follow-up replies with zero codec errors.
We selected `−9 dB` to match the `RODAKOS_VOICE_DUCK_DB=9` default, keep faster volume-90 median latency, and provide stronger attenuation for weaker far-field speech.

We flashed the final development-signed production package `20261230-194647` (`ota-20261230-pr134-rc2-duck9`, version `0.1.7`, `rodakos.bin` `7,692,352 B`, SHA-256 `06138381b971f7b70c848f761467eb349a5798335ed381cf6eefcdcf3a190aec`) incrementally onto `COM6`.
It reused immutable Recovery (`338,864 B`, SHA-256 `5c82add6004da4f629f029dc2699fbaae9050952726f262d3ba008145e657919`) and passed all nine startup checks.
Three `voice_diag dual_mic_bench` runs measured `state_bytes=4,608`, warm mean `211 µs` (max `212–218 µs`), cold mean `211–212 µs` (max `213–216 µs`), and `cpu_ge_350us = 0`.

| Input | Volume | Trials | Dual-mic candidates / attenuated | Local interruptions | Server interruptions | Same-session replies | `cpu_ge_350us` (max µs) |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Live-mic pure playback | 90 | 30 | 0 / 0 (20,203 windows) | 2 (room sound / edge `AFE VAD`) | 0 | — | 0 (271) |
| Live-mic pure playback | 100 | 30 | 0 / 0 (22,789 windows) | 0 | 0 | — | 0 (267) |
| USB single, 500 ms, and 700 ms | 90 | 6 | 0 / 0 | 6/6 | 0 | 6/6 | 0 (258) |
| USB single, 500 ms, and 700 ms | 100 | 6 | 0 / 0 | 6/6 | 0 | 6/6 | 0 (263) |
| Desktop speaker (`speaker_double_talk.wav`) | 90 | 8 | 0 / 0 | 8/8 (median 1,156 ms) | 0 | 8/8 | 0 (256) |
| Desktop speaker (`speaker_double_talk.wav`) | 100 | 8 | 0 / 0 | 8/8 (median 1,047 ms) | 0 | 7/8 (14 s window), 8/8 retest (22 s window, median 1,031 ms) | 0 (258) |

Across all `88` fresh-boot voice trials (`41,489` interrupt-free PMU blocks), CPU time averaged `145.3 µs` and peaked at `271 µs`, with `cpu_ge_350us = 0`.
Maximum instruction and data stall durations were `23 µs` and `22 µs`, respectively.
All `88` trials had zero codec control or write errors, and `internal_largest` and `dma_largest` stayed at or above `12,288 B` (`internal_min = 12,039 B`, `dma_min = 12,035 B`).
A subsequent 3-cycle `tools/run_serial_camera_smoke.py` run passed `3/3` with `0 B` median internal heap drop, `0` errors, idle `internal_free >= 42,163 B`, and `internal_largest = 12,288 B`.
Volume returned to `80` after testing.

This batch and the silent post-review check (`20261231-005235`, `ota-20261230-pr134-rc4-codex-duck9`, `rodakos.bin` `7,694,608 B`, SHA-256 `dcd907bd958ff7a4f19ef8b26be5358123cbb565fdad1f0de666e8dcc8020960`, reusing the same immutable Recovery) record four explicit boundaries:

- **Volume-90 pure-playback `AFE VAD` edge (open)**: Dual-mic sidechannel produced `0` candidates and `0` attenuated frames across all pure-playback runs (`60` initial plus `30` quiet-room retest). Volume 100 passed `30/30` with zero interruptions. The existing `#110` `3,000,000` input threshold and confirmation durations stay unchanged, while this PR adds `HeadroomEvidencePower()` to filter low-frequency evidence power during stable headroom playback. Volume 90 logged `2/30` local `AFE VAD` triggers initially (including one room-noise event) and `1/30` in the quiet-room retest (`input_power=2,874,215` near `3,000,000`, plus one follow-up `turn_id=2` after a completed reply). This playback gate remains open pending root-cause fix or maintainer waiver.
- **Post-Camera `HotWorkspace` DRAM split check**: Package `rc4` passed all nine startup checks, and ELF disassembly verified IRAM residency for every hot function with zero external Flash calls. Before Camera, three `voice_diag dual_mic_bench` runs measured `state_bytes=3,920`, `in_dram=true`, `hot_in_dram=true`, `evidence_hops=124`, `candidates=1`, warm max `262–268 µs`, cold max `250–255 µs`, and `cpu_ge_350us = 0`. After one `tools/run_serial_camera_smoke.py` cycle (`0` errors, `internal_largest = 12,288 B`), three `dual_mic_bench` runs measured `in_dram=false`, `hot_in_dram=true`, `evidence_hops=124`, `candidates=1`, warm max `259–265 µs`, cold max `268–270 µs`, and `cpu_ge_350us = 0`. That lowers the post-Camera cold peak from `354–408 µs` to `< 270 µs` while keeping the largest internal block at `>= 12 KiB`. Audible playback retests and live post-Camera WebSocket checks on `rc4` remain for daytime testing.
- **Stage B trimming verification**: Separate builds confirmed that `CONFIG_RODAKOS_VOICE_DUAL_MIC_DUCK=n` excludes `voice_dual_mic_sidechannel.cc` and all `VoiceDualMicSidechannel::` symbols. Enabling it links zero external `dsps_dotprod` references with zero `dependencies.lock` drift.
- **Waived live human double-talk**: By explicit maintainer agreement, we waived `0.5 m` and `1.5 m` live human double-talk trials for this pass. They remain an open acoustic qualification item.

## Acceptance Boundary

Host tests cover barge-in windowing, `vad:end` ownership, playback epochs, stale audio rejection, PCM continuity across AFE fetch timeouts, and session cleanup. Hardware qualification covers the following requirements.

- Zero false interruptions during controlled silent-room TTS playback.
- Proper microphone and reference gain stepping with zero reference clipping.
- Complete post-barge-in utterance capture including trailing syllables.
- Repeated same-session barge-ins without opening a second WebSocket or resetting.
- Clean return to local wake monitoring after `session.end`, timeout, or transport error.
- Controlled human talker testing across quiet, overlapping speech, fan/ambient noise, and reverberation.

USB injection checks the software lifecycle. Acoustic qualification requires a live microphone.
