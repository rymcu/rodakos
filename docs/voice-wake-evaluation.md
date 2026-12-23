# Wake Word Evaluation

This document records how RodakOS measures local wake recognition and the results that chose the
wake phrase, MultiNet model and detection window. The identity contract and shadow fields are in
[Rodak identity and wake word](voice-identity-wake-word.md).

## Method

The USB serial console accepts `RODAK_VOICE_TEST_V1 wake_eval <threshold_permille>
<lead_ms>[ <pinyin command>]`, next to the existing `wake` and `audio_*` voice diagnostics. It is
accepted only while wake monitoring is idle. It replays the uploaded diagnostic audio into the idle wake
recognizer in place of the microphone, after `lead_ms` of low dither. The device logs every match with its
MultiNet probability. No voice session opens. The device restores the threshold and command after it feeds the
clip and a 1.5 s tail, or when listening stops. A command that cannot be restored releases
the model, and the next re-arm rebuilds it from the active identity before it listens again.
Clips must be 16 kHz PCM16. The tool does not resample. A leading `+` sends the clip through the
wake frontend, and `~<db>~` mixes in the live microphone (see below).

`tools/run_wake_eval.py` uploads each `pos_*` / `neg_*` WAV clip and sweeps thresholds and lead
times. The lead time moves the phrase onset inside MultiNet's detection window. The evaluator
runs in real time: one trial takes the clip length plus lead plus tail.

```powershell
python tools\run_wake_eval.py --port COM3 --clips <dir> --log <file> --match '^pos_' `
  --thresholds 100,140,200 --leads 0,1000,2000 [--command "hai da ke"] [--gain-db -30]
