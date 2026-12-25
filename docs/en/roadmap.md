# RodakOS Roadmap

> [简体中文](../roadmap.md)

Updated 2026-12-25. This page summarizes the current baseline (`05ac48c`) and the remaining open work. [OTA release readiness](../ota-release-readiness.md) and the feature documents linked below hold the dated candidate records (packages, digests, and serial windows). Earlier snapshots of this page live in the [documentation archive](../archive/README.md).

This page distinguishes three evidence levels:

- **Implemented**: the source path exists in the repository.
- **Host-verified**: a recorded software or host test exercised the path.
- **Hardware-verified**: a recorded device or hardware-fixture window exercised the path.

A new host test or local firmware build never closes an existing hardware gate.

## Release decision

Production release remains **NO_GO**. Three hard gates still block release:

- Production signing root deployment and an offline-signed Rodak OTA on hardware ([#30](https://github.com/rymcu/rodakos/issues/30)).
- Physical power cuts during download, FAT flush or rename, and flash or NVS writes ([#29](https://github.com/rymcu/rodakos/issues/29)).
- The eight-hour qualification soak on an identified ordinary production build ([#28](https://github.com/rymcu/rodakos/issues/28)).

GitHub Actions provide a regression signal rather than a delivery gate. Delivery gates consist of local host tests, local builds, package verification, and recorded device windows. See [host CI](host-ci.md) and [firmware CI](firmware-ci.md).

## Current baseline

- **Hardware platforms and build foundation.** Flagship ESP32-S3 BigSmart (16 MiB flash, 8 MiB PSRAM, `phone-os`, LVGL 9.3, and `esp_lvgl_port` 2.8) builds alongside three 4 MiB no-PSRAM boards. Those `rymcu/ESP32-Open` boards are `rymcu_esp32_devkitc`, `rymcu_esp32c3_devkitm_1`, and `rymcu_esp32s3_devkitc_1`. Three declarative `products/*` targets (`esp32s3_devkitc_psram_node`, `esp32_oled_button_node`, and `env_display_node`) also build under ESP-IDF 6.0.2. All targets share `components/rodakos_hal_boards`, Board Manager, and source-verified overlays ([dependency maintenance](dependency-maintenance.md), [Architecture V2 blueprint](architecture-v2-blueprint.md), [modular AIoT design](modular-aiot-design.md)).
- **OTA updates and offline signing.** BigSmart uses immutable Recovery, an isolated A/B state journal, and SD-staged `ota_0` updates. It verifies per-task RSA-2048 manifests attached in Rodak and supports offline signing tools ([production signing](production-signing.md)). End-to-end Rodak OTA (098/099) and all software-reset rows of the interruption matrix (100/101) pass on hardware.
- **Resource recovery.** Hardware runs pass single-point allocation failures across Home, image decode, Camera, voice, MQTT, OTA download, TLS, and NVS (095, 102). Hardware runs also pass real `STREAMON` OOM with retry (096) and arbitrary LVGL task allocation failure (097, while LVGL core sites recover via panic reboot). Stopping local or remote Camera restores the largest internal/DMA block to 8,192 bytes (085, 094), including the first post-Camera voice session (106).
- **Camera and voice arbitration.** Camera-time SRTP no longer allocates internal DMA bounce buffers (104). Starting a voice session stops any active remote Camera stream before opening the voice WebSocket (105).
- **Trusted onboarding and networking.** Devices install a pinned server certificate anchor over USB or LAN first setup (6-digit on-screen SRP6a code) for HTTPS, MQTTS, and WSS. Networking includes bounded DNS-SD route verification, same-authority MQTT client replacement, connection-epoch result isolation, background token renewal, and mDNS/DHCP host names ([trusted server discovery](trusted-server-discovery.md), [LAN first setup](lan-onboarding-design.md), [credential refresh](mqtt-credential-refresh.md)). LAN first setup passes on hardware across hotspots, Wi-Fi changes, and forged responders A/B/C (2026-10-18/20).
- **Apps and Shell.** Firmware uses static app registration, Shell-owned Lock Screen and Control Center, and exact-ID Home pages and folders. Home retains widgets only for the active page and neighbors ([Home layout](home-layout-design.md)) and renders category gradients with Ionicons line icons ([icon visual refresh](icon-visual-refresh.md)). The Themes app manages color presets, signed appearance status, and publisher trust ([theme store design](theme-store-design.md)).
- **Realtime voice and local wake.** Local MultiNet wake runs with wake-time AEC, AGC, silence-restarted detection windows, and a wake chime ([wake word evaluation](voice-wake-evaluation.md)). `rodak-realtime-voice/v1` sessions run a separate `assistant_play` task, a 20 s reply-stall watchdog, and versioned voice identity ([voice assistant](voice-assistant.md)). Firmware registers no on-device MCP tools and applies volume and light changes through MQTT effects.
- **Reply captions and message center** (implemented and host-verified, with 2026-11-27 BigSmart joint run and PR [#105](https://github.com/rymcu/rodakos/pull/105)). The Shell voice bar shows turn progress and `output.caption` text synced to written RAV1 frames. `VoiceCaptionTimeline` paginates cues across clause punctuation for 1–5 full lines without the former 40 px clip ([voice assistant](voice-assistant.md), [voice contract](rodak-realtime-voice-contract-v1.md)). `MessagesApp`, Home header badges, and Lock Screen counts follow `inbox/changed` and pinned HTTPS ([AIoT contract](rodak-aiot-contract-v1.md)). PR #105 adds explicit line heights, dynamic timestamp widths, title/summary deduplication, and `tests/messages_ui` inside `ui_shared_lvgl`.
- **Announce playback sessions (implemented and host-verified).** MQTT `voice.announce` opens a playback-only voice session on the `wake_notify` task ([voice contract](rodak-realtime-voice-contract-v1.md)). A busy assistant retains one latest-wins record, drops it after 30 s, and blocks later bindings from opening stale records ([architecture](architecture.md)). `tests/voice_volume_service/` covers admission and binding fences, with no hardware run recorded yet.
- **Background busy gates and MQTT dispatch split (implemented and host-verified).** Appearance and Inbox sync defer on lock-free Voice, Camera, Display, and OTA observations. `UnifiedMqttService` delegates domain messages to a fixed dispatch table and three handlers. `SystemWorkQueue` builds only in host tests ([architecture](architecture.md)).
- **Internal work slots** (implemented and host-verified). OTA, LAN first setup, and setup-QR hand flash, NVS, and deep-TLS work to `app_main` through one slot each ([architecture](architecture.md)). `app_main` pumps those slots in order OTA, LAN, QR, and unbound slots fail visibly rather than running on a PSRAM stack.
- **Wave 2 core modularization and defect fixes (implemented and host-verified).** `DisplayService` gates its first shared frame behind privacy-hide redraw and rolls back `capture_publishing_` on OOM. `RecorderApp` enforces single-flight test tones, and `CloudBindingCoordinator` guards background unbind epochs. `main.cc`, `HomeApp`, `VoiceAudioFrontend`, and `DeviceCloudConfigService` split focused collaborators. `OtaUpdateService` reclaims its 6 KiB `ota_report` internal stack across backoff timers.
- **Waves 4–7 lifecycle, governance, voice recovery, and DVP hardening** (verified on `COM6`, [#86](https://github.com/rymcu/rodakos/pull/86), `b7b41f3d`–`781b6d35`, Wave 7 `20261208-185552`). Covers the cJSON `global_error` overlay, lock-free terminal publication and generation leases in `WebRtcCameraService`, PSRAM single-flight SD probes, and root `ruff.toml` (`ruff==0.15.12`). It reduces voice and MQTT locks and scales ES7210 `-6 dB` barge-in power by `1/4` with empty-ASR follow-up recovery. `VoiceWakeService` raises its PSRAM supervisor stack to `8,192 B` (`6,000 B` post-voice watermark on `COM6`). DVP starts sensors before controllers with spinlock-guarded `stream_generation` and IRAM queue posting (`0` `VS-ISR OVF`/`E:RX` on `COM6`, [OTA release readiness](../ota-release-readiness.md)).
- **Architecture V2 modularization, headless stack budgets, and Camera PSRAM reduction ([#90](https://github.com/rymcu/rodakos/pull/90)–[#97](https://github.com/rymcu/rodakos/pull/97)).** Splits core components under `components/` (`rodakos_core ⊬ rodakos_cloud` and `rodakos_cloud ⊬ UI/media`) from Stage A opt-in modules under `rodakos_modules/*`. Converges boot onto `rodak::Run(...)` and `rodak::RunStandardProduct(...)` (including `main/headless_runtime.cc`). Adds declarative `UserApp`, zero-extra-stack `AppActorLoop`, 4-layer `SDKCONFIG_DEFAULTS`, Board Manager `board_amend.yaml` hash checks, Direct A/B OTA (`partitions_4m_ab.csv`), `SerialConsoleTransport`, and `products/env_display_node`. Raises provisioning stack to `8,192 B` (`1,944 B` free on `COM7`) and `sdkconfig.defaults.headless` main stack to `10,240 B`. Lowers `esp_peer` SCTP buffers from `800 KiB` to `224 KiB` and shares `JpegEncodeGate` scratch memory.
- **Architecture V2.1, V2.2, and V2.3 two-stage trimming closures.** See [Architecture V2.1 trimming closure](#architecture-v21-trimming-closure), [Architecture V2.2 trimming](#architecture-v22-trimming), and [Architecture V2.3 trimming](#architecture-v23-trimming) below.
- **BigSmart dual-band wake AEC, 24 dB headroom, ceiling arbitration, and local-stop `session.end`** (verified on `COM6` on 2026-12-22, [#108](https://github.com/rymcu/rodakos/pull/108), [#109](https://github.com/rymcu/rodakos/pull/109)). Adds complementary dual-band `WakeEchoFilter` with on-demand internal-SRAM hot tables during strong playback, cutting CPU cost over 2x via Xtensa float bit-casts (`d0a0e95`, `afa3a69`). Realigns MultiNet wake windows across the 525-sample pure-echo delay. Latches 24 dB conversation ADC headroom with 200–320 ms room-reverb decay tails in `VoiceBargeInPolicy` and adds an owner volume ceiling state machine. Gates serial diagnostic commands and `esp-dsp` linking behind `CONFIG_RODAKOS_VOICE_DIAGNOSTICS`. Sends `session.end` on local realtime exit and separates remote versus local playback stops ([AEC integration](voice-aec-integration.md), [voice contract](rodak-realtime-voice-contract-v1.md)).
- **Visual Configurator Studio and unified safe flash** (verified across host and browser suites, [#104](https://github.com/rymcu/rodakos/pull/104), [#106](https://github.com/rymcu/rodakos/pull/106), `a3ca068`–`05ac48c`). Provides a zero-dependency local HTTP/SSE configurator (`rodakos_studio.ps1`, `tools/configurator/`) with vendored minimal Three.js 0.187.0 3D pinout preview. Includes a guided wizard, a single-row expert top bar down to 900 px, per-tab 14-day browser draft restore, and clickable GPIO conflict links. Derives PSRAM summaries solely from module specs, supports `partitions_8m_ab.csv` and `partitions_16m_ab.csv` overrides, and verifies firmware reuse against active configs. Pairs with unified NVS-preserving `flash_rodakos.ps1` across 16 MiB Recovery and Direct A/B layouts, tested by `tests/configurator` and `tests/configurator/ui_smoke.js` ([Visual Configurator Studio](tools/configurator.md)).

## Architecture V2.1 trimming closure

V2.1 makes Stage A feature recipes and Stage B resolved configurations fail closed. Full rules, valid and rejected recipes, the two CI-only link probes, and the recorded `esp_lvgl_port` boundary live in [Architecture V2 blueprint](architecture-v2-blueprint.md). The declarative `battery` rule lives in [modular AIoT design](modular-aiot-design.md).

**Verification boundary.** Pre-merge candidate `da745f21` collected host and local ESP-IDF 6.0.2 static build evidence. After merge (`efa154b`), both hosted GitHub Actions workflows passed ([firmware build 49438043250](https://github.com/rymcu/rodakos/actions/runs/49438043250) and [host checks 49438043267](https://github.com/rymcu/rodakos/actions/runs/49438043267)). No device was flashed in that closure.

Static builds at candidate `da745f21` (ESP-IDF 6.0.2) compare against baseline `394cd489` (0 B delta against D2 `4aef2cc4`). Remaining space equals slot capacity minus image size, and every 4 MiB target uses 1,900,544 B for `ota_0` and `ota_1`. "Named components" counts non-empty `build_components` entries in `project_description.json` (raw array lengths are one higher due to one empty entry):

| Target | Image (B) | Δ vs `394cd489` | Slot (capacity B) | Remaining (B) | Internal SRAM `394cd489` -> `da745f21` | `.dram0.data` / `.dram0.bss` (B) | Named components |
| --- | ---: | ---: | --- | ---: | --- | --- | ---: |
| `rymcu_bigsmart` | 7,631,504 | −1,152 | `ota_0` (13,959,168) | 6,327,664 | DIRAM 170,181 -> 170,165, IRAM 16,384 | 46,406 / 17,800 -> 17,784 | 186 |
| Recovery | 338,864 | 0 | `factory` (2,621,440) | 2,282,576 | DIRAM 45,888, IRAM 16,384 (unchanged) | 12,601 / 2,944 | 65 |
| `rymcu_esp32_devkitc` | 1,486,048 | −11,392 | `ota_0`/`ota_1` (1,900,544) | 414,496 | IRAM 69,587 (unchanged), DRAM 61,271 -> 61,263 | 36,495 / 24,776 -> 24,768 | 151 |
| `rymcu_esp32c3_devkitm_1` | 1,622,336 | −12,928 | `ota_0`/`ota_1` (1,900,544) | 278,208 | DRAM 118,314 -> 118,306 | 32,236 / 24,800 -> 24,792 | 150 |
| `rymcu_esp32s3_devkitc_1` | 1,498,816 | −11,248 | `ota_0`/`ota_1` (1,900,544) | 401,728 | DIRAM 119,345, IRAM 16,384 (unchanged) | 39,730 / 23,176 | 155 |
| `env_display_node` | 1,743,664 | −7,088 | `ota_0`/`ota_1` (1,900,544) | 156,880 | DIRAM 120,764 -> 120,748, IRAM 16,384 | 39,953 / 24,008 -> 23,992 | 159 |
| `esp32s3_devkitc_psram_node` | 1,509,920 | −11,184 | `ota_0`/`ota_1` (1,900,544) | 390,624 | DIRAM 127,465 -> 127,449, IRAM 16,384 | 40,882 / 23,416 -> 23,400 | 155 |
| `ci_mid_ui_apps_probe` (CI only) | 1,126,912 | — | `ota_0`/`ota_1` (1,900,544) | 773,632 | — | — | 159 |
| `ci_rtc_display_probe` (CI only) | 313,072 | — | `ota_0`/`ota_1` (1,900,544) | 1,587,472 | — | — | 163 |

- **BigSmart.** Component membership, built-in apps, and the 11-step boot sequence stayed unchanged, and both `screen-jpeg-linked.json` (`full`) and `camera-teardown-linked.json` reported `success=true`.
- **`env_display_node`.** Removed `rodak_appearance` and omitted `appearance_service.cc`, `phone_shell.cc`, and `qmi8658_motion_sensor.cc`.
- **D3 CI trimming audit and host suites.** Every C/C++ object recorded `VALID` Ninja dependencies (1,515 for `env_display_node`, 1,542 for `ci_mid_ui_apps_probe`, and 1,533 for `ci_rtc_display_probe`). The audit rejected all 6 cross-recipe controls and 6 Stage A negative controls. WSL Debian ext4 passed `tools/run_release_host_checks.sh`, `tools/check_aiot_contract.py`, `test_firmware_ci.py` (97 tests), and board-generation tests.

The V2.1 table above preserves historical figures at `da745f21`. See [Architecture V2.3 trimming](#architecture-v23-trimming) for current static sizes.

## Architecture V2.2 trimming

V2.2 extended the V2.1 rules across three areas (see [Architecture V2 blueprint](architecture-v2-blueprint.md)):

- **A. Pre-`project()` Stage A gates.** Root `CMakeLists.txt` rejected missing prerequisites (`usb_msc` -> `storage`, `voice` -> `audio`, and `camera` -> `audio` + `jpeg_alloc` prior to V2.3). It also rejected `usb_msc` without USB OTG, media modules without PSRAM support, `esp32s3`-only modules on other chips, and mismatched `IDF_TARGET` values. Board devices (PCA9557 and GT911) stayed confined to the board layer.
- **B. Stage B Kconfig leaves.** Added default-`y` leaves for `rodakos_iot_kit` `RELAY` and `SSD1306` drivers, lunar and boot wordmark fonts, and LAN or serial provisioning channels. It also added six base app leaves (Calendar, Clock, Messages, Smart, System Info, and WoL) and moved outbound voice builders into a voice-gated unit.
- **C. Battery injection and CI Stage B audits.** Standard runtime constructed a single `BatteryMonitor` only for validated `battery=true` claims. `firmware_ci.py` added dedicated Stage A negative controls and Stage B `sdkconfig`, source, and ELF app-class audits.

**Verification boundary.** V2.2 (`6224873f4687fa2536514d807d7e55090874bc16`) recorded only host and local ESP-IDF 6.0.2 static build evidence with no device flash and no V2.2 firmware release:

| Target | Image (B) | Remaining (B) | Internal and External RAM (B) |
| --- | ---: | ---: | --- |
| `rymcu_bigsmart` (16 apps) | 7,631,008 | 6,328,160 | DIRAM 170,165, External RAM 35,148, IRAM 16,384 |
| `rymcu_bigsmart`, `CONFIG_RODAKOS_APP_SYSTEM_INFO=n` (15 apps) | 7,606,432 | 6,352,736 | DIRAM 170,113, External RAM 35,068, IRAM 16,384 |
| `rymcu_esp32_devkitc` | 1,486,608 | 413,936 | IRAM 69,587, DRAM 61,423 |
| `rymcu_esp32c3_devkitm_1` | 1,623,264 | 277,280 | DRAM 118,458 |
| `rymcu_esp32s3_devkitc_1` | 1,498,784 | 401,760 | DIRAM 119,489, IRAM 16,384 |
| `esp32s3_devkitc_psram_node` | 1,509,856 | 390,688 | DIRAM 127,593, IRAM 16,384 |
| `esp32_oled_button_node` | 1,369,152 | 531,392 | DRAM 62,165, IRAM 61,787 |
| `env_display_node` | 1,740,800 | 159,744 | DIRAM 120,892, IRAM 16,384 |
| `ci_mid_ui_apps_probe` (CI only, 8 apps) | 1,121,056 | 779,488 | DIRAM 62,104, IRAM 16,384 |
| `ci_mid_ui_apps_probe`, all six app leaves `n` (Home and Settings only) | 1,039,136 | 861,408 | DIRAM 62,052, IRAM 16,384 |
| `ci_rtc_display_probe` (CI only) | 312,560 | 1,587,984 | DIRAM 62,508, IRAM 16,384 |

Disabling all six base app leaves on `ci_mid_ui_apps_probe` (8 -> 2 apps) saved 81,920 B of flash and 52 B of DIRAM. Disabling System Info on BigSmart saved 24,576 B of flash, 52 B of DIRAM, and 80 B of External RAM. The table above is historical at `6224873f`. See below for current V2.3 static sizes.

## Architecture V2.3 trimming

V2.3 completes the two-stage compile-time trimming matrix across four domains (see [Architecture V2 blueprint](architecture-v2-blueprint.md) and [modular AIoT design](modular-aiot-design.md)):

- **Cross-chip UI opening and module decoupling.** `rodakos_ui` opens across `esp32`, `esp32c3`, and `esp32s3`, while `appearance` remains gated to PSRAM-capable chips (`esp32` and `esp32s3`). `rodakos_camera` drops its `rodakos_audio` and `esp_http_server` dependencies through `SetupQrAudioFocus` (`camera` now requires only `jpeg_alloc`), and `rodakos_storage` decouples from `rodakos_camera` via weak symbols.
- **Media, storage, voice, and 14-app Stage B leaves.** Adds default-`y` leaves for `rodakos_storage` (`OTA_SD_RECOVERY`, `WEB_FILES`), `rodakos_camera` (`SETUP_QR`, `CALIBRATION`), and `rodakos_audio` (`MUSIC_PLAYER`, `RECORDER`). Adds `rodakos_voice` `LOCAL_WAKE` (omitting 2,203,819 B `srmodels.bin` while keeping cloud/button/announce `VoiceAssistantService`) and `DIAGNOSTICS`. Also adds the 8 feature app leaves (`ASSISTANT`, `CAMERA`, `FILES`, `GYRO`, `MUSIC`, `PHOTOS`, `RECORDER`, `THEMES`) plus cross-component `inbox_*`, `wake_on_lan_*`, and `lunar_calendar.cc` trimming.
- **4 MiB flash slimming.** Adds `UI_ICON_FONT` (20 px), `UI_LARGE_ICON_FONT` (30 px), `IOT_ACTUATOR_HUB`, and `IOT_STATUS_LED`. Omits `SensorHubService` when `AHT20` and `SHT3X` are `n`, and moves `RealtimeVoiceSessionGate` plus inbound voice parsers into `realtime_voice_only.cc`. `env_display_node` shrinks by `22,112 B` versus V2.2, `esp32_oled_button_node` shrinks by `13,760 B`, and 4 MiB headless targets shrink by `13,456`–`15,152 B`.
- **Standard product capabilities and battery boundary.** Expands `product.json` to 9 capabilities, adding default-`false` `sd_storage`, `audio_output`, and `motion_sensor`. Permits `battery=true` on `headless-aiot` and on confined, symlink-free, YAML-validated, hash-stamped `amend_dir` recipes.
- **Live ESP-IDF 6.0.2 CI audits**. `firmware_ci.py` runs all 18 Stage A negative controls against real root `CMakeLists.txt` and 6 cross-recipe negative controls. It also runs full Stage B audits across trimmed targets and default BigSmart (`DIRAM 170,181 B`, `External RAM 35,148 B`, `IRAM 16,384 B`, 16 apps).

**Verification boundary.** Host tests (WSL ASan/UBSan/TSan and Python/CMake gates) plus local Windows ESP-IDF 6.0.2 static builds and `firmware_ci.py` audits cover every target. On `COM6` (`rymcu_bigsmart`), package `20261219-150117` (`7,617,072 B`) passed `-VerifyOnly`, preserved-NVS flash, boot health markers (16 apps, `internal_free=58,491 B`, `internal_largest=28,672 B`), and Wi-Fi + `UnifiedMqtt connected=1`. It also passed 3-cycle Camera smoke (`0` errors, open `internal_largest=8,704 B`, idle `12,288 B`, `0 B` median drop) and 3-boot `Main health` variance (`internal_free` `46,443..46,855 B`, span `412 B`, `internal_largest >= 8,192 B`, `stack_min_free=5,316 B`). On bare `COM8` (`RYMCU ESP32-S3-DevKitC-1`, `ESP32-S3-WROOM-1-N8R2`, without wired ST7789 glass, sensors, or relay), `rymcu_esp32s3_devkitc_1` (`1,485,184 B`) passed 3-boot Direct A/B `ota_0` confirmation, Wi-Fi + `UnifiedMqtt connected=1`, and `Main health` (`internal_free=157,664..157,704 B`, span `40 B`). Trimmed `env_display_node` (`1,718,688 B`) initialized SPI ST7789 + LVGL `CompactDisplaySession` (`240x240`, `DMA=11,520 B`), degraded cleanly to `sensor_status=offline`, and reached `UnifiedMqtt connected=1`. Finally, `esp32s3_n8r2_psram_node` (`1,491,088 B`, `CONFIG_SPIRAM_MODE_QUAD=y`) verified the 2 MiB 80 MHz Quad-PSRAM pool and reached `UnifiedMqtt connected=1` (`psram_free=2,050,168 B`, [OTA release readiness](../ota-release-readiness.md)). Physical panel inspection, wired peripherals, and `ESP32`/`ESP32-C3` DevKit runs remain open:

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
| Production release | Generate and deploy the production key. Run a wired Recovery migration with readback and an offline-signed Rodak OTA. | [Production signing](production-signing.md), [#30](https://github.com/rymcu/rodakos/issues/30) |
| Power interruption | Build a controlled power fixture and cut power during download, FAT flush or rename, flash writes, and NVS writes. | [OTA release readiness](../ota-release-readiness.md#interruption-matrix), [#29](https://github.com/rymcu/rodakos/issues/29) |
| Qualification soak | Run the eight-hour soak on an ordinary build with the 8 KiB closed-Camera gate and calibrate the open-Camera threshold under concurrent TLS/MQTT/display load. | [OTA release readiness](../ota-release-readiness.md#resource-failures-and-soak), [#28](https://github.com/rymcu/rodakos/issues/28) |
| Architecture V2/V2.3 BigSmart regression | V2.3 package `20261219-150117` passed boot, 3-boot heap variance, and Camera smoke on `COM6`, and PR #108/#109 recorded 2026-12-22 `COM6` dual-band wake AEC runs. Combined voice and media regression on the latest merged tip stays tracked. | [Architecture V2 blueprint](architecture-v2-blueprint.md), [OTA release readiness](../ota-release-readiness.md) |
| Multi-target AIoT and hybrid products | Bare `COM8` verified `rymcu_esp32s3_devkitc_1`, `env_display_node` LVGL DMA, and 2 MiB Quad-PSRAM boot. Still open: `rymcu_esp32_devkitc`, `rymcu_esp32c3_devkitm_1`, and `esp32_oled_button_node` bring-up, MQTT load tests, Direct A/B cloud OTA with rollback, 5 s physical reset, wired `AHT20`/`SHT3x`/relay and ST7789 visual checks, and a 24 h `products/env_display_node` soak. | [Modular AIoT design](modular-aiot-design.md), [Architecture V2 blueprint](architecture-v2-blueprint.md) |
| Architecture V2.1–V2.3 trimmed-flavor device acceptance | Verify the `esp_lvgl_port` `2.8.0~1` partial DMA boundary, screens without lunar font, wordmark, or System Info, disabled single provisioning channels, BigSmart `VOICE_LOCAL_WAKE=n` cloud/button/announce flavor, physical ADC battery readings, and `sd_storage`, `audio_output`, and `motion_sensor` Standard capabilities on hardware. | [V2.1 trimming closure](#architecture-v21-trimming-closure), [V2.2 trimming](#architecture-v22-trimming), [V2.3 trimming](#architecture-v23-trimming) |
| Smart "My Home" | Implement household-wide Rodak device display and 6-primitive control over pinned HTTPS with a shared `CloudSyncWorker` and PSRAM Slab storage within the BigSmart 8 KiB DMA gate. | [Smart Home design](smart-home-design.md), [#84](https://github.com/rymcu/rodakos/issues/84) |
| Resource failures | Test DMA/IRQ/cache-off failures, physical SD removal, and slow cards (local Camera blocks voice by audio-focus design). | [Camera diagnostics](camera-teardown-diagnostics.md), [#28](https://github.com/rymcu/rodakos/issues/28) |
| Camera image | Verify physical color, exposure, optics with a test chart, and camera supply rails. | [Camera diagnostics](camera-teardown-diagnostics.md) |
| Trusted server recovery | Test new-address and single-interface roaming, stale DNS caches, AP isolation, unknown SSIDs, and damaged or missing trust recovery. | [Trusted server discovery](trusted-server-discovery.md), [#33](https://github.com/rymcu/rodakos/issues/33) |
| Home and Shell | Verify physical swipes, Arrange, page restoration, readability, and three-page turnover with the 25-app test flavor. | [Home layout](home-layout-design.md), [#27](https://github.com/rymcu/rodakos/issues/27) |
| Voice | Verify Music/Recorder coexistence, repeated-wake suppression, TTS tail, real-talker acoustic barge-in across distances and volumes, false accept/reject rates, and long runs. | [Voice assistant](voice-assistant.md), [AEC integration](voice-aec-integration.md), [wake evaluation](voice-wake-evaluation.md), [#23](https://github.com/rymcu/rodakos/issues/23), [#63](https://github.com/rymcu/rodakos/issues/63) |
| Captions and message center | Verify caption-to-speaker offset on short and long replies, barge-in clearing, zero caption leak in the first display-share frame, GT911 unread dot and pull-down band, inbox sync SRAM/DMA headroom, and offline or pending-verification recovery. | [Voice contract](rodak-realtime-voice-contract-v1.md), [AIoT contract](rodak-aiot-contract-v1.md) |
| Announce playback | Verify playback-only start, no follow-up, no reconnect, wake-word stop, `busy` ACK, 30 s deferred discard, rebind during admission, and urgent announce during music on hardware. | [Voice contract](rodak-realtime-voice-contract-v1.md), [AIoT contract](rodak-aiot-contract-v1.md) |
| Background work, MQTT split, and work slots | Verify Appearance and Inbox deferral during voice/streams/OTA, MQTT four-handler routing, and LAN/QR saves through `app_main` work slots on hardware (moving any service onto `SystemWorkQueue` requires separate approval and SRAM evidence). | [Architecture](architecture.md), [#28](https://github.com/rymcu/rodakos/issues/28) |
| LAN first setup error paths | Run hardware checks for wrong codes, expired requests, and user cancellation. | [LAN first setup](lan-onboarding-design.md) |
| Cloud diagnosis | Verify real credential expiry or revocation, DNS/HTTP cancellation latency, on-device typography, and touch handling. | [Voice assistant](voice-assistant.md), [#24](https://github.com/rymcu/rodakos/issues/24) |
| Voice identity | Test NVS power-cut reboot, clock sync, model recovery under memory pressure, multi-speaker discrimination, and two-device isolation. | [Voice identity](voice-identity-wake-word.md) |
| Audio and light | Verify codec start/stop fault recovery, audible speaker output, RGB driver faults, and physical light output. | [MQTT volume effects](mqtt-volume-effects.md), [MQTT light effects](mqtt-light-effects.md) |
| Media and input | Test physical SD and touch behavior, remote-input timing under load, and GT911 touch stability. | [Media browsing](media-browsing.md), [Media save](media-save.md), [MQTT command semantics](mqtt-command-semantics.md) |
| Board telemetry | Verify hardware battery and charging readings plus I2C, SD, and memory-pressure diagnostics. | [AIoT contract](rodak-aiot-contract-v1.md) |

Recorded `COM3` voice, provisioning, WebRTC, and appearance gates remain accepted within their documented limits. An ordinary regression rerun never supplies new evidence for the production key, physical power loss, acoustics, or resource exhaustion.

## Deferred design decisions

- Keep free icon drag deferred until physical tests verify paging and touch together.
- Extend host LVGL tests into `PhoneSystem` policy once hardware dependencies are cleanly isolated.
- Refine service-backed status, app capability visibility in `Settings` and `SystemInfo`, consistent back/home transitions, and the default photo path (`/photos` versus `/DCIM`).
- Keep native capability fields descriptive only. Any future untrusted MiniApp runtime requires a dedicated capability broker, isolated storage, resource quotas, authenticated transport, and signed staged installation ([OpenOS comparison](openos-comparison.md)).
- Keep swipe unlock as a privacy cover until the firmware enforces PIN, encrypted storage, Secure Boot, and Flash Encryption policies.
- Revisit Board Manager IMU metadata only after upstream Board Manager defines a native IMU device type.
- Expand the Smart app from local board-light control to household-wide Rodak "My Home" display and capability control over pinned HTTPS. Keep sync on the shared worker without adding a second internal-SRAM stack ([Smart Home design](smart-home-design.md) and [#84](https://github.com/rymcu/rodakos/issues/84)).

## Maintenance rules

- Follow [firmware build and flash](firmware-download.md) for all supported build, package, and flash workflows. Preserve the 16 MiB Recovery layout, Direct A/B slot bounds, and Board Manager ownership of generated files.
- Record the source commit, package, digests, and serial windows of each candidate as a dated section in [OTA release readiness](../ota-release-readiness.md) or the owning feature document before updating this page.
- Never add dated chronological logs to this page or to root `README.md`.
- Turn off test-only app populations and fault-injection build switches before leaving any device in normal use.
- Runtime binary plug-in loading, direct execution of application images from SD, and any parallel hand-written board layer (`Do not add a hand-written main/board/`) remain outside project scope.
