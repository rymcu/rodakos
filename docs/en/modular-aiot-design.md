# RodakOS Modular AIoT And Multi-Board Design

[简体中文](../modular-aiot-design.md)

This document specifies how RodakOS scales from the 16 MiB Flash / 8 MiB PSRAM ESP32-S3 RYMCU
BigSmart "Phone OS" target down to 4 MiB Flash, no-PSRAM AIoT nodes across Xtensa and RISC-V
ESP32 SoCs. All targets share one Board Manager HAL (`components/rodakos_hal_boards/`) and one
cloud wire contract ([Rodak AIoT v1](rodak-aiot-contract-v1.md)), with zero behavioral or binary
regression on BigSmart.

## 1. Design Goals And Non-Regression Rules

1. **One firmware repository, two runtime profiles**:
   - **`phone-os`** (`rymcu_bigsmart` default): full LVGL 320x240 UI shell, 16 built-in apps, SD
     card storage, immutable factory Recovery (`partitions_16m.csv`), MultiNet wake + Opus realtime
     voice, and GC0308/Display WebRTC peers.
   - **`headless-aiot` and `hybrid-aiot`** (`rymcu_esp32_devkitc`, `rymcu_esp32c3_devkitm_1`,
     `rymcu_esp32s3_devkitc_1`, plus declarative `products/<product>/product.json` targets):
     converged onto `rodak::RunStandardProduct(...)` in `main/standard_product_runtime.h` and
     `main/standard_product_runtime.cc`, including `CompactDisplaySession`. `RunHeadlessRodakOs()`
     in `main/headless_runtime.h` and `main/headless_runtime.cc` delegates directly to it. These
     builds fit within a 1,856 KiB A/B OTA slot on 4 MiB Flash with **zero PSRAM requirement**.
2. **BigSmart default invariance**:
   - Plain `.\generate_board_config.ps1`, `.\build_rodakos.ps1`, `.\build_ota_bundle.ps1`, and
     `tools/ota_security.py` default to `rymcu_bigsmart`, `productKey = rymcu-bigsmart`,
     `targetSlot = ota_0`, `partitions_16m.csv`, `sdkconfig.defaults`, `usb_serial_jtag`, and the
     byte-identical BigSmart MQTT reported-shadow payload (`capabilities` omitted unless configured).
3. **Board Manager HAL and Two-Stage Trimming discipline**:
   - Every board lives under `components/rodakos_hal_boards/boards/rymcu/<board>/` with
     `board.json`, `board_info.yaml`, `board_peripherals.yaml`, `board_devices.yaml`, and
     `sdkconfig.defaults.board` (plus optional per-product `-a/--amend` `board_amend.yaml`).
     Handwritten parallel board layers under `main/board/` stay prohibited (no parallel directory
     exists). Optional modules live under `rodakos_modules/` and enter `EXTRA_COMPONENT_DIRS`
     before `project()` (Stage A). Intra-module leaf drivers trim via Kconfig (Stage B). See
     [Architecture V2 Blueprint](architecture-v2-blueprint.md).

```mermaid
flowchart TD
  subgraph HAL["components/rodakos_hal_boards + esp_board_manager"]
    BS["rymcu_bigsmart (ESP32-S3, 16MB+8MB PSRAM)"]
    E32["rymcu_esp32_devkitc (ESP32-WROOM-32, 4MB, no PSRAM)"]
    EC3["rymcu_esp32c3_devkitm_1 (ESP32-C3-MINI-1, 4MB, no PSRAM)"]
    ES3["rymcu_esp32s3_devkitc_1 (ESP32-S3-DevKitC-1, 4MB+, optional PSRAM)"]
  end
  subgraph Core["Mandatory System Core (components/rodakos_core + rodakos_cloud)"]
    PLAT["rodakos_platform.h + board_identity.h + rodak::Run"]
    PROV["SerialConsoleTransport (UART0 CH343P / USB Serial-JTAG) + LanOnboardingService"]
    CLOUD["DeviceCloudConfigService + UnifiedMqttService + AppActorLoop/UserApp"]
    OTA_SD["SD + Factory Recovery OTA (rodakos_storage -> ota_0)"]
    OTA_AB["Direct A/B Flash OTA (ota_ab: ota_0 <-> ota_1)"]
  end
  subgraph Profiles["Opt-In Modules (rodakos_modules/*) & Product Layer (products/*)"]
    PHONE["PhoneSystem + rodakos_ui + rodakos_voice + rodakos_camera/rtc"]
    KIT["StandardProductRuntime + rodakos_iot_kit (SensorHub, ActuatorHub, StatusLed)"]
  end
  BS --> PLAT
  E32 --> PLAT
  EC3 --> PLAT
  ES3 --> PLAT
  PLAT --> PROV --> CLOUD
  BS --> OTA_SD --> PHONE
  E32 & EC3 & ES3 --> OTA_AB --> KIT
```

