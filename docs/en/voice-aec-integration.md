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
At 24 dB, VAD-positive frames during quiet reference (`input_power <= 200,000` and ratio `< 16×`) lower the minimum PCM power to `3,072`.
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
At 24 dB, the 180 ms non-deep threshold requires `< 8×` speech, 120 ms of clear speech, or a clear confirming frame.
Otherwise, mixed windows require 300 ms of non-deep evidence and a passing confirming frame.
A 240 ms run can trigger an early interruption with 180 ms of measured clear speech.
Each frame must pass both checks. Its input power must be known, and the frame must show no residual echo.

Sometimes only a few speech frames pass the energy checks after echo cancellation.
For this case, gain must stay at 24 dB while VAD reports continuous speech for at least 360 ms.
At least two measured clear speech frames in the last 360 ms must meet these conditions.

- Input power must be below 3,000,000 and the power ratio must be below 32×.
- These frames must total at least 120 ms. Frames with a ratio below 8× must contribute at least 60 ms.
- The current frame must meet the first condition. Prefix frames and gain transitions cannot contribute to these durations.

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
The first boot confirmed Recovery handoff and all nine main-system startup markers.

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
At volume 100, confirmations occurred at 1,275, 1,099, 1,705, 1,019, 1,970, and 986 ms, with 7/13 confirming in the first phrase.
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

## Acceptance Boundary

Host tests cover barge-in windowing, `vad:end` ownership, playback epochs, stale audio rejection, PCM continuity across AFE fetch timeouts, and session cleanup. Hardware qualification covers the following requirements.

- Zero false interruptions during controlled silent-room TTS playback.
- Proper microphone and reference gain stepping with zero reference clipping.
- Complete post-barge-in utterance capture including trailing syllables.
- Repeated same-session barge-ins without opening a second WebSocket or resetting.
- Clean return to local wake monitoring after `session.end`, timeout, or transport error.
- Controlled human talker testing across quiet, overlapping speech, fan/ambient noise, and reverberation.

USB injection checks the software lifecycle. Acoustic qualification requires a live microphone.
