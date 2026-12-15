# RodakOS

RodakOS is ESP-IDF firmware for ESP32-family boards. Its default flagship target is the RYMCU
BigSmart board (ESP32-S3, 320x240 touch Phone OS). The same repository also builds 4 MiB headless
and compact-display AIoT nodes across ESP32, ESP32-C3, and ESP32-S3 through two-stage compile-time
trimming. It uses ESP-IDF 6.0.2, LVGL 9.3, and Espressif Board Manager.

## Choose a build

| Device | Board or product | Features | Update layout |
| --- | --- | --- | --- |
| Sensor node | ESP32, ESP32-C3 or ESP32-S3 DevKit | `iot_kit` | 4 MiB Direct A/B |
| Sensor node with Octal PSRAM | `esp32s3_devkitc_psram_node` | `iot_kit` | 4 MiB Direct A/B |
| 128×64 OLED and button | [`esp32_oled_button_node`](products/esp32_oled_button_node) | `iot_kit` | 4 MiB Direct A/B |
| 240×240 sensor display | `env_display_node` | `iot_kit` and `ui` | 4 MiB Direct A/B |
| 320×240 touchscreen | `rymcu_bigsmart` | Phone OS, voice, camera and media | 16 MiB with SD and Recovery |

Select modules in `board.json` or `product.json`. Then select drivers and fonts in Kconfig.
For example, the [display product](products/env_display_node/product.json) uses LVGL without
the desktop, motion service or appearance packages. Its [defaults](products/env_display_node/sdkconfig.defaults.user)
omit the CJK font. See [build sizes and pending hardware tests](docs/roadmap.md#architecture-v21-trimming-closure).

The [OLED product](products/esp32_oled_button_node/product.json) uses a 1 KiB framebuffer
and runs without LVGL. The [peripheral guide](site/content/docs/3.hardware/2.custom-peripherals.md)
covers wiring, button events and telemetry.

## Features

- **Phone OS shell**: static app registry, single lifecycle host, navigation, and a Shell-owned
  Lock Screen and Control Center above the current app.
- **Home**: versioned exact-ID layout in `home/layout`, folders, and an Arrange mode with one
  guarded save. Home supports up to eight pages plus a read-only `All Apps` page. Only the active
  page and its two neighbors keep their widgets. See [Home layout](docs/home-layout-design.md).
- **Built-in apps**: Home, Settings, Photos, Camera, Clock, Calendar, Files, Gyro, System,
  Music, Recorder, Assistant, Smart, Wake (Wake-on-LAN), Themes, and Messages. Messages provides a
  message center with todo complete and snooze on a draft server API. See
  [AIoT §7.6](docs/rodak-aiot-contract-v1.md). Stage A feature trimming drops apps whose modules
  are absent.
- **Hardware services**: LCD, backlight, cached GT911 touch polling, WiFi, SD card with
  path-scoped leases, early-boot USB MSC mode, audio playback and recording, GC0308 camera,
  QMI8658 motion, RGB light, and battery monitor. The firmware opens heavy devices on demand, not
  at boot.
- **Modular AIoT nodes**: declarative `products/<product>/product.json` targets and 4 MiB
  `rymcu/ESP32-Open` boards run `UserApp` callbacks on `app_main` through `AppActorLoop` with zero
  extra task stacks. Optional `rodakos_iot_kit` adds hot-plug `AHT20` and `SHT3x` sensors,
  `ActuatorHub` with `GpioRelayDriver`, and `HeadlessStatusLed`. See
  [Architecture V2 blueprint](docs/architecture-v2-blueprint.md) and
  [modular AIoT design](docs/modular-aiot-design.md).
- **IO10 key**: a single click toggles Control Center, a double click opens Smart, and a long
  press locks the device. Custom bindings in NVS replace these defaults.
- **Voice**: local MultiNet wake word with a wake-time echo canceller, gain control, and a wake
  chime. It runs `rodak-realtime-voice/v1` sessions over pinned WSS with AEC, barge-in, a separate
  playback task for replies, playback-only announcements (`voice.announce`), reply captions, turn
  progress in a Shell bar, and versioned voice identity. The firmware registers no MCP tools. Rodak
  controls volume and light through MQTT effects. See [voice assistant](docs/voice-assistant.md).
- **Rodak cloud**: MQTT provisioning and same-authority credential refresh, shadow and
  telemetry, correlated volume and light effects, command results bound to their original
  connection, and Camera or screen-share WebRTC peers with MQTT signaling. See the
  [AIoT contract](docs/rodak-aiot-contract-v1.md).
- **Trusted server**: a server identity pins HTTPS, MQTTS, and WSS to a stable `.local` name. USB
  installs this identity, or a LAN first setup installs it with a 6-digit code that the device
  displays on its screen (SRP6a). The firmware authenticates each DNS-SD candidate before it promotes
  a route. The device registers its own `rodakos-xxxxxx` mDNS and DHCP host name. See
  [trusted server discovery](docs/trusted-server-discovery.md) and
  [LAN first setup](docs/lan-onboarding-design.md).
- **OTA**: BigSmart uses immutable Recovery, an isolated A/B OTA journal, SD-staged updates into
  one 13.3125 MiB `ota_0` slot, per-task RSA-2048 manifests, and offline production signing. See
  [Rodak MQTT and SD Recovery OTA](docs/mqtt-ota-sd-recovery.md). 4 MiB AIoT boards use Direct A/B
  OTA (`ota_0`/`ota_1`, `partitions_4m_ab.csv`, `rodakos-ota-v2`).
- **Appearance**: signed SD packages for boot logo, wallpaper, and theme with publisher
  confirmation and next-boot trial. See [appearance customization](docs/appearance-customization.md).

Production release is still **NO_GO**. The open gates are the production signing root, real power
cuts, the eight-hour qualification soak, and the remaining physical checks. The
[roadmap](docs/roadmap.md) lists them. [OTA release readiness](docs/ota-release-readiness.md)
keeps the dated device evidence.

## Hardware And Frameworks

- RYMCU BigSmart: ESP32-S3, 16 MiB flash, 8 MiB PSRAM, 320x240 ST7789 LCD, GT911 touch,
  PCA9557 IO expander, ES8311/ES7210 audio codecs, GC0308 DVP camera, WS2812 RGB light,
  LEDC backlight.
- `rymcu/ESP32-Open` 4 MiB boards: `rymcu_esp32_devkitc` (ESP32), `rymcu_esp32c3_devkitm_1`
  (ESP32-C3), and `rymcu_esp32s3_devkitc_1` (ESP32-S3), plus declarative products
  `env_display_node` (ST7789 + AHT20/SHT3x), `esp32_oled_button_node` (SSD1306 + button),
  and `esp32s3_devkitc_psram_node`.
- ESP-IDF 6.0.2 with its recommended Xtensa and RISC-V GCC toolchains, LVGL 9.3,
  `esp_lvgl_port` 2.8, Espressif Board Manager, and `rodakos_hal_boards`.

## Build

Activate the project-local ESP-IDF 6.0.2 environment once per shell. The build, package, and flash
scripts reject other IDF versions. You do not need a global PowerShell profile.
[Firmware build and flash](docs/firmware-download.md) gives the full procedure.

```powershell
# Choose one target per build. Save local edits to the root sdkconfig before switching boards.
# The default BigSmart build clears build/, including isolated subdirectories.

# Activate ESP-IDF. The script prefers the installed 6.0.2. -List shows all installed versions.
. .\activate_idf.ps1
. .\activate_idf.ps1 -Version v6.0.2

# First build, board changes, or after deleting generated board files (default: rymcu_bigsmart)
.\build_rodakos.ps1

# Build headless AIoT firmware for rymcu/ESP32-Open 4 MiB Direct A/B boards (add -Isolated for build/<board>/)
.\build_rodakos.ps1 -Board rymcu_esp32_devkitc -Isolated
.\build_rodakos.ps1 -Board rymcu_esp32c3_devkitm_1 -Isolated
.\build_rodakos.ps1 -Board rymcu_esp32s3_devkitc_1 -Isolated

# Build declarative products into isolated build/<product>/ directories
.\build_rodakos.ps1 -Product env_display_node
.\build_rodakos.ps1 -Product esp32_oled_button_node
.\build_rodakos.ps1 -Product esp32s3_devkitc_psram_node

# Daily incremental build of the BigSmart ota_0 application
idf.py build

# Build main + Recovery and a signed package (development key on this host)
.\build_ota_bundle.ps1 -SigningKeyPath C:\secure\ota-private.pem `
  -VerificationKeyPath C:\secure\ota-public.pem `
  -SigningTaskNo <rodak-task> -SigningVersion <compiled-version>

# Production: keep the private key offline. Package with the public key only.
.\build_ota_bundle.ps1 -VerificationKeyPath C:\secure\ota-public.pem `
  -SigningTaskNo <rodak-task> -SigningVersion <compiled-version> -OfflineSigning

# Refresh a Recovery-layout device, preserving NVS and the OTA journal
.\flash_and_test.ps1 -Port COM3 -NoMonitor

# First Recovery-layout migration. This clears all device state.
.\flash_and_test.ps1 -Port COM3 -Erase -NoMonitor
```

- Do not use root `idf.py flash` or `idf.py app-flash` on BigSmart. They write to the small
  factory (Recovery) partition. A normal BigSmart Rodak OTA uploads only `build/rodakos.bin`.
- Without `-Erase`, the flash script checks that the installed partition table and immutable
  Recovery match the package. It then writes only `otadata` and `ota_0`. Then it checks the
  Recovery handoff, the boot confirmation, and Home startup.
- [Production signing](docs/production-signing.md) gives the steps for offline signing,
  signature attachment, and readback.
- Board Manager generates `components/gen_bmgr_codes/`, and Git ignores it.
  `generate_board_config.ps1` runs Board Manager generation (including `-Amend` `board_amend.yaml`),
  normalizes paths, and reconfigures the project.
- `dependencies.lock` is the authoritative resolved component graph for the default BigSmart build.
  Isolated targets keep their own `build/<target>/dependencies.lock`. Each component pins its own
  managed versions in its `idf_component.yml`, checked by `tools/check_dependency_pins.py`.
- The CMake build generates reviewed overlays for managed components (codec, MQTT, cJSON,
  WebSocket, LVGL/LodePNG, camera/DVP, AES DMA, and screen JPEG allocator) from `cmake/` and
  `patches/`. The build stops if the upstream source changes. See
  [dependency maintenance](docs/dependency-maintenance.md).

## Host Tests

Host tests run under WSL or Linux, outside the firmware build. This command runs one suite:

```powershell
wsl -d Debian -- bash -lc '
  cmake -S /mnt/d/workspace/rodakos/tests/app_model \
        -B ~/.cache/rodakos-app-model -G Ninja -DCMAKE_BUILD_TYPE=Debug &&
  cmake --build ~/.cache/rodakos-app-model &&
  ctest --test-dir ~/.cache/rodakos-app-model --output-on-failure
'
```

The full release regression runs all suites with ASan/UBSan and leak checks, cJSON TSan, `ruff`,
and the Python tests. It needs the reviewed ESP-IDF 6.0.2 source tree:

```bash
export RODAKOS_IDF_PATH=/path/to/esp-idf-v6.0.2
bash tools/run_release_host_checks.sh "$HOME/.cache/rodakos-release"
```

Each `tests/<suite>/README.md` states what the suite compiles and what it does not prove.
[Host CI](docs/host-ci.md) describes the dependencies and the CI workflow.

## Project Layout

```text
main/
├── main.cc                    # BigSmart entry (rodak::Run) and headless fallback entry
├── headless_runtime.{h,cc}    # Headless board wrapper delegating to RunStandardProduct
├── standard_product_runtime.* # Tier 1 Standard runtime and CompactDisplaySession
└── CMakeLists.txt             # Product/board entry wiring and generate_product_compose hook

products/
├── esp32_oled_button_node/    # ESP32-DevKitC with an I2C OLED and a GPIO button
├── env_display_node/          # Hybrid 4 MiB compact ST7789 + AHT20/SHT3x product
└── esp32s3_devkitc_psram_node/ # Headless ESP32-S3 PSRAM product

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
├── rodakos_iot_kit/           # SensorHub (AHT20/SHT3x), ActuatorHub (Relay), HeadlessStatusLed
├── rodakos_storage/           # FileService, path leases, SD OTA staging, WebFileSystemService
├── rodakos_usb_msc/           # Early-boot TinyUSB mass-storage gate
├── rodakos_jpeg_alloc/        # Shared JPEG allocator linker shim and JpegEncodeGate
├── rodakos_ui/                # LVGL wrapper, PhoneShell, InputRouter, Display/Appearance/Motion
├── rodakos_fonts/             # Font subset (Chinese glyphs, Ionicons UI icons, EDIX logo)
├── rodak_appearance/          # Signed appearance package parsing and policy
├── rodakos_audio/             # Codec adapters, AudioOutputService, Music, Recorder
├── rodakos_voice/             # MultiNet wake, AEC/AGC, VoiceAssistantService, realtime WSS
├── rodakos_camera/            # GC0308 camera service and setup QR scanner
├── quirc/                     # QR decoder library for setup QR
├── rodakos_rtc/               # Camera and screen-share WebRTC peer services
├── esp_peer/                  # WebRTC peer library (local copy with RodakOS fixes)
├── rodakos_apps/              # Feature-trimmed built-in Phone OS apps
└── rodakos_release_diag/      # Test-only diagnostics (compiled only if RODAKOS_RELEASE_TESTS=ON)

third_party/cjson/             # Vendored cJSON source for host and appearance builds
cmake/, patches/               # Reviewed overlays applied to managed components at build time
tools/                         # OTA signing, compose generator, overlay scripts, serial tools
tests/                         # Host test suites, one directory per suite
docs/                          # Architecture, contracts, evidence, and roadmap
site/                          # Nuxt documentation site
```

## Hardware Configuration

Board configuration lives under `components/rodakos_hal_boards/boards/rymcu/<board>/`. For
`rymcu_bigsmart`:

- `board.json`: board metadata, Stage A features, partition file, and defaults.
- `board_devices.yaml`: LCD, touch, audio codecs, SD card, camera, buttons, and RGB light.
- `board_peripherals.yaml`: GPIO, I2C, SPI, SDMMC, ADC, DVP, and LEDC/RMT pins.
- `board_info.yaml` and `sdkconfig.defaults.board`: board identity and build defaults.
- `setup_device.c`: board-specific initialization hooks, including the camera `DVP_EN` power reset.
- `components/esp_io_expander_pca9557/`: the board's local IO-expander driver.

BigSmart is the default full Phone OS board (`16 MiB` flash, `partitions_16m.csv`, SD and Recovery
OTA). Headless AIoT node boards (`rymcu_esp32_devkitc`, `rymcu_esp32c3_devkitm_1`,
`rymcu_esp32s3_devkitc_1`) live alongside it using `4 MiB` Direct A/B flash
(`partitions_4m_ab.csv`), UART0 (`CH343P`) or USB provisioning, WS2812 status RGB, and `AHT20` or
`SHT3x` I2C temperature-humidity reporting. The [products](products/) directory contains three example configurations. See
[modular AIoT design](docs/modular-aiot-design.md). Board schematics live in `images/`. The
open-source 3D parametric enclosure (`build123d`, STL/STEP, and assembly guide) lives in
[BigSmart-Open (`enclosure/v6_parametric`)](https://github.com/rymcu/BigSmart-Open/tree/main/enclosure/v6_parametric).

BigSmart uses `partitions_16m.csv`. The firmware stages OTA payloads on the SD card. Internal
flash therefore holds an immutable Recovery and one large main application slot:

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

Use hexadecimal partition sizes. Shorthand such as `1M` or `15M` caused capacity errors before.

## Documentation

Core guides:

- [Architecture](docs/architecture.md): layers, services, and app model
- [Architecture V2 blueprint](docs/architecture-v2-blueprint.md): two-stage trimming, module DAG,
  and V2.1 Stage A/B gates
- [Modular AIoT design](docs/modular-aiot-design.md): 4 MiB boards, Direct A/B OTA, and `UserApp`
  products
- [Firmware build and flash](docs/firmware-download.md) and [Troubleshooting](TROUBLESHOOTING.md)
- [Roadmap](docs/roadmap.md): current baseline and open work
- [OTA release readiness](docs/ota-release-readiness.md): release gates and dated device evidence

Design and contracts:

- [Rodak AIoT v1 contract](docs/rodak-aiot-contract-v1.md) with its
  [command semantics](docs/mqtt-command-semantics.md),
  [implementation notes](docs/aiot-implementation-notes.md), and
  [machine-readable schemas](contracts/rodak-aiot/v1/README.md)
- [Rodak realtime voice v1 contract](docs/rodak-realtime-voice-contract-v1.md) with its
  [machine-readable schemas](contracts/rodak-realtime-voice/v1/README.md)
- [Rodak MQTT and SD Recovery OTA](docs/mqtt-ota-sd-recovery.md) and
  [production signing](docs/production-signing.md)
- [Serial provisioning](docs/serial-provisioning.md),
  [trusted server and LAN discovery](docs/trusted-server-discovery.md),
  [LAN first setup without USB](docs/lan-onboarding-design.md),
  [QR code provisioning format](docs/qr-provisioning.md), and
  [MQTT credential refresh](docs/mqtt-credential-refresh.md)
- [Home layout and folder design](docs/home-layout-design.md),
  [icon visual refresh](docs/icon-visual-refresh.md),
  [appearance customization](docs/appearance-customization.md),
  [theme store design](docs/theme-store-design.md), and
  [OpenOS comparison](docs/openos-comparison.md)
- [Dependency maintenance](docs/dependency-maintenance.md)

Features and their verification boundaries:

- Voice: [assistant](docs/voice-assistant.md), [AEC and barge-in](docs/voice-aec-integration.md),
  [identity and wake word](docs/voice-identity-wake-word.md),
  [wake word evaluation](docs/voice-wake-evaluation.md), and
  [task retirement](docs/voice-task-retirement.md)
- MQTT effects: [volume](docs/mqtt-volume-effects.md) and [light](docs/mqtt-light-effects.md)
- Media: [music playback](docs/music-playback.md), [Photos/Files browsing](docs/media-browsing.md),
  and [media save](docs/media-save.md)
- Video: [WebRTC peer integration](docs/esp-peer-integration.md),
  [Camera teardown diagnostics](docs/camera-teardown-diagnostics.md), and
  [video task retirement](docs/task-retirement.md)
- Appearance hardware evidence: [appearance verification](docs/appearance-verification.md)
- CI: [host CI](docs/host-ci.md) and [firmware CI](docs/firmware-ci.md)
- [Historical plans](docs/archive/README.md) and [agent notes](AGENTS.md)

Each dated hardware record names the exact package that it observed. Write new evidence in the
document that owns the feature, not in this README.

## Acknowledgments

The hardware abstraction uses Espressif Board Manager and the `rodakos_hal_boards` definitions.
The UI uses the RodakOS-owned font subset in `rodakos_modules/rodakos_fonts` for Chinese glyphs
and Ionicons UI icons (MIT).
