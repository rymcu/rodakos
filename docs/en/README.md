# RodakOS

[简体中文](../../README.md)

RodakOS is ESP-IDF firmware for ESP32-family boards. Its default flagship target is the RYMCU BigSmart board (ESP32-S3, 320x240 touch Phone OS). The same repository builds 4 MiB headless and compact-display AIoT nodes across ESP32, ESP32-C3, and ESP32-S3 through two-stage compile-time trimming. It uses ESP-IDF 6.0.2, LVGL 9.3, and Espressif Board Manager.

## Choose a Build

| Device | Board or product | Stage A features | Update layout |
| --- | --- | --- | --- |
| Sensor node | `rymcu_esp32_devkitc`, `rymcu_esp32c3_devkitm_1`, `rymcu_esp32s3_devkitc_1` | `iot_kit` | 4 MiB Direct A/B |
| Sensor node with Octal PSRAM | [`esp32s3_devkitc_psram_node`](../../products/esp32s3_devkitc_psram_node/product.json) | `iot_kit` | 4 MiB Direct A/B |
| 128x64 OLED and button | [`esp32_oled_button_node`](../../products/esp32_oled_button_node/product.json) | `iot_kit` | 4 MiB Direct A/B |
| 240x240 sensor display | [`env_display_node`](../../products/env_display_node/product.json) | `iot_kit`, `ui` | 4 MiB Direct A/B |
| 320x240 touchscreen | `rymcu_bigsmart` | Full Phone OS, voice, camera, media | 16 MiB SD + Recovery |

Select Stage A modules (`iot_kit`, `storage`, `usb_msc`, `jpeg_alloc`, `ui`, `appearance`, `motion`, `audio`, `voice`, `camera`, `rtc`, `apps`) in `board.json` or `product.json`. Then select drivers, fonts, and built-in apps in Kconfig (Stage B). For example, the [display product](../../products/env_display_node/product.json) uses LVGL without the desktop shell, motion service, or appearance packages. Its [user defaults](../../products/env_display_node/sdkconfig.defaults.user) omit the CJK font. See [roadmap](roadmap.md) for build sizes and open hardware gates.

The [OLED product](../../products/esp32_oled_button_node/product.json) uses a 1 KiB framebuffer and runs without LVGL. The [peripheral guide](../../site/content/en/docs/3.hardware/2.custom-peripherals.md) covers wiring, button events, and telemetry. You can also launch [RodakOS Studio](tools/configurator.md) (`rodakos_studio.ps1`) for visual module selection, 2D/3D pin conflict checks, browser draft recovery, two-stage trimming, and local flashing.

## Features

