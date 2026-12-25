# Wake Word Evaluation

> Language: [简体中文](../voice-wake-evaluation.md) | **English**

This document records how RodakOS evaluates local wake recognition and presents the measurements behind the default wake phrase, MultiNet model selection, and detection-window realignment. Identity persistence rules and shadow fields live in [Rodak Identity and Wake Word](voice-identity-wake-word.md).

## Method

Alongside the `wake` and `audio_*` serial diagnostics, the USB console accepts `RODAK_VOICE_TEST_V1 wake_eval <threshold_permille> <lead_ms>[ <pinyin command>]` whenever wake monitoring is idle. After `lead_ms` of low-level dither, the evaluator feeds uploaded diagnostic PCM into the idle wake recognizer in place of the microphone. It logs every match with its MultiNet probability without opening a cloud voice session. Once the clip and a 1.5 s tail finish (or listening stops), the service restores the original threshold and command graph. If restoring the command fails, the service releases the model so the next re-arm rebuilds it from the active identity. Clips must use 16 kHz PCM16 because the harness performs no resampling. A leading `+` routes audio through the wake frontend (AEC + AGC), and `~<db>~` mixes live microphone audio into the clip.

`tools/run_wake_eval.py` uploads `pos_*` and `neg_*` WAV clips and sweeps thresholds and lead offsets (`lead_ms`) to shift phrase onset across MultiNet's 3 s detection window. Each trial runs in real time, taking clip duration plus lead and tail.

```powershell
python tools\run_wake_eval.py --port COM3 --clips <dir> --log <file> --match '^pos_' `
  --thresholds 100,140,200 --leads 0,1000,2000 [--command "hai da ke"] [--gain-db -30]
