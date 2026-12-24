# Voice AEC and barge-in integration

RodakOS keeps the microphone path active while assistant TTS is playing. The
BigSmart audio path uses the ES7210/ES8311 loopback reference, ESP-SR AFE, and
WebRTC VAD to decide whether a speaking-time interruption is real. The wire
messages and stale-result rules are defined in the
[realtime voice v1 contract](rodak-realtime-voice-contract-v1.md).

## Device path

The BigSmart ES7210 exposes four 16 kHz TDM slots. The board wiring maps the
physical microphones as follows:

- physical `MIC1` is `ADC_MIC2P/N`.
- physical `MIC2` is `ADC_MIC1P/N`.
- `MIC3` is the ES8311 speaker loopback and is the AEC reference.

The conversation frontend (`rodakos_modules/rodakos_voice/phone_os/voice_audio_frontend.cc`) reads
the four-channel stream from `AudioCodecInput`
(`rodakos_modules/rodakos_audio/rodakos_adapters/audio_codec_input.cc`), selects the active
microphone and retains the loopback reference as `M/R`, then passes it to ESP-SR AFE with
`AEC_MODE_VOIP_HIGH_PERF` and WebRTC VAD (`VAD_MODE_0`). Recorder uses its own input ownership and the default uniform
gain profile. Conversation and wake capture step `MIC3` reference gain by system
output volume (`0–68`: 9 dB / `±24,576` trip; `69–81`: 6 dB / `±17,398`;
`82–93`: 3 dB / `±12,317`; `94–100`: 0 dB / `±8,720`, applied only when
`AudioCodecInput::is_tdm_4slot_ == true` so ESP32-P4 2-slot ES8311 capture is
untouched). Either four `MIC3` samples beyond the active volume-band threshold OR two
main-microphone peaks at/beyond `±30,000` with sustained reference energy (`≥ 1024²`)
enter first-stage `24 dB` microphone headroom (`0 dB` reference) for conversation;
conversation playback keeps `24 dB` latched across 1–2 s inter-clause TTS pauses so
the linear AEC echo path does not toggle `24 -> 30 -> 24 dB` mid-reply, while
wake monitoring adds a second `18 dB` stage under persistent main-mic overload.
`VoiceInputPowerHistory` normalizes settled 24 dB reads to the 30 dB power scale on
ingest and scales once to the target frame's gain, while `VoicePcmAssembler` marks
`gain_transition` across the 64 ms RX DMA settling window plus 200 ms AFE delay (or
mixed-gain sub-chunks) so transitional frames continue normal Opus/VAD uplink without
confirming local barge-in. Wake monitoring runs its synchronous canceller in front of
MultiNet, described in [wake word evaluation](voice-wake-evaluation.md#wake-frontend-aec-and-agc).

Fetched PCM, including silence, is the continuous Opus uplink source. Frames
carry sample-weighted VAD metadata and a sample-clock timestamp. The service
does not append AFE `vad_cache` samples because those onset samples already
exist in the continuous stream.

The sample clock is anchored at the first fetch. When a later fetch shows that a
timestamp would be later than the fetch time, the anchor moves back. Before this
correction, a late first fetch put most frames 30–85 ms in the future for the
whole session. Barge-in rejects frames more than 30 ms ahead of the device
clock, so in most sessions no frame could reach it.

## Interruption policy

After actual playback starts, `VoiceBargeInPolicy`
(`rodakos_modules/rodakos_voice/phone_os/voice_barge_in_policy.h`) ignores the first 400 ms,
while AEC is still adapting to the new reply. It then requires at least 180 ms
of fresh VAD silence to arm. The normal confirmation run lasts at least
360 ms, with a 240 ms fast path for measured clear speech at 24 dB. Within
the most recent 360 ms, at least 180 ms must pass both energy gates:

- DC-removed AFE output RMS of at least 256 at 30 dB or 128 at 24 dB.
- A microphone-to-AFE power ratio of at most 32× for weak output. Strong output
  uses the limits below. The input is the loudest gain-consistent microphone
  power over the last 200 ms, with a −3 dB / −6 dB decay tail across 200–320 ms.
  Unknown input power skips the ratio check.

| Microphone gain | Strong RMS | Strong ratio limit | Loud residual (both conditions) | Deep residual |
| --- | ---: | ---: | --- | --- |
| 30 dB | ≥512 | 96× | input ≥16,777,216 and ratio ≥8× | ratio ≥48× and PCM power <1,048,576 |
| 24 dB | ≥256 | 64× | input ≥3,000,000 and ratio ≥5× | ratio ≥48× at any PCM power |

Weak output at ≥16× is also residual. At 24 dB, deep frames only count
toward a full 360 ms of passing evidence. Non-deep residual frames require
300 ms independently (5 of 6 frames) to block four-frame Vol 100 nonlinear
harmonic bursts, while a window containing clear speech requires 180 ms.
At 24 dB a run can confirm at 240 ms with 180 ms of measured clear
evidence (passes both gates, known input power, no residual classification).
Only frames **after** initial arming can enter the pre-onset buffer.
It retains the latest contiguous suffix of measured clear, VAD-negative
frames at settled 24 dB, limited to two whole frames and 120 ms total.
The prefix contributes neither duration nor energy until a VAD-positive
frame in the same run independently passes as measured clear. A quiet
first speech frame can therefore wait for a later clear frame. A new
silence dip, invalid VAD, capture gap or gain transition drops a pending
prefix. Only frames still in the 360 ms window count.

Once the initial post-grace silence has armed the policy, a brief `<180 ms`
VAD silence dip clears the current speech run and evidence without disarming
the policy for an immediately following 24 dB utterance. A short confirmation skips
any deep prefix when choosing the onset. At 30 dB, all passing frames count
toward 180 ms with a clear frame, 240 ms with only residual frames, or 360 ms
if all are deep, and `<180 ms` silence dips still require 180 ms silence
rearm. Gain transitions contribute no evidence and cannot confirm a local
interruption. PCM uplink continues.

Short noise, invalid VAD, missing frames, and stale queued PCM do not trigger an
interruption. A VAD silence frame ends the run and clears the energy evidence.
A speech frame that fails a gate does not end the run, because speech energy
dips between syllables.

Each `output.stop` logs
`Barge-in gate stats: vad_speech_ms=… quiet_rejected_ms=… echo_rejected_ms=…`,
and `AFE VAD confirmed:` adds `input_power` and the same counters.

### Hardware calibration (BigSmart, 2026-11-24)

These values come from serial tests on one BigSmart at volume 40, with the
device speaker playing real TTS from a local Rodak. The tests used
`tools/run_serial_voice_test.py`. Injected speech came from `--barge-in`.
Echo-only sessions came from `--live-mic-playback` with a quiet room. No human
spoke during the tests.

| Signal after AEC+NS | Measured |
| ------------------- | -------- |
| Injected speech, input/output ratio of loud speech frames | 4–29 dB, median 12 dB |
| Injected speech, frames passing both gates in a VAD run | 3–4 of 6 frames per 360 ms |
| Echo only, longest VAD speech run | 480 ms |
| Echo only, frames passing both gates at −15 dB | at most 1 per run |

| Rule on hardware | Injected interruptions detected | Echo-only false interruptions |
| ---------------- | -------------------------------- | ----------------------------- |
| Every frame passes, −9 dB (first #57 version) | 0 of 5 | 0 of 7 |
| 180 ms in window, −12 dB | 6 of 9 | not run |
| 180 ms in window, −15 dB (current) | 9 of 10 | 0 of 6 |

In the one missed run, the VAD labelled no frame as speech during the replay, so
no energy gate was reached. In the echo-only runs at −15 dB, the VAD labelled
1.3–2.0 s of each reply as speech. The quiet gate rejected 87–100 % of that time
and the echo gate rejected the rest.

The calibration does not cover a human talker, other volumes, or other rooms.

While the ES8311 loopback carries playback (mean square above 1024, about
−60 dBFS) and for 1 s after it, `VoiceMicSelector` does not switch between MIC1
and MIC2. A switch would change the echo path under a converged AEC.

When the policy detects speech, the service:

1. sends `vad` with `state: "start"`, source `esp-sr`, a positive sequence, and
   the current playback epoch when the negotiated strategy permits device VAD.
2. sends `playback.abort` with `reason: "vad_detected"` on the same session and
   epoch.
3. closes the local decoder and DAC output, while retaining the WebSocket,
   recorder, AFE, and Opus uplink.
4. rejects late TTS frames until the next `output.start`.
5. sends one matching `vad` `state: "end"` after 600 ms of fresh silence, so a
   pause between words does not end the utterance.

The tagged interruption does not call the local wake service and does not open a
second session or send a new `input.start`. Manual wake interruption uses
`reason: "wake-word"` and follows the normal same-session input restart. A
pending VAD end owns its original sequence and epoch until cleanup, so a later
local event cannot overwrite it.

`features.device_vad_epoch: 1` in `session.open` advertises that the device can
correlate VAD and playback epochs. If the server selects
`server-authoritative`, the device continues uploading audio but suppresses
device VAD control events. `hybrid-fallback` permits device boundaries when
server-side boundaries do not arrive.

Status (2026-10-24, COM3): the uplink no longer falls behind during playback. Two causes were
fixed. Reply playback moved to its own task, and the capture loop no longer sleeps one tick after
each full read. Before the second fix, the I2S RX ring overflowed and the uplink frame age reached
about 4.7 s after 70 s of playback. The frame age now stays at 0 ms. Server-side barge-in works.
On that October build, device-side barge-in rarely met the energy gate after AEC/NS.
The November calibration above records the later windowed policy and device results.

## Audio ownership and memory

The assistant owns the ADC with priority 30 through
`voice-conversation-frontend`. Wake monitoring uses priority 10 and Recorder
uses priority 20. `StopRecorderForPlayback()` is intentionally a no-op: keeping
capture alive is required for AEC/VAD barge-in and preserves pre-roll while a
reply is playing.

AFE capture/fetch work and the cleanup path use PSRAM where the ESP-SR and
WebSocket components permit it. Provisioning and wake notification keep their
internal stacks because they access NVS. The MQTT worker reserves a separate
8 KiB internal stack. Its resource notes are in
[MQTT worker resources](mqtt-ota-sd-recovery.md#mqtt-worker-resources).

The wake-to-cloud recorder retains the newest 80 frames, about 4.8 seconds at
60 ms per frame. If DNS/TLS/WebSocket setup exceeds that window, the recorder
discards the oldest frames.

## USB diagnostics

The local `RODAK_VOICE_TEST_V1` fixture exercises the AFE/Opus/WebSocket/TTS
lifecycle without changing settings:

```text
audio_begin <sample_count>
audio_chunk <sample_offset> <PCM16LE_hex>
wake
stop
audio_clear
```

The fixture stores input in PSRAM, accepts at most 256 samples per sequential
upload chunk, and is limited to ten seconds. It replaces only microphone input.
the electrical reference remains connected. It checks transport, lifecycle,
playback gating, repeated cleanup, and Rodak event correlation. It cannot prove
real-person wake accuracy, echo attenuation, double-talk performance, or room
noise rejection.

For acoustic capture, use the diagnostic commands below. Send each command on
the serial console with the `RODAK_VOICE_TEST_V1 ` prefix. The device replies
with `RODAK_AEC_DATA {...}` lines and then one
`RODAK_VOICE_TEST_RESULT {"ok":...}` line:

```text
aec_arm <milliseconds>
aec_stop
aec_status
aec_read <channel> <sample-offset> <sample-count>
aec_clear
```

Capture is limited to six seconds of four-channel TDM plus AFE output in PSRAM.
Readback is available only after capture stops and is limited to 256 samples per
request. These samples are not hardware-synchronised timestamps and do not by
themselves establish ERLE.

`tools/capture_aec_diagnostics.py` runs this sequence. It waits for playback,
arms a capture, reads every channel back and writes one WAV per channel plus
`metadata.json`. `tools/analyze_aec_diagnostics.py <directory>` then reports
levels, clipping and lag correlation against the `tdm-slot-1` reference. Its
output is a diagnostic, not an acoustic acceptance score.

```powershell
python tools/capture_aec_diagnostics.py --port COM3 --output build/logs/aec-<stamp>
python tools/analyze_aec_diagnostics.py build/logs/aec-<stamp>
```

## Live microphone volume sweep on BigSmart, 2026-11-25

For [issue #63](https://github.com/rymcu/rodakos/issues/63), one BigSmart running
0.1.5 on COM4 made three ordinary Rodak voice requests at each volume. Every trial
started with the same injected recording requesting a one-minute story. At the first
playback marker the harness sent `audio_live` to restore the physical microphones.
It injected no barge-in speech. Rodak generated a new story for each trial. The
reported and desired volumes matched before and after every trial.

| Volume | Replies completed | Device AFE abort | Rodak ASR interruption |
| ---: | ---: | ---: | ---: |
| 60 | 3/3 | 0/3 | 0/3 |
| 80 | 1/3 | 0/3 | 2/3 at 15.10 s and 23.08 s |
| 100 | 1/3 | 1/3 at 3.72 s | 1/3 at 2.30 s |

Times are relative to the device playback-start marker. For Rodak ASR interruptions
the endpoint is the device's playback statistics line. In all three server-side
cases the server interrupted playback after its ASR recognized the transcript “嗯嗯”. The device returned to follow-up listening in these cases too.
Completed replies were checked against the number of TTS segments sent by Rodak
and the number of packets received by the device.

At volume 100, trial 3, the device detected local VAD at 3.65 s
(`frame_age_ms=52`, `pcm_power=206001`, `input_power=182884`). At 3.72 s it
logged `TTS interrupted`, `vad_sent=yes`, `abort_sent=yes`, `source=esp-sr`.
Rodak recorded receipt of `playback.abort` with reason `vad_detected` for the same
session. The harness sent its cleanup stop only after this event. Issue #63 used
IntelliConnect and reported `vad_sent=suppressed`. Both captures show a device
abort. This sweep did not independently record room sound or isolate acoustic echo.
The board's reported and desired volumes returned to 30 after the last trial.

### High-level capture and delayed AFE input-power comparison

Package `20261125-193609` was built from `e7f924c` with the ADC headroom and input-power
history changes (0.1.5, app SHA-256
`ba8716079b910d993ed3525c37857f12c459c1e335fe0aaece8c23a652215e40`). A six-second
stock capture at volume 100 had 5.67% of MIC3 reference samples and 0.77% of the selected
microphone samples at or beyond ±32,760. A six-second capture on the final build measured
0.057% and 0.143%, respectively. Each capture contained 96,000 samples per channel,
no recorded discontinuities and no mic switch. They used different generated stories.

The stock capture's microphone and AFE RMS envelopes correlated most strongly at roughly
140 ms of delay (10 ms blocks). The old four-read, 80 ms peak could therefore compare an
echo with the quieter input *after* the corresponding speaker burst. In one 60 ms slice
the AFE power was 1,932,486, the recent 80 ms raw peak was 1,532,522, and the 200 ms peak
was 415,736,931. The wider history rejects this residual with the existing power ratio.
It resets at session stop and AFE buffer resynchronization.

| Volume | Complete replies on fixed build | Device AFE aborts | Server ASR interruptions | Injected speech interrupted and next reply finished |
| ---: | ---: | ---: | ---: | ---: |
| 60 | 3/3 | 0 | 0 | 1/1 |
| 80 | 5/5 | 0 | 0 | 1/1 |
| 100 | 6/6 | 0 | 0 | 1/1 |

The 14 physical-microphone trials used the same request as the stock sweep. Rodak's
completed segment packet totals matched device reception, and the codec reported zero
write failures. One volume-80 reply lasted only 2.76 s. Four other volume-80 replies lasted
39–47 s. At volume 100 the six trials lasted 29–70 s. The separate interruption trials
injected speech during playback and checked local confirmation, `playback.abort`, VAD end,
the next playback epoch, and natural return to follow-up. An initial fixed 12 s observation
ended before the next story finished. The table uses the later natural-completion checks.
Physical double-talk with a human and other rooms remains open.

The board finished on the development-signed production-flavor package with reported and
desired volume restored to 30. Recovery handoff, local OTA confirmation and Home startup
passed after flashing.

## High-volume AEC and ducking acceptance on BigSmart, 2026-12-22

One BigSmart on `COM6` (device `4de63b8e-3ceb-4fac-bca4-df5c84c33fd7`) ran the
high-volume conversation stability, multi-clause barge-in, and concurrent
ES8311/GT911 I2C stress suites on development-signed production-flavor package
`20261222-165908` (`ota-20261222-aec-r11`, version `0.1.7`, `rodakos.bin`
`7,735,504 B`, app SHA-256
`8721f10730f867ff9270a0a52cdaaf8f35871d02eb45af487b8f30eaa24474bf`, immutable
Recovery SHA-256
`5c82add6004da4f629f029dc2699fbaae9050952726f262d3ba008145e657919`).

### Live-microphone conversation stability

Each trial triggered a multi-clause Rodak TTS reply (`barge_count.wav`), called
`audio_live` at the first `Playback started` marker so physical `MIC1`/`MIC2`
picked up the full acoustic box echo in an open room, and recorded completion,
`24 dB` headroom latching, and codec write health:

| Volume | Completed without device AFE self-interruption | Device AFE self-interruptions | Rodak server `"嗯嗯"` (`output.stop`) aborts | Entered 24 dB headroom | Codec write failures |
| ---: | ---: | ---: | ---: | ---: | ---: |
| 90 | 9/10 (90.0% device-side; 7/10 end-to-end; 30/30 device-side on `r7`) | 1 | 2/10 (`0` logged on device; see `rymcu/rodak#408`) | 10/10 | 0 |
| 100 | 28/30 (93.3% device-side; 16/30 end-to-end; 29/30 device-side on `r10`) | 2 (at 27.32 s and 7.22 s) | 12/30 (`0` logged on device; see `rymcu/rodak#408`) | 30/30 | 0 |

Latching `24 dB` across inter-clause TTS pauses eliminated mid-reply
`24 -> 30 -> 24 dB` device-side self-interruptions. Cross-checking Rodak's
`server-device.ndjson` showed that while the device logged `0` server aborts
(because `VoiceAssistantService` currently treats `output.stop` like a normal
playback end), Rodak's uncalibrated `sensevoice-preview-streaming` preview ASR
still hallucinated `"嗯嗯"` on `-41.4` to `-32.3 dBFS` residual echo peaks and
issued unendorsed `output.stop` aborts on `2/10` Vol 90 and `12/30` Vol 100
trials ([rymcu/rodak#408](https://github.com/rymcu/rodak/issues/408)). Extending
`VoiceInputPowerHistory` with a `200–320 ms` room-reverberation decay tail
eliminated late `>200 ms` post-burst reverb aborts (`pcm_power=18829` after
`input_power=366684`), while the two remaining open-room Vol 100 interruptions
occurred on a 27.3 s continuous reply (`pcm_power=76715`, `input_power=2411273`,
`31.4×` ratio just inside the `32×` boundary) and an open-room transient
(`pcm_power=350441`, `input_power=5778536`, `16.5×` ratio above the live
acoustic barge-in speech level). Two-and-a-half-second 4-channel diagnostic
captures measured `0` `MIC3` reference clips at `±32,760` (`0` dB stepped
reference gain at Vol 94–100) and `22.4–25.1 dB` main-to-AFE RMS reduction.

### Barge-in during high-volume playback

Using conversation-EOF diagnostic clip replacement after waking on `story.wav`
so every `barge_two_clause_700ms.wav` replay overlaps active TTS playback:

| Volume | Single-clause USB (`barge_single`) | Two-clause 500 ms pause (`barge_two_clause_500ms`) | Two-clause 700 ms pause (`barge_two_clause_700ms`, active overlap) | Live acoustic room speaker (`acoustic_room_single`) |
| ---: | ---: | ---: | ---: | ---: |
| 90 | 2/2 (`next_reply=2/2`) | 2/2 (`next_reply=2/2`) | 2/2 (`vad_ends=2`, `next_reply=2/2`) | 2/2 (`next_reply=2/2`) |
| 100 | 2/2 (`next_reply=2/2`) | 2/2 (`next_reply=2/2`) | 2/2 (`next_reply=1/2`; rep 1 hit `rymcu/rodak#408` `voice-turn-no-reply`) | 2/2 (`next_reply=2/2`) |

All 16/16 (`100%`) high-volume barge-in trials interrupted active TTS within a
single WebSocket session, emitted `playback.abort` (`reason: "vad_detected"`),
and re-armed local wake monitoring (`Always-on wake monitoring armed`).

### Concurrent diagnostic ducking and GT911 I2C stress

At Volume 100, `wake_echo 540 12 duck` ran one continuous `282,240 ms` playback
stream across **105/105** completed `Wake duck attack` / `Wake duck release`
cycles (`945` serialized ES8311 ceiling writes through `SetOutputVolumeCeiling`)
concurrently with cached GT911 touch polling (`19` `Touch poll alive` intervals,
`errors=0`):

- `output_lost_due_to_volume_write = 0`
- `i2c_error_count = 0`, `control_failures = 0`, `unapplied_attacks = 0`, `restore_failures = 0`
- Post-suite 3-cycle `tools/run_serial_camera_smoke.py` check after continuous
  voice/wake testing passed `3/3` camera open/preview/close recoveries
  (`internal_heap_median_drop = 0`, `internal_free_min = 45,247 B`,
  `internal_largest_min = 12,800 B`, `supervisor_stack_min_free = 5,992 B`,
  `error = 0`), and the device was restored to baseline Volume 80
  (`shadow=(80, 80, 567, 1)`).

**Evidence boundary**: These `2026-12-22` tests ran on a single BigSmart (`COM6`)
against live Rodak TTS and a calibrated desktop loudspeaker in one room.
Multi-board validation and live human talkers across multiple rooms/SNR tiers
remain open.

## High-volume counting regression (#110)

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
cannot confirm. The new loud-input threshold sits above the 2.32–2.52 million
far-field examples and below the 3.1 million echo samples. A 5× lower bound
includes the observed 5.5–7.7× low-attenuation bursts.

The following stress test holds VAD at speech after arming and runs the C++
policy at each of 960 possible sample offsets. Each run uses 13 frames starting
seven frames before AFE sample 78,400 (volume 90) or 64,023 (volume 100),
plus the offset. Reconstruct MIC1 peaks from DC-removed 320-sample reads ending
at or before the AFE frame end, with the normal 200/260/320 ms decay boundaries.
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
The playback path stays unchanged. Measuring acoustic distortion and perceived
loudness requires a speaker test with and without the filters. The enclosure
and amplifier contributions have not been isolated.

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

**The active-interruption gate remains open.** Outside the capture protocol,
two initial volume-90 trials with muted PC output were excluded. The first
two unmuted attempts at +1.2 s both missed. Starting 850 ms after the 24 dB
gain log gave 2/2 local interruptions with replies at 90 and 0/2 at 100.
The table below keeps a separate fixed-delay comparison with no recording,
using +1.2 s from the switch to live microphones. A miss ended the trial after
15 s. A server stop was counted separately and did not qualify as a local hit.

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
Camera smoke completed three preview/close cycles with zero errors and zero
median internal heap drop. Main-task health samples had at least 46,499 B
internal and 38,299 B DMA free. During Camera the MQTT task observed the
largest free block fall to 7,936 B for both heaps. Sampling does not establish
continuous peak usage. The final flash restored the exact mode-0
application above, with reported and desired volume both 80.

### Follow-up on missed room interruptions and empty ASR, 2026-12-23

On the same COM6 board, start a story, switch to live microphones at playback
start, arm a 5.5 s diagnostic capture about 220 ms later, then play
`barge_single.wav` on the PC speaker 1.2–1.95 s after playback start.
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
in the first playback matched the device power exactly. The policies made
the same decisions on all 13 traces, including identical confirmation and
onset times for the five local hits. Specific failures included:

- At volume 100, 120 ms of VAD silence cleared the evidence without satisfying
  the 180 ms rearm. The next run had PCM powers 70,691, 25,556 and 96,912
  against input 1,591,748. With a 120 ms rearm the middle frame still failed
  the weak 32× gate. Only 120 ms passed in the window.
- In another miss the policy was armed but only two residual frames passed
  together (120 ms of the required 240 ms). Even bypassing rearm at 24 dB
  offline did not recover any of the six trials missed by both sides. It
  advanced local detection in the two server-only trials. Do not relax rearm
  on this evidence.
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

Align the uplinks to the speaker clip by cross-correlation. At 1.75–2.00 s
of the clip, the failed sample had higher RMS (209 vs 38) but much lower
absolute correlation with the stimulus (0.018 vs 0.469, peak within ±90
samples). Exchange 500 ms between the recordings starting at 1.50 or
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
candidate and left the samples unchanged. B applied a linear 10 ms attack
to 25% amplitude (−12.04 dB), held for 1,000 ms, and extended the hold
on renewed evidence up to 1,600 ms from attack. Release took four playback
frames. New attacks were inhibited for 650 ms after the hold. The experiment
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
volume 100 pair 2 arm B. Its partial record was retained separately and
the arm repeated after reconnect, so this pair spans a board reset.

| Volume | Arm | Local triggers | Local within clip | Server only | Completed second reply | Empty ASR / recorded second ASR |
| ---: | --- | ---: | ---: | ---: | ---: | ---: |
| 90 | A | 9/12 | 8/12 | 0/12 | 4/12 | 1/8 |
| 90 | B | 9/12 | 9/12 | 1/12 | 8/12 | 0/10 |
| 100 | A | 5/12 | 5/12 | 0/12 | 1/12 | 0/3 |
| 100 | B | 8/12 | 7/12 | 1/12 | 5/12 | 1/7 |

The within-clip column is a post hoc timing check from the PC playback
command. One local trigger per arm fell outside that interval. Three A and
two B interruptions lacked a second ASR result. Both arms had one confirmed
empty transcript. Replaying the respective 5,260 ms and 2,920 ms inputs with
Chinese SenseVoice INT8 reproduced both empty results. No first playback
was counted as both a local and a server interruption.

Of the 24 pairs, 11 completed a second reply only with B and three only
with A. Local triggers favored B in six pairs and A in three. B requested
ducking in 23 trials, but only 15 attenuated a frame whose original PCM
peak exceeded 128. In nine of the 17 local hits that happened before
confirmation. Natural pauses and late cues limit attribution. In the matching
pure-playback counting controls, the stock `20261223-123246` package had 0/30
local self-interruptions at Vol 90 and 3/30 at Vol 100 (at +7.43 s, +11.95 s,
and +11.93 s, 0/60 server), while B
had 0/30 at each volume (interleaved A control 0/10, 0 server) but entered
ducking on 20/60 counting trials and attenuated non-quiet frames on 15/60.
The observed reply improvement warrants more testing, but these side effects
do not justify enabling ducking by default.

### 24 dB onset carryover, sticky arming, and 300 ms residual gate, 2026-12-23

Room traces and stock counting logs motivated three changes under 24 dB
headroom:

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

The initial implementation (`e16e550`) kept 30 dB behavior unchanged. At 24 dB it retained
armed state across `<180 ms` silence dips (still clearing `speech_ms_` and
evidence on every `vad=0`), carried two measured clear pre-onset frames
across a `vad=0 -> 1` edge, enabled the fast path and raised the pure-residual
threshold from 240 ms to 300 ms. The review follow-up below tightens when
those frames qualify.

Offline C++ ASan/UBSan replay of the updated policy passed 481/481 `app_model`
tests (including 44 policy tests), 4/4 `voice_identity_integration`, and
108/108 `voice_wake_service` tests. On recorded hardware traces it produced
0/960 false triggers across all six forced-speech echo sweeps (`v90_-2/0/+1`,
`v100_-2/0/+1`), preserved 960/960, 673/960, and 960/960 on the three saved
room captures, produced 0/8 on failure-study counting traces and 0/70 on the
`duck-ab` counting traces, and raised room recall from 5/13 to 8/13 on the
failure-study traces (recovering `tx03`, `tx05`, `tx08`; −120 to −180 ms on
`tx06`/`tx07`) and from 13/24 to 15/24 on `duck-ab` Arm A (median latency
1,751 ms vs 1,933 ms).

ESP-IDF 6.0.2 built signed BigSmart package `20261223-205835`
(`ota-20261223-voice110-v2`, `rodakos.bin` 7,663,728 B in 13,959,168 B `ota_0`,
app SHA-256 `5a83b338afe287a59bf204e8ea78f43ac95bf95683ebe914ab49fff0baf78871`,
immutable Recovery 338,864 B) and the Stage B trimmed target (`5,250,768 B`);
JPEG allocator and Camera teardown link audits passed in both builds. After
NVS-preserving flash on COM6, read-only partition/Recovery verification and
all 9/9 boot markers passed.

| COM6 suite (`20261223-205835`) | Volume 90 | Volume 100 |
| --- | --- | --- |
| Live-mic pure-playback counting (`barge_count.wav`) | 0/30 local, 0/30 server | 0/30 local, 0/30 server |
| USB barge-in (`single`, `500 ms`, `700 ms`, 2 reps each) | 6/6 local, 6/6 replies | 6/6 local, 6/6 replies |
| Live room speaker (`barge_single.wav`, 4 delays × 2) | 6/8 local, 3/8 replies (0 server-only) | 6/8 local, 3/8 replies (1 server-only) |

All 60 counting trials completed normally with zero codec write failures. In
the 16 live desktop-speaker trials, local recall rose to 12/16 (75.0%; 13/16
including one Vol 100 server abort) with four first-clause early interrupts at
1,012–1,219 ms (zero duplicate local/server counts). Server traces on the six
local hits that timed out before a second reply showed `VAD_START`,
`PLAYBACK_ABORT`, and `VAD_END` arriving cleanly on the server, which stopped
at `vad-interrupt-started` without running a second ASR turn. Post-voice
3-cycle Camera smoke passed 3/3 (`error = 0`, `internal_heap_median_drop = 0.0`,
`internal_free >= 45,363 B`, `dma_free >= 37,119 B`, `internal_largest >= 20,480 B`,
`supervisor_stack_min_free = 5,992 B`), and device volume returned to 80.
Controlled live-human 0.5 m and 1.5 m double-talk on COM6 remains open.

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
one marginal pass no longer confirm at 3,106 ms from playback start.
The next clear onset confirms at 3,706 ms, still within the stimulus.
Median stimulus-to-confirmation time changed from 1,751 to 1,753 ms in A
and remained 1,756 ms in B. The six forced-speech counting sweeps remained
at 0/960 each. The three room sweeps retained 960/960, 673/960 and 960/960.
The sweeps vary alignment within recordings and do not measure independent
trials. The historical ducking input does not enable ducking in this build.

#### COM6 retest with the reviewed changes

Seven new boundary cases cover initial arming, missing clear speech,
residual-only confirmation, mixed and 120 ms frames, replacement of a
pending prefix, the delayed second onset and a gain transition across
clock rollover. Six failed against `e16e550`. All 51 policy cases passed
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
The live stories and room input differed between batches, so the fixed-input
replay and live results must be interpreted separately. Room recall and
follow-up reliability remain open. The three-cycle post-voice Camera smoke
completed with zero errors and no median internal heap drop.

## Acceptance boundary

Host tests cover barge-in timing, VAD end ownership, playback epochs, stale
audio rejection, PCM continuity across AFE fetch timeouts, and cleanup. The
hardware gate must additionally demonstrate:

- no false interruption during controlled silent playback.
- proper microphone/reference gain and no reference clipping.
- complete speech capture after a barge-in, including the spoken tail.
- repeated same-session interruptions without a second WebSocket or reset.
- recovery to local wake monitoring after `session.end`, timeout, or error.
- a controlled real-person test with silence, speech overlap, fan/noise, and
  reverberation.

USB-injected protocol passes are lifecycle evidence only. They do not replace
the acoustic gate.