- **Phone OS shell**: static app registry, single lifecycle host, navigation, and a Shell-owned Lock Screen and Control Center above the active app.
- **Home**: versioned exact-ID layout in `home/layout`, folders, and an Arrange mode with one guarded save. Home supports up to eight pages plus a read-only `All Apps` page. Only the active page and its two neighbors keep their LVGL widgets. See [Home layout](home-layout-design.md).
- **Built-in apps**: Home, Settings, Photos, Camera, Clock, Calendar, Files, Gyro, System, Music, Recorder, Assistant, Smart, Wake (Wake-on-LAN), Themes, and Messages. Messages provides a message center with todo complete and snooze actions. See [AIoT contract](rodak-aiot-contract-v1.md). Stage A module selection and Stage B `CONFIG_RODAKOS_APP_*` switches drop disabled apps at compile time.
- **Hardware services**: LCD, backlight, cached GT911 touch polling, WiFi, SD card with path-scoped leases, and early-boot USB MSC mode. Also covers audio playback and recording, GC0308 camera, QMI8658 motion (gated by `motion`), RGB light, and battery monitor. Heavy devices open on demand rather than at boot.
- **Modular AIoT nodes**: declarative `products/<product>/product.json` targets and 4 MiB `rymcu/ESP32-Open` boards run `UserApp` callbacks on `app_main` through `AppActorLoop`. They allocate zero extra task stacks. Optional `rodakos_iot_kit` adds hot-plug `AHT20` and `SHT3x` sensors, `ActuatorHub` with `GpioRelayDriver`, `SSD1306` OLED support, and `HeadlessStatusLed`. See [Architecture V2 blueprint](architecture-v2-blueprint.md) and [modular AIoT design](modular-aiot-design.md).
- **IO10 key**: a single click toggles Control Center, a double click opens Smart, and a long press locks the device. Custom NVS bindings override these defaults.
- **Voice**: local MultiNet wake word (`ni hao da ke`) with dual-band wake echo cancellation, conversation ADC headroom normalization, owner volume-ceiling arbitration, gain control, and a wake chime. It runs `rodak-realtime-voice/v1` sessions over pinned WSS with full-duplex AEC and barge-in. A separate playback task handles replies and playback-only announcements (`voice.announce`), distinguishes interrupted playback from normal completion, and closes realtime sessions on local stop. It also renders reply captions, turn progress, and versioned voice identity. Firmware registers no MCP tools, and the server drives volume and light through correlated MQTT effects. See [voice assistant](voice-assistant.md) and [voice AEC integration](voice-aec-integration.md).
- **Rodak cloud**: supports MQTT provisioning, same-authority credential refresh, shadow, and telemetry. Also handles correlated volume and light effects, connection-bound command results, and WebRTC peers over MQTT signaling. See [Rodak AIoT v1 contract](rodak-aiot-contract-v1.md).
- **Trusted server**: a server identity pins HTTPS, MQTTS, and WSS to a stable `.local` host name. USB provisioning installs this identity, or LAN first setup installs it with a 6-digit screen code (SRP6a). Firmware authenticates each DNS-SD candidate before promoting a route and registers its `rodakos-xxxxxx` mDNS and DHCP host name. See [trusted server discovery](trusted-server-discovery.md) and [LAN first setup](lan-onboarding-design.md).
- **OTA**: BigSmart uses immutable Recovery, an isolated `ota_state` journal, SD-staged updates into one 13.3125 MiB `ota_0` slot, per-task RSA-2048 manifests, and offline production signing. See [MQTT and SD Recovery OTA](mqtt-ota-sd-recovery.md). 4/8/16 MiB AIoT boards and products use Direct A/B OTA (`ota_0`/`ota_1`, `partitions_4m_ab.csv`, `partitions_8m_ab.csv`, `partitions_16m_ab.csv`, `rodakos-ota-v2`).
- **Appearance**: signed SD packages for boot logo, wallpaper, and theme with publisher confirmation and next-boot trial protection. See [appearance customization](appearance-customization.md).

Production release remains **NO_GO**. Open gates include the production signing root, real power cuts, the eight-hour qualification soak, and remaining hardware checks. The [roadmap](roadmap.md) tracks open work, and [OTA release readiness](../ota-release-readiness.md) keeps dated device evidence.

## Hardware and Frameworks

- **RYMCU BigSmart**: ESP32-S3, 16 MiB flash, and 8 MiB Octal PSRAM. Includes 320x240 ST7789 LCD, GT911 touch, PCA9557 IO expander, ES8311/ES7210 audio codecs, GC0308 DVP camera, WS2812 RGB, and LEDC backlight.
- **`rymcu/ESP32-Open` boards and products**: `rymcu_esp32_devkitc` (ESP32), `rymcu_esp32c3_devkitm_1` (ESP32-C3), and `rymcu_esp32s3_devkitc_1` (ESP32-S3), plus declarative products `env_display_node` (ST7789 + AHT20/SHT3x), `esp32_oled_button_node` (SSD1306 + button), and `esp32s3_devkitc_psram_node`. See [HAL Boards](components/rodakos_hal_boards.md).
- **Toolchain and frameworks**: ESP-IDF 6.0.2 with its locked Xtensa and RISC-V GCC toolchains, LVGL 9.3, `esp_lvgl_port` 2.8, Espressif Board Manager, and `rodakos_hal_boards`.

## Build and Flash

Activate the project-local ESP-IDF 6.0.2 environment once per shell session. The build, package, and flash scripts reject other IDF versions and require no global PowerShell profile. [Firmware build and flash](firmware-download.md) gives the full procedure.

