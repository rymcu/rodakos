# RodakOS Roadmap

Updated 2026-12-19. This page lists the current baseline and the open work.
[OTA release readiness](ota-release-readiness.md) and the feature documents linked below keep
the dated candidate evidence (packages, hashes, serial windows). The
[documentation archive](archive/README.md) keeps earlier versions of this page.

This page uses three evidence levels:

- **Implemented**: the source path exists.
- **Host-verified**: a recorded software test exercised the path.
- **Hardware-verified**: a recorded device or fixture run exercised the path.

A new host test or firmware build does not change an existing hardware gate.

## Release decision

Production release is **NO_GO**. These gates block the release:

- Production signing root deployment and a production-signed Rodak OTA
  ([#30](https://github.com/rymcu/rodakos/issues/30)).
- Real power cuts during download, FAT flush/rename and flash/NVS writes
  ([#29](https://github.com/rymcu/rodakos/issues/29)).
- The eight-hour qualification soak on an identified ordinary build
  ([#28](https://github.com/rymcu/rodakos/issues/28)).

GitHub Actions give a useful regression signal, but they are not a delivery gate. The delivery
gates are local tests, local builds, package verification and recorded device windows. See
[host CI](host-ci.md) and [firmware CI](firmware-ci.md).

## Current baseline

- **Platform**: flagship ESP32-S3 BigSmart (16 MiB flash, 8 MiB PSRAM, `phone-os` with LVGL 9.3
  and `esp_lvgl_port` 2.8) plus 4 MiB no-PSRAM `rymcu/ESP32-Open` boards (`rymcu_esp32_devkitc`,
  `rymcu_esp32c3_devkitm_1`, `rymcu_esp32s3_devkitc_1`) and declarative `products/*` targets on
  ESP-IDF 6.0.2, `rodakos_hal_boards` + Board Manager, and a pinned dependency graph with
  source-verified build overlays ([dependency maintenance](dependency-maintenance.md),
  [Architecture V2 blueprint](architecture-v2-blueprint.md),
  [modular AIoT design](modular-aiot-design.md)).
- **OTA**: immutable Recovery, isolated A/B journal, SD-staged `ota_0` updates, per-task RSA
  manifests attached in Rodak, offline production signing tools
  ([production signing](production-signing.md)). End-to-end Rodak OTA (098/099) passes on
  hardware. All software-reset rows of the interruption matrix (100/101) also pass on hardware.
- **Resource recovery**: these failures pass on hardware:
  - Single-point allocation failures for Home, image, Camera, voice, MQTT, OTA download, TLS and
    NVS (095, 102).
  - A real STREAMON OOM with retry (096).
  - An arbitrary LVGL task allocation failure (097). LVGL core allocation sites recover through a
    panic reboot.

  After stop, local and remote Camera return the largest internal/DMA block to 8,192 bytes
  (085, 094). This is also true for the first voice session after Camera (106).
- **Camera and voice**: Camera-time SRTP no longer uses internal DMA bounce buffers (104). A voice
  session stops the remote Camera stream before it opens its WebSocket (105).
- **Networking**: server trust with pinned HTTPS/MQTTS/WSS, installed over USB or by a first
  setup over the LAN with an on-screen 6-digit SRP6a code. Bounded DNS-SD route verification,
  same-authority MQTT client replacement, connection-epoch result isolation, background token
  renewal before expiry, and a device mDNS/DHCP host name
  ([trusted server discovery](trusted-server-discovery.md), [LAN first setup](lan-onboarding-design.md),
  [credential refresh](mqtt-credential-refresh.md)). LAN first setup passes on hardware on a
  hotspot, after a Wi-Fi change, and against forged responders A/B/C (2026-10-18/20).
- **Apps and Shell**: static registry, Shell-owned Lock Screen and Control Center, exact-ID Home
  layout with folders, and widgets kept only for the active page and its neighbors
  ([Home layout](home-layout-design.md)). Home icons use category gradients and Ionicons line
  icons ([icon visual refresh](icon-visual-refresh.md)). The Themes app holds color presets,
  appearance package status and publisher trust ([theme store design](theme-store-design.md)).
- **Voice**: local MultiNet wake with a wake-time AEC, AGC, a detection window that restarts in
  silence and a wake chime ([wake word evaluation](voice-wake-evaluation.md)).
  `rodak-realtime-voice/v1` sessions with a separate `assistant_play` playback task, a 20 s
  reply-stall watchdog and versioned voice identity ([voice assistant](voice-assistant.md)). The
  firmware registers no MCP tools. Rodak controls volume and light through MQTT effects.
- **Reply captions and message center** (2026-11-27, implemented and host-verified): a Shell
  voice bar displays turn progress and `output.caption` captions synced to the written RAV1 frame
  ([voice assistant](voice-assistant.md#reply-captions-and-turn-progress),
  [voice contract §6.2](rodak-realtime-voice-contract-v1.md)). The Messages app, a Home header
  entry, and a Lock Screen count follow the draft `inbox/changed` + pinned HTTPS API
  ([AIoT contract §7.6](rodak-aiot-contract-v1.md)). Rodak implements the server side. A
  2026-11-27 joint run on BigSmart observed captions switching at the written frame, signal-driven
  inbox sync, and on-device complete and snooze reaching the server.
- **Announce playback sessions** (implemented and host-verified): MQTT `voice.announce` opens a
  playback-only voice session
  ([voice contract §8](rodak-realtime-voice-contract-v1.md#8-server-initiated-announce)). The
  MQTT worker admits the request locally and sends one ACK. The session starts on the
  `wake_notify` task. A busy Assistant keeps one latest-wins record. The service discards each
  record 30 s after admission and prevents a later binding from opening it
  ([announce admission](architecture.md#server-initiated-announce-admission)).
  `tests/voice_volume_service/` covers the state machine, admission, and binding fence. No
  hardware run exists.
- **Background work and MQTT structure** (implemented and host-verified): Appearance and Inbox
  sync defer on lock-free Voice, Camera, Display, and OTA observations. The observations gate
  only those two consumers ([busy gates](architecture.md#background-busy-gates)).
  `UnifiedMqttService` keeps the transport and authority boundaries and delegates domain work to
  a fixed dispatch table and three handlers
  ([MQTT dispatch](architecture.md#mqtt-dispatch-and-handlers)). The `SystemWorkQueue`
  foundation is host-only: the default firmware does not compile it and no production service uses
  it ([work queue](architecture.md#system-work-queue-foundation)). Host suites
  `system_work_queue`, `resource_arbiter`, and `mqtt_dispatch` run in the release host runner.
  These changes add no device evidence.
- **Internal work slots** (implemented and host-verified): OTA, LAN first setup, and setup-QR
  hand their flash, NVS, and deep-TLS work to `app_main` through one slot each. LAN and QR use a
  single-lock slot, so their constructors allocate no extra internal-RAM mutex. If no task is
  bound, the hand-over fails visibly and runs nothing on a PSRAM stack. The main loop pumps the
  slots once each, in the order OTA, LAN, QR
  ([internal work slots](architecture.md#internal-work-slots)). No hardware run exists.
- **Wave 2 firmware core modularization and defect fixes** (implemented and host-verified):
  `DisplayService` gates the first shared frame behind the LVGL privacy-hide redraw and rolls back
  `capture_publishing_` on OOM. `RecorderApp` enforces atomic single-flight for speaker test tones.
  `CloudBindingCoordinator` runs Settings Bound/Unbound transitions in the background with Inbox
  epoch guarding. `main.cc` delegates input routing (`InputRouter`), shared busy-gate policy
  (`busy_gate_policy.h`), serial voice diagnostics, and `RODAKOS_RELEASE_TESTS`-only wiring.
  `HomeApp` splits into `HomeCollectionModal` and `HomeArrangeController` with a merged header timer
  and factory-injected `HomePageSession`. `VoiceAudioFrontend` adds `SubmitAnnounceWork` and splits
  out `VoiceDiagnosticAudioBuffer` and `VoiceWakeEvaluator`. `DeviceCloudConfigService` splits JSON,
  HTTP, 3-namespace NVS, and rollback transactions while preserving on-device NVS layout.
  `OtaUpdateService` reclaims the 6 KiB `ota_report` internal stack across exponential timer backoff
  while routing `RefreshCloudConfig()` to the `app_main` stack (`tests/ota_security`
  `ota_report_service`). No hardware run exists for these refactors. Existing device gates remain
  open.
- **Wave 4 lifecycle, lock, and dependency hardening** (implemented and host-verified, with cold
  boot, preserved-NVS Wi-Fi, and MQTT connection hardware-verified on `COM6`,
  [#86](https://github.com/rymcu/rodakos/pull/86)): the build compiles `espressif/cjson` 1.7.19~2
  through a checked overlay that removes the `global_error` write from every `cJSON_Parse*` call
  ([dependency maintenance](dependency-maintenance.md#cjson-parse-error-overlay)). MQTT Host
  fixtures carry per-case lock identity under TSan. `WebRtcCameraService` publishes its terminal
  state outside both locks, holds a Start generation across synchronous `NEW_CONNECTION` re-entry,
  and admits data-channel open only by lease. `FileManagerApp` and `SystemInfoApp` share
  single-flight SD-probe slots in PSRAM with same-core stack reclamation. `LightService` uses a
  plain `std::mutex`. `VoiceAssistantService` splits its inbound queue and status light into
  single-lock value types. `SystemWorkQueue` stays out of the production build. Production DIRAM
  is 170,045 B (16 B below the baseline), with no added `pthread_mutex_init` or `__cxa_atexit`.
  A 2026-12-07 incremental flash of package `20261207-103021` on `COM6` passed Recovery handoff,
  boot health, local OTA confirmation, preserved-NVS Wi-Fi, and `UnifiedMqtt` online health
  ([OTA release readiness](ota-release-readiness.md)). Interactive Camera, slow-SD, voice-light,
  and OTA device gates remain open.
- **Wave 5 architecture governance** (implemented and host-verified, with cold boot, preserved-NVS
  Wi-Fi/MQTT, and a 12-turn live voice dialogue/barge-in window hardware-verified on `COM6`,
  `b7b41f3d` to `76f55d48`): a root `ruff.toml` (exclude boundary only, no global `ignore`, no new
  `# noqa`) clears 51 diagnostics in 19 Python files and gates `tools/run_release_host_checks.sh`
  and the host-checks workflow with `ruff==0.15.12`
  ([host CI](host-ci.md)). `VoiceAssistantService` splits three header-only value collaborators,
  and `UnifiedMqttService` splits two lock-free ones. `RodakRealtimeVoiceTransport` folds
  `frame_mutex_` into its leaf lock (four to three semaphores)
  ([architecture](architecture.md#service-notes)). Test code fixes a display ACK test race.
  Host runner (scope all) passed with ASan/UBSan, cJSON TSan, and 11/11 voice negative controls.
  The production build is 7,603,936 B packaged (`ota_0` 46% free), DIRAM 170,045 B (no change from
  baseline), and `pthread_mutex_init` count 16 (no change). Recovery is 270,544 B. A 2026-12-07
  incremental flash of package `20261207-184718` on `COM6` measured `+84 B` live internal SRAM
  headroom and passed 12 live dialogue turns (`1,242` Opus frames, `write_failures=0`, background
  token renewal). It exposed `-6 dB` analog-headroom barge-in threshold scaling and post-barge-in
  discarded-turn follow-up re-arming as open voice work
  ([OTA release readiness](ota-release-readiness.md)). Existing device gates remain open.
- **Wave 6 voice recovery and analog-headroom barge-in** (implemented and host-verified, with cold
  boot, preserved-NVS Wi-Fi/MQTT, automated multi-turn/barge-in/live-mic voice runs, and bounded
  Camera smoke observed on `COM6`, `da1b632b` to `781b6d35`): `UnifiedMqttService` decouples
  voice-recovery deferral from idle token renewal polling and silently resets after a self-healing
  reconnect. With the ES7210 `-6 dB` analog-gain backoff, `VoiceBargeInPolicy` applies a `1/4`
  power conversion, while `VoiceAudioFrontend` holds the gain for `600 ms` after AFE `VAD_SPEECH`
  (capped at `15 s`), carries frame-level `adc_headroom` across the `200 ms` AFE pipeline window,
  and keeps the dual-mic `ResetSession()`. `VoiceAssistantService` consumes `frame.adc_headroom`
  and, after a `hybrid-fallback` barge-in discards an empty ASR result, restores listening with an
  `epoch=0` `vad:start/end`. Host runner (scope all) passed `ruff check`, 52 suites under
  ASan/UBSan/LSan, cJSON TSan, 11/11 voice negative controls, UI glyphs, 8 Python unittest groups
  (161/161), and 5/5 JPEG negative controls. The ESP-IDF 6.0.2 static build of all three artifacts
  gives `7,603,776 B` unbundled (`7,604,672 B` packaged `20261208-071326`, `ota_0` 46% free),
  resident DIRAM `170,045 B` (`+0 B`), `main.cc` `pthread_mutex_init` count 16, and Recovery
  `270,544 B`. A 2026-12-08 unattended `COM6` run on `20261208-071326` passed Recovery handoff,
  first boot, 3-turn follow-up (`324` frames), 2x consecutive barge-in (`173` frames), and live
  physical-mic playback (`204` frames, 0 false triggers) with `write_failures=0` and zero false
  MQTT recovery deferral logs across 8 sessions. Camera smoke observed clean `STREAMOFF` teardown
  and zero heap drift alongside pre-existing DVP `VS-ISR OVF` and post-voice supervisor stack
  watermark (`3,812 B`) notes ([OTA release readiness](ota-release-readiness.md)). High-volume
  (`>= 80`) `24 dB` acoustic barge-in, live server empty-ASR discard, and existing release gates
  remain open.
- **Wave 7 DVP startup/ISR race hardening and VoiceWakeService supervisor stack headroom**
  (implemented, host-verified, and cold-boot/post-voice Camera smoke + multi-turn/barge-in voice
  hardware-verified on `COM6`):
  `VoiceWakeService` raises its PSRAM supervisor stack from `6,144` to `8,192 B` (`+2,048 B` PSRAM,
  zero internal SRAM cost) and extracts `[[gnu::noinline]]` helpers (`PollAssistantStateLocked`,
  `ExpireUnconfiguredIdentityLocked`, `ExpireActiveIdentityLocked`) so `SupervisorTick` (`80 B`
  frame) and `ReconcileIdentityLocked` (`128 B` frame) stay shallow before deeper runtime/stop calls.
  In the checked camera overlay (`tools/prepare_camera_teardown_patch.py`), `common_video_start`
  starts `ESP_CAM_SENSOR_DVP` sensors before `esp_cam_ctlr_start` while preserving upstream
  controller-before-sensor startup and rollback for non-DVP sensors. `esp_cam_new_dvp_ctlr_ext`
  sets `GPIO_INTR_DISABLE` before `gpio_isr_handler_add`. `dvp_vsync_isr` and `dvp_receive_isr`
  share IRAM-only `dvp_isr_try_enqueue` (zero flash calls in linked ELF) with spinlock-cached queue
  and state checks (`dvp_receive_isr` gated to `DVP_CAM_FSM_RXING`). `dvp_cam_ctlr_start` resets
  stale queue events, re-posts `DVP_CAM_EVENT_SHUTDOWN` on concurrent shutdown, advances a
  spinlock-guarded `stream_generation`, and re-disables VSYNC if stop/teardown races
  `gpio_intr_enable` while restoring VSYNC if a concurrent `stop -> start` already reactivated the
  stream. `dvp_cam_ctlr_register_event_callbacks` and `dvp_cam_ctlr_stop` synchronize teardown,
  FSM, callback, and generation state under `spinlock`. `dvp_task` keeps the
  `DVP_CAM_EVENT_RECV_DATA` hot path in IRAM, moves per-frame `dvp_handle_sync_end` to flash, and
  unifies the `dvp_stopping_locked` (`teardown_started || stream_stop_requested ||
  shutdown_requested`) predicate plus `stream_generation` checks across `dvp_task`, lock-guarded
  `on_trans_finished`/`on_get_new_trans` callbacks, `dvp_start_capturing_if_active`,
  `dvp_enable_vsync_if_active`, and `dvp_cam_ctlr_start`. Host checks passed `ruff check`
  (`0.15.12`), all 52 suites under ASan/UBSan/LSan (including `camera_teardown_patch` 53/53,
  `camera_worker_lifecycle` 2/2 with 18/18 negative controls, and `voice_wake_service` 2/2).
  `display_control_ack_service` `rodakos_display_preopen_negative_controls` exceeded its
  pre-existing 400 s CTest timeout on WSL 9p I/O and passed 18/18 in 430.6 s when run directly with
  the same ASan/UBSan flags. cJSON strict TSan, 11/11 voice negative controls, UI glyphs, 8 Python
  unittest groups (161/161), 5/5 JPEG negative controls, and strict `setarch -R` TSan on
  `camera_worker_lifecycle` (30/30) and `voice_wake_service` also passed. The ESP-IDF 6.0.2
  3-artifact static build gives Production OFF `7,607,248 B` unbundled (`ota_0` 45.50% free),
  resident DIRAM `169,413 B` (`-632 B` vs Wave 6 baseline `170,045 B`), `main.cc`
  `pthread_mutex_init` count `16` (`+0`), `0` `__cxa_atexit` in modified units, zero test/fault
  symbol leaks, and verified `camera-teardown-linked.json` and `screen-jpeg-linked.json`.
  Diagnostic ON is `7,632,976 B` (`ota_0` 45.32% free, DIRAM `171,937 B`). Recovery is `338,592 B`
  (`factory` 87.08% free). A 2026-12-08 unattended `COM6` run on packaged Production OFF
  `20261208-185552` (`7,607,248 B`) passed `-VerifyOnly`, preserved-NVS incremental flash, first
  boot (`internal_free=57,763 B`, `supervisor_stack_min_free=7,152 B`), clean-boot 3-cycle Camera
  smoke (`software-smoke-observed`, `failures: []`, `error: 0`, `111/115/94 ms` first frames,
  `0` `VS-ISR OVF`/`E:RX`, `supervisor_stack_min_free=6,592 B`), multi-turn voice (`--turns 3`,
  `797` Opus frames, `write_failures=0`) + consecutive barge-in (`--barge-in --interruptions 2`,
  `542` Opus frames, `write_failures=0`), and post-voice 3-cycle Camera smoke
  (`software-smoke-observed`, `failures: []`, `error: 0`, `105/135/117 ms` first frames, `0`
  `VS-ISR OVF`/`E:RX`, `internal_heap_median_drop=0.0 B`, `supervisor_stack_min_free=6,000 B >=
  4,096 B`) ([OTA release readiness](ota-release-readiness.md)). Existing release gates remain open.
- **Architecture V2 modularization and multi-target closure (Phases 0–4)** (implemented and
  host-verified, no hardware run recorded, [#90](https://github.com/rymcu/rodakos/pull/90)–[#94](https://github.com/rymcu/rodakos/pull/94),
  `1899ed2` to `4b7c433`): splits the repository into an always-discovered system core under
  `components/` (`rodakos_core`, `rodakos_cloud`, `rodak_ota_state`, `rodakos_hal_boards`,
  `esp_board_manager`) with machine-enforced header isolation (`rodakos_core ⊬ rodakos_cloud`,
  `rodakos_cloud ⊬ UI/media`) and opt-in feature modules under `rodakos_modules/*` selected before
  `project()` (Stage A) from `board.json` or `product.json` into isolated per-target
  `build/<target>/` and `dependencies.lock` directories. It unifies boot execution behind
  `rodak::Run(...)` and `rodak::RunStandardProduct(...)`, converges `main/headless_runtime.cc` onto
  `RunStandardProduct`, and adds declarative `UserApp` / `UserAppRuntime`, the zero-extra-stack
  `AppActorLoop` on `app_main`, `MqttCommandLedger` `in-flight` tracking, 4-layer
  `SDKCONFIG_DEFAULTS`, Board Manager `-a/--amend` (`board_amend.yaml`) dirty checks, Direct A/B
  OTA (`partitions_4m_ab.csv`, `rodakos-ota-v2`), `SerialConsoleTransport` (`UART0`/`CH343P`,
  USB Serial/JTAG, and dual S3), Stage B Kconfig leaf-driver trimming
  (`CONFIG_RODAKOS_IOT_DRIVER_AHT20/SHT3X/RELAY`, `CONFIG_RODAKOS_UI_CJK_FONT`), zero-heap
  `ActuatorHub` + pre-latched `GpioRelayDriver`, and the first 4 MiB no-PSRAM hybrid display
  product `products/env_display_node` (`ST7789` 240x240 + `AHT20`/`SHT3x`). All 4 boards and
  `products/env_display_node` build in ESP-IDF 6.0.2 CI with headless builds excluding LVGL,
  ESP-SR, WebRTC, camera, and TinyUSB. Physical device bring-up and BigSmart V2 regression remain
  open ([Architecture V2 blueprint](architecture-v2-blueprint.md),
  [modular AIoT design](modular-aiot-design.md)).
- **Headless and provisioning stack budgets** (implemented, with `serial_prov` verified on
  `rymcu_esp32_devkitc` `COM7`, [#96](https://github.com/rymcu/rodakos/pull/96), `a4b97c1`): raises
  `kProvisioningTaskStackBytes` from `6,144 B` to `8,192 B` (`stack_min_free=1,944 B` on `COM7`
  during fresh `server_trust` provisioning) and raises `CONFIG_ESP_MAIN_TASK_STACK_SIZE` in
  `sdkconfig.defaults.headless` from `8,192 B` to `10,240 B` after observing an `884 B` watermark
  on the headless `app_main` loop.
- **Camera capture PSRAM peak and churn reduction** (implemented and host-verified, no COM6 run
  recorded, [#97](https://github.com/rymcu/rodakos/pull/97), `394cd48`): lowers `esp_peer` SCTP
  send/recv cache config in `webrtc-peer-config.h` from `800 KiB` (`400 KiB` / `400 KiB`) to
  `224 KiB` (`160 KiB` send / `64 KiB` recv). The actual change in the largest contiguous PSRAM
  block awaits COM6 measurement. `CameraService::PreviewTask` reuses `latest_frame_.rgb565` with
  in-place 180-degree rotation (`-150 KiB` peak, zero per-frame churn), and `JpegEncodeGate` shares
  one aligned JPEG output scratch buffer across `DisplayService` and `CameraService::CaptureJpeg`.
- **Architecture V2.1 trimming closure** (implemented and host-verified, static builds only, no
  hardware run recorded, [#98](https://github.com/rymcu/rodakos/pull/98), `394cd489` to `da745f21`
  merged as `efa154b`): see
  [Architecture V2.1 trimming closure](#architecture-v21-trimming-closure).
- **Architecture V2.2 trimming** (implemented and host-verified, static builds only, no hardware
  run recorded, no firmware release, measured at `6224873f`): see
  [Architecture V2.2 trimming](#architecture-v22-trimming).
- **Architecture V2.3 trimming** (implemented and host-verified across all 9 ESP-IDF 6.0.2 static
  build targets and live Stage A/B CI audits; default BigSmart 16-app boot, preserved-NVS
  Wi-Fi/MQTT, 3-boot `Main health` heap variance, `internal_largest >= 8,192 B`, and 3-cycle Camera
  smoke hardware-verified on `COM6`; `rymcu_esp32s3_devkitc_1` 3-boot baseline, V2.3 trimmed
  `env_display_node` LVGL `CompactDisplaySession` DMA boot, and `N8R2` 2 MiB Quad-PSRAM node boot +
  `UnifiedMqtt connected=1` hardware-verified on bare `COM8`; unwired peripherals, `ESP32`/`ESP32-C3`
  DevKits, and firmware release remain open): see
  [Architecture V2.3 trimming](#architecture-v23-trimming) and
  [OTA release readiness](ota-release-readiness.md).

## Architecture V2.1 trimming closure

V2.1 makes Stage A feature recipes and Stage B resolved configuration fail closed. The rules,
the valid and rejected recipes, the two CI-only link probes, and the recorded `esp_lvgl_port`
boundary live in [Architecture V2 blueprint §7](architecture-v2-blueprint.md#7-v21-feature-recipe-rules-stage-a--resolved-configuration-rules-stage-b).
The declarative `battery` rule lives in
[modular AIoT design](modular-aiot-design.md#declarative-product-features-capabilities-and-the-battery-boundary).

**Verification boundary**: pre-merge candidate `da745f21` had only software, Host, and local
ESP-IDF 6.0.2 static build evidence. After merge, hosted GitHub Actions passed on `efa154b`
([firmware build 49438043250](https://github.com/rymcu/rodakos/actions/runs/49438043250),
[host checks 49438043267](https://github.com/rymcu/rodakos/actions/runs/49438043267)). Future
hardware acceptance uses merged `efa154b` artifacts, not earlier PR builds. We flashed no device
and ran no physical acceptance.

Static builds at candidate `da745f21` (ESP-IDF 6.0.2). The deltas compare with the original
baseline `394cd489`. Every production image has the same size as at D2 `4aef2cc4` (delta 0 B).
Remaining space = slot capacity − image size. All 4 MiB targets use the same value for `ota_0` and
`ota_1`. "Named components" counts the non-empty entries of `build_components` in
`project_description.json`. Each production list also has one empty entry, so its raw list length
is one higher (187/66/152/151/156/160/156 in table order).

| Target | Image (B) | Δ vs `394cd489` | Slot (capacity B) | Remaining (B) | Internal SRAM `394cd489` -> `da745f21` | `.dram0.data` / `.dram0.bss` (B) | Named components |
| --- | ---: | ---: | --- | ---: | --- | --- | ---: |
| `rymcu_bigsmart` | 7,631,504 | −1,152 | `ota_0` (13,959,168) | 6,327,664 | DIRAM 170,181 -> 170,165, IRAM 16,384 | 46,406 / 17,800 -> 17,784 | 186 |
| Recovery | 338,864 | 0 | `factory` (2,621,440) | 2,282,576 | DIRAM 45,888, IRAM 16,384 (no change) | 12,601 / 2,944 | 65 |
| `rymcu_esp32_devkitc` | 1,486,048 | −11,392 | `ota_0`/`ota_1` (1,900,544) | 414,496 | IRAM 69,587 (no change), DRAM 61,271 -> 61,263 | 36,495 / 24,776 -> 24,768 | 151 |
| `rymcu_esp32c3_devkitm_1` | 1,622,336 | −12,928 | `ota_0`/`ota_1` (1,900,544) | 278,208 | DRAM 118,314 -> 118,306 | 32,236 / 24,800 -> 24,792 | 150 |
| `rymcu_esp32s3_devkitc_1` | 1,498,816 | −11,248 | `ota_0`/`ota_1` (1,900,544) | 401,728 | DIRAM 119,345, IRAM 16,384 (no change) | 39,730 / 23,176 | 155 |
| `env_display_node` | 1,743,664 | −7,088 | `ota_0`/`ota_1` (1,900,544) | 156,880 | DIRAM 120,764 -> 120,748, IRAM 16,384 | 39,953 / 24,008 -> 23,992 | 159 |
| `esp32s3_devkitc_psram_node` | 1,509,920 | −11,184 | `ota_0`/`ota_1` (1,900,544) | 390,624 | DIRAM 127,465 -> 127,449, IRAM 16,384 | 40,882 / 23,416 -> 23,400 | 155 |
| `ci_mid_ui_apps_probe` (CI only) | 1,126,912 | — | `ota_0`/`ota_1` (1,900,544) | 773,632 | — | — | 159 |
| `ci_rtc_display_probe` (CI only) | 313,072 | — | `ota_0`/`ota_1` (1,900,544) | 1,587,472 | — | — | 163 |

- **BigSmart**: the build added or removed no component compared with the baseline. The built-in
  app set and the 11-step boot order did not change. `screen-jpeg-linked.json` (scope `full`,
  `allocator_link_verified=true`, bound to the SHA-256 of the current ELF) and
  `camera-teardown-linked.json` both report `success=true`.
- **`env_display_node`**: compared with the baseline, the build removes `rodak_appearance`. It no
  longer compiles `appearance_service.cc`, `phone_shell.cc`, or `qmi8658_motion_sensor.cc`. No
  other target added or removed a component.
- **D3 CI trimming audit** on the real build graph, compiled sources, and ELF. This was a local
  audit of the candidate builds with the Board Manager output captured at that time
  (`evidenceMode` `coordinator-candidate-build-with-captured-board-generation`), not a hosted
  GitHub Actions run. All C-family objects are `VALID` (1,515 for `env_display_node`, 1,542 for
  `ci_mid_ui_apps_probe`, and 1,533 for `ci_rtc_display_probe`). The audit rejects all 6
  cross-recipe controls. Real ESP-IDF CMake rejects all 6 Stage A negative controls.
- **Host and Python**: on a WSL Debian ext4 clone, `tools/run_release_host_checks.sh` passed
  completely, including `ruff check` (all checks passed) and 100% of the CTest suites.
  `tools/check_aiot_contract.py` passed. Board generation ran 18 tests: 16 passed and 2 skipped
  because the ESP-IDF source that ADC metadata extraction needs was absent. `test_firmware_ci.py`
  passed 97 tests (LF checkout). On a Windows CRLF checkout, `test_firmware_ci.py` passed 97 tests
  and board generation passed 18 tests.
- **Device acceptance still required** (not done in this closure):
  - COM7 Direct A/B OTA, bootloader rollback, 5 s long-press factory reset, and AHT20/SHT3x/Relay
    on hardware.
  - C3 and S3 DevKit boot on hardware.
  - 24 h soak of `env_display_node`.
  - BigSmart 3-boot `Main health` heap variance.
  - Device observation of the recorded `esp_lvgl_port 2.8.0~1` partial DMA allocation boundary.

The V2.1 table above is history at candidate `da745f21`. For the current static sizes, see
[Architecture V2.2 trimming](#architecture-v22-trimming).

## Architecture V2.2 trimming

V2.2 extends the V2.1 rules in three parts. The rules live in
[Architecture V2 blueprint §7](architecture-v2-blueprint.md#7-v21-feature-recipe-rules-stage-a--resolved-configuration-rules-stage-b).

- **A. Stage A before `project()`**: root `CMakeLists.txt` also rejects a missing module
  prerequisite (`usb_msc` -> `storage`, `voice` -> `audio`, `camera` -> `audio` + `jpeg_alloc`),
  `usb_msc` on a chip without USB OTG, media modules on a chip without PSRAM support, these
  modules on any chip other than `esp32s3`, and a cached or exported `IDF_TARGET` that is not the
  board chip. Board devices and pins stay in the board layer.
- **B. Stage B Kconfig leaves**: iot_kit `RELAY` and `SSD1306` drivers, the lunar and boot
  wordmark fonts, LAN onboarding and serial provisioning, and six app leaves (Calendar, Clock,
  Messages, Smart, System Info, WoL). Every new leaf defaults to `y`. The earlier `WAKE_AEC`,
  `WAKE_AGC`, and `WAKE_CHIME` leaves guard code inside shared voice units and remove no
  translation unit. V2.2 only makes their owner resolution stricter. The outbound realtime voice
  builders follow Stage A `voice`, not a Stage B leaf.
- **C. Battery and apps**: the Standard runtime constructs a `BatteryMonitor` only for a
  validated declarative `battery=true` claim. The six app leaves let a recipe keep only Home and
  Settings.
- **CI**: `firmware_ci.py` runs 11 more Stage A negative controls from its own table (the six
  V2.1 controls stay) and audits Stage B on the resolved `sdkconfig`, compiled sources, and ELF of
  each trimmed target and of the default BigSmart build
  ([blueprint §7.5](architecture-v2-blueprint.md#75-ci-stage-b-audit-v22)).

**Verification boundary**: only software, Host, and local ESP-IDF 6.0.2 static build evidence
exists. We flashed no device and ran no physical acceptance. There is no V2.2 firmware release,
and this page claims no final gate and no hardware pass. Real battery ADC readings are
unverified. Only host tests and synthetic gate inputs exercise the positive battery path.

Static builds at `6224873f4687fa2536514d807d7e55090874bc16` (ESP-IDF 6.0.2). Remaining space =
slot capacity − image size. The 4 MiB slot is 1,900,544 B. The BigSmart `ota_0` slot is
13,959,168 B. `mid-min` and `big-nosystem` are local measurement variants, not CI targets or
products.

| Target | Image (B) | Remaining (B) | Internal SRAM (B) |
| --- | ---: | ---: | --- |
| `rymcu_bigsmart` (16 apps) | 7,631,008 | 6,328,160 | DIRAM 170,165, External RAM 35,148, IRAM 16,384 |
| `rymcu_bigsmart`, `CONFIG_RODAKOS_APP_SYSTEM_INFO=n` (15 apps, Themes kept) | 7,606,432 | 6,352,736 | DIRAM 170,113, External RAM 35,068, IRAM 16,384 |
| `rymcu_esp32_devkitc` | 1,486,608 | 413,936 | IRAM 69,587, DRAM 61,423 |
| `rymcu_esp32c3_devkitm_1` | 1,623,264 | 277,280 | DRAM 118,458 |
| `rymcu_esp32s3_devkitc_1` | 1,498,784 | 401,760 | DIRAM 119,489, IRAM 16,384 |
| `esp32s3_devkitc_psram_node` | 1,509,856 | 390,688 | DIRAM 127,593, IRAM 16,384 |
| `esp32_oled_button_node` | 1,369,152 | 531,392 | DRAM 62,165, IRAM 61,787 |
| `env_display_node` | 1,740,800 | 159,744 | DIRAM 120,892, IRAM 16,384 |
| `ci_mid_ui_apps_probe` (CI only, 8 apps) | 1,121,056 | 779,488 | DIRAM 62,104, IRAM 16,384 |
| `ci_mid_ui_apps_probe`, all six app leaves `n` (Home and Settings only) | 1,039,136 | 861,408 | DIRAM 62,052, IRAM 16,384 |
| `ci_rtc_display_probe` (CI only) | 312,560 | 1,587,984 | DIRAM 62,508, IRAM 16,384 |

- **App leaves**: turning off the six app leaves on the mid probe (8 -> 2 apps) saves 81,920 B of
  image and 52 B of DIRAM. Turning off System Info on BigSmart (16 -> 15 apps, Themes kept) saves
  24,576 B of image, 52 B of DIRAM, and 80 B of External RAM.
- **Default targets**: compared with the commit before the app leaves (`ae7ba99f`), the nine
  default targets have the same image size and RAM. Compared with `64bcb430`, the battery change
  moves the seven production images by −16 B (BigSmart) to +304 B
  (`rymcu_esp32c3_devkitm_1`). The two CI probes and all RAM figures stay the same.
- **Device acceptance still required** (not done in V2.2):
  - Every V2.1 item above.
  - Boot and run each trimmed image on hardware: `env_display_node` with its fonts, SSD1306, and
    relay off, and BigSmart with the default 16 apps.
  - Calendar without the lunar font, boot logo without the EDIX wordmark, and Settings without
    System Info on a real screen.
  - LAN first setup and serial provisioning on the default images, and provisioning on a recipe
    that turns one of them off.
  - Wake AEC, AGC, and chime on BigSmart.
  - Battery voltage and charge readings from a real ADC on a validated `battery=true` product.
- **Not recorded**: a firmware CI run of the 11 V2.2 Stage A negative controls and the V2.2
  Stage B audit in real ESP-IDF CMake. A host test runs the 11 controls against the root
  `CMakeLists.txt` in CMake script mode.

The V2.2 table above is history at `6224873f`. For the current static sizes, see
[Architecture V2.3 trimming](#architecture-v23-trimming).

## Architecture V2.3 trimming

V2.3 completes the two-stage trimming matrix across four domains. The full rules live in
[Architecture V2 blueprint §7](architecture-v2-blueprint.md#7-v21-feature-recipe-rules-stage-a--resolved-configuration-rules-stage-b)
and [modular AIoT design §2](modular-aiot-design.md#2-modular-feature-trimming-matrix-feat_).

- **Cross-chip UI and module decoupling**: `rodakos_ui` opens across `esp32`, `esp32c3`, and
  `esp32s3`, while `appearance` remains gated to PSRAM-capable chips (`esp32` / `esp32s3`).
  `rodakos_camera` drops its `rodakos_audio` and `esp_http_server` dependencies (`SetupQrAudioFocus`
  interface; `camera` now requires only `jpeg_alloc`), and `rodakos_storage` decouples from
  `rodakos_camera` via weak chart-page symbols.
- **Media, storage, voice, and 14-app Stage B leaves**: adds default-`y` Stage B switches for
  `rodakos_storage` (`OTA_SD_RECOVERY`, `WEB_FILES`), `rodakos_camera` (`SETUP_QR`, `CALIBRATION`),
  `rodakos_audio` (`MUSIC_PLAYER`, `RECORDER`), `rodakos_voice` (`LOCAL_WAKE` omitting the 2,203,819 B
  `srmodels.bin` MultiNet bundle while keeping cloud/button/announce `VoiceAssistantService`, plus
  `DIAGNOSTICS`), and the remaining 8 feature-derived apps (`ASSISTANT`, `CAMERA`, `FILES`, `GYRO`,
  `MUSIC`, `PHOTOS`, `RECORDER`, `THEMES`) so all 14 non-core apps are independently switchable
  alongside cross-component `inbox_*` (`APP_MESSAGES`), `wake_on_lan_*` (`APP_WOL`), and
  `lunar_calendar.cc` (`APP_CALENDAR`) trimming.
- **4 MiB flash slimming**: adds `UI_ICON_FONT` (20 px) and `UI_LARGE_ICON_FONT` (30 px),
  `IOT_ACTUATOR_HUB`, `IOT_STATUS_LED`, `SensorHubService` auto-omission when both `AHT20` and
  `SHT3X` are `n`, and splits `RealtimeVoiceSessionGate` plus inbound realtime voice parsers into
  `realtime_voice_only.cc` with zero-ABI voice/appearance guards in `rodakos_cloud`.
  `env_display_node` disables `UI_ICON_FONT`, `UI_LARGE_ICON_FONT`, and `IOT_ACTUATOR_HUB`
  (`−22,112 B` vs V2.2); `esp32_oled_button_node` disables `IOT_ACTUATOR_HUB` (`−13,760 B` vs V2.2);
  and every 4 MiB headless board/product shrinks by `13,456`–`15,152 B`.
- **Standard product capabilities and battery boundary**: expands `product.json` to 9 capabilities
  (`sd_storage`, `audio_output`, `motion_sensor` added, all defaulting to `false`) and allows
  `battery=true` on `headless-aiot` and with a confined, symlink-free, YAML-validated, hash-stamped
  `amend_dir`.
- **Live ESP-IDF 6.0.2 CI audits**: `firmware_ci.py` runs all 18 Stage A negative controls (6 D2 +
  12 CI table) against real ESP-IDF 6.0.2 CMake, 6 cross-recipe negative controls, full Stage B
  resolved-`sdkconfig`/source/ELF audits across `env_display_node`, `ci_mid_ui_apps_probe`,
  `ci_rtc_display_probe`, and `rymcu_bigsmart` (`DIRAM 170,181 B`, `External RAM 35,148 B`,
  `IRAM 16,384 B`, 16 registered apps, `screen-jpeg-linked.json` and `camera-teardown-linked.json`
  both `success=true`), and headless/amend audits across the remaining 5 targets.

**Verification boundary**: software, Host (WSL ASan/UBSan/TSan + Python/CMake gate suites), and
local Windows ESP-IDF 6.0.2 static build + live `firmware_ci.py` audit evidence covers all 9
targets. On `COM6` (`rymcu_bigsmart`), package `20261219-150117` (`7,617,072 B`) passed `-VerifyOnly`,
preserved-NVS flash, all 9 boot health markers (16 registered apps, `VoiceWakeService` boot
`internal_free=58,491 B` / `internal_largest=28,672 B`), preserved Wi-Fi + `UnifiedMqtt connected=1`,
3-cycle Camera smoke (`software-smoke-observed`, `failures: []`, `error: 0`, open
`internal_largest=8,704 B`, idle `12,288 B`, `internal_heap_median_drop=0 B`), and 3-boot
`Main health` variance (`internal_free` `46,443..46,855 B`, span `412 B`; `internal_largest`
`12,800..21,504 B >= 8,192 B`; `stack_min_free=5,316 B`). On bare `COM8`
(`RYMCU ESP32-S3-DevKitC-1`, `ESP32-S3-WROOM-1-N8R2`, without external ST7789 glass, AHT20/SHT3x, or
GPIO relay wired), `rymcu_esp32s3_devkitc_1` (`1,485,184 B`) passed 3-boot Direct A/B `ota_0`
confirmation, preserved-NVS Wi-Fi + `UnifiedMqtt connected=1`, and `Main health`
(`internal_free=157,664..157,704 B`, span `40 B`; `internal_largest=98,304..102,400 B`;
`stack_min_free=2,640..2,784 B`); V2.3 trimmed `env_display_node` (`1,718,688 B`) initialized SPI
ST7789 + LVGL `CompactDisplaySession` (`240x240`, `DMA=11,520 B`, Montserrat font fallback), degraded
cleanly to `sensor_status=offline`, and reached `UnifiedMqtt connected=1`
(`internal_free=125,952 B`, `internal_largest=69,632 B`, `dma_largest=79,872 B`,
`stack_min_free=5,768 B`); and `esp32s3_n8r2_psram_node` (`1,491,088 B`, `CONFIG_SPIRAM_MODE_QUAD=y`)
verified the 2 MiB 80 MHz Quad-PSRAM pool and reached `UnifiedMqtt connected=1`
(`internal_free=195,319 B`, `psram_free=2,050,168 B`, `psram_largest=2,031,616 B`,
`stack_min_free=2,816 B`) ([OTA release readiness](ota-release-readiness.md)). Physical ST7789 panel
inspection, wired AHT20/SHT3x/Relay peripheral tests, and `rymcu_esp32_devkitc` /
`rymcu_esp32c3_devkitm_1` hardware runs remain open.

| Target | Image (B) | Δ vs V2.2 (B) | Slot capacity (B) | Remaining (B) | Named components |
| --- | ---: | ---: | ---: | ---: | ---: |
| `rymcu_bigsmart` (16 apps) | 7,616,112 | −14,896 | 13,959,168 | 6,343,056 | 186 |
| `rymcu_esp32_devkitc` | 1,472,832 | −13,776 | 1,900,544 | 427,712 | 151 |
| `rymcu_esp32c3_devkitm_1` | 1,608,112 | −15,152 | 1,900,544 | 292,432 | 150 |
| `rymcu_esp32s3_devkitc_1` | 1,485,184 | −13,600 | 1,900,544 | 415,360 | 151 |
| `esp32s3_devkitc_psram_node` | 1,496,400 | −13,456 | 1,900,544 | 404,144 | 151 |
| `esp32_oled_button_node` | 1,355,392 | −13,760 | 1,900,544 | 545,152 | 151 |
| `env_display_node` | 1,718,688 | −22,112 | 1,900,544 | 181,856 | 155 |
| `ci_mid_ui_apps_probe` (CI only, 8 apps) | 1,106,544 | −14,512 | 1,900,544 | 794,000 | 155 |
| `ci_rtc_display_probe` (CI only) | 312,560 | 0 | 1,900,544 | 1,587,984 | 159 |

## Open work

| Area | Remaining work | Owner document |
| --- | --- | --- |
| Production release | Generate and deploy the production key. Do a wired Recovery migration with readback. Run an offline-signed Rodak OTA. | [Production signing](production-signing.md), [#30](https://github.com/rymcu/rodakos/issues/30) |
| Power interruption | Build a controlled power fixture. Cut power during download, FAT flush/rename, flash writes, and NVS writes. | [OTA release readiness](ota-release-readiness.md#interruption-matrix), [#29](https://github.com/rymcu/rodakos/issues/29) |
| Qualification soak | Run the eight-hour soak on an ordinary build with the 8 KiB gate for closed Camera. Set the open-Camera threshold from a TLS/MQTT/screen test during Camera. | [OTA release readiness](ota-release-readiness.md#resource-failures-and-soak), [#28](https://github.com/rymcu/rodakos/issues/28) |
| Architecture V2 BigSmart regression | Post-V2/V2.3 preserved-NVS flash, 9-marker boot log, 3-boot `Main health` internal-heap variance (`412 B` span), `internal_largest >= 8,192 B` (`8,704 B` camera-open / `12,288 B` idle), and 3-cycle Camera smoke passed on `COM6` (`20261219-150117`). Live post-V2.3 multi-turn voice dialogue smoke on `COM6` remains open. | [Architecture V2 blueprint](architecture-v2-blueprint.md#6-empirical-measurements--closure-notes), [OTA release readiness](ota-release-readiness.md) |
| Multi-target AIoT and hybrid products | `rymcu_esp32s3_devkitc_1` (`N8R2` on `COM8`) passed 3-boot Direct A/B `ota_0` confirmation, `RODAK_PROVISION_READY`, preserved-NVS Wi-Fi/MQTT, `app_main` watermark (`stack_min_free=2,640..5,768 B`), `env_display_node` SPI+LVGL `CompactDisplaySession` DMA init, and 2 MiB Quad-PSRAM pool bring-up. Still open: bring up `rymcu_esp32_devkitc` and `rymcu_esp32c3_devkitm_1`, test MQTT command/shadow under load, Direct A/B cloud OTA with rollback, 5 s physical factory reset, wired `AHT20`/`SHT3x` + `GpioRelayDriver` / `ActuatorHub`, physical ST7789 visual check, and a 24 h soak of `products/env_display_node`. | [Modular AIoT design](modular-aiot-design.md), [Architecture V2 blueprint](architecture-v2-blueprint.md#6-empirical-measurements--closure-notes) |
| Architecture V2.1 device acceptance | Run COM7 Direct A/B OTA, rollback, 5 s reset, and AHT20/SHT3x/Relay. Boot C3/S3 DevKits. Run `env_display_node` 24 h soak, BigSmart 3-boot heap variance, and `esp_lvgl_port` 2.8.0~1 DMA boundary check. Only static builds exist. | [V2.1 trimming closure](#architecture-v21-trimming-closure), [Architecture V2 blueprint](architecture-v2-blueprint.md#74-recorded-sdk-boundary-not-fixed) |
| Architecture V2.2 device acceptance | Boot the trimmed images on hardware. Check Calendar without the lunar font, the boot logo without the wordmark, and Settings without System Info. Run LAN first setup and serial provisioning, BigSmart wake AEC/AGC/chime, and real battery ADC readings. Only static builds exist, and there is no V2.2 firmware release. | [V2.2 trimming](#architecture-v22-trimming), [Architecture V2 blueprint §7](architecture-v2-blueprint.md#7-v21-feature-recipe-rules-stage-a--resolved-configuration-rules-stage-b) |
| Architecture V2.3 device acceptance | Default BigSmart 16-app V2.3 build passed on `COM6` (`20261219-150117`), and bare `COM8` (`ESP32-S3-WROOM-1-N8R2`) passed `rymcu_esp32s3_devkitc_1` 3-boot, V2.3 trimmed `env_display_node` (icon fonts and `ActuatorHub` off) LVGL DMA + MQTT boot, and 2 MiB Quad-PSRAM V2.3 node boot. Still open: physical ST7789 glass and wired AHT20/SHT3x inspection on `env_display_node`, `esp32_oled_button_node` (with `ActuatorHub` off) on `ESP32`, a `VOICE_LOCAL_WAKE=n` cloud/button/announce voice flavor on BigSmart, physical battery ADC readings on a `headless-aiot` or confined-`amend_dir` `battery=true` node, and hardware runs of `sd_storage`, `audio_output`, and `motion_sensor` Standard capabilities. | [V2.3 trimming](#architecture-v23-trimming), [Architecture V2 blueprint §7](architecture-v2-blueprint.md#7-v21-feature-recipe-rules-stage-a--resolved-configuration-rules-stage-b) |
| Smart "My Home" | Implement household-wide Rodak device display and 6-primitive control over pinned HTTPS with a shared `CloudSyncWorker` and PSRAM Slab storage. Cover Phase 0 contract/schema, Phase 1 Rodak server, Phase 2 firmware service, and Phase 3A–3C UI with the BigSmart 8 KiB DMA gate. | [Smart Home design](smart-home-design.md), [#84](https://github.com/rymcu/rodakos/issues/84) |
| Resource failures | DMA/IRQ/cache-off failures, physical SD removal and slow cards. Voice during the local Camera app is not tested. By design, Camera audio focus blocks it. | [Camera diagnostics](camera-teardown-diagnostics.md), [#28](https://github.com/rymcu/rodakos/issues/28) |
| Camera image | Physical color, exposure and optics with a test chart. Camera supply rails. | [Camera diagnostics](camera-teardown-diagnostics.md) |
| Trusted server recovery | New-address and single-interface roaming, stale DNS caches, AP isolation, unknown SSIDs, damaged/missing trust recovery | [Trusted server discovery](trusted-server-discovery.md), [#33](https://github.com/rymcu/rodakos/issues/33) |
| Home and Shell | Physical swipes, Arrange, page restoration, readability, three-page turnover with the 25-app test flavor | [Home validation](home-layout-design.md#validation-boundary), [#27](https://github.com/rymcu/rodakos/issues/27) |
| Voice | Music/Recorder coexistence, repeated-wake suppression, TTS tail, acoustic barge-in with real talkers at different distances and playback volumes, false accept/reject rates, and long-duration measurements. | [Voice verification](voice-assistant.md#verification-gates), [AEC integration](voice-aec-integration.md), [wake evaluation](voice-wake-evaluation.md#not-done-yet), [#23](https://github.com/rymcu/rodakos/issues/23), [#63](https://github.com/rymcu/rodakos/issues/63) |
| Captions and message center | Device checks: caption-to-speaker offset for short and long replies, barge-in clearing, and no caption in the first display-share frame. Also check the Home unread dot and pull-down band on GT911, internal SRAM/DMA during inbox sync, and offline or 待核对 recovery. | [Voice contract §6.2](rodak-realtime-voice-contract-v1.md), [AIoT contract §7.6](rodak-aiot-contract-v1.md) |
| Announce playback | Device runs for playback-only start, no follow-up, no reconnect, wake-word stop, `busy` ACK, and 30 s deferred discard. Also test rebind during admission and urgent announce during music. | [Voice contract §8](rodak-realtime-voice-contract-v1.md#8-server-initiated-announce), [AIoT contract](rodak-aiot-contract-v1.md) |
| Background work and MQTT | Device runs for Appearance and Inbox deferral during voice, streams and OTA, and for the MQTT handler split (commands, effects, streams, OTA notification). Device runs for LAN first setup and setup-QR saves through the `app_main` internal work slots. Any move of a service onto a `SystemWorkQueue` lane needs its own approval, stack and internal SRAM measurements, and device evidence. | [Architecture](architecture.md#system-work-queue-foundation), [#28](https://github.com/rymcu/rodakos/issues/28) |
| LAN first setup | Hardware runs for a wrong code, an expired request and a user cancel | [LAN first setup](lan-onboarding-design.md) |
| Cloud diagnosis | Real credential expiry/revocation, DNS/HTTP cancellation latency, device typography and touch | [Cloud diagnosis](voice-assistant.md#device-cloud-diagnosis-and-recovery), [#24](https://github.com/rymcu/rodakos/issues/24) |
| Voice identity | NVS power-cut/reboot, clock sync, model recovery under pressure, multi-speaker and two-device isolation | [Identity validation](voice-identity-wake-word.md#validation-gates) |
| Audio and light | Codec start/stop failure recovery, audible output, RGB driver failures and physical light output | [MQTT volume effects](mqtt-volume-effects.md), [MQTT light effects](mqtt-light-effects.md) |
| Media and input | Physical SD/touch, remote-input timing under load, GT911 touch | [Media browsing](media-browsing.md), [Media save](media-save.md), [Command boundary](mqtt-command-semantics.md#command-results-and-replay-boundary) |
| Board telemetry | Battery/charging readings on hardware, I2C/SD/memory-pressure diagnostics | [AIoT device properties](rodak-aiot-contract-v1.md#9-shadow-and-telemetry) |

The recorded COM3 voice, provisioning, WebRTC and appearance gates stay accepted within their
documented limits. An ordinary regression rerun is not new evidence for the production key, power
loss, acoustics or resource exhaustion.

## Deferred design decisions

- Keep free drag deferred until physical tests prove paging and touch together.
- Extend host LVGL coverage into PhoneSystem policy when the tests can isolate its hardware
  dependencies.
- Refine service-backed status, app capability visibility in Settings and System, and consistent
  back/home transitions. Decide the preferred capture location: `/photos` or `/DCIM`.
- Native capabilities stay descriptive metadata. A future untrusted MiniApp runtime needs a
  separate capability broker, per-app storage, resource limits, authenticated transport and
  signed staged installation. See [OpenOS comparison](openos-comparison.md).
- Swipe unlock stays a privacy cover until the firmware has PIN, encrypted storage, Secure Boot
  and Flash Encryption policies.
- Consider Board Manager IMU metadata only when Board Manager has a first-class device type for it.
- Expand the Smart app from local board-light control to household-wide Rodak "My Home" device
  display and capability-driven control over pinned HTTPS without adding a second internal-SRAM
  sync stack. See [Smart Home design](smart-home-design.md) and
  [#84](https://github.com/rymcu/rodakos/issues/84).

## Maintenance rules

- Use [firmware download](firmware-download.md) for the supported build/package/flash flow. Keep
  the Recovery partition layout and the Board Manager ownership of generated code.
- Record the source, package, hashes and device windows of each new candidate as a dated section.
  Put it in [OTA release readiness](ota-release-readiness.md) or in the feature document that owns
  it. Then update the baseline and the open-work table on this page.
- Do not add dated logs to this page or to `README.md`.
- Disable test-only populations and fault-injection flavors before normal device use.
- Runtime binary plug-in loading, execution of application images directly from SD, and a parallel
  hand-written board layer stay outside the current scope.
