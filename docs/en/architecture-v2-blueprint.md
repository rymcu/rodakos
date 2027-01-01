# RodakOS Architecture V2 Blueprint: ESP-IDF Native Trimming & System/User Layer Separation

[简体中文](../architecture-v2-blueprint.md)

Status: **Implemented (Phase 0–4 and V2.1 Complete).** V2.2 and V2.3 trimming are active with
host tests, ESP-IDF 6.0.2 static builds, CI Stage A/B audits, `flash_rodakos.ps1`, and the
[Visual Trim & Build Studio](tools/configurator.md). Hardware checks cover default BigSmart V2.3
boot, 3-boot heap variance, Camera smoke, and dual-band wake AEC on `COM6`. Bare `COM8` checks
cover `rymcu_esp32s3_devkitc_1` 3-boot, V2.3 trimmed `env_display_node` LVGL DMA boot, and `N8R2`
2 MiB Quad-PSRAM node boot with MQTT. Unwired peripherals, `ESP32` and `ESP32-C3` DevKits, and
production firmware release stay open.

Baseline: `1899ed2` -> V2.1 Closure (`efa154b`, ESP-IDF 6.0.2, 4 boards under
`components/rodakos_hal_boards/boards/rymcu/`, 2 declarative `products/*`, 2 CI-only probes).
V2.2 static measurements sit at `6224873f` (3 declarative `products/*`). V2.3 adds cross-SoC UI,
40 Stage B leaves across 10 groups, 9 capabilities, confined-amend `battery=true`, and dual-band
wake AEC leaf gating.

## 1. Purpose And Non-Regression Rules

RodakOS builds across `rymcu_bigsmart` (`esp32s3`, 16 MiB Flash, 8 MiB PSRAM, `phone-os`) and
three 4 MiB no-PSRAM `ESP32-Open` boards (`rymcu_esp32_devkitc`, `rymcu_esp32c3_devkitm_1`,
`rymcu_esp32s3_devkitc_1`, `headless-aiot`). See [Modular AIoT Design](modular-aiot-design.md).
The earlier `1899ed2` layout kept all business code in one `main/` component and branched on board
names in four places. It mixed AIoT core with Phone headers behind 32 `#if RODAKOS_HEADLESS`
guards and lacked a clean system/product boundary.

This Architecture Decision Record (ADR) defines the V2 target architecture. It enables compile-time
trimming under ESP-IDF 6.0.2's real build order while preserving every `rymcu_bigsmart` invariant:

1. **Zero runtime plugin loading (compile-time trimming only)**: This matches `AGENTS.md`
   Non-Goals. The firmware loads no `.ko` dynamic modules and runs no code from SD.
2. **BigSmart invariance**: Immutable 2.5 MiB factory `recovery/` keeps the `rodak_ota_state`
   RSA-2048 and SHA-256 ABI. Boot order stays fixed (NVS -> pending factory reset -> USB MSC gate
   -> Board Manager -> UI/LVGL -> cached touch bridge -> fonts -> backlight -> services ->
   `PhoneSystem::Start()`). Internal heap and DMA headroom must not regress.
3. **Host/device parity**: Every architectural mechanism works identically across WSL
   ASan/UBSan/TSan C++ host tests and ESP-IDF 6.0.2 static-library builds (`--gc-sections`).

---

## 2. Two-Stage Trimming Model (Aligned With ESP-IDF 6.0.2 Build Order)

Linux Kbuild (`obj-$(CONFIG_X) += foo.o`) runs **after** Kconfig. ESP-IDF 6.0.2 runs in the
opposite order:

1. Component discovery scans `components/` and `EXTRA_COMPONENT_DIRS`.
2. Component Manager (`prepare_dependencies`) reads every discovered component's
   `idf_component.yml` (excluding only `EXCLUDE_COMPONENTS`, **not** `COMPONENTS`) and downloads
   managed dependencies.
3. Early requirement expansion runs each component's `CMakeLists.txt` in script mode to collect
   `REQUIRES`. `CONFIG_*` is unavailable here, while IDF build properties set before `project()`
   are available.
4. ESP-IDF generates Kconfig from discovered build components and includes `sdkconfig.cmake`.
5. `add_subdirectory()` evaluates each component's `CMakeLists.txt` with `CONFIG_*` available.

Because of steps 1–3, placing optional heavy modules inside auto-discovered `components/` or
relying on `COMPONENTS` filtering does **not** prevent downloading `lvgl`, `esp-sr`, `esp_peer`, or
`esp_tinyusb`. RodakOS V2 therefore separates trimming into **two strictly scoped stages**:

| Stage | Timing | Authoritative Input | Responsibility |
| --- | --- | --- | --- |
| **Stage A: Module & Dependency Selection** | Before `project()` | `board.json` + `products/<product>/product.json` | Adds selected module paths from `rodakos_modules/` to `EXTRA_COMPONENT_DIRS`. Sets `idf_build_set_property(RODAKOS_FEATURES_CSV ...)` for conditional `REQUIRES`. Isolates per-product `build/<product>/`, `SDKCONFIG`, and `DEPENDENCIES_LOCK`. |
| **Stage B: Intra-Module Drivers & Policy** | During Kconfig & `add_subdirectory()` | Layered `SDKCONFIG_DEFAULTS` + Kconfig | Toggles leaf drivers (`CONFIG_RODAKOS_IOT_DRIVER_*`, `CONFIG_RODAKOS_UI_CJK_FONT`, `CONFIG_RODAKOS_BATTERY_ADC`, `CONFIG_RODAKOS_WAKE_*`), selects policies (`OTA_DIRECT_AB` vs `OTA_SD_RECOVERY`), and tunes polling intervals. |

A post-`project()` CMake assertion checks that `product.json` features, `BUILD_COMPONENTS`, and
resolved `sdkconfig` values agree. Any mismatch stops configure with `FATAL_ERROR`.

---

## 3. Component Boundaries & Acyclic Dependency DAG

**Boundary rule**: *One optional heavy external dependency defines one component boundary.*

Optional modules (along with `esp_peer`, `quirc`, `rodak_appearance`, and `rodakos_fonts`) live
under **`rodakos_modules/`** outside auto-discovered `components/`. Only `rodak_ota_state` (shared
with `recovery/`), `rodakos_hal_boards`, `esp_board_manager`, `cmake_utilities`, `json`, and the
two mandatory core components stay in `components/`.