```powershell
# Save local edits to the root sdkconfig before switching boards.
# The default BigSmart cold build clears build/, including isolated subdirectories.

# Activate ESP-IDF (prefers installed 6.0.2; -List prints all installed versions)
. .\activate_idf.ps1
. .\activate_idf.ps1 -Version v6.0.2

# Optional: open the local Visual Trim, 3D Pinout & Build Studio workbench
.\rodakos_studio.ps1

# First build, board switch, or rebuild after deleting generated board files (default: rymcu_bigsmart)
.\build_rodakos.ps1

# Build headless AIoT firmware for 4 MiB Direct A/B boards (-Isolated writes to build/<board>/)
.\build_rodakos.ps1 -Board rymcu_esp32_devkitc -Isolated
.\build_rodakos.ps1 -Board rymcu_esp32c3_devkitm_1 -Isolated
.\build_rodakos.ps1 -Board rymcu_esp32s3_devkitc_1 -Isolated

# Build declarative products into isolated build/<product>/ directories
.\build_rodakos.ps1 -Product env_display_node
.\build_rodakos.ps1 -Product esp32_oled_button_node
.\build_rodakos.ps1 -Product esp32s3_devkitc_psram_node

# Daily incremental build of the BigSmart ota_0 application
idf.py build

# Unified NVS-preserving incremental flash across BigSmart Recovery and Direct A/B targets
.\flash_rodakos.ps1 -Port COM3 -Product env_display_node -Mode PreserveNvs

# Build main + Recovery and a signed development package
.\build_ota_bundle.ps1 -SigningKeyPath C:\secure\ota-private.pem `
  -VerificationKeyPath C:\secure\ota-public.pem `
  -SigningTaskNo <rodak-task> -SigningVersion <compiled-version>

# Production: keep the private key offline and package with the public key only
.\build_ota_bundle.ps1 -VerificationKeyPath C:\secure\ota-public.pem `
  -SigningTaskNo <rodak-task> -SigningVersion <compiled-version> -OfflineSigning

# Refresh a Recovery-layout BigSmart device while preserving NVS and the OTA journal
.\flash_and_test.ps1 -Port COM3 -NoMonitor

# First Recovery-layout migration (erases all device state)
.\flash_and_test.ps1 -Port COM3 -Erase -NoMonitor
```

- Do not run root `idf.py flash` or `idf.py app-flash` on BigSmart. Those commands write into the small `factory` (Recovery) slot. Normal BigSmart OTA uploads only `build/rodakos.bin`.
- Without `-Erase`, `flash_and_test.ps1` and `flash_rodakos.ps1` verify the installed partition table and immutable Recovery digest first. They then write only `otadata` and `ota_0` and verify boot handoff logs.
- [Production signing](production-signing.md) covers offline signing, signature attachment, and flash readback.
- Git ignores Board Manager output under `components/gen_bmgr_codes/`. `generate_board_config.ps1` runs Board Manager generation (including `-Amend` `board_amend.yaml`), normalizes paths, and reconfigures CMake.
- `dependencies.lock` is the authoritative component lockfile for the default BigSmart build. Isolated targets maintain `build/<target>/dependencies.lock`. Each component pins managed versions in its `idf_component.yml`, verified by `tools/check_dependency_pins.py`.
- CMake generates reviewed overlays for managed components (codec, MQTT, cJSON, WebSocket, LVGL/LodePNG, camera/DVP, AES DMA, and screen JPEG allocator) from `cmake/` and `patches/`. Builds stop immediately if upstream sources drift. See [dependency maintenance](dependency-maintenance.md).

## BigSmart Simulator

Install the site dependencies with Node.js 24 and pnpm 12, then run `pnpm --dir site dev`. Open `/simulator/` to operate the LVGL screens on the V6 model, inspect the assembly, and export a 30 fps LCD track for Blender. The web preview includes a verified WebAssembly build. See [BigSmart Simulator](tools/simulator.md) to rebuild the module after UI changes, replay a gesture track, or update the 3D model.

## Host Tests

Host tests run under WSL or Linux outside the firmware build. Run a single suite with CMake and CTest:

```powershell
wsl -d Debian -- bash -lc '
  cmake -S /mnt/d/workspace/rodakos/tests/app_model \
        -B ~/.cache/rodakos-app-model -G Ninja -DCMAKE_BUILD_TYPE=Debug &&
  cmake --build ~/.cache/rodakos-app-model &&
  ctest --test-dir ~/.cache/rodakos-app-model --output-on-failure
'
```

The full release runner executes all suites with ASan/UBSan, leak detection, native cJSON TSan, `ruff`, and Python unit tests against the reviewed ESP-IDF 6.0.2 tree:

```bash
export RODAKOS_IDF_PATH=/path/to/esp-idf-v6.0.2
bash tools/run_release_host_checks.sh "$HOME/.cache/rodakos-release"
```

Each `tests/<suite>/README.md` states what the suite compiles and what remains hardware-only. See [host CI](host-ci.md) for dependencies and CI jobs, and [Desktop Icon Preview](tools/icon_preview.md) for PC icon-font rendering.

## Project Layout

```text
main/
├── main.cc                    # BigSmart entry (rodak::Run) and headless fallback entry
├── headless_runtime.{h,cc}    # Headless board wrapper delegating to RunStandardProduct
├── standard_product_runtime.* # Tier 1 Standard runtime and CompactDisplaySession
└── CMakeLists.txt             # Product/board entry wiring and generate_product_compose hook