```

Positive clips come from three Windows OneCore `zh-CN` TTS voices (Huihui, Kangkang, and Yaoyao) at speaking rates 0.8, 1.0, and 1.3. Baseline negative clips cover ten near-miss Mandarin phrases in pinyin. These include `ni hao` ("hello"), `ni hao da ge` ("hello big brother"), `ni hao da ka` ("hello punch-in"), `hai da ge` ("hi big brother"), and `hai da ke ji` ("Haida Tech"). The remaining five are `hai da kai ma` ("still open it?"), `da ke hu` ("major client"), `hai zi da le` ("child grew up"), `da kai kong tiao` ("turn on AC"), and `jin tian tian qi zen me yang` ("weather today").

**Method limits**: Pure USB injection bypasses room acoustics, microphone frequency response, ES7210 analog gain, and dual-mic switching, while TTS clips are cleaner than spontaneous human speech. These sweeps compare candidate phrases, models, and window alignment on equal terms rather than measuring far-field recall or false accepts per hour. The physical acoustic gates in [Rodak Identity and Wake Word](voice-identity-wake-word.md#validation-gates) remain open.

## Results

The baseline tables below ran on 2026-10-22 and 2026-10-23 on one BigSmart flashed (`ota_0` only) with a development-signed `RODAKOS_RELEASE_TESTS` build.

### Phrase Choice: `ni hao da ke` vs. `hai da ke` (MultiNet5, Before Window Realignment)

| Command | Recall at onset 0 / 1 / 2 s | Near-miss false accepts (threshold 0.14) |
| --- | --- | --- |
| `ni hao da ke` (`"你好达克"`) | 9/9, 9/9, 1/9 | `ni hao da ge` 3/3 (0.53–0.84), `ni hao da ka` 3/3 (0.22–0.50) |
| `hai da ke` | 9/9, 9/9, 1/9 | `hai da ge` 3/3 (0.41–0.61), **`hai da ke ji` 3/3 (0.98–0.99)** |

Thresholds 0.10, 0.14, and 0.20 yielded the same recall within one trial, and true wake matches scored mostly above 0.90.

Both commands achieved identical clean-speech recall, but `hai da ke` failed near-miss separation. An everyday phrase containing those syllables (`hai da ke ji`, "Haida Tech") scored 0.98–0.99, matching the wake phrase so no threshold can reject it. Toneless pinyin also lets `hai` match four common Mandarin homophones. By contrast, `ni hao da ke` foils scored markedly lower than true wakes and separate cleanly via rival disambiguation or threshold tuning. **RodakOS therefore keeps `"你好达克"` (`ni hao da ke`).**

### Detection Window

MultiNet expires `kDetectionDurationMs` (3 s) after `clean()` and flushes buffered audio. Under a static 3 s window, utterances starting at 2 s matched only 1/9 times versus 9/9 at 0 s and 1 s. That static boundary dropped roughly one third of randomly timed utterances before any acoustic loss.

`TrackWakeWindowLocked` fixes this boundary with dual-mode realignment. In quiet rooms, the window resets after 400 ms of silence once its age reaches at least 1.0 s. Continuous modulated playback rarely produces 400 ms of quiet-room silence between syllables. During playback, the window also realigns once its age reaches 1.2 s and 400 ms of continuous verified pure-echo frames elapse. Pure-echo qualification requires `MIC3` active, `≥ 6 dB` echo attenuation, reference-normalized residual within pure-echo bounds, `WakeEchoFilter` 525-sample delay alignment, and `last_hb_gain() < 0.35`. Any speech onset, gain switch, or slow-frame fallback inhibits pure-echo realignment. `wake_eval` and `tools/run_wake_eval.py` support continuous multi-utterance stream sweeps (`<lead_ms>x<repeats>@<stride_ms>`, or `--continuous-repeats` and `--continuous-stride-ms`) without manual per-trial `clean()`.

With realignment active, `ni hao da ke` matched 54/54 trials across onsets 0, 0.5, 1.0, 1.5, 2.0, and 2.5 s. On the final build, it matched 36/36 across 0, 1.0, 2.0, and 2.5 s. Baseline near-miss false accepts stayed at 6/30 (`ni hao da ge` and `ni hao da ka` prior to rival disambiguation), adding zero false wakes. A 45-minute quiet-room idle check produced zero wakes (a sanity check rather than an FA/h figure).

Attenuating clips whose raw peaks sit near -3 dBFS shows the quiet-speech roll-off:

| Attenuation | Clip peak range | Recall (MultiNet5, threshold 0.14) |
| --- | --- | --- |
| -20 dB | -26 to -23 dBFS | 18/18 |
| -30 dB | -36 to -33 dBFS | 18/18 |
| -36 dB | -42 to -39 dBFS | 15/18 |
| -42 dB | -48 to -45 dBFS | 8/18 |

Raw recall drops once speech peaks fall below -40 dBFS. Enabling the [wake frontend](#wake-frontend-aec-and-agc) extends usable sensitivity by several dB.

### Model: MultiNet5 vs. MultiNet7

| Model | Recall (`ni hao da ke`, onsets 0/1/2 s) | Matched probability | Free PSRAM while listening |
| --- | --- | --- | --- |
| `mn5q8_cn` | 27/27 with realignment | mostly 0.95–0.99 | 2.64 MB |
| `mn7_cn` | 13/27 (threshold 0.14), 15/27 (0.10) | 0.10–0.66 | 2.10 MB |

Espressif publishes Mandarin benchmarks for MultiNet5 and MultiNet6 only. On this test set, `mn7_cn` scored low confidence, missed entire clips at every threshold, and consumed ~0.54 MB more PSRAM plus ~0.47 MB more flash. **RodakOS stays on `mn5q8_cn`.** `rodakos_modules/rodakos_voice/phone_os/voice_audio_frontend.cc` supports both model loaders, and host tests verify their command-table ownership ([frontend identity tests](../../tests/voice_audio_frontend_identity/README.md)).

### Wake Frontend: AEC and AGC

`VoiceWakeFrontend` (`rodakos_modules/rodakos_voice/phone_os/voice_wake_frontend.cc`) runs echo cancellation and WebRTC gain control synchronously on the capture task ahead of MultiNet, adding zero extra tasks or ring buffers while leaving conversation AFE unchanged:

- **AEC**: Default `afe_aec_create("MR", 2, AFE_TYPE_SR, AFE_MODE_LOW_COST)` (64 ms filter) cancels echo using the selected mic and TDM slot 1 ES8311 loopback. It runs whenever playback is active (mean square above 1024, about -60 dBFS, plus 1 s hangover). Under `DualMicPolicy::kAdaptiveStrongEcho`, quiet tails (`< 2.5e6` mean square at `0 dB` `MIC3` gain, below 1,580 RMS) stay on full-band 16 kHz ESP-SR AEC. Active volume 60+ `24 dB` headroom playback (`2.5e6+` mean square) or `18 dB` second-stage protection engages `WakeEchoFilter` (`rodakos_modules/rodakos_voice/phone_os/wake_echo_filter.cc`). `WakeEchoFilter` is a delay-aligned ($D = 525$ samples, `kTaps = 64`, `kHbTaps = 12`) complementary dual-band canceller. Its `0–4 kHz` band runs half-rate double-talk-protected dual-NLMS plus coherence masking, accelerated by Xtensa `rfr`/`wfr` bit-casts and pre-folded `12x16` `Predict4Var` MLP inference. Its `2.5–8 kHz` band subtracts the pre-NLMS raw low-pass output from the delayed raw input via a 15-tap complementary half-band high-pass response. Four-stage microsecond counters record `nlms_us`, `fft_us`, `mask_us`, and `hb_us`. At `24 dB` headroom (`scale = 1.0`), `WakeEchoFilter` keeps weak speech in low-band mask mode unless high-band SNR exceeds `>3.2 kHz` nonlinear speaker THD. At `18 dB` heavy backoff (`scale = 2.0`), it preserves `1.5–3.8 kHz` formant lift and aspiration cues. `WakeEchoFilter` holds `0 B` of internal SRAM during idle listening and Camera preview (`boot internal_free = 57,023 B`, `internal_largest = 28,672 B`). During strong playback, it allocates `HotDynamic` (~2.5 KiB), `HotTables` (~2.8 KiB), and `Band[65]` (`3,120 B`) in internal SRAM on demand. That allocation runs only when at least `16 KiB` free RAM and an `8 KiB` largest DMA block remain afterward, releasing on `Reset()` or `Stop()`. Every sample written into `wake_chunk_buffer_` carries its `SpeechBand` tag and verified pure-echo flag. Rival disambiguation across the four 4-syllable leaf commands (`"ni hao da ke"`, `"ni hao da ge"`, `"ni hao da ka"`, `"ni hao da kai"`) thus stays sample-aligned across AGC and gain steps. On `mn5q8_cn`, adding a 5-syllable command ID 5 (`"ni hao da ke ai"`) triggers a non-leaf beam-search penalty in `libmultinet.a` on connected commands (`"ni hao da ke da kai kong tiao"`). Firmware therefore omits the 5-syllable foil from MultiNet in favor of post-wake ASR filtering if needed. Diagnostic ducking (`wake_echo <seconds> <db> duck`) and runtime overrides (`wake_policy`, `wake_filter`) stay behind `CONFIG_RODAKOS_VOICE_DIAGNOSTICS && CONFIG_RODAKOS_WAKE_AEC` and never touch production TTS or media output.
- **AGC**: `esp_agc_open(AGC_MODE_2)` (9 dB compression gain, -3 dBFS target, limiter enabled) runs per 10 ms block at ~1% of one core.
- `CONFIG_RODAKOS_WAKE_AEC` and `CONFIG_RODAKOS_WAKE_AGC` (`rodakos_modules/rodakos_voice/Kconfig.projbuild`) toggle each stage independently, and a failed stage init logs and bypasses cleanly without halting wake capture.

`wake_eval +...` routes clips through this frontend. `wake_echo <seconds> <attenuation_db>` plays speech-band noise on the speaker, aborting if output is busy or when a real wake claims focus. `~<db>~` (-30 to +24 dB) mixes live speaker echo from the hardware microphone into the clip. `tools/run_wake_eval.py --frontend --echo-db N --echo-gain-db G` coordinates both and resets AEC and AGC before every trial:

| Early single-mic frontend metric | Raw path | Through frontend |
| --- | --- | --- |
| CPU while idle (no playback) | — | 1.1%–1.3% of one core |
| CPU during playback | — | 19.9%–20.7% of one core |
| Real speaker echo attenuation at -6 dBFS | — | 18.0–20.2 dB |
| Recall, full-level clip | 18/18 | 18/18 |
| Recall, clip at -36 dB (peaks -42 to -39 dBFS) | 15/18 | 18/18 |
| Recall, clip at -42 dB (peaks -48 to -45 dBFS) | 8/18 | 12/18 |
| Near-miss false accepts, full level | 6/30 | 6/30 |

Early baseline with `wake_echo` active and live microphone echo mixed at 0 dB (measured before pure-echo realignment and dual-band `WakeEchoFilter` landed):

| Playback level | Raw path | Through early single-mic frontend |
| --- | --- | --- |
| -6 dBFS | 6/18 | 16/18 |
| -12 dBFS, onsets 0/1 s | 18/18 | 14/18 |
| -12 dBFS, onsets 0/0.5/1.5/2 s (earlier build) | 24/36 | 28/36 |

On that early baseline, loud-playback recall rose sharply while remaining misses clustered at the 2 s onset before pure-echo window realignment existed. Testing `AFE_MODE_HIGH_PERF` in the wake path gave no recall gain (12/18 vs. 13/18), so low-cost ESP-SR AEC remains the light-echo tier alongside `WakeEchoFilter`.

## Wake Buffer Placement and Reuse on BigSmart, 2026-11-25

One BigSmart on COM4 ran 40 interleaved trials on one ESP-IDF 6.0.2 build (`e7f924c`) comparing four chunk-buffer layouts. Modes covered stock chunking, reusable chunk buffers, and a copy into a 16-byte-aligned 1,024 B MultiNet buffer in internal SRAM or PSRAM. Model weights, AEC state, and task stacks stayed in their default pools.

Each clip repeated a 16 kHz PCM16 positive or negative phrase three times with a 500 ms lead, 1.5 s tail, and 140-permille threshold. Positive clips ran four times per mode in quiet and playback, while negative clips ran twice per mode in quiet. Each trial dropped eight warm-up reads and the closing restore read. The table reports the median **per-trial P99** processing time per 32 ms read:

| Clip and speaker condition | Stock (ms) | Reuse (ms) | Internal SRAM input (ms) | PSRAM input (ms) |
| --- | ---: | ---: | ---: | ---: |
| Positive, quiet | 36.96 | 35.77 | 36.00 | 35.96 |
| Positive, speaker playing with AEC | 43.37 | 42.87 | 43.44 | 41.90 |
| Negative, quiet | 36.08 | 36.38 | 36.34 | 36.51 |

Across 10,712 timed reads, 926 exceeded 32 ms, with zero read failures and zero inter-read gaps above 64 ms (56.24 ms max). All four modes preserved a 22,528 B minimum largest free internal/DMA block. All 16 quiet positive runs matched all three repetitions, and all 8 quiet negative runs produced zero wakes. Under continuous speaker playback with drifting live-echo phase, runs with at least one detection scored 4/4 stock, 4/4 reuse, 3/4 SRAM, and 2/4 PSRAM. These results support keeping the stock buffer placement.

The trial ran development-signed package `20261125-155310` (app SHA-256 `da9be29a7347dd0094a5bc33e5772c3f3ec36153acedf0f3b736aad20e9fc7cf`), then restored 0.1.5 package `20261125-094038` (app SHA-256 `02ee07947cf4606702092ae3fc2d4a966e98926585e357e465851360f8191f8f`) with verified flashing, Recovery handoff, Home startup, and local OTA confirmation.

## High-Volume Wake AEC, Phase Sweep, and 24 dB Ablation on BigSmart, 2026-12-22

One BigSmart on `COM6` ran four-stage microsecond profiling, a five-volume sweep, a three-way `24 dB` ablation, and 45.7 s continuous un-cleaned MultiNet phase sweeps. It also ran near-miss and connected-command suites on package `20261222-165908` (`ota-20261222-aec-r11`, version `0.1.7`, `rodakos.bin` `7,735,504 B`, SHA-256 `8721f10730f867ff9270a0a52cdaaf8f35871d02eb45af487b8f30eaa24474bf`).

### Four-Stage Microsecond Profiling and ADC Clipping at Volume 100

Across 22 trials at volume 100 (`18` positives across 3 rates x 6 leads `200..750 ms` and `4` negatives, totaling `2,684` frames and ~1.37 M samples/channel):

- **Clipping (`±32,760`)**: `MIC1 = 0`, `MIC2 = 0`, `MIC3 reference = 0` (`0 dB` stepped reference gain plus `18 dB` second-stage microphone headroom).
- **CPU and frame budget**: `mean_frontend_cpu_pct = 17.94%` (`5.741 ms` per `32 ms` read, cut **2.21x** from `39.7%`). Optimizations combined Xtensa `rfr`/`wfr` bit-casts, on-demand SRAM hot blocks (`Band[65]`), pre-folded `12x16` `Predict4Var` MLP inference, a 3-tap reference HPF, and lookahead-gated cadence. At `kTaps = 64` + `kHbTaps = 12`, CPU sits `2.94` percentage points above the `<= 15%` stretch goal. Mean stage times per `32 ms` frame measured `nlms_us = 1585.1`, `fft_us = 530.9`, `mask_us = 2085.4`, and `hb_us = 919.9` (`total_filter_ms = 5.121 ms`). `dual_max_us` recorded median **`7,459 us`** (`<= 8 ms`), P99 `15,913 us` (`8,480 us` pre-conversation), `dual_fallbacks = 0`, and `failures = 0`.
- **Fixed Volume 100 far-field acoustic ceiling**: Fixed `wake_echo` room playback scored `0/18` positive (`0/4` false wakes). Diagnostic speech-onset ducking (`echo100_misses_duck`) scored `1/1` positive (`1/6` foil false wake under ducking, `0/6` fixed). Raw four-slot TDM capture at volume 100 (`18 dB` gain) measured `5,336` and `6,216` RMS echo on `MIC1` and `MIC2`. Reference-uncorrelated nonlinear box-speaker distortion reached `1,361` RMS (`18.9%` THD, `0.811` coherence in `1.2–2.5 kHz`) against `193.2` RMS (`-39 dBFS`) desktop speech (`-25.8 dB` SER, `-17.0 dB` SINR).

### Continuous 45.7 s Un-Cleaned MultiNet Phase Sweep

Fourteen consecutive utterances at a `3,250 ms` stride (`45.7 s` continuous stream without per-trial `clean()`, sweeping across MultiNet's 3 s timeout boundary):

| Playback condition | Volume 60 positive (realignments / timeouts) | Volume 60 negative | Volume 100 positive (realignments / timeouts) | Volume 100 negative |
| --- | ---: | ---: | ---: | ---: |
| Continuous modulated speech-band echo (`wake_echo`, `~0~`) | **14/14 (100%, 14 / 0)** | 0/14 | 9/14 (15 / 0, up to 14/14 by echo phase and mic) | 0/14 |
| Continuous polyphonic acoustic music (`52 s` progression, live mic `~0~`) | **14/14 (100%, 14 / 0)** | 0/14 | **14/14 (100%, 14 / 0)** | 0/14 |

Verified pure-echo realignment reset the window before utterances aged past MultiNet's 3 s ceiling (`1/1` hit in `[1800, 3000) ms` on volume-100 music, `0` positive timeouts). It added zero false wakes (`0/56` across all four 45.7 s negative streams).

### Five-Volume Sweep and Three-Way 24 dB Ablation (Volumes 60 and 80)

Five-volume sweep under default `adaptive` / `dual` (`6` positive and `2` negative runs per mode at leads `200, 750 ms`, `--echo-db 12`):

| Volume | Room positive | Room false wakes | USB (`~0~` live echo) positive | USB false wakes |
| ---: | ---: | ---: | ---: | ---: |
| 30 | **6/6** | 0/2 | **6/6** | 0/2 |
| 60 | **4/6** | 0/2 | **6/6** | 0/2 |
| 80 | 0/6 (`3/6` at 24 dB before `MIC2` 18 dB step) | 0/2 | **6/6** | 0/2 |
| 90 | 0/6 | 0/2 | 3/6 | 0/2 |
| 100 | 0/6 | 0/2 | 2/6 | 0/2 |

Three-way `24 dB` hardware ablation (`20261222-100326`) comparing `fullband_espsr` (`policy=espsr`), `lowband_mask` (`policy=always, filter=low`), and pre-THD-gate `dualband_comp` (`policy=always, filter=dual`) motivated lowering `kStrongDualReferenceEnergy` from `14.4e6` to `2.5e6` and gating `24 dB` `hb_gain` against `>3.2 kHz` speaker THD:

| Volume | `fullband_espsr` Room / USB (CPU) | `lowband_mask` Room / USB (CPU) | `dualband_comp` (pre-THD gate) Room / USB (CPU) |
| ---: | ---: | ---: | ---: |
| 60 | 0/6 / 3/6 (9.96%) | **6/6** / 4/6 (19.55%) | 3/6 / **5/6** (21.86%) |
| 80 | 0/6 / 5/6 (10.04%) | **3/6** / **5/6** (18.19%) | 0/6 / 4/6 (20.62%) |

All 18 ablation cells and all 10 five-volume sweep cells recorded `0` false wakes. Lowering `kStrongDualReferenceEnergy` and gating `24 dB` `hb_gain` raised default volume-60 recall from `0/6` room, `4/6` USB, and `7/14` continuous echo to **`4/6` room, `6/6` USB, and `14/14` continuous echo**.

### Near-Miss Foils and Connected Command (`ni hao da ke da kai kong tiao`)

- **Original 6-foil `misses` set** (including `"ni hao da ge"`): `0/6` quiet room, `0/6` volume-60 fixed echo (`1/1` positive), `0/6` volume-100 fixed echo, and `1/6` volume-100 diagnostic ducking (`1/1` positive).
- **Three-voice 4-syllable foils** (`12` clips across Huihui, Kangkang, and Yaoyao for `ni hao da ge`, `ni hao da ka`, `ni hao da kai`, and homophone `ni hao da ka`): **`0/12` quiet room, `0/12` quiet USB, and `0/12` volume-100 fixed echo**.
- **Three-voice 5-syllable foil (`ni hao da ke ai`)** (`3` clips): `2/3` quiet room and `3/3` quiet USB (expected while 5-syllable prefix rejection stays deferred to server ASR).
- **Connected command (`ni hao da ke da kai kong tiao`, wake + "turn on AC")**: **`10/10` (`100%`) quiet USB and `10/10` (`100%`) quiet room** across 5 voices/rates x leads `200, 750 ms`. Wake confirmation delta measured **`0 ms`** at `lead = 200 ms` (`1504 ms` normal, `1344 ms` fast) and `+160 ms` (`<= 250 ms`) at `lead = 750 ms`. In live room standby at volume 80, `pos_concat_normal.wav` woke immediately (`target=0.897`, `ge=0.337`) and opened session `cfce5c08-9f0c-45a2-bb62-a6120420adea`. Because the `137 ms` volume-80 wake chime overlapped the `-39 dBFS` `"da kai kong tiao"` tail, server Silero VAD dropped that tail as ambient noise.

## Pending Work

- **Trained WakeNet model** for `"你好达克"` (`ni hao da ke`) via Espressif's TTS training service (`esp-sr` issue #88). Dedicated WakeNet weights offer stronger far-field recall, while MultiNet remains required for dynamic `voice_identity` phrase updates.
- **Multi-room human acoustic qualification**: speakers, distances, background noise, and idle FA/h sweeps defined in [Rodak Identity and Wake Word](voice-identity-wake-word.md#validation-gates).

## Wake Confirmation

Once MultiNet accepts the wake phrase, `VoiceAssistantService` plays a 120 ms two-tone chime after claiming audio focus and before opening the cloud WebSocket. Without this chime, users heard 0.9–1.9 s of silence during cloud handshake and often repeated the wake phrase. `CONFIG_RODAKOS_WAKE_CHIME` (`rodakos_modules/rodakos_voice/Kconfig.projbuild`) toggles the chime. The pre-roll recorder keeps capturing throughout the chime, and device AEC strips chime echo from the uplink.

The chime opens speaker output at 16 kHz, drains its PCM frames, and closes output immediately so the first TTS reply still opens the codec at the negotiated downlink rate. On BigSmart, chime output took 141–146 ms and `session.ready` followed ~0.85 s later without adding handshake latency. Two consecutive simulated-wake sessions passed `tools/run_serial_voice_test.py --cycles 2` with full TTS playback and wake re-arm. Startup `AFE input stalled` warnings appeared at the same rate in pre-chime six-hour soak logs (148 of 184 sessions) and are unrelated to the chime.