## 2. Modular Feature Trimming Matrix (`FEAT_*`)

Compile-time feature flags partition heavy UI and media subsystems away from the always-present
AIoT control plane. 4 MiB no-PSRAM targets link only the components and overlays they use.

| Feature macro | Subsystem / services | `phone-os` (`rymcu_bigsmart`) | `headless-aiot` (4 MiB baseline) | Notes & resource impact |
| --- | --- | :---: | :---: | --- |
| `FEAT_AIOT_CORE` | NVS, WiFi STA, SNTP, mDNS/DNS-SD trusted discovery, `DeviceCloudConfigService`, `UnifiedMqttService`, `LanOnboardingService` | ON | ON | Core identity, pinned HTTPS/MQTTS, shadow, telemetry, and `ping`. Stage B `CONFIG_RODAKOS_CLOUD_LAN_ONBOARDING` (default `y`) can omit LAN first setup when another provisioning path is used. |
| `FEAT_SERIAL_PROVISIONING` | `SerialProvisioningService` + `SerialConsoleTransport` (`RODAK_PROVISION_V1`) | ON (`usb_serial_jtag`) | ON (`UART0` / dual) | 4 KiB RX ring buffer and `8,192 B` task stack (PR #96). Supports `server_trust:1` and `binding_nonce` HMAC proof. Stage B `CONFIG_RODAKOS_CLOUD_SERIAL_PROVISIONING` (default `y`) can omit `serial_console_transport.cc`. |
| `FEAT_BOARD_RGB_LIGHT` | `LightService` (`ws2812` RMT) + correlated MQTT `light.patch` (`HeadlessStatusLed` gated by `CONFIG_RODAKOS_IOT_STATUS_LED`) | ON (`GPIO43`) | ON (`HeadlessStatusLed`) | Headless status overlay clears once online so user `light.patch` commands control the LED. |
| `FEAT_BOARD_BUTTON` | Board Manager `button` (`DiscoverBoardButtons`) | ON (`IO10` + `ButtonBindingService`) | ON (`boot_button`) | Headless: single click requests an immediate sensor sample and publish. A 5 s hold triggers factory reset. |
| `FEAT_SENSOR_TEMP_HUMIDITY` | `rodakos_modules/rodakos_iot_kit/` (`TempHumidityI2cSensor`, `SensorHubService`, `ActuatorHub`, `GpioRelayDriver`, Stage B `CONFIG_RODAKOS_IOT_DRIVER_*`, `CONFIG_RODAKOS_IOT_ACTUATOR_HUB`) | Optional | ON | 4 KiB internal worker stack, auto-probe + hot-plug re-probe, pre-latched relay GPIO, and pulse/cooldown guards. `SensorHubService` omits when both `AHT20` and `SHT3X` are `n`. `ActuatorHub` omits when `ACTUATOR_HUB=n`. |
| `FEAT_OTA_SD_RECOVERY` | SD-staged candidate + `ota_state` journal + immutable factory `recovery` -> `ota_0` (`rodakos_storage`, Stage B `CONFIG_RODAKOS_STORAGE_OTA_SD_RECOVERY`) | ON | OFF | Requires an SD card and the 16 MiB partition layout (`partitions_16m.csv`). |
| `FEAT_OTA_DIRECT_AB` | `RODAKOS_OTA_DIRECT_AB`: streaming HTTP(S) -> passive `ota_0`/`ota_1` + `ota_ab` NVS (`rodakos_cloud`) | OFF | ON | Pre-flash RSA-2048 check, pre-commit SHA-256 check, and ESP-IDF bootloader rollback. Also supports `partitions_8m_ab.csv` and `partitions_16m_ab.csv`. |
| `FEAT_BATTERY_ADC` | `BatteryMonitor` (voltage divider + charge detector ADC, Stage B `CONFIG_RODAKOS_BATTERY_ADC`) | ON | Optional (auto-omitted) | Supports curve-fitting (S3/C3) and line-fitting (ESP32). Omits telemetry when absent. The Standard runtime injects it only for a checked `battery=true` claim on `headless-aiot` or `hybrid-aiot` (see below). |
| `FEAT_UI_LVGL` | `rodakos_modules/rodakos_ui` + `rodakos_apps` + `rodakos_fonts` across `esp32`/`esp32c3`/`esp32s3` (Stage B `CONFIG_RODAKOS_UI_CJK_FONT`, `LUNAR_FONT`, `BOOT_LOGO_FONT`, `ICON_FONT`, `LARGE_ICON_FONT`, and 14 `CONFIG_RODAKOS_APP_*` leaves) | ON | OFF (ON for `hybrid-aiot`) | Headless skips all LVGL and font flash. Compact hybrid displays can disable the 1.2 MiB CJK font, lunar/boot fonts, and 20 px/30 px icon fonts via Stage B. All 14 non-core apps trim independently while Home and Settings stay resident. |
| `FEAT_SD_STORAGE` | `rodakos_modules/rodakos_storage` (`FileService`, path leases, `WebFileSystemService` behind `CONFIG_RODAKOS_STORAGE_WEB_FILES`) | ON | OFF (opt-in via `sd_storage`) | Headless nodes run without SD storage unless `sd_storage=true` (`storage`) is claimed. |
| `FEAT_USB_MSC` | `rodakos_modules/rodakos_usb_msc` (`usb_msc_mode.cc` TinyUSB gate) | ON | OFF | Requires native USB OTG and SD storage on `esp32s3`. |
| `FEAT_AUDIO_CODEC` | `rodakos_modules/rodakos_audio` (`ES8311`/`ES7210`, `AudioOutputService`, `AudioService`, Stage B `CONFIG_RODAKOS_AUDIO_MUSIC_PLAYER` and `RECORDER`) | ON | OFF (opt-in via `audio_output`) | Skips `esp_codec_dev` and vendored `minimp3` when `audio` is off. Standard products on `esp32s3` can expose `AudioOutputService` and `AudioService` via `audio_output=true`. |
| `FEAT_VOICE_ASSISTANT` | `rodakos_modules/rodakos_voice` (`VoiceAssistantService`, `rodak-realtime-voice/v1`, Stage B `CONFIG_RODAKOS_VOICE_LOCAL_WAKE`, `WAKE_AEC`, and `DIAGNOSTICS`) | ON | OFF | `VOICE_LOCAL_WAKE=n` drops the ~2.10 MiB `srmodels.bin` MultiNet bundle while keeping cloud, button, and announce sessions. `WAKE_AEC=n` drops `wake_echo_filter.cc` and `esp-dsp`. Turning `voice` off omits the module and `realtime_voice_only.cc`. |
| `FEAT_CAMERA_WEBRTC` | `rodakos_modules/rodakos_camera` (Stage B `SETUP_QR`, `CALIBRATION`, decoupled from `audio`) + `rodakos_rtc` + `rodakos_jpeg_alloc` | ON | OFF | Skips DVP, LodePNG, screen-JPEG, and S3 AES-DMA overlays when excluded. |
| `FEAT_MOTION_IMU` | `MotionService` + `QMI8658` I2C adapter (`rodakos_ui`, Stage A `motion` feature) | ON | OFF (opt-in via `motion_sensor`) | Powers `GyroApp` on BigSmart and exposes `MotionService` to Standard `UserApp` targets via `motion_sensor=true`. |
| `FEAT_APPEARANCE` | `AppearanceService` (`rodakos_modules/rodak_appearance`, Stage A `appearance` feature, PSRAM-capable chips only) | ON | OFF | Couples to the LVGL boot logo, Home wallpaper, and Themes app. |
| `FEAT_INBOX` | `InboxService` (`components/rodakos_cloud`, gated on `apps` + `CONFIG_RODAKOS_APP_MESSAGES`) | ON | OFF | Couples to `MessagesApp`, the Home unread dot, and the Lock Screen counter. |

### Declarative Product Features, Capabilities, And The Battery Boundary

The `FEAT_*` rows describe logical subsystems. A declarative product selects modules through the
Stage A `features` list in `product.json`, and `tools/generate_product_compose.py` checks that
list. `main/CMakeLists.txt` runs the generator during CMake configure, so a rejected manifest stops
configure with `FATAL_ERROR` before compiling any source. The full feature list, prerequisite
rules, and rejected recipes live in
[Architecture V2 Blueprint §7](architecture-v2-blueprint.md#7-v21-feature-recipe-rules-stage-a--resolved-configuration-rules-stage-b).
These product-side rules apply:

- `features` must be a non-empty list of known Stage A names. The generator sorts them into
  canonical order and checks every prerequisite (`apps`/`appearance`/`motion` -> `ui`,
  `usb_msc` -> `storage`, `voice` -> `audio`, `camera` -> `jpeg_alloc`, and the `rtc` transport
  rules).
- Root `CMakeLists.txt` also checks module prerequisites and chip limits before `project()`
  (V2.2/V2.3). `ui`, `motion`, and `apps` work across `esp32`, `esp32c3`, and `esp32s3`.
  `appearance` requires a PSRAM-capable chip (`esp32` or `esp32s3`). `usb_msc` requires USB OTG,
  and `usb_msc`, `jpeg_alloc`, `audio`, `voice`, `camera`, and `rtc` resolve only on `esp32s3`.
- `capabilities` keys are `status_led`, `temp_humidity_sensor`, `board_buttons`, `compact_display`,
  `battery`, `relay_actuator`, `sd_storage`, `audio_output`, and `motion_sensor`. The three V2.3
  keys default to `false` when omitted. `status_led`, `temp_humidity_sensor`, and `relay_actuator`
  need `iot_kit`. `compact_display` needs `ui`. `sd_storage` needs `storage`. `audio_output` needs
  `audio`. `motion_sensor` needs `motion`. After `project()`, each claimed capability must also
  resolve its components and Stage B leaves (`IOT_STATUS_LED` for `status_led`,
  `DRIVER_AHT20`/`DRIVER_SHT3X` for `temp_humidity_sensor`, and `DRIVER_RELAY` + `IOT_ACTUATOR_HUB`
  for `relay_actuator`).
- `motion` and `appearance` stay separate from `ui`. Inside `rodakos_ui`, `appearance` selects
  `appearance_service.cc` and `rodak_appearance`, `motion` selects the QMI8658 sources, and `apps`
  selects the shell sources including `phone_shell.cc`. `env_display_node` (`iot_kit`, `ui`)
  therefore omits `rodak_appearance`, `appearance_service.cc`, `phone_shell.cc`, and
  `qmi8658_motion_sensor.cc`. BigSmart's default recipe still builds all of them.

**Battery boundary (Gate 6 + V2.3 update).** A declarative product (`headless-aiot` or
`hybrid-aiot`) may claim `battery=true` only when all three conditions hold:

1. If the product declares no `amend_dir`, both `RODAKOS_AMEND_HASH` and
   `components/gen_bmgr_codes/.rodakos_amend_hash` must equal `none`.
2. If the product declares an `amend_dir`, that directory must stay inside the repository or
   product root with zero symlinks anywhere inside `amend_dir`. `board_amend.yaml` and every
   referenced `apply` YAML fragment must parse without duplicate or merge keys and stay inside
   `amend_dir`. The directory SHA-256 must match both `RODAKOS_AMEND_HASH` and
   `components/gen_bmgr_codes/.rodakos_amend_hash`.
3. The generated Board Manager metadata must describe the selected board, declare a real oneshot
   ADC input `adc_battery_voltage` (plus `adc_battery_charge` when present), and resolve
   `CONFIG_RODAKOS_BATTERY_ADC=y`. Generic ADC peripheral support alone does not suffice.

If any condition fails, configure stops with `FATAL_ERROR`. When every condition holds, the root
gate defines `RODAK_STANDARD_BATTERY_PROVIDER` privately on `main`. Only then does the Standard
runtime construct one `BatteryMonitor` and pass it to `UnifiedMqttService` for `headless-aiot` and
`hybrid-aiot` shadow reports. A recipe without `battery=true` keeps a null provider and compiles no
monitor object in the Standard runtime. The shadow handler either borrows an injected provider or
builds one fallback monitor, never both. BigSmart is not a declarative product. It keeps its
injected `BatteryMonitor`, and its default recipe requires matching amendment records. All three
shipped product examples (`env_display_node`, `esp32s3_devkitc_psram_node`, and
`esp32_oled_button_node`) declare `battery=false`. Only host tests and synthetic gate inputs
exercise the positive Standard path. Real hardware battery ADC readings remain an open device gate.

### Cross-SoC & No-PSRAM Platform Helpers (`components/rodakos_core/phone_os/rodakos_platform.h`)

- `RODAK_EXT_BSS`: expands to `EXT_RAM_BSS_ATTR` only when `CONFIG_SPIRAM` is active. It expands to
  nothing on no-PSRAM chips (`ESP32-WROOM-32`, `ESP32-C3-MINI-1`, 4 MiB `ESP32-S3-WROOM-1-N4`).
- `RODAK_APP_CORE_ID`: resolves to `1` when `CONFIG_SOC_CPU_CORES_NUM > 1` (`esp32`, `esp32s3`) and
  `0` on single-core RISC-V (`esp32c3`).
- `RodakMallocPreferPsram` / `RodakCallocPreferPsram`: prefers `MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT`
  when PSRAM exists at compile time and runtime, falling back to
  `MALLOC_CAP_DEFAULT | MALLOC_CAP_8BIT` on internal-SRAM-only targets.
- Root `CMakeLists.txt` applies `mqtt_event_patch.cmake`, `cjson_patch.cmake`, and (when `voice`
  or `esp_websocket_client` builds) `websocket_redirect_patch.cmake`. It skips LVGL,
  `esp_codec_dev`, screen JPEG, camera DVP, and ESP32-S3 AES-DMA overlays when their target
  components are absent from the build graph.

## 3. Prototype Board Hardware Matrix (`rymcu/ESP32-Open`)

All four boards live under `components/rodakos_hal_boards/boards/rymcu/<board_name>/` and map to
distinct hyphenated `rodak-aiot/v1` product keys via
`components/rodakos_core/phone_os/board_identity.h`.

| Attribute | RYMCU BigSmart | RY-ESP32-DevKitC | RY-ESP32-C3-DevKitM-1 | ESP32-S3-DevKitC-1 |
| --- | --- | --- | --- | --- |
| **Board Manager ID** (`RODAKOS_BOARD`) | `rymcu_bigsmart` | `rymcu_esp32_devkitc` | `rymcu_esp32c3_devkitm_1` | `rymcu_esp32s3_devkitc_1` |
| **Cloud `productKey`** | `rymcu-bigsmart` | `rymcu-esp32-devkitc` | `rymcu-esp32c3-devkitm-1` | `rymcu-esp32s3-devkitc-1` |
| **Module / SoC** | `ESP32-S3` (dual Xtensa LX7) | `ESP32-WROOM-32` (`esp32`, dual Xtensa LX6) | `ESP32-C3-MINI-1` (`esp32c3`, single RISC-V) | `ESP32-S3-WROOM-1/2` (`esp32s3`, dual Xtensa LX7) |
| **Flash / PSRAM baseline** | 16 MiB / 8 MiB PSRAM | 4 MiB / No PSRAM | 4 MiB / No PSRAM | 4 MiB / No PSRAM baseline (PSRAM via `products/esp32s3_devkitc_psram_node`) |
| **Runtime profile** | `phone-os` | `headless-aiot` | `headless-aiot` | `headless-aiot` (or `hybrid-aiot` via `products/env_display_node`) |
| **Partition table & OTA** | `partitions_16m.csv` (`ota_0` + SD Recovery) | `partitions_4m_ab.csv` (`ota_ab` Direct A/B) | `partitions_4m_ab.csv` (`ota_ab` Direct A/B) | `partitions_4m_ab.csv` (`ota_ab` Direct A/B) |
| **USB / UART bridge** | Native USB Serial/JTAG (`GPIO19`/`GPIO20`) | Single Type-C -> `CH343P` -> `UART0` (`GPIO1`/`GPIO3`), **no native USB** | Type-C -> `CH343P` `UART0` + native USB (`GPIO18`/`GPIO19`, `dual_uart_usb_jtag`) | Dual Type-C: `CH343P` `UART0` + native USB (`GPIO19`/`GPIO20`, `dual_uart_usb_jtag`) |
| **Onboard WS2812 RGB (`board_rgb`)** | `GPIO43` (RMT, GRB) | **`GPIO17`** (RMT, GRB, 1 LED) | **`GPIO8`** (RMT, GRB, 1 LED) | **`GPIO38`** (RMT, GRB, 1 LED) |
| **User / BOOT button** | `GPIO10` (`IO10`, active-low) | **`GPIO0`** (`boot_button`, active-low) | **`GPIO9`** (`boot_button`, active-low) | **`GPIO0`** (`boot_button`, active-low) |
| **External sensor `i2c_master` (Port 0)** | Shared internal I2C bus | **`SDA = GPIO21`, `SCL = GPIO22`** (never use `GPIO6..11` SPI flash pins!) | **`SDA = GPIO4`, `SCL = GPIO5`** | **`SDA = GPIO8`, `SCL = GPIO9`** |

### Multi-Board And Product Build Selection

`generate_board_config.ps1` and `build_rodakos.ps1` accept `-Board` (default `rymcu_bigsmart`),
`-Product`, `-Amend`, `-BuildDir`, and `-Isolated`. They write `rodakos_selected_board.cmake`
inside the target build directory so subsequent `idf.py build` runs keep `RODAKOS_BOARD`,
`IDF_TARGET`, `RODAKOS_AMEND_HASH`, and `SDKCONFIG_DEFAULTS`. `flash_rodakos.ps1` provides guarded
NVS-preserving incremental flashing across both 16 MiB immutable Recovery and 4/8/16 MiB Direct A/B
layouts, while `rodakos_studio.ps1` starts the local
[Visual Trim & Build Studio](tools/configurator.md):

```powershell
. .\activate_idf.ps1 -Version v6.0.2

# Default BigSmart build and NVS-preserving incremental flash
.\build_rodakos.ps1
.\flash_rodakos.ps1 -Port COM6 -Mode PreserveNvs

# Headless 4 MiB prototype builds (isolated into build/<board>/)
.\build_rodakos.ps1 -Board rymcu_esp32_devkitc -Isolated
.\build_rodakos.ps1 -Board rymcu_esp32c3_devkitm_1 -Isolated
.\build_rodakos.ps1 -Board rymcu_esp32s3_devkitc_1 -Isolated

# Declarative product builds and flash (isolated into build/<product>/)
.\build_rodakos.ps1 -Product env_display_node
.\build_rodakos.ps1 -Product esp32_oled_button_node
.\build_rodakos.ps1 -Product esp32s3_devkitc_psram_node
.\flash_rodakos.ps1 -Product env_display_node -Port COM8 -Mode PreserveNvs

# Launch local Visual Trim & Build Studio
.\rodakos_studio.ps1
```

Switching `-Board` or `-Amend` clears stale `sdkconfig` and `components/gen_bmgr_codes/` before
regenerating the Board Manager tables for the target chip (`esp32`, `esp32c3`, or `esp32s3`).
Building `esp32c3` requires the `riscv32-esp-elf` toolchain alongside `xtensa-esp-elf` in ESP-IDF
6.0.2.

## 4. 4 MiB Direct A/B OTA Layout And Security Model

### `partitions_4m_ab.csv`

Headless 4 MiB boards lack an SD card slot and cannot stage a full firmware backup externally. They
use dual-slot ESP-IDF A/B partitions with explicit hexadecimal offsets and sizes below `0x400000`
(4 MiB). Larger 8 MiB and 16 MiB module variants can select `partitions_8m_ab.csv` or
`partitions_16m_ab.csv` for wider A/B slots:

```csv
# Name,   Type, SubType,  Offset,   Size,     Flags
nvs,      data, nvs,      0x9000,   0x6000,
otadata,  data, ota,      0xf000,   0x2000,
phy_init, data, phy,      0x11000,  0x1000,
ota_0,    app,  ota_0,    0x20000,  0x1d0000,
ota_1,    app,  ota_1,    0x1f0000, 0x1d0000,
coredump, data, coredump, 0x3c0000, 0x10000,
```

| Partition | Offset | Size (Hex) | Size (KiB) | Purpose |
| --- | ---: | ---: | ---: | --- |
| `nvs` | `0x9000` | `0x6000` | 24 KiB | WiFi, `device_cloud`, `unified_mqtt`, `serial_prov`, and `ota_ab` state |
| `otadata` | `0xF000` | `0x2000` | 8 KiB | ESP-IDF A/B boot selector and `ESP_OTA_IMG_PENDING_VERIFY` rollback state |
| `phy_init` | `0x11000` | `0x1000` | 4 KiB | RF PHY calibration data |
| `ota_0` | `0x20000` | `0x1D0000` | 1,856 KiB | Application slot A (1,900,544 B) |
| `ota_1` | `0x1F0000` | `0x1D0000` | 1,856 KiB | Application slot B (1,900,544 B) |
| `coredump` | `0x3C0000` | `0x10000` | 64 KiB | Crash diagnostics (ends at `0x3D0000`, leaving 192 KiB margin below `0x400000`) |

### Direct A/B Signed State Machine (`rodakos-ota-v2`)

To prevent cross-board or cross-layout confusion, `rodakos-ota-v2` binds both `<productKey>` (line
2) and `<targetSlot>` (line 3, `"ota_ab"` for Direct A/B vs `"ota_0"` for SD-Recovery):

```text
rodakos-ota-v2
<productKey>
ota_ab
rsa2048-sha256
<taskNo>
<version>
<fileSize>
<checksumValue>
```

```mermaid
sequenceDiagram
  participant S as Rodak Server
  participant A as Running Slot (ota_0 / ota_1)
  participant P as Passive Slot (esp_ota_get_next_update_partition)
  participant B as ESP-IDF Bootloader
  S->>A: MQTT ota/notify {taskNo, toVersion}
  A->>S: POST /api/v1/ota/download-ticket + GET /api/v1/ota/manifest/{taskNo}
  Note over A: 1. Check RSA-2048 signature (productKey, ota_ab) & fileSize <= P.size BEFORE flash erase
  A->>P: esp_ota_begin(P, OTA_WITH_SEQUENTIAL_WRITES)
  A->>S: GET artifact stream (4 KiB chunks)
  loop each chunk
    A->>P: esp_ota_write() + incremental SHA-256 + ota/progress
  end
  Note over A: 2. Check exact byte count & SHA-256 == checksumValue BEFORE esp_ota_end
  A->>P: esp_ota_end() + esp_ota_set_boot_partition(P)
  Note over A: Persist ota_ab NVS {task_no, target_version, phase=booting_new}
  A->>B: esp_restart()
  B->>P: Boot passive slot in ESP_OTA_IMG_PENDING_VERIFY
  Note over P: Healthy startup -> esp_ota_mark_app_valid_cancel_rollback()
  P->>S: MQTT connect -> POST /api/v1/ota/tasks/{taskNo}/result {success: true}
```

Security invariants:

1. **Authenticate before flash write**: `OtaUpdateService` rejects an invalid RSA-2048 signature,
   wrong `productKey` or `targetSlot`, or `fileSize` exceeding the passive partition before
   `esp_ota_begin()` touches flash.
2. **Check digest before boot switch**: truncated downloads or mid-stream bit flips fail the final
   SHA-256 comparison before `esp_ota_end()` and `esp_ota_set_boot_partition()`, keeping the
   running slot active.
3. **Automatic bootloader rollback (`CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y`)**: if the newly
   booted slot resets before `OtaUpdateService::ConfirmRunningImage()` marks it valid, the
   bootloader falls back to the previous slot. On boot, `OtaUpdateService` compares the running
   partition against the persisted `ota_ab` target, detects the rollback, marks the task failed,
   and reports the failure to Rodak with exponential backoff once network connectivity returns.

Sign a headless Direct A/B image with `tools/ota_security.py`:

```bash
python tools/ota_security.py sign \
  --manifest manifest.json \
  --private-key ota-private.pem \
  --public-key ota-public.pem \
  --image build/rymcu_esp32c3_devkitm_1/rodakos.bin \
  --task ota_1796800000000_1234abcd \
  --version 1.5.0 \
  --product-key rymcu-esp32c3-devkitm-1 \
  --target-slot ota_ab
```

## 5. UART0 (`CH343P`) And USB Provisioning & Headless UX

### `SerialConsoleTransport`

BigSmart connects directly through ESP32-S3's internal `usb_serial_jtag` peripheral. The three
DevKits differ:

- `RY-ESP32-DevKitC` (`ESP32-WROOM-32`) has **no native USB peripheral**
  (`SOC_USB_SERIAL_JTAG_SUPPORTED == 0`). It routes its USB Type-C connector through an onboard
  `CH343P` USB-UART bridge to `UART0` (`GPIO1` TX / `GPIO3` RX).
- `RY-ESP32-C3-DevKitM-1` and `ESP32-S3-DevKitC-1` connect `CH343P` to `UART0` and also expose
  native USB Serial/JTAG (`GPIO18`/`GPIO19` on C3, `GPIO19`/`GPIO20` on S3).

`SerialConsoleTransport` (`components/rodakos_cloud/phone_os/serial_console_transport.h` and
`components/rodakos_cloud/phone_os/serial_console_transport.cc`) abstracts console driver setup,
non-blocking ring-buffer reads (`4096 B` RX ring, above the `2048 B` wire frame cap), and TX drain
synchronization behind one interface. PR #96 sets the `serial_prov` task stack to `8,192 B` and
`sdkconfig.defaults.headless` `app_main` to `10,240 B`.

- **BigSmart default**: keeps the `usb_serial_jtag` VFS driver path unchanged.
- **UART0 console path** (`RODAKOS_CONSOLE_UART` or `!SOC_USB_SERIAL_JTAG_SUPPORTED`): installs the
  ESP-IDF `UART_NUM_0` ring-buffer driver and calls `uart_vfs_dev_use_driver()` so `ESP_LOG*`
  output and `RODAK_PROVISION_V1` share the `CH343P` serial port.
- **Dual-port option** (`RODAKOS_CONSOLE_DUAL_UART_USB_JTAG`): polls both `UART0` and
  `usb_serial_jtag` so plugging a USB-C cable into either connector completes provisioning without
  rebuilding.

### Screenless Owner Binding, Status LED, And Button Controls

Headless boards cannot show an 8-digit pairing code on an LCD, so they combine three local paths:

1. **Nonce-authenticated USB/UART binding**: Rodak's desktop Serial Lab sends `RODAK_PROVISION_V1`
   with WiFi credentials, `bootstrap_url`, optional `server_trust`, and a 64-hex `binding_nonce`
   ([serial provisioning](serial-provisioning.md)). The device saves its random 256-bit secret,
   returns `bindingProof = HMAC-SHA256(SHA256(deviceSecret), binding_nonce)`, and reboots after TX
   drain. On boot, it calls `GET /api/v1/aiot/devices/bootstrap?productKey=<key>` and posts
   `POST /api/v1/aiot/devices/binding/request` with its board `productKey`. Rodak matches the
   pending request against `bindingProof` to complete binding without a screen.
2. **`HeadlessStatusLed` WS2812 state cues**:
   - **Slow blue pulse**: WiFi unconfigured / awaiting serial provisioning.
   - **Cyan blink**: associating WiFi or connecting to Rodak cloud.
   - **Amber double-blink**: `binding/request` pending owner approval.
   - **Purple fast blink**: Direct A/B OTA download or write in progress.
   - **Online & bound**: clears the status overlay (`LightService::SetOverlay(0, std::nullopt)`) so
     the onboard WS2812 reflects user MQTT `light.patch` colors (or stays off when disabled).
3. **`boot_button` physical actions**:
   - **Single click**: calls `SensorHubService::RequestImmediateSample()` and triggers an immediate
     MQTT `telemetry` + `shadow/report` publish.
   - **Long press (5 s)**: flashes a red warning overlay on `board_rgb`, schedules a default `nvs`
     factory reset via `RunPendingFactoryReset`, and reboots.

## 6. `AHT20` And `SHT3x` I2C Temperature-Humidity Sensor Integration

### Wiring And Bus Sharing

External I2C temperature-humidity modules connect to the board's `i2c_master` (Port 0) pins at
`3.3 V`:

| Board | `VCC` | `GND` | `SDA` | `SCL` | Supported I2C addresses |
| --- | --- | --- | --- | --- | --- |
| `RY-ESP32-DevKitC` | `3V3` | `GND` | `GPIO21` | `GPIO22` | `0x38` (`AHT20`), `0x44` / `0x45` (`SHT3x`) |
| `RY-ESP32-C3-DevKitM-1` | `3V3` | `GND` | `GPIO4` | `GPIO5` | `0x38` (`AHT20`), `0x44` / `0x45` (`SHT3x`) |
| `ESP32-S3-DevKitC-1` | `3V3` | `GND` | `GPIO8` | `GPIO9` | `0x38` (`AHT20`), `0x44` / `0x45` (`SHT3x`) |

`board_peripherals.yaml` enables internal GPIO pull-ups so bare breakout wires do not float when
unplugged. Standard `AHT20` and `SHT30`/`SHT31`/`SHT35` modules provide 4.7 kOhm–10 kOhm pull-ups
for 100 kHz–400 kHz signaling.

### Pure-C++20 Protocol Codec, Stage B Trimming & `ActuatorHub` (`rodakos_modules/rodakos_iot_kit/iot_kit/`)

Both sensor families use the same **CRC-8** polynomial (`0x31`, `x^8 + x^5 + x^4 + 1`, `init = 0xFF`,
no input/output reflection, `xor_out = 0x00`). The codec has zero ESP-IDF dependencies so host
ASan/UBSan suites (`tests/iot_sensor_kit/`) test the production parser directly:

- **`AHT20` (`0x38`)**:
  - Initialization: sends `0xBE 0x08 0x00` when the status calibration bit (`status & 0x08`) is
    unset, and uses soft reset `0xBA`.
  - Measurement: sends `0xAC 0x33 0x00`, waits ~80 ms, and reads 7 bytes
    (`[status, rh_hi, rh_mid, rh_lo_t_hi, t_mid, t_lo, crc]`).
  - Frame check: rejects the frame if busy (`(status & 0x80) != 0`), uncalibrated
    (`(status & 0x08) == 0`), or CRC-8 over bytes `0..5` differs from byte `6`.
  - Conversion: 20-bit raw humidity `S_RH / 2^20 * 100.0` (`0..100 %RH`) and 20-bit raw temperature
    `S_T / 2^20 * 200.0 - 50.0` (`-40..85 C`).
- **`SHT30` / `SHT31` / `SHT35` (`0x44` ADDR=LOW, `0x45` ADDR=HIGH)**:
  - Measurement: single-shot high repeatability without clock stretching (`0x24 0x00`, soft reset
    `0x30 0xA2`), reading 6 bytes (`[t_msb, t_lsb, t_crc, rh_msb, rh_lsb, rh_crc]`).
  - Checksum: checks **both** 2-byte CRC-8 checksums independently before conversion.
  - Conversion: `T = -45.0 + 175.0 * raw_t / 65535.0` and `RH = 100.0 * raw_rh / 65535.0`.

### Auto-Probe, Delta Polling, And Wire Projection

1. **Hot-plug-safe auto-probe (`TempHumidityI2cSensor`)**: acquires Board Manager's `"i2c_master"`
   `i2c_master_bus_handle_t` and probes `SHT3x (0x44)` -> `SHT3x (0x45)` -> `AHT20 (0x38)`. When no
   sensor responds (such as a bare DevKit booted without wiring), the driver enters `kOffline` and
   logs only on state changes (`kOffline <-> kOk <-> kError`). Periodic re-probing recovers
   automatically when a sensor is attached at runtime.
2. **Allocation-free `SensorHubService`**: one `4,096 B` internal-SRAM worker polls every `10 s`
   and stores a fixed-size POD `TempHumiditySnapshot` (`char model[16]`, `uint8_t i2c_address`,
   `float temperature_c`, `float humidity_rh`, `SensorReadStatus status`) with zero `std::string`
   allocations. It triggers an immediate MQTT publish (rate-limited to `>= 2 s`) when status
   changes, `|dT| >= 0.2 C`, or `|dRH| >= 1.0 %RH`.
3. **Wire contract compliance ([AIoT §9.1–§9.2](rodak-aiot-contract-v1.md#9-shadow-and-telemetry))**:
   - When `status == "ok"`, both `devices/{k}/telemetry` and `devices/{k}/shadow/report` emit
     `sensors.temperature_c`, `sensors.humidity_rh`, and `sensors.temp_humidity` (`status: "ok"`,
     `model`, `address`, `temperature_c`, `humidity_rh`).
   - When `status` is `"offline"` or `"error"`, `shadow/report` emits
     `sensors.temp_humidity.status` without numeric readings, and `telemetry` omits `sensors`
     completely. The firmware **never emits `0.0` or stale numbers**.
   - Headless nodes also report `capabilities` (`profile: "headless-aiot"`,
     `ota_mode: "direct-ab"`, `features: ["light", "button", "sensor.temp_humidity"]`) in
     `shadow/report` so Rodak discovers the hardware profile without firmware-version heuristics.