products/
├── esp32_oled_button_node/    # ESP32-DevKitC with I2C SSD1306 OLED and GPIO button
├── env_display_node/          # Hybrid 4 MiB compact ST7789 + AHT20/SHT3x product
└── esp32s3_devkitc_psram_node/ # Headless ESP32-S3 Octal PSRAM product

recovery/                      # Immutable Recovery (factory) application

components/                    # Always-discovered mandatory core and HAL foundation
├── rodakos_core/              # Stage runner, platform helpers, WiFi, time, light, battery
├── rodakos_cloud/             # UnifiedMqtt, provisioning, server trust, OTA, UserApp runtime
├── rodak_ota_state/           # OTA journal, signature format, and release-test fault points
├── rodakos_hal_boards/        # Four board definitions (board.json, YAML, BigSmart PCA9557)
├── esp_board_manager/         # Espressif Board Manager
├── cmake_utilities/           # CMake helper utilities
├── json/                      # IDF 5 `json` name re-exported to managed cJSON for ESP-SR
└── gen_bmgr_codes/            # Generated board config (gitignored)

rodakos_modules/               # Opt-in Stage A feature modules (added before project())
├── rodakos_iot_kit/           # SensorHub (AHT20/SHT3x), ActuatorHub (Relay), SSD1306, status LED
├── rodakos_storage/           # FileService, path leases, SD OTA staging, WebFileSystemService
├── rodakos_usb_msc/           # Early-boot TinyUSB mass-storage gate
├── rodakos_jpeg_alloc/        # Shared JPEG allocator linker shim and JpegEncodeGate
├── rodakos_ui/                # LVGL wrapper, PhoneShell, InputRouter, Display/Appearance/Motion
├── rodakos_fonts/             # Font subset (Chinese glyphs, Ionicons UI icons, EDIX logo)
├── rodak_appearance/          # Signed appearance package parsing and policy
├── rodakos_audio/             # Codec adapters, AudioOutputService, Music, Recorder
├── rodakos_voice/             # MultiNet wake, dual-band Wake AEC/AGC, VoiceAssistantService, WSS
├── rodakos_camera/            # GC0308 camera service and setup QR scanner
├── quirc/                     # QR decoder library for setup QR
├── rodakos_rtc/               # Camera and screen-share WebRTC peer services
├── esp_peer/                  # WebRTC peer library (local copy with RodakOS fixes)
├── rodakos_apps/              # Stage A/B trimmed built-in Phone OS apps
└── rodakos_release_diag/      # Test-only diagnostics (compiled only if RODAKOS_RELEASE_TESTS=ON)