The graph below maps the cross-target union of modules, not one target's recipe. Declarative
products enter through `products/<product>/main/app_main.cc`. BigSmart enters through `app_main` in
`main/main.cc`, which calls `rodak::Run(kBigSmartHooks)`. Only targets that select `iot_kit`
include `rodakos_iot_kit` (BigSmart's `board.json` does not). Module edges follow Stage A features
(see [§7](#7-v21-feature-recipe-rules-stage-a--resolved-configuration-rules-stage-b)). `rodakos_ui`
requires `rodak_appearance` only with `appearance` and `rodakos_jpeg_alloc` only with `jpeg_alloc`.
`rodakos_rtc` requires `rodakos_camera` only with `camera` and `rodakos_ui` only with `ui` +
`jpeg_alloc`.

```mermaid
flowchart TD
  PROD["products/&lt;product&gt;/ (User Product Layer: 3-line app_main + UserApp + product.json)"]

  subgraph MODS["rodakos_modules/ (Opt-in via EXTRA_COMPONENT_DIRS before project())"]
    APPS["rodakos_apps"]
    VOICE["rodakos_voice (esp-sr, esp-dsp, opus, ws, srmodels)"]
    RTC["rodakos_rtc (esp_peer, libsrtp)"]
    JPEG["rodakos_jpeg_alloc (Shim, WHOLE_ARCHIVE)"]
    UI["rodakos_ui (lvgl, lvgl_port, gt911, fonts, appearance)"]
    AUDIO["rodakos_audio (esp_codec_dev, mp3)"]
    CAM["rodakos_camera (esp_video, quirc)"]
    IOT["rodakos_iot_kit (SensorHub, ActuatorHub, StatusLed)"]
    STOR["rodakos_storage (fatfs, sdmmc, http_server, SD OTA)"]
    MSC["rodakos_usb_msc (esp_tinyusb)"]
  end

  subgraph CORE["Always-Present System Core"]
    CLOUD["rodakos_cloud (UnifiedMqtt, Provisioning, OTA + Direct A/B)"]
    BASE["rodakos_core (Stage Runner, Platform, WiFi, BoardAdapter, Time, Light)"]
  end

  subgraph HAL["Shared Foundation (components/)"]
    OTASTATE["rodak_ota_state (RSA-2048 + SHA-256, shared with recovery/)"]
    BMGR["rodakos_hal_boards + esp_board_manager (board.json, YAML, -a/--amend)"]
  end

  PROD --> APPS & IOT & CLOUD & BASE
  APPS --> UI & CLOUD
  VOICE --> AUDIO & CLOUD
  RTC --> CAM & UI & CLOUD
  UI --> JPEG & BASE
  CAM --> JPEG & BASE
  AUDIO --> CLOUD & BASE
  IOT --> CLOUD & BASE
  STOR --> CLOUD & BASE
  MSC --> STOR & BASE
  CLOUD --> BASE & OTASTATE
  BASE --> BMGR
```

### 3.1 Final Component Inventory (12 Production + 1 Test-Only)

| Component | Tier | Location | Owned Scope | Exclusive Heavy Dependencies |
| --- | --- | --- | --- | --- |
| `rodakos_core` | Mandatory Core | `components/` | `rodakos_platform.h`, `board_identity`, `settings`, `factory_reset`, `task-retirement`, `internal_work_slot`, stage runner, `board_device_adapter`, `wifi_*`, `time`, `light`, `battery_*` (`CONFIG_RODAKOS_BATTERY_ADC`) | `nvs_flash`, `esp_wifi`, `esp_board_manager`, `led_strip`, `button` |
| `rodakos_cloud` | Mandatory Core | `components/` | `server_trust*`, `device_cloud_*`, pairing, serial/LAN onboarding (`CONFIG_RODAKOS_CLOUD_*`), OTA + Direct A/B, `UnifiedMqtt`, `CommandLedger`, shadow/dispatch hooks, stream leases. Feature and Stage B leaves: `inbox_*` (`apps` + `APP_MESSAGES`), `wake_on_lan_*` (`apps` + `APP_WOL`), `voice_assistant_transport` + `realtime_voice_only` (`voice`), `mqtt_stream_peer_commands` (`rtc`), zero-ABI voice/appearance JSON and handler guards | `mqtt`, `mdns`, `cjson`, `protocomm`, `rodak_ota_state` |
| `rodakos_iot_kit` | Optional Module | `rodakos_modules/` | `ThingCapability`, `SensorHubService` (omitted when `DRIVER_AHT20=n` and `DRIVER_SHT3X=n`), `ActuatorHub` (`ACTUATOR_HUB`), AHT20/SHT3x/Relay/SSD1306 drivers (`DRIVER_*`), `HeadlessStatusLed` (`STATUS_LED`) | `esp_driver_i2c`, `esp_driver_gpio`, `esp_driver_ledc` |
| `rodakos_storage` | Optional Module | `rodakos_modules/` | `file_*`, SD-staging `OtaStagingBackend` (`OTA_SD_RECOVERY`), `WebFileSystemService` (`WEB_FILES`, decoupled from `rodakos_camera` via weak chart-page symbols) | `fatfs`, `sdmmc`, `esp_http_server` |
| `rodakos_usb_msc` | Optional Module | `rodakos_modules/` | `usb_msc_mode` early-boot gate | `esp_tinyusb` |
| `rodakos_ui` | Optional Module | `rodakos_modules/` | Cross-SoC (`esp32`/`esp32c3`/`esp32s3`). Always: `phone_ui/*` base widgets, `backlight_adapter`, `lvgl_psram_alloc`. Stage B fonts (`CJK_FONT`, `LUNAR_FONT`, `BOOT_LOGO_FONT`, `ICON_FONT`, `LARGE_ICON_FONT`). By Stage A/B: shell/navigation/`input_router` (`apps`), `lunar_calendar` (`APP_CALENDAR`), `display_service` (`jpeg_alloc`), `appearance_service` (`appearance`, PSRAM-capable chip), QMI8658 `motion_service` (`motion`) | `lvgl`, `esp_lvgl_port`, `gt911`, `rodakos_fonts`. `rodak_appearance` only with `appearance` |
| `rodakos_audio` | Optional Module | `rodakos_modules/` | Codec input/output, `audio_*`, `AudioFocusMediaControl`, `music_player` (`AUDIO_MUSIC_PLAYER`), `recording` (`AUDIO_RECORDER`), volume shadow contributor | `esp_codec_dev` (vendored CC0 `minimp3`) |
| `rodakos_voice` | Optional Module | `rodakos_modules/` | `voice_assistant_service`, `realtime_voice_*`, and voice-identity shadow contributor. Stage B `VOICE_LOCAL_WAKE` (`voice_wake_*`, `srmodels.bin`, `--defsym=_ctype_`), `WAKE_AEC` (`wake_echo_filter.cc` + `esp-dsp`), `WAKE_AGC`, `WAKE_CHIME`, `VOICE_DUAL_MIC_DUCK`, and `VOICE_DIAGNOSTICS` (6 diagnostic TUs plus `wake_echo_onset.cc` with `WAKE_AEC`) | `esp-sr`, `esp-dsp` (with `VOICE_LOCAL_WAKE` + `WAKE_AEC`), `esp-opus`, `esp-opus-encoder`, `esp_websocket_client` |
| `rodakos_camera` | Optional Module | `rodakos_modules/` | `camera_*` (decoupled from `rodakos_audio` & `esp_http_server` via `SetupQrAudioFocus`), `setup_qr_*` (`CAMERA_SETUP_QR`), `camera_calibration*` (`CAMERA_CALIBRATION`), `quirc` | `esp_video`, `esp_sccb_intf`, `usb_host_uvc`, `quirc` |
| `rodakos_rtc` | Optional Module | `rodakos_modules/` | `webrtc_*`, `esp_peer` (moved from `components/`). Selects camera peer (`camera`) and screen peer (`ui` + `jpeg_alloc`) from `RODAKOS_FEATURES_CSV` | `esp_peer`, `esp_libsrtp` |
| `rodakos_apps` | Optional Module | `rodakos_modules/` | Built-in `PhoneApp` set. `Home` and `Settings` stay mandatory while all 14 other apps are gated by Stage A features and Stage B `CONFIG_RODAKOS_APP_*` in `app_features.h` | Depends on `rodakos_ui` and enabled feature modules |
| `rodakos_jpeg_alloc` | Linker Shim | `rodakos_modules/` | `screen_jpeg_allocation.cc`, `jpeg_encode_gate.h`, `--wrap=jpeg_calloc*` (`WHOLE_ARCHIVE`) | Owns `esp_new_jpeg` pin (shared by `ui`, `camera`, `display`) |
| `rodakos_release_diag` | Test-Only Module | `rodakos_modules/` | `release_test_wiring`, `lvgl_alloc_failure` (`--wrap=heap_caps_*_default`), `voice_feed_progress.lf` | Included only when `RODAKOS_RELEASE_TESTS=ON` |

Key architectural notes on core and link shims:

- **`rodakos_core` merges base and device**: No RodakOS product needs base without Board Manager,
  Wi-Fi, or time. Recovery is a standalone project depending only on `rodak_ota_state`.
  Header-isolation host tests enforce pure C++ portability inside `rodakos_core`. `rodakos_cloud`
  stays separate from `rodakos_core` so future offline-local products remain possible and
  `core ->/ cloud` stays machine-enforced.
- **Cycle-breaking extension points**: Phase 1 replaced the 32 `#if RODAKOS_HEADLESS` blocks with
  registration interfaces in `rodakos_cloud`: `MqttShadowContributor`, `OtaStagingBackend`, a
  locked stream-transport interface for `MqttStreamHandler`, and a serial-diagnostics command
  registry.
- **LVGL custom heap**: `lvgl_psram_alloc.c` lives in `rodakos_ui` with `-u lv_mem_init` on
  `rodakos_ui`'s `INTERFACE`. That order is deterministic because `rodakos_ui` links before `lvgl`.
  A configure-time assertion requires `CONFIG_LV_USE_CUSTOM_MALLOC=y` whenever `rodakos_ui` builds.
- **Managed-component patches and lock isolation**: Seven manifest-checked CMake scripts in `cmake/`
  take `--project-manifest` pointing to the owning module. `tools/check_dependency_pins.py` checks
  that one manifest pins each managed dependency. Vendored `cJSON.c` lives in
  `third_party/cjson/`.

---

## 4. System Layer vs. User Code Layer

Application developers building products on RodakOS should not edit OS boot code, MQTT transport
plumbing, OTA checks, or shared board definitions.

### 4.1 `app_main()` Placement & Fixed Stage Runner (No Linker Initcalls)

- **System components never define `app_main()`**: FreeRTOS passes `-u app_main` and silently
  selects the first archive defining the symbol. Each product owns a 3–5 line
  `products/<product>/main/app_main.cc` calling `rodak::Run(...)` or `rodak::RunStandardProduct(...)`.
- **Single fixed stage runner (`rodak::Run`)**: This replaces linker-section initcalls. Initcalls
  invert host vs. device `--gc-sections` retention, bloat 4 MiB flash with `WHOLE_ARCHIVE`, lose
  compile-time constructor DI, and cannot express BigSmart intra-stage SRAM reservations.

Fixed execution order inside `rodak::Run(const ProductHooks& hooks)`:

1. `NVS init` -> `RunPendingFactoryReset()`
2. `hooks.early_gate()` (BigSmart: USB MSC boot gate, which may not return)
3. `hooks.shape_heap()` (BigSmart: interrupt line warming and GPIO ISR service)
4. `esp_board_manager_init()`
5. `hooks.display(ctx)` (optional: theme, `PhoneUi`, LVGL port, cached touch bridge, fonts, backlight)
6. `hooks.compose(ctx)` (plain C++ construction and compile-time reference DI)
7. `hooks.start(ctx)` (starts resident lightweight sensors with a bounded first-sample wait, e.g.
   `<= 300 ms`. Heavy hardware such as codec, camera, and IMU stays on-demand per `AGENTS.md`)
8. `[System]` Serial provisioning and `UnifiedMqttService::Start()` (reserves MQTT internal stack
   before heavy post-transport services)
9. `hooks.post_transport(ctx)` (BigSmart: Inbox and `VoiceWakeService` after MQTT stack reservation)
10. `[System]` `OtaUpdateService::ConfirmRunningImage()` (sensor probe failure does not block
    confirmation unless a product adds a health predicate)
11. `[System]` Wi-Fi auto-connect
12. `[System]` Main task event pump loop

**Stage vs. event distinction**: `OnCloudConnected` is a **repeatable event** (fires on initial
connect and every reconnect), never a one-time boot stage. `UnifiedMqttService::OnConnected`
already publishes telemetry and shadow from current provider snapshots. User callbacks must not
re-trigger an initial publish.

### 4.2 Two-Tier Product Integration

Both tiers execute through the same `rodak::Run()` runner so boot-order regression tests cover all
products:

- **Tier 1 — Standard AIoT Product (`rodak::RunStandardProduct(kMyUserApp)`)**:
  - Target: headless sensor/actuator nodes and compact hybrid displays (`products/env_display_node`).
    `CompactDisplaySession` (`main/standard_product_runtime.h`) provides boot-lifetime single-open,
    publish-once, bounded-lock rendering with a 1-byte atomic state.
  - Configure generates `rodakos_compose_generated.cc` from `product.json` with explicit
    topological `ComposeStandard(StandardCtx&)` calls, compiled identically by host tests.
  - Developer implements `rodak::UserApp` and a static `constexpr UserAppDescriptor` (no dynamic
    allocation, no `std::function`, borrowed `std::string_view` / `std::span` views):
    - `commands[]` (`CmdResult::kDone` or `CmdResult::kDeferred` with move-only `DeferredReply`).
      `CommandLedger` tracks an **`in-flight`** state so replayed command IDs cannot run twice.
    - `shadow[]` (declarative `{key, apply, report}` fields). The system manages version tracking,
      delta handling, and reported echo.
    - `OnTelemetry(AppCtx&, TelemetryWriter&)` (replaces hardcoded temp/humidity provider hooks).
    - `OnEvent(AppCtx&, const Event&)` (16-byte POD local sensor/button events for edge automation).
    - `OnSystemReady(AppCtx&)`.
  - Standard tier exposes only Command, Shadow, and Telemetry. Raw `MqttTopicRoute` stays
    restricted to Advanced tier so unauthorized topic subscriptions cannot cause broker ACL
    disconnects.
- **Tier 2 — Advanced Custom Product (`rodak::Run(kBigSmartHooks)`)**:
  - Target: `rymcu_bigsmart` and complex multi-subsystem devices.
  - It reuses `ComposeStandard()` building blocks and expresses cross-domain preemption through
    host-testable `resource_arbiter.h` tables. It registers LVGL `PhoneApp` instances explicitly on
    the LVGL task and communicates with business logic via snapshots or `PostToApp(Event)`.

### 4.3 Zero-Extra-Stack Actor Model On `app_main`

Allocating an extra 4 KiB internal-RAM stack hurts tight 4 MiB no-PSRAM chips such as
`rymcu_esp32_devkitc`. Instead, all `UserApp` callbacks run serially on `app_main`.
`sdkconfig.defaults.headless` gives `app_main` a `10,240 B` internal stack after PR #96, and
BigSmart `sdkconfig.defaults` keeps `8,192 B` (both safe for NVS access). Five hard rules govern
this loop:

1. **System work priority**: Every wakeup drains `PumpInternalWork()` (OTA and LAN handoffs) first,
   and checks the internal work slot again after each user event.
2. **No blocking waits in callbacks**: Waiting synchronously on MQTT or system workers deadlocks.
   Callbacks exceeding ~50 ms log a warning. Async operations must use `DeferredReply` or
   `PostToApp`.
3. **One doorbell, two input classes**: `ulTaskNotifyTake(pdTRUE, wait)` wakes the loop. Commands
   enter a bounded non-blocking queue (e.g. `8 x 16 B`). A full queue records `busy` in
   `CommandLedger` before ACKing so replays return the same result. Sensor/button events coalesce
   in atomic bitflags. Each wakeup inspects every input source.
4. **Stack watermark gate**: `Main health` `stack_min_free` must hold a checked safety margin
   (target `>= ~1.5 KiB`) under concurrent OTA, credential refresh, and user command load.
   PR #96 raised `serial_prov` from `6,144 B` to `8,192 B` (measured `stack_min_free=1,944 B` on
   COM7). It also raised `sdkconfig.defaults.headless` `app_main` from `8,192 B` to `10,240 B`
   after observing `884 B` on `rymcu_esp32_devkitc`.
5. **Injectable loop class**: Deadline scheduling (`min(led_tick, user_timer, health_log)`,
   preserving the 100 ms LED cadence) lives in a pure C++ class with an injectable clock and
   doorbell for `std::thread` host tests.

### 4.4 Layered Configuration & Native Hardware Amendments

- **Compile-time config precedence** (enforced via per-product `build/<product>/` and
  `-D SDKCONFIG=build/<product>/sdkconfig`):
  1. `base.defaults` (lowest)
  2. `feature.defaults` (auto-appended per selected module)
  3. `boards/<vendor>/<board>/sdkconfig.defaults.board`
  4. `products/<product>/sdkconfig.defaults.user` (highest compile-time layer. CI builds clean so
     stale `sdkconfig` cannot mask overrides)
- **Runtime precedence**: `Compile-time defaults < NVS persisted config < Cloud Shadow desired`.
- **Hardware amendments**: Reuse vendored `esp_board_manager 0.5.15`'s native
  **`-a/--amend` + `board_amend.yaml` + `gen_skip`** instead of inventing a custom overlay format.
  `generate_board_config.ps1` hashes `-Amend` in its board-switch dirty check.
  `products/esp32s3_devkitc_psram_node/sdkconfig.defaults.user` retires the former orphan
  `sdkconfig.psram.overlay`.

---

## 5. Four-Phase Migration Plan & Acceptance Gates

No source files moved before Phase 1 completed. Every phase stayed independently revertible.

| Phase | Scope | Acceptance Gates |
| --- | --- | --- |
| **Phase 0: Baseline & Scaffolding** (zero behavior change) | 1. Introduce logical source path map (`tests/cmake/rodak_sources.cmake` + `tools/rodak_paths.py`) and move vendored `cJSON.c` to `third_party/cjson/`.<br>2. Consolidate board metadata into authoritative `board.json` per board and generate `board_identity`.<br>3. Isolate per-product `build/<product>/`, `SDKCONFIG`, and `DEPENDENCIES_LOCK`.<br>4. Record 4-board baselines and check S3 DevKitC dependency pulls. | `tools/run_release_host_checks.sh` passes. All 4 boards clean-build with ESP-IDF 6.0.2. `-ValidateOnly` passes. Firmware section sizes and symbol sets stay unchanged. |
| **Phase 1: In-Place Decoupling** (no file moves) | 1. Replace 32 `#if RODAKOS_HEADLESS` blocks with cloud extension points.<br>2. Add `OtaStagingBackend` and locked stream-transport callbacks.<br>3. Land `rodak::Run()`, boot-sequence host test, and `tests/mqtt_cloud_integration/test_header_isolation.py` (`cloud ->/ ui/media`).<br>4. Bring up 3 headless DevKits on hardware and record stack/heap metrics. | All host suites pass. BigSmart passes the 9-marker boot check, heap variance gate, and `RELEASE_TESTS` concurrency checks. Three DevKits complete provisioning, MQTT, Direct A/B OTA with rollback, and factory reset. |
| **Phase 2: Physical Component Extraction** (1 component = 1 commit) | Extract in DAG order: `core` + `cloud` -> `iot_kit` -> `storage` -> `usb_msc` -> `ui` (`-u lv_mem_init` + `CONFIG_LV_USE_CUSTOM_MALLOC=y`) -> `jpeg_alloc` -> `audio` -> `voice` -> `camera` -> `rtc` -> `apps`. Move `esp_peer`, `quirc`, `rodak_appearance`, `rodakos_fonts` to `rodakos_modules/`. Parameterize 7 `cmake/` patch scripts and add `tools/check_dependency_pins.py`. | Every commit builds all 4 boards. **CI asserts `build_components` on all 3 headless boards excludes `lvgl`, `esp-sr`, `esp_peer`, `esp_video`, and `tinyusb`**. Map diff stays limited to object paths. BigSmart smoke test passes. |
| **Phase 3: User Code Layer & First Hybrid Product** | Land `UserApp`, `app_main` actor pump, `CommandLedger` `in-flight`, generated `rodakos_compose_generated.cc`, `products/` + external `EXTRA_COMPONENT_DIRS`, and `board_amend.yaml` dirty checks. Convert ~15 UI `EXT_RAM_BSS_ATTR` sites to `RODAK_EXT_BSS`. Ship `products/env_display_node`. | Hybrid product fits in 4 MiB no-PSRAM flash and passes 24 h soak with stable `internal_largest`. Host tests cover sample `UserApp`. BigSmart full regression passes. |
| **Phase 4: Architecture V2 Closure & Stage B Actuator/Driver Trimming** | 1. Land Stage B Kconfig leaf drivers (`CONFIG_RODAKOS_IOT_DRIVER_*`, poll/notify intervals, `CONFIG_RODAKOS_UI_CJK_FONT`).<br>2. Ship zero-heap `ActuatorHub` and pre-latched `GpioRelayDriver`, wired into `StandardProductSpec`.<br>3. Converge `RunHeadlessRodakOs()` (`main/headless_runtime.cc`) onto `rodak::RunStandardProduct(...)` and align V2 docs. | Strict `sdkconfig` `#undef` Stage B permutation tests and `ActuatorHub` ASan/UBSan tests pass. `headless_runtime` and `products/*` share one `StandardProductRuntime`. All 4 boards and 2 declarative products build cleanly. |

---

## 6. Empirical Measurements & Closure Notes

Real build and hardware measurements back the following items rather than assumptions:

1. **Exact 4-board ESP-IDF 6.0.2 build baselines (Measured in Phase 0, clean builds)**:
   - `rymcu_esp32_devkitc` (`esp32`, isolated `build/rymcu_esp32_devkitc/`): `1,441,456 B`
     (`1.375 MiB` / `1.8125 MiB` slot, 24.1% free), `149` build components, 0 UI/media/voice
     components.
   - `rymcu_esp32c3_devkitm_1` (`esp32c3`, isolated `build/rymcu_esp32c3_devkitm_1/`): `1,571,824 B`
     (`1.499 MiB` / `1.8125 MiB` slot, 17.3% free), `148` build components, 0 UI/media/voice
     components.
   - `rymcu_esp32s3_devkitc_1` (`esp32s3`, isolated `build/rymcu_esp32s3_devkitc_1/`): `1,454,144 B`
     (`1.387 MiB` / `1.8125 MiB` slot, 23.5% free). After Phase 2 extraction into
     `rodakos_modules/*`, all 3 headless boards exclude `lvgl`, `esp-sr`, `esp_peer`, `esp_video`,
     `tinyusb`, `esp_codec_dev`, `esp_websocket_client`, and `esp_libsrtp` from `build_components`.
     `.github/workflows/scripts/firmware_ci.py` enforces this in CI.
   - `rymcu_bigsmart` (`esp32s3`, default `build/`): `7,620,448 B` (`7.267 MiB` / `13.3125 MiB`
     `ota_0`, 45.4% free), `176` build components. Both the JPEG allocator audit and Camera
     teardown audit pass (`success=True`).
2. **`DEPENDENCIES_LOCK` isolation under ESP-IDF 6.0.2 (Checked in Phase 0–3)**:
   - Setting **both** `set(DEPENDENCIES_LOCK ...)` (read by `component.cmake:247`) and
     `idf_build_set_property(DEPENDENCIES_LOCK ...)` (read by `build.cmake:678`) before
     `project(rodakos)` isolates `build/<target>/dependencies.lock` and `build/<target>/sdkconfig`.
     Tracked root `dependencies.lock` keeps zero diff.
   - Note: `idf.py bmgr` still clears root `sdkconfig` on board switch (backed up under
     `components/gen_bmgr_codes/sdkconfig.bmgr_board.old`) and shares `components/gen_bmgr_codes/`.
3. **Compatibility of `esp_board_manager -a/--amend` (`board_amend.yaml`) and Stage B Kconfig `bool=n` semantics (Checked in Phase 3–4)**:
   - `generate_board_config.ps1` hashes `-Amend` (`board_amend.yaml`) in its board-switch dirty
     check. `products/env_display_node` (`rymcu_esp32s3_devkitc_1` + SPI ST7789 240x240 compact
     display, no touch/CJK font) uses native `-a` amendments on 4 MiB no-PSRAM flash. Setting
     `CONFIG_RODAKOS_UI_CJK_FONT=n` omits the 1.2 MiB `font_puhui_16_4.c` unit.
   - Because ESP-IDF Kconfig omits disabled `bool` options (`#undef`) from `sdkconfig.h` rather
     than defining them to `0`, Stage B headers (`iot_kit_config.h`, `phone_fonts.cc`) check
     `defined(CONFIG_X) && CONFIG_X` under `ESP_PLATFORM` and strict-sdkconfig tests.
4. **Remaining physical hardware gates**:
   - BigSmart 3-boot `Main health` heap variance (`412 B` span on `COM6`) is hardware-measured.
     `rymcu_esp32s3_devkitc_1` idle and MQTT `app_main` watermarks (`stack_min_free=2,640..5,768 B`
     across headless, `env_display_node`, and `N8R2` 2 MiB Quad-PSRAM flavors on bare `COM8`) are
     also hardware-measured. `stack_min_free` under concurrent Direct A/B cloud OTA, credential
     refresh, and user command load stays open. The 24 h soak of `products/env_display_node` with
     physical ST7789 and AHT20/SHT3x wiring also stays open.
5. **V2.1 trimming closure**: Section 7 records the Stage A and Stage B rules as implemented. The
   static build results and the open device gates live in the
   [roadmap](roadmap.md#architecture-v21-trimming-closure).
6. **V2.2 trimming (A/B/C)**: Section 7 records the added Stage A prerequisite and chip rules, the
   added Stage B leaves, and the Standard runtime battery injection. The measurements in item 1 are
   Phase 0 history. The V2.2 static sizes and the pending device list live in the
   [roadmap](roadmap.md#architecture-v22-trimming).
7. **V2.3 trimming**: Section 7 records the cross-SoC `ui` opening, the `camera` -> `audio`
   decoupling, and the Stage B leaf set across media, storage, voice, fonts, `iot_kit`, and 14
   apps. It also covers cross-component `rodakos_cloud` and `rodakos_ui` linkage,
   `realtime_voice_only.cc` trimming, the 9 declarative capabilities, and `battery=true` on
   `headless-aiot` and confined `amend_dir` recipes. All 18 Stage A negative controls, 6
   cross-recipe controls, and 9 ESP-IDF 6.0.2 target builds with Stage B audits pass. The `COM6`
   BigSmart hardware run (`20261219-150117`) and `COM8` `ESP32-S3-DevKitC-1 N8R2` 3-flavor runs
   live in the [roadmap](roadmap.md#architecture-v23-trimming) and
   [OTA release readiness](../ota-release-readiness.md).

---

## 7. V2.1 Feature Recipe Rules (Stage A) & Resolved Configuration Rules (Stage B)

V2.1 makes both stages fail closed. Root `CMakeLists.txt` enforces Stage A before `project()`.
`main/CMakeLists.txt` runs `tools/generate_product_compose.py` during `project()` and stops with
`FATAL_ERROR` on non-zero exit. The post-`project()` assertion checks resolved `BUILD_COMPONENTS`
and `sdkconfig`. All three reject bad recipes during CMake configure, before compiling any source.
Checks are software and static build only (ESP-IDF 6.0.2). V2.2 and V2.3 extend both stages. Stage
A adds module prerequisite and chip rules, opens `ui` across `esp32`/`esp32c3`/`esp32s3`, and
decouples `camera` from `audio` (§7.1). Stage B expands leaf trimming across `rodakos_iot_kit`,
`rodakos_storage`, `rodakos_ui`, `rodakos_audio`, `rodakos_camera`, `rodakos_voice`,
`rodakos_cloud`, and all 14 non-core apps (§7.3). It also adds three Standard product capabilities
(`sd_storage`, `audio_output`, `motion_sensor`) and allows `battery=true` on `headless-aiot` and
confined `amend_dir` products.

### 7.1 Stage A Features And Prerequisites

Stage A has 12 feature names, in this canonical order: `iot_kit`, `storage`, `usb_msc`,
`jpeg_alloc`, `ui`, `appearance`, `motion`, `audio`, `voice`, `camera`, `rtc`, `apps`.
`appearance` (`rodak_appearance`) and `motion` (QMI8658 sources inside `rodakos_ui`) are separate
from `ui`. Only the default BigSmart `board.json` recipe keeps the earlier full meaning of `ui`:
root `CMakeLists.txt` expands only that exact recipe to include `appearance` and `motion`. Every
other board, product, and explicit `-DRODAKOS_FEATURES` list stays as written. Root
`CMakeLists.txt` publishes the list to components as `RODAKOS_FEATURES_CSV`. A product's explicit
`-DRODAKOS_FEATURES` may only repeat its `product.json` `features`. Any other set stops configure.

The root `CMakeLists.txt` gate applies to every board, product, and explicit list. The quoted text
is the root CMake diagnostic:

| Rule | Root CMake diagnostic (configure stage) |
| --- | --- |
| Feature name not in the 12 above | `Unknown RodakOS Stage A feature '<x>'` |
| `appearance`, `motion` or `apps` without `ui` | `RodakOS Stage A feature '<x>' requires 'ui'` |
| `ui` + `rtc` without `jpeg_alloc` (display peer) | `RodakOS Stage A features 'ui' and 'rtc' select the display peer, which requires 'jpeg_alloc'` |
| `rtc` without `camera` and without `ui` | `RodakOS Stage A feature 'rtc' has no transport: ...` |
| `usb_msc` without `storage`, `voice` without `audio`, `camera` without `jpeg_alloc` (V2.2/V2.3) | `RodakOS Stage A feature '<x>' requires '<y>'` |
| `usb_msc` on a chip without USB OTG (V2.2) | `RodakOS Stage A feature 'usb_msc' requires a chip with USB OTG; '<chip>' has none` |
| `jpeg_alloc`, `appearance`, `audio`, `voice`, `camera` or `rtc` on a chip without PSRAM support (V2.2/V2.3) | `RodakOS Stage A feature '<x>' requires a chip that supports PSRAM; '<chip>' has none` |
| `usb_msc`, `jpeg_alloc`, `audio`, `voice`, `camera` or `rtc` on a chip other than `esp32s3` (V2.2) | `RodakOS Stage A feature '<x>' is restricted to esp32s3, the only target its managed components and ABI resolve for; board '<b>' chip '<c>' is not supported` |
| A cached or exported `IDF_TARGET` that is not the board chip (V2.2) | `IDF_TARGET '<x>' from the CMake cache does not match board ...` or `IDF_TARGET '<x>' from the environment does not match board ...` |

The root gate checks these rules in table order and stops at the first failure. The prerequisite
rules come after the `rtc` rules, so an `rtc` recipe keeps its own diagnostic. The chip rules use
the chip of the selected board, never a cached or exported `IDF_TARGET`. The `IDF_TARGET` checks
come last, so a recipe or chip error keeps priority over a stale target. A PSRAM-capable chip
without fitted PSRAM still configures, as the no-PSRAM CI probes do.

For product manifests, `tools/generate_product_compose.py` also rejects invalid recipes during
configure with its own messages:

- Unknown names (`unknown Stage A features [...]`), duplicate entries (`duplicate entries in 'features'`), and an empty list.
- A missing prerequisite, reported as `Stage A feature '<x>' requires [<missing>]` from
  `FEATURE_PREREQUISITES`: `usb_msc` -> `storage`, `appearance`/`motion`/`apps` -> `ui`, `voice` ->
  `audio`, and `camera` -> `jpeg_alloc`. The generator repeats the two `rtc` transport rules and
  rejects `appearance` on chips without PSRAM support (`esp32c3`). It keeps `ui`, `motion`, and
  `apps` open across `esp32`, `esp32c3`, and `esp32s3`.
- A claimed capability whose feature is not selected
  (`capability '<c>' requires Stage A feature '<f>'`). `status_led`, `temp_humidity_sensor`, and
  `relay_actuator` need `iot_kit`. `compact_display` needs `ui`. `sd_storage` needs `storage`.
  `audio_output` needs `audio`. `motion_sensor` needs `motion`.

Six negative controls ran against real ESP-IDF 6.0.2 CMake at `da745f21` and again in V2.3. All six
exited non-zero with the expected root gate message: `apps_without_ui` (`apps`),
`appearance_without_ui` (`iot_kit,appearance`), `motion_without_ui` (`iot_kit,motion`),
`rtc_display_without_jpeg` (`ui,rtc`), `rtc_without_transport` (`jpeg_alloc,rtc`), and
`unknown_feature` (`ui,display`).

V2.2 and V2.3 add a separate CI table of 12 Stage A negative controls in
`.github/workflows/scripts/firmware_ci.py` (`STAGE_A_CI_NEGATIVE_CASES`). The table does not change
the product generator fixture `tests/product_compose/fixtures/invalid_recipes.json`. Each case
names a real board, so the earlier rules pass and the root gate rejects the intended violation. The
table covers module prerequisites (`voice` -> `audio`, `camera` -> `jpeg_alloc`, `usb_msc` ->
`storage`), `usb_msc` on `esp32c3` and `esp32` (no USB OTG), `appearance` and `audio` on `esp32c3`
(no PSRAM), `jpeg_alloc` on `esp32` (not `esp32s3`), an environment `IDF_TARGET` mismatch, and two
priority cases. Host tests in `tests/product_compose/test_generate_product_compose.py` and
`.github/workflows/scripts/test_firmware_ci.py`, plus a real ESP-IDF 6.0.2
`stage_a_negative_controls` run, check all 18 Stage A negative controls.

### 7.2 Built And Audited Recipes

| Target | Class | Stage A features | Production build target |
| --- | --- | --- | --- |
| `rymcu_esp32_devkitc`, `rymcu_esp32c3_devkitm_1`, `rymcu_esp32s3_devkitc_1` | 4 MiB headless board (`board.json`) | `iot_kit` | Yes |
| `esp32s3_devkitc_psram_node` | Declarative product, headless | `iot_kit` | Yes |
| `env_display_node` | Declarative product, hybrid | `iot_kit`, `ui` (no `appearance`, no `motion`) | Yes |
| `esp32_oled_button_node` | Declarative product, headless (SSD1306 OLED without LVGL) | `iot_kit` | Yes |
| `rymcu_bigsmart` | Flagship (`board.json`, Advanced tier) | `storage`, `usb_msc`, `jpeg_alloc`, `ui`, `appearance`, `motion`, `audio`, `voice`, `camera`, `rtc`, `apps` | Yes |
| `recovery/` | Separate factory project | None (Stage A does not apply) | Yes |
| `ci_mid_ui_apps_probe` (`tests/product_compose/fixtures/mid_ui_apps_probe`) | CI-only link probe | `ui`, `apps` (no PSRAM) | **No**: test fixture, not a SKU |
| `ci_rtc_display_probe` (`tests/product_compose/fixtures/rtc_display_probe`) | CI-only link probe | `jpeg_alloc`, `ui`, `rtc` (no `camera`) | **No**: test fixture, not a SKU |

`.github/workflows/scripts/firmware_ci.py` `TRIM_TARGETS` audits `env_display_node` and the two
probes on their real build graph, compiled sources, and linked ELF:

- **`ci_mid_ui_apps_probe`**: with default app leaves (all `y`), the linked ELF registers 8
  built-in apps: Calendar, Clock, Home, Messages, Settings, Smart, SystemInfo, and Wol. The probe
  shares `env_display_node` user defaults, so its CJK, lunar, boot wordmark, 20 px icon, and 30 px
  large-icon fonts stay off. `rodakos_audio`, `rodakos_voice`, `rodakos_camera`, `rodakos_rtc`,
  `rodakos_storage`, `rodakos_usb_msc`, `rodakos_jpeg_alloc`, `rodak_appearance`, `esp_peer`,
  `esp-sr`, `esp_codec_dev`, `esp_video`, `esp_websocket_client`, and TinyUSB stay absent from the
  build graph.
- **`ci_rtc_display_probe`**: the real `DisplayService` and `WebRtcDisplayService` link without
  Camera. The probe uses a display-encoder-only JPEG allocator audit
  (`scope_context=display-encoder`). This audit stays separate from the BigSmart production audit.
  The BigSmart audit still runs in scope `full`, and the probe does not relax it.
- **Cross-recipe controls**: the audit also checks each target's evidence against the other
  targets' rules. It rejects all 6 cross-recipe pairings, so one recipe's evidence cannot satisfy
  another recipe's audit.

In V2.3, every C-family object reports `VALID`, bound to its build path and Ninja dependency
record: `1,516` for `env_display_node`, `1,546` for `ci_mid_ui_apps_probe`, and `1,540` for
`ci_rtc_display_probe` (compared with V2.1 `da745f21` counts of `1,515`, `1,542`, and `1,533`).

### 7.3 Stage B Resolved-Configuration Rules

- After `project()`, the assertion compares resolved `sdkconfig` with `BUILD_COMPONENTS` and
  `product.json`. Each Stage B prefix has one owning component, and a symbol is valid only when
  its owner builds:

  | Prefix | Owner | Leaves that a built owner must resolve |
  | --- | --- | --- |
  | `CONFIG_RODAKOS_IOT_*` | `rodakos_iot_kit` | `DRIVER_AHT20`, `DRIVER_SHT3X`, `DRIVER_RELAY`, `DRIVER_SSD1306`, `ACTUATOR_HUB`, `STATUS_LED` |
  | `CONFIG_RODAKOS_STORAGE_*` | `rodakos_storage` | `OTA_SD_RECOVERY`, `WEB_FILES` |
  | `CONFIG_RODAKOS_UI_*` | `rodakos_ui` | `CJK_FONT`, `LUNAR_FONT`, `BOOT_LOGO_FONT`, `ICON_FONT`, `LARGE_ICON_FONT` |
  | `CONFIG_RODAKOS_AUDIO_*` | `rodakos_audio` | `MUSIC_PLAYER`, `RECORDER` |
  | `CONFIG_RODAKOS_CAMERA_*` | `rodakos_camera` | `SETUP_QR`, `CALIBRATION` (`CALIBRATION=y` requires `SETUP_QR=y`) |
  | `CONFIG_RODAKOS_BATTERY_*` | `rodakos_core` | None (`BATTERY_ADC` is visible only with Board Manager ADC support) |
  | `CONFIG_RODAKOS_CLOUD_*` | `rodakos_cloud` | `LAN_ONBOARDING`, `SERIAL_PROVISIONING` |
  | `CONFIG_RODAKOS_WAKE_*` | `rodakos_voice` | `AEC`, `AGC`, `CHIME` (each `=y` requires `VOICE_LOCAL_WAKE=y`) |
  | `CONFIG_RODAKOS_VOICE_*` | `rodakos_voice` | `LOCAL_WAKE`, `DIAGNOSTICS`, `DUAL_MIC_DUCK` |
  | `CONFIG_RODAKOS_APP_*` | `rodakos_apps` | `ASSISTANT`, `CALENDAR`, `CAMERA`, `CLOCK`, `FILES`, `GYRO`, `MESSAGES`, `MUSIC`, `PHOTOS`, `RECORDER`, `SMART`, `SYSTEM_INFO`, `THEMES`, `WOL` |

  A built owner that does not resolve a listed leaf stops configure. For the eight feature-gated
  apps (`ASSISTANT`, `CAMERA`, `FILES`, `GYRO`, `MUSIC`, `PHOTOS`, `RECORDER`, `THEMES`), Kconfig
  `depends on` forces them off when their Stage A feature or Stage B service leaf is absent, and
  the post-`project()` gate rejects `=y` without that prerequisite. A resolved `CONFIG_RODAKOS_*`
  symbol without an owner rule also stops configure. Every leaf defaults to `y`, so a recipe that
  sets nothing keeps default BigSmart behavior.
- Leaves that select translation units remove them when `n` (`WAKE_AGC` and `WAKE_CHIME` remain
  intra-unit `#if` guards inside `voice_wake_frontend.cc` and `voice_wake_service.cc`):
  - `IOT_DRIVER_RELAY`, `IOT_DRIVER_SSD1306`, `IOT_ACTUATOR_HUB`, and `IOT_STATUS_LED` remove
    `relay_gpio_driver.cc`, `ssd1306_oled_canvas.cc` and `ssd1306_i2c_oled.cc`, `actuator_hub.cc`,
    and `headless_status_led.cc`. When both `IOT_DRIVER_AHT20` and `IOT_DRIVER_SHT3X` are `n`,
    `rodakos_iot_kit` also omits `sensor_hub_service.cc`. `env_display_node` disables `SSD1306`,
    `RELAY`, and `ACTUATOR_HUB`, while `esp32_oled_button_node` disables `ACTUATOR_HUB`.
  - `STORAGE_OTA_SD_RECOVERY` and `STORAGE_WEB_FILES` remove `ota_sd_recovery.cc` and
    `web_file_system_service.cc` + `web_access_guard.cc` (plus `settings_web_files_page.cc` when
    `apps` builds). BigSmart falls back to `DirectAbOtaStagingBackend` when SD recovery staging is
    `n`.
  - `UI_LUNAR_FONT`, `UI_BOOT_LOGO_FONT`, `UI_ICON_FONT`, and `UI_LARGE_ICON_FONT` remove the 12 px
    lunar subset, 36 px EDIX wordmark, 20 px icon font (`rodakos_icons_20_4.c`), and 30 px icon
    font (`rodakos_icons_30_4.c`), falling back to built-in Montserrat text fonts.
    `env_display_node` sets all four plus `UI_CJK_FONT` to `n`.
  - `AUDIO_MUSIC_PLAYER` and `AUDIO_RECORDER` remove `audio_service.cc` + `music_player_service.cc`
    and `recording_service.cc` (`AudioFocusService` binds through `AudioFocusMediaControl*`).
  - `CAMERA_SETUP_QR` and `CAMERA_CALIBRATION` remove `setup_qr_{decoder,payload,provisioning,provisioning_store,scan_service}.cc`
    and `camera_calibration.cc` + `camera_calibration_service.cc` (`SetupQrAudioFocus` decouples
    `rodakos_camera` from `rodakos_audio`).
  - Disabling `VOICE_LOCAL_WAKE` removes `voice_wake_{frontend,service,settings}.cc`, the 2.10 MiB
    `srmodels.bin` bundle, and `--defsym=_ctype_=__ctype_ptr__`.
    `VoiceAssistantService` remains available for cloud, button, and announcement sessions.
  - `WAKE_AEC` controls `wake_echo_filter.cc` and the link to `esp-dsp`.
    The build includes `wake_echo_onset.cc` only when `VOICE_DIAGNOSTICS` is also enabled.
    Disabling `VOICE_DIAGNOSTICS` removes the six diagnostic and observer units.
  - Disabling `VOICE_DUAL_MIC_DUCK` removes `voice_dual_mic_sidechannel.cc`.
    [Dual-microphone analysis](voice-aec-integration.md) in conversations requires neither local wake detection nor wake AEC.
  - `CLOUD_LAN_ONBOARDING` and `CLOUD_SERIAL_PROVISIONING` remove
    `lan_onboarding_service.cc` + `trust_setup_{protocol,transport}.cc` and
    `serial_console_transport.cc`.
  - All 14 `APP_*` leaves independently remove their app translation units while keeping `Home` and
    `Settings`. Cross-component linkage trims `inbox_{model,service}.cc` in `rodakos_cloud` when
    `APP_MESSAGES=n`, `wake_on_lan_{packet,service}.cc` in `rodakos_cloud` when `APP_WOL=n`, and
    `lunar_calendar.cc` in `rodakos_ui` when `apps` is active and `APP_CALENDAR=n`.
- `rodakos_cloud` compiles `realtime_voice_only.cc` (outbound builders including `session.end`
  `local-stop`, inbound session/MCP/Turn/Caption/RAV1 parsers, and `RealtimeVoiceSessionGate`) and
  `voice_assistant_transport.cc` only when Stage A selects `voice`. It compiles
  `mqtt_stream_peer_commands.cc` only with `rtc`. Zero-ABI body guards in `device_cloud_json.cc`,
  `mqtt_shadow_effects_handler.cc`, and `mqtt_ota_appearance_handler.cc` omit voice and appearance
  wire branches when `voice` or `appearance` are absent.
- Each of the 9 claimed product capabilities needs its Stage A feature, component, and Stage B
  leaves resolved to `y`: `status_led` (`IOT_STATUS_LED`), `temp_humidity_sensor` (`DRIVER_AHT20` or
  `DRIVER_SHT3X`), `board_buttons`, `compact_display` (`ui`), `battery` (`BATTERY_ADC` + ADC
  metadata), `relay_actuator` (`DRIVER_RELAY` + `IOT_ACTUATOR_HUB`), `sd_storage` (`storage`),
  `audio_output` (`audio`), and `motion_sensor` (`motion`).
- Standard runtime battery (V2.2/V2.3): the root gate defines `RODAK_STANDARD_BATTERY_PROVIDER` on
  `main` only after a declarative `battery=true` claim passes every battery check. V2.3 allows
  `battery=true` on `headless-aiot` and `hybrid-aiot`, and accepts a confined `amend_dir` with zero
  symlinks. Its `board_amend.yaml` `apply` fragments must stay inside `amend_dir` under strict YAML
  checks, and its directory SHA-256 must match `RODAKOS_AMEND_HASH` and
  `components/gen_bmgr_codes/.rodakos_amend_hash`. Only host tests and synthetic gate inputs
  exercise the positive path. No real battery ADC reading exists yet.
- Disabled Kconfig `bool` options are `#undef` in `sdkconfig.h`, never `0`. Stage B headers keep
  the `defined(CONFIG_X) && CONFIG_X` form.
- The declarative `battery=true` rules live in
  [Modular AIoT Design §2](modular-aiot-design.md#declarative-product-features-capabilities-and-the-battery-boundary).

### 7.4 Recorded SDK Boundary (Not Fixed)

With the locked `esp_lvgl_port 2.8.0~1`, if the second display DMA buffer allocation fails, the
first buffer can remain allocated. Its size depends on the display configuration. For
`env_display_node` reviewed at Gate 3 (240 pixels x 12 rows x RGB565, two internal DMA buffers,
11,520 B total), that is one 5,760 B buffer. This boundary sits in the upstream SDK. V2.1 records
it without modifying the SDK, and the device check stays in the roadmap's open work.

<a id="75-ci-stage-b-audit-v22"></a>

### 7.5 CI Stage B Audit (V2.2 / V2.3)

`.github/workflows/scripts/firmware_ci.py` keeps its own copy of the owner table, intra-leaf
prerequisites, cross-component app-leaf units, and leaf-to-unit map. It checks them against the
actual resolved `sdkconfig`, compiled sources, and linked ELF of each audited target. Host tests in
`.github/workflows/scripts/test_firmware_ci.py` check that the CI copy matches the root owner table
and the component CMake gates.

- A built owner with a missing leaf, a leaf resolved without its owner, a violated intra-leaf or
  feature-app prerequisite, and an orphan `CONFIG_RODAKOS_*` symbol all fail the audit.
- A leaf at `y` with a built owner needs each of its units compiled once. A leaf at `n`, or a leaf
  whose owner is not built, needs its units compiled zero times and none of its listed symbol
  patterns in the ELF. Cross-component units (`wake_echo_onset.cc`, `inbox_*`, `wake_on_lan_*`,
  `lunar_calendar.cc`, and Settings/Camera subpages) follow the same rule when their governing
  leaves are `n`.
- When `rodakos_apps` builds, the registered apps must equal Home and Settings plus the apps whose
  leaves are `y` and whose Stage A/B prerequisites are active. Without `apps`, no app class, app
  registration, or `SoftKeyboard` symbol may link.
- The `cloud` app, voice (`voice_assistant_transport.cc` + `realtime_voice_only.cc`), and `rtc`
  units follow their Stage A/B gates. Shared cloud units must compile once in every target.
- `env_display_node` must resolve `SSD1306`, `RELAY`, `ACTUATOR_HUB`, `CJK_FONT`, `LUNAR_FONT`,
  `BOOT_LOGO_FONT`, `ICON_FONT`, and `LARGE_ICON_FONT` to `n`. The mid probe shares those five font
  defaults, while the `rtc` probe keeps the fonts at `y`. `esp32_oled_button_node` must resolve
  `ACTUATOR_HUB`, `RELAY`, `AHT20`, and `SHT3X` to `n` and `SSD1306` to `y`. Every audited target
  keeps LAN onboarding and serial provisioning at `y`.
- BigSmart must resolve every non-`iot_kit` leaf and `BATTERY_ADC` to `y`, compile every gated unit
  once, register the 16 default apps, and link the measured wake (`srmodels.bin`), font, and
  `SoftKeyboard` symbols.