```

The clips are TTS output from the three Windows OneCore zh-CN voices (Huihui, Kangkang,
Yaoyao) at speaking rates 0.8, 1.0 and 1.3. Negatives are near-miss phrases: 你好, 你好大哥,
你好打卡, 嗨大哥, 海达科技, 还打开吗, 大客户, 孩子大了, 打开空调 and 今天天气怎么样.

**Limits.** The injected signal skips the room, microphone, ES7210 gain and microphone selection,
and TTS speech is cleaner than real speech. These results compare phrases, models and window
handling on equal terms. They do not measure far-field recall or false accepts per hour. The
acoustic gates in [Rodak identity and wake word](voice-identity-wake-word.md#validation-gates)
remain open.

## Results

All results below were measured on 2026-10-22/23 on one BigSmart board, with a development-signed
`RODAKOS_RELEASE_TESTS` build flashed to `ota_0` only.

### Phrase choice: 你好达克 vs 嗨，达克 (MultiNet5, before window realignment)

| Command | Recall, onset 0 / 1 / 2 s | Near-miss false accepts (threshold 0.14) |
| --- | --- | --- |
| `ni hao da ke` | 9/9, 9/9, 1/9 | 你好大哥 3/3 (0.53–0.84), 你好打卡 3/3 (0.22–0.50) |
| `hai da ke` | 9/9, 9/9, 1/9 | 嗨大哥 3/3 (0.41–0.61), **海达科技 3/3 (0.98–0.99)** |

Thresholds 0.10, 0.14 and 0.20 gave the same recall within one trial. Matched probabilities on
target phrases were mostly above 0.9.

The two phrases have the same recall on clean speech. `hai da ke` is worse on false accepts: a
common word that contains it (海达科技) scores as high as the wake phrase itself, so no threshold can
reject it. Pinyin commands carry no tones, so `hai` also matches 还, 海, 孩 and 害. The near misses of
`ni hao da ke` score lower than true wakes and can be separated by raising the threshold if field
tests show false wakes. **RodakOS keeps 你好达克.**

### Detection window

MultiNet times out `kDetectionDurationMs` (3 s) after `clean()` and discards its buffered audio.
With the previous static window, a phrase that began 2 s into the window matched 1/9 times, against
9/9 at 0 s and 1 s. A phrase that starts at a random time therefore failed about one time in three
on top of every acoustic loss. In quiet rooms the window restarts after 400 ms of silence once it is
at least 1 s old. During continuous modulated playback (where syllable valleys prevent the quiet-room
silence ratio from holding for 400 ms), `TrackWakeWindowLocked` also realigns once the window is at
least 1.2 s old and 400 ms of continuous verified pure-echo frames (`MIC3` active, `≥ 6 dB` echo
attenuation, reference-normalized residual within pure-echo bounds, and no speech onset, gain switch,
or slow-frame fallback) have elapsed. `wake_eval` supports continuous multi-utterance periodic stream
phase sweeps (`<lead_ms>x<repeats>@<stride_ms>`, or `--continuous-repeats` / `--continuous-stride-ms`
in `tools/run_wake_eval.py`) without per-trial manual `clean()`.

With realignment, `ni hao da ke` matched 54/54 trials with onsets of 0, 0.5, 1, 1.5, 2 and 2.5 s,
and 36/36 (onsets 0, 1, 2 and 2.5 s) on the final build. The near-miss false accepts stayed at 6/30
(你好大哥 and 你好打卡 only), so realignment did not add false wakes on this set. The device then sat
idle in a quiet room for about 45 minutes without a wake. That is not a false-accept rate.

Attenuating the clips shows where recall drops off. Clip peaks start near −3 dBFS:

| Attenuation | Clip peak | Recall (MultiNet5, threshold 0.14) |
| --- | --- | --- |
| −20 dB | −26 to −23 dBFS | 18/18 |
| −30 dB | −36 to −33 dBFS | 18/18 |
| −36 dB | −42 to −39 dBFS | 15/18 |
| −42 dB | −48 to −45 dBFS | 8/18 |

Recall falls once speech peaks are below about −40 dBFS. The [wake frontend](#wake-frontend-aec-and-agc)
moves that edge down by a few dB.

### Model: MultiNet5 vs MultiNet7

| Model | Recall (`ni hao da ke`, onsets 0/1/2 s) | Matched probability | PSRAM free while listening |
| --- | --- | --- | --- |
| `mn5q8_cn` | 27/27 with realignment | mostly 0.95–0.99 | 2.64 MB |
| `mn7_cn` | 13/27 (threshold 0.14), 15/27 (0.10) | 0.10–0.66 | 2.10 MB |

Espressif publishes Chinese benchmarks for MultiNet5 and MultiNet6 only. MultiNet7 recognised the
target text on this set but with low confidence, and missed whole clips at every threshold. It
also costs about 0.54 MB more PSRAM and 0.47 MB more image. **RodakOS stays on `mn5q8_cn`.** The
frontend (`rodakos_modules/rodakos_voice/phone_os/voice_audio_frontend.cc`) accepts both models
because host tests checked their command-table ownership (see
[frontend identity tests](../tests/voice_audio_frontend_identity/README.md)), so a later model
change is a configuration change plus this evaluation.

### Wake frontend: AEC and AGC

`VoiceWakeFrontend` (`rodakos_modules/rodakos_voice/phone_os/voice_wake_frontend.cc`) runs ESP-SR
echo cancellation and WebRTC gain control on the capture task, in front of MultiNet. It is
synchronous: no extra task, ring buffer, or AFE output contract. The conversation AFE is unchanged.

- **AEC** (`afe_aec_create("MR", 2, AFE_TYPE_SR, AFE_MODE_LOW_COST)`, 64 ms filter length) uses the
  selected microphone and the volume-stepped ES8311 loopback in TDM slot 1 while playback is active
  (mean square above 1024, about −60 dBFS, plus 1 s hangover). Under
  `DualMicPolicy::kAdaptiveStrongEcho`, quiet sub-1,580-RMS tails (`< 2.5e6` mean square at `0 dB`
  `MIC3` headroom gain) stay on full-band 16 kHz ESP-SR AEC, whereas active Volume 60+ `24 dB`
  headroom playback (`~6.0e6+` mean square) or `18 dB` second-stage protection engages
  `WakeEchoFilter` (`wake_echo_filter.cc`): a delay-aligned ($D = 525$ samples, `kTaps = 64`,
  `kHbTaps = 12`) complementary dual-band canceller combining half-rate double-talk-protected
  dual-NLMS + coherence mask (`0–4 kHz`) with pre-NLMS raw low-pass subtraction
  $x_{\text{hb}}[n] = x_{\text{raw}}[n - D] - x_{\text{lp,raw}}[n]$ (`2.5–8 kHz`) and 4-stage
  microsecond profiling (`nlms_us / fft_us / mask_us / hb_us`). At `24 dB` moderate headroom
  (`scale = 1.0`), `WakeEchoFilter` keeps weak far-field speech in pure low-band mask mode unless
  post-cancellation high-band SNR clearly exceeds `>3.2 kHz` nonlinear speaker THD, while `18 dB`
  heavy backoff (`scale = 2.0`) preserves `1.5–3.8 kHz` formant lift and high-band aspiration.
  `WakeEchoFilter` holds `0 B` of internal SRAM during idle listening and camera preview
  (`boot internal_free = 57,023 B`, `internal_largest = 28,672 B`), claiming `HotDynamic`
  (`~2.5 KiB`), `HotTables` (`~2.8 KiB`), and `Band[65]` (`3,120 B`) in 1-cycle internal SRAM on
  demand during active strong playback when at least `16 KiB` free and an `8 KiB` largest DMA block
  remain afterward, then releasing them on `Reset()` / `Stop()`. Each sample emitted into
  `wake_chunk_buffer_` carries its originating `SpeechBand` and verified pure-echo flag so MultiNet
  candidate disambiguation across the four equal-length 4-syllable leaf commands (`"ni hao da ke"`,
  `"ni hao da ge"`, `"ni hao da ka"`, `"ni hao da kai"`) stays time-aligned across AGC and gain
  transitions. Hardware testing on `mn5q8_cn` showed that registering a 5-syllable extension ID 5
  (`"ni hao da ke ai"`) activates an internal non-leaf beam-search penalty in `libmultinet.a` on
  connected utterances (`"你好达克打开空调"`), so `"你好大可爱"` is intentionally excluded from the
  MultiNet command table until post-wake ASR prefix rejection is needed. Diagnostic-only ducking
  (`wake_echo <seconds> <db> duck`, plus runtime ablation overrides `wake_policy` and `wake_filter`)
  remains strictly gated behind `CONFIG_RODAKOS_VOICE_DIAGNOSTICS && CONFIG_RODAKOS_WAKE_AEC` and is
  never wired to production TTS or media playback.
- **AGC** (`esp_agc_open(AGC_MODE_2)`, 9 dB compression gain, −3 dBFS target, limiter on) runs on
  every 10 ms block and costs about 1% of one core.
- `CONFIG_RODAKOS_WAKE_AEC` and `CONFIG_RODAKOS_WAKE_AGC`
  (`rodakos_modules/rodakos_voice/Kconfig.projbuild`) switch each stage off. A stage that fails to
  create is skipped and logged, not fatal.

`wake_eval +...` sends a clip through this frontend. `wake_echo <seconds> <attenuation_db>` plays
speech-band noise through the speaker. It fails if the speaker is already owned, and a real wake
stops it before the assistant asks for audio focus. `~<db>~` (−30 to +24 dB) adds the live
microphone, which picks up that echo, to the injected clip.
`run_wake_eval.py --frontend --echo-db N --echo-gain-db G` drives both and restarts the echo for
every clip.

Each `wake_eval +` trial recreates AEC and AGC, so no gain or filter state carries over from the
previous clip. Runs made before that reset read higher (15/18 at −42 dB, 4/30 near misses). The
figures below are from the final build.

| Measurement | Raw path | Through the frontend |
| --- | --- | --- |
| CPU, idle (no playback) | — | 1.1–1.3% of one core |
| CPU, while playing | — | 19.9–20.7% of one core |
| Echo reduced, real speaker echo at −6 dBFS playback | — | 18.0–20.2 dB |
| Recall, full-level clip | 18/18 | 18/18 |
| Recall, clip at −36 dB (peaks −42 to −39 dBFS) | 15/18 | 18/18 |
| Recall, clip at −42 dB (peaks −48 to −45 dBFS) | 8/18 | 12/18 |
| Near-miss false accepts, full level | 6/30 | 6/30 |

With `wake_echo` playing (restarted for each clip) and the live microphone, which carries the real
speaker echo, mixed into each clip at 0 dB:

| Playback level | Raw path | Through the frontend |
| --- | --- | --- |
| −6 dBFS | 6/18 | 16/18 |
| −12 dBFS, onsets 0/1 s | 18/18 | 14/18 |
| −12 dBFS, onsets 0/0.5/1.5/2 s (earlier build) | 24/36 | 28/36 |

At loud playback the frontend restores most wakes. At moderate playback it is mixed: worse at
onsets 0/1 s, better across more onsets, equal overall (42/54 each). Most remaining misses in both paths start 2 s
into the window: continuous, modulated playback never looks like 400 ms of silence, so the window
cannot realign and the phrase can straddle MultiNet's timeout again. Playback that is music rather
than this synthetic noise has pauses and has not been measured. Running AEC during playback was not
checked for effects on music decoding or UI timing.

An earlier echo test added the loopback signal itself to the injected clip. AEC cannot remove that,
because it is not an acoustic echo, and its in/out ratio stayed near 0 dB. Those runs are not used
here. `AFE_MODE_HIGH_PERF` was also tried for the wake AEC and recalled no better (12/18 against
13/18), so the low-cost mode stays.

## Wake buffer placement and reuse on BigSmart, 2026-11-25

One BigSmart on COM4 ran 40 interleaved trials on a single ESP-IDF 6.0.2 image built from
`e7f924c`. The four modes used the current chunking code, reusable chunk buffers, or the
current code with an extra copy into a 16-byte-aligned MultiNet input buffer. The last two
modes used identical code and checked the address of that 1,024-byte buffer in internal
SRAM or PSRAM. The model, AEC and task stacks kept their normal placement.

Each clip consisted of three repetitions of the same 16 kHz PCM16 positive or negative
utterance, with a 500 ms lead, a 1.5 s tail and a threshold of 140 permille. The positive
clip ran four times per mode in each condition. The negative clip ran twice per mode in
quiet. Each trial discarded eight warm-up reads and the closing read that restores the
recognizer. The table gives the median of the **per-trial P99** elapsed times, from a
successful microphone read returning through completion of wake processing.

| Clip and speaker condition | Current (ms) | Reuse (ms) | Internal SRAM input (ms) | PSRAM input (ms) |
| --- | ---: | ---: | ---: | ---: |
| Positive, quiet | 36.96 | 35.77 | 36.00 | 35.96 |
| Positive, speaker playing with AEC | 43.37 | 42.87 | 43.44 | 41.90 |
| Negative, quiet | 36.08 | 36.38 | 36.34 | 36.51 |

Of 10,712 timed reads, 926 took longer to process than their 32 ms audio duration.
There were zero reported read failures and zero measured read-to-read gaps over 64 ms.
The longest gap was 56.24 ms. The capture adapter did not provide a DMA overrun count.
The lowest sampled largest free block was 22,528 B for both internal RAM and DMA in every
mode. Sampling covered trial start, every 32 timed reads and trial end.

All 16 quiet positive trials recognized all three repetitions. All eight quiet negative
trials had zero detections. With speaker playback, the number of trials with at least
one detection was 4/4 current, 4/4 reuse, 3/4 SRAM and 2/4 PSRAM. The uploaded PCM was
identical. The wake AEC used a live loopback reference from the continuously playing speaker,
whose phase varied between trials. This limits recognition and timing comparisons under playback.

These results support keeping the current placement. In paired playback trials the PSRAM
input P99 was higher twice and lower twice. Reuse reduced the median P99 for the positive
clip, increased it for the negative clip, and produced no observed increase in the largest
free internal block. This run covered wake processing only. Conversation AFE, Opus and
human acoustic wake performance need separate measurements.

The development-signed trial package was `20261125-155310`, app SHA-256
`da9be29a7347dd0094a5bc33e5772c3f3ec36153acedf0f3b736aad20e9fc7cf`.
The original 0.1.5 package was `20261125-094038`, app SHA-256
`02ee07947cf4606702092ae3fc2d4a966e98926585e357e465851360f8191f8f`.
The original app matched flash before the experiment. After the trials the guarded
incremental flash restored that package, checked the write, and checked Recovery
handoff, Home startup, and local OTA boot confirmation.

## High-volume wake AEC, phase sweep, and 24 dB ablation on BigSmart, 2026-12-22

One BigSmart on `COM6` ran the wake profiling, five-volume sweep, 3-way `24 dB`
ablation, 45.7 s continuous un-cleaned MultiNet phase sweeps, and near-miss /
connected-speech suites on development-signed production-flavor package
`20261222-165908` (`ota-20261222-aec-r11`, version `0.1.7`, `rodakos.bin`
`7,735,504 B`, app SHA-256
`8721f10730f867ff9270a0a52cdaaf8f35871d02eb45af487b8f30eaa24474bf`).

### Four-stage microsecond profiling and ADC clipping at Volume 100

Across 22 trials at Volume 100 (`18` positive windows across 3 speaking rates ×
6 phase leads `200..750 ms`, plus `4` negative trials; `2,684` dual-band 32 ms
frames, ~1.37 M samples per channel):

- **Clipping (`±32,760`)**: `MIC1 = 0`, `MIC2 = 0`, `MIC3 reference = 0` (`0 dB`
  stepped reference gain + `18 dB` second-stage microphone headroom).
- **CPU and frame budget**: `mean_frontend_cpu_pct = 17.94%` (`5.741 ms` per
  `32 ms` read, down **2.21×** from `39.7%` via Xtensa `rfr`/`wfr` hardware
  bit-cast intrinsics, on-demand internal-SRAM hot blocks including `Band[65]`,
  pre-folded `12×16` `Predict4Var` MLP evaluation, 3-tap high-pass, and
  lookahead-gated cadence; `2.94` percentage points above the `≤ 15%` stretch
  goal when retaining `kTaps = 64` + `kHbTaps = 12`). Mean `WakeEchoFilter`
  stages per `32 ms` frame: `nlms_us = 1585.1`, `fft_us = 530.9`,
  `mask_us = 2085.4`, `hb_us = 919.9` (`total_filter_ms = 5.121 ms`);
  `dual_max_us` median **`7,459 us`** (`≤ 8 ms`), P99 `15,913 us` (`8,480 us`
  pre-conversation), `dual_fallbacks = 0`, `failures = 0`.
- **Fixed Volume 100 far-field physical ceiling**: fixed `wake_echo` room
  playback scored `0/18` positive (`0/4` false wakes), whereas diagnostic
  speech-onset ducking (`echo100_misses_duck`) scored `1/1` positive (`1/6`
  foil false wake under ducking; `0/6` fixed). Raw 4-slot TDM capture at
  Volume 100 (`18 dB` gain) measured `5,336` / `6,216` RMS echo on `MIC1` /
  `MIC2` with `1,361` RMS (`18.9%` THD, magnitude-squared coherence `0.811` in
  `1.2–2.5 kHz`) reference-uncorrelated nonlinear box-speaker distortion against
  `193.2` RMS (`−39 dBFS`) desktop-speaker speech (`−25.8 dB` input SER,
  `−17.0 dB` post-cancellation distortion SINR).

### Continuous 45.7 s un-cleaned MultiNet phase sweep

Fourteen consecutive utterances at `3,250 ms` stride (`45.7 s` continuous stream
without per-trial `clean()`, sweeping across MultiNet's 3 s timeout boundary):

| Condition | Volume 60 positive (realignments / timeouts) | Volume 60 negative | Volume 100 positive (realignments / timeouts) | Volume 100 negative |
| --- | ---: | ---: | ---: | ---: |
| Continuous modulated speech-band echo (`wake_echo`, `~0~`) | **14/14 (100%, 14 / 0)** | 0/14 | 9/14 (15 / 0; up to 14/14 depending on echo phase / selected mic) | 0/14 |
| Continuous polyphonic acoustic music (`52 s` progression, live mic `~0~`) | **14/14 (100%, 14 / 0)** | 0/14 | **14/14 (100%, 14 / 0)** | 0/14 |

Verified pure-echo realignment fired before utterances aged into MultiNet's 3 s
timeout boundary (`1/1` hit in `[1800, 3000) ms` on Vol 100 music, `0` positive
timeouts at Vol 60 and Vol 100), without adding false wakes (`0/56` across all
four negative 45.7 s streams).

### Five-volume sweep and 3-way 24 dB ablation (Volumes 60 and 80)

Five-volume sweep under default `adaptive` / `dual` (`6` positive + `2` negative
trials per mode at leads `200, 750 ms`, `--echo-db 12`):

| Volume | Room positive | Room false wakes | USB (`~0~` live echo) positive | USB false wakes |
| ---: | ---: | ---: | ---: | ---: |
| 30 | **6/6** | 0/2 | **6/6** | 0/2 |
| 60 | **4/6** | 0/2 | **6/6** | 0/2 |
| 80 | 0/6 (`3/6` at 24 dB before `MIC2` 18 dB step) | 0/2 | **6/6** | 0/2 |
| 90 | 0/6 | 0/2 | 3/6 | 0/2 |
| 100 | 0/6 | 0/2 | 2/6 | 0/2 |

Three-way `24 dB` hardware ablation (`20261222-100326`) comparing
`fullband_espsr` (`policy=espsr`), `lowband_mask` (`policy=always, filter=low`),
and `dualband_comp` (`policy=always, filter=dual`) motivated lowering
`kStrongDualReferenceEnergy` to `2.5e6` and gating `24 dB` `hb_gain` against
`>3.2 kHz` speaker THD:

| Volume | `fullband_espsr` Room / USB (CPU) | `lowband_mask` Room / USB (CPU) | `dualband_comp` (pre-THD gate) Room / USB (CPU) |
| ---: | ---: | ---: | ---: |
| 60 | 0/6 / 3/6 (9.96%) | **6/6** / 4/6 (19.55%) | 3/6 / **5/6** (21.86%) |
| 80 | 0/6 / 5/6 (10.04%) | **3/6** / **5/6** (18.19%) | 0/6 / 4/6 (20.62%) |

All 18 ablation cells and all 10 five-volume sweep cells recorded `0` false
wakes. Lowering `kStrongDualReferenceEnergy` (`14.4e6 -> 2.5e6`) and gating
`24 dB` `hb_gain` lifted default Volume 60 recall from `0/6` room / `4/6` USB /
`7/14` continuous echo to **`4/6` room / `6/6` USB / `14/14` continuous echo**.

### Near-miss foils and connected command (`你好达克打开空调`)

- **Original 6-foil `misses` set** (including `"你好大哥"`): `0/6` quiet room,
  `0/6` Volume 60 fixed echo (`1/1` positive), `0/6` Volume 100 fixed echo, and
  `1/6` Volume 100 diagnostic ducking (`1/1` positive).
- **Three-voice 4-syllable foils** (`12` clips across Huihui/Kangkang/Yaoyao for
  `你好大哥 / 你好打卡 / 你好打开 / 你好大咖`): **`0/12` quiet room, `0/12` quiet
  USB, and `0/12` Volume 100 fixed echo**.
- **Three-voice 5-syllable `"你好大可爱"`** (`3` clips): `2/3` quiet room, `3/3`
  quiet USB (expected while post-wake ASR prefix rejection is deferred).
- **Connected command `"你好达克打开空调"`** (`5` voices/speeds × leads `200, 750 ms`):
  **`10/10` (`100%`) quiet USB and `10/10` (`100%`) quiet room**, with **`0 ms`**
  wake confirmation delta at `lead = 200 ms` (`1504 ms` vs `1504 ms` normal,
  `1344 ms` vs `1344 ms` fast) and `+160 ms` (one MultiNet chunk, `≤ 250 ms`) at
  `lead = 750 ms`. In a live room standby test at Volume 80, playing
  `pos_concat_normal.wav` without a comma pause woke immediately (`target=0.897`,
  `ge=0.337`) and opened session `cfce5c08-9f0c-45a2-bb62-a6120420adea`; the
  `137 ms` Volume 80 wake chime overlapped the `−39 dBFS` `"打开空调"` tail so
  server Silero VAD discarded the post-chime tail as ambient noise.

## Not done yet

- **A trained WakeNet model** for 你好达克 through Espressif's TTS training service (esp-sr issue
  #88). This is the long-term option with the best published far-field figures. It locks the wake
  phrase in the model, so Rodak identity changes would still need MultiNet.
- **Acoustic acceptance**: speakers, distances, noise, and false accepts per hour, as listed in the
  identity validation gates.

## Wake confirmation

When the wake word is accepted, the assistant plays a 120 ms two-tone chime after audio focus is
granted and before the WebSocket opens. Before this, nothing signalled the wake until the cloud
session answered, 0.9–1.9 s later, so users repeated the phrase. `CONFIG_RODAKOS_WAKE_CHIME`
(`rodakos_modules/rodakos_voice/Kconfig.projbuild`) disables it. The recorder keeps running and the
device AEC removes the chime from the uplink.

The chime opens the speaker at 16 kHz, waits for its frames to play and closes the speaker again,
so the first TTS reply still opens it at the negotiated downlink rate. On the device this took
141–146 ms, and `session.ready` followed about 0.85 s later, as before. Two consecutive simulated-wake sessions passed the
`tools/run_serial_voice_test.py --cycles 2` gate with full TTS replies and wake re-arm. The
`AFE input stalled` warning at conversation start also appears in most earlier session logs
(148 of 184 sessions in the six-hour soak), so it is not caused by the chime.