third_party/cjson/             # Vendored cJSON source for host and appearance builds
cmake/, patches/               # Reviewed overlays applied to managed components at build time
tools/                         # Studio configurator, icon preview, OTA signing, serial tools
tests/                         # Host test suites, one directory per suite
docs/                          # Chinese docs and docs/en/ English mirror docs
site/                          # Bilingual Nuxt documentation site and protocol lab
```

## Hardware Configuration

Board definitions live under `components/rodakos_hal_boards/boards/rymcu/<board>/`. For `rymcu_bigsmart`:

- `board.json`: board metadata, default Stage A features, partition file, and defaults chain.
- `board_devices.yaml`: LCD, touch, audio codecs, SD card, camera, buttons, and RGB light.
- `board_peripherals.yaml`: GPIO, I2C, SPI, SDMMC, ADC, DVP, and LEDC/RMT pins.
- `board_info.yaml` and `sdkconfig.defaults.board`: board identity and build defaults.
- `setup_device.c`: board initialization hooks, including the camera `DVP_EN` power reset.
- `components/rodakos_hal_boards/boards/rymcu/rymcu_bigsmart/components/esp_io_expander_pca9557/`: local PCA9557 IO-expander driver.

BigSmart is the default full Phone OS board (`16 MiB` flash, `partitions_16m.csv`, SD and Recovery OTA). Three headless AIoT boards (`rymcu_esp32_devkitc`, `rymcu_esp32c3_devkitm_1`, `rymcu_esp32s3_devkitc_1`) use `4 MiB` Direct A/B flash (`partitions_4m_ab.csv`, plus `partitions_8m_ab.csv` and `partitions_16m_ab.csv` in Studio). They support UART0 (`CH343P`) or USB provisioning, WS2812 status RGB, and `AHT20` or `SHT3x` I2C telemetry. `products/` contains three declarative reference products. See [modular AIoT design](modular-aiot-design.md). Board schematics live in `images/`. The open-source 3D parametric enclosure (`build123d`, STL/STEP, and assembly guide) lives in [BigSmart-Open (`enclosure/v6_parametric`)](https://github.com/rymcu/BigSmart-Open/tree/main/enclosure/v6_parametric).

BigSmart uses `partitions_16m.csv`. Firmware stages OTA payloads on the SD card, so internal flash holds an immutable Recovery and one large main application slot:

```csv
# Name,    Type, SubType, Offset,   Size,     Flags
nvs,       data, nvs,     0x9000,   0x6000,
otadata,   data, ota,     0xf000,   0x2000,
phy_init,  data, phy,     0x11000,  0x1000,
ota_state, data, nvs,     0x12000,  0x6000,
recovery,  app,  factory, 0x20000,  0x280000,
app,       app,  ota_0,   0x2a0000, 0xd50000,
coredump,  data, coredump,0xff0000, 0x10000,
```

Always write exact hexadecimal partition sizes. Shorthand values such as `1M` or `15M` trigger flash-capacity errors.

## Documentation

Core guides:

- [Architecture](architecture.md): layers, hardware services, and app model
- [Architecture V2 blueprint](architecture-v2-blueprint.md): two-stage trimming, module DAG, and Stage A/B fail-closed gates
- [Modular AIoT design](modular-aiot-design.md): 4 MiB boards, Direct A/B OTA, and `UserApp` products
- [Firmware build and flash](firmware-download.md), [RodakOS Studio](tools/configurator.md), and [Troubleshooting](TROUBLESHOOTING.md)
- [Roadmap](roadmap.md): current baseline and open gates
- [OTA release readiness](../ota-release-readiness.md): release gates and dated device evidence

Design and contracts:

- [Rodak AIoT v1 contract](rodak-aiot-contract-v1.md) with [command semantics](mqtt-command-semantics.md), [implementation notes](aiot-implementation-notes.md), and [machine-readable schemas](../../contracts/rodak-aiot/v1/README.md)
- [Rodak realtime voice v1 contract](rodak-realtime-voice-contract-v1.md) and [machine-readable schemas](../../contracts/rodak-realtime-voice/v1/README.md)
- [MQTT and SD Recovery OTA](mqtt-ota-sd-recovery.md) and [production signing](production-signing.md)
- [Serial provisioning](serial-provisioning.md), [trusted server and LAN discovery](trusted-server-discovery.md), [LAN first setup without USB](lan-onboarding-design.md), [QR code provisioning format](qr-provisioning.md), and [MQTT credential refresh](mqtt-credential-refresh.md)
- [Home layout and folder design](home-layout-design.md), [icon visual refresh](icon-visual-refresh.md), [Desktop Icon Preview](tools/icon_preview.md), [appearance customization](appearance-customization.md), [theme store design](theme-store-design.md), [smart home app design](smart-home-design.md), and [OpenOS comparison](openos-comparison.md)
- [Dependency maintenance](dependency-maintenance.md) and [HAL Boards](components/rodakos_hal_boards.md)

Features and CI boundaries:

- Voice: [assistant](voice-assistant.md), [AEC and barge-in](voice-aec-integration.md), [identity and wake word](voice-identity-wake-word.md), [wake word evaluation](voice-wake-evaluation.md), and [voice task retirement](voice-task-retirement.md)
- MQTT effects: [volume](mqtt-volume-effects.md) and [light](mqtt-light-effects.md)
- Media and storage: [music playback](music-playback.md), [Photos and Files browsing](media-browsing.md), and [media save](media-save.md)
- Video and lifecycle: [WebRTC peer integration](esp-peer-integration.md), [Camera teardown diagnostics](camera-teardown-diagnostics.md), and [task retirement](task-retirement.md)
- Appearance hardware evidence: [appearance verification](appearance-verification.md)
- CI and site: [host CI](host-ci.md), [firmware CI](firmware-ci.md), and [documentation site](site.md)
- Archive and agent rules: [historical plans](../archive/README.md) and [agent notes](../../AGENTS.md)

Each dated hardware record names the exact package digest observed on device. Record new hardware evidence in the owning feature document rather than in this README.

## Acknowledgments

The hardware abstraction layer builds on Espressif Board Manager and `components/rodakos_hal_boards`. The UI uses the font subset in `rodakos_modules/rodakos_fonts` for Chinese glyphs and Ionicons UI icons (MIT).
