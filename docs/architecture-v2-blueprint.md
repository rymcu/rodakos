# RodakOS Architecture V2 Blueprint: ESP-IDF Native Trimming & System/User Layer Separation

Status: **Implemented (Phase 0–4 Complete)**
Baseline: `1899ed2` -> V2 Closure (ESP-IDF 6.0.2, 4 supported boards under `components/rodakos_hal_boards/boards/rymcu/` + declarative `products/*`)

## 1. Purpose And Non-Regression Rules

RodakOS already builds across `rymcu_bigsmart` (`esp32s3`, 16 MiB Flash, 8 MiB PSRAM, `phone-os`) and three `ESP32-Open` 4 MiB no-PSRAM boards (`rymcu_esp32_devkitc`, `rymcu_esp32c3_devkitm_1`, `rymcu_esp32s3_devkitc_1`, `headless-aiot`) as documented in [Modular AIoT Design](modular-aiot-design.md). However, the current `1899ed2` layout still keeps all business code inside a monolithic `main/` component, branches on board names in four places, mixes AIoT core with Phone-only headers behind 32 `#if RODAKOS_HEADLESS` guards, and lacks a clean boundary between an immutable OS layer and product-specific user code.

This Architecture Decision Record (ADR) locks down the V2 target architecture so RodakOS achieves Linux-grade compile-time trimmability while respecting **ESP-IDF 6.0.2's real build order** and preserving every `rymcu_bigsmart` invariant:

1. **Zero runtime plugin loading (compile-time trimming only)**: Matches `AGENTS.md` Non-Goals; no `.ko` dynamic modules or SD code execution.
2. **BigSmart invariance**: Immutable 2.5 MiB factory `recovery/` (`rodak_ota_state` RSA-2048 + SHA-256 ABI preserved), strict boot sequence (NVS -> pending factory reset -> USB MSC gate -> Board Manager -> UI/LVGL -> cached touch bridge -> fonts -> backlight -> services -> `PhoneSystem::Start()`), and non-regressing internal heap/DMA headroom.
3. **Host/device parity**: Every architectural mechanism must work identically across WSL ASan/UBSan/TSan C++ host tests and ESP-IDF 6.0.2 static-library builds (`--gc-sections`).

---

## 2. Two-Stage Trimming Model (Aligned With ESP-IDF 6.0.2 Build Order)

Linux Kbuild (`obj-$(CONFIG_X) += foo.o`) runs **after** Kconfig. ESP-IDF 6.0.2 runs in the opposite order:

1. Component discovery scans `components/` and `EXTRA_COMPONENT_DIRS`.
2. Component Manager (`prepare_dependencies`) reads every discovered component's `idf_component.yml` (excluding only `EXCLUDE_COMPONENTS`, **not** `COMPONENTS`) and downloads managed dependencies.
3. Early requirement expansion runs each component's `CMakeLists.txt` in script mode to collect `REQUIRES` (`CONFIG_*` is unavailable here; IDF build properties set before `project()` **are** available).
4. Kconfig is generated from discovered build components, and `sdkconfig.cmake` is included.
5. `add_subdirectory()` evaluates each component's `CMakeLists.txt` with `CONFIG_*` available.

Because of steps 1–3, placing optional heavy modules inside auto-discovered `components/` or relying on `COMPONENTS` filtering does **not** prevent downloading `lvgl`, `esp-sr`, `esp_peer`, or `esp_tinyusb`. RodakOS V2 therefore separates trimming into **two strictly scoped stages**:

| Stage | Timing | Source of Truth | Responsibility |
| --- | --- | --- | --- |
| **Stage A: Module & Dependency Selection** | Before `project()` | `board.json` + `products/<product>/product.json` | Adds only required module paths from `rodakos_modules/` to `EXTRA_COMPONENT_DIRS`; sets `idf_build_set_property(RODAKOS_FEATURES_CSV ...)` for conditional `REQUIRES`; isolates per-product `build/<product>/`, `SDKCONFIG`, and `DEPENDENCIES_LOCK`. |
| **Stage B: Intra-Module Drivers & Policy** | During Kconfig & `add_subdirectory()` | Layered `SDKCONFIG_DEFAULTS` + Kconfig | Enables/disables leaf drivers (`DRIVER_AHT20`, `DRIVER_SHT3X`, `DRIVER_RELAY`), selects `choice` policies (`OTA_DIRECT_AB` vs `OTA_SD_RECOVERY`, `CONSOLE_UART` vs `DUAL_UART_USB_JTAG`), and tunes parameters (telemetry period, route capacities). |

A post-`project()` CMake assertion verifies that `product.json` features, the resolved component closure, and Kconfig values agree; any mismatch fails fast with `FATAL_ERROR`.

---

## 3. Component Boundaries & Acyclic Dependency DAG

**Boundary rule**: *One optional heavy external dependency defines one component boundary.*

Optional modules (along with existing `esp_peer`, `quirc`, `rodak_appearance`, and `rodakos_fonts`) live under **`rodakos_modules/`** outside the auto-discovered `components/` directory. Only `rodak_ota_state` (shared with `recovery/`), `rodakos_hal_boards`, `esp_board_manager`, and the two mandatory core components remain in the always-discovered path.

The graph below is a cross-target module relationship sketch (the union of modules across targets), not the recipe of any single target. The `products/<product>/` entry applies to declarative products; BigSmart enters through `app_main` in `main/main.cc`, which calls `rodak::Run(kBigSmartHooks)`. `rodakos_iot_kit` belongs only to targets that select `iot_kit` (the BigSmart `board.json` does not). In each recipe, the module edges come from the Stage A features (see [§7](#7-v21-feature-recipe-rules-stage-a--resolved-configuration-rules-stage-b)): `rodakos_ui` requires `rodak_appearance` only with `appearance` and `rodakos_jpeg_alloc` only with `jpeg_alloc`; `rodakos_rtc` requires `rodakos_camera` only with `camera` (camera peer) and `rodakos_ui` only with `ui` + `jpeg_alloc` (display peer).

```mermaid
flowchart TD
  PROD["products/&lt;product&gt;/ (User Product Layer: 3-line app_main + UserApp + product.json)"]

  subgraph MODS["rodakos_modules/ (Opt-in via EXTRA_COMPONENT_DIRS before project())"]
    APPS["rodakos_apps"]
    VOICE["rodakos_voice (esp-sr, opus, ws, srmodels)"]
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
| `rodakos_core` | Mandatory Core | `components/` | `rodakos_platform.h`, generated `board_identity`, `settings`, `factory_reset`, `task-retirement`, `internal_work_slot`, fixed boot stage runner, `board_device_adapter`, `wifi_*`, `time`, `light`, `battery_*` | `nvs_flash`, `esp_wifi`, `esp_board_manager`, `led_strip`, `button` |
| `rodakos_cloud` | Mandatory Core | `components/` | `server_trust*`, `device_cloud_*`, pairing, serial & LAN onboarding, OTA core + Direct A/B, `UnifiedMqtt` core, `CommandLedger`, shadow & dispatch extension points, MQTT stream routing and leases (`mqtt_stream_handler`, `stream_lease`) | `mqtt`, `mdns`, `cjson`, `protocomm`, `rodak_ota_state` |
| `rodakos_iot_kit` | Optional Module | `rodakos_modules/` | `ThingCapability`, `SensorHubService`, `ActuatorHub`, AHT20/SHT3x/Relay drivers, `HeadlessStatusLed` | `esp_driver_i2c`, `esp_driver_gpio`, `esp_driver_ledc` |
| `rodakos_storage` | Optional Module | `rodakos_modules/` | `file_*`, SD-staging `OtaStagingBackend`, `WebFileSystemService` | `fatfs`, `sdmmc`, `esp_http_server` |
| `rodakos_usb_msc` | Optional Module | `rodakos_modules/` | `usb_msc_mode` early-boot gate | `esp_tinyusb` |
| `rodakos_ui` | Optional Module | `rodakos_modules/` | Always: `phone_ui/*` base widgets, `backlight_adapter`, `PhoneServices`, `lvgl_psram_alloc`. By Stage A feature: `phone_shell`, `phone_navigation`, `input_router` (`apps`); `display_service` (`jpeg_alloc`); `appearance_service` (`appearance`); QMI8658 `motion_service` (`motion`) | `lvgl`, `esp_lvgl_port`, `gt911`, `rodakos_fonts`; `rodak_appearance` only with `appearance` |
| `rodakos_audio` | Optional Module | `rodakos_modules/` | Codec input/output, `audio_*`, `music_player`, `recording`, volume shadow contributor | `esp_codec_dev`, `esp-libhelix-mp3` |
| `rodakos_voice` | Optional Module | `rodakos_modules/` | `voice_*`, `realtime_voice_*`, voice-identity shadow contributor, `srmodels.bin` packing, `--defsym=_ctype_` | `esp-sr`, `esp-opus`, `esp-opus-encoder`, `esp_websocket_client` |
| `rodakos_camera` | Optional Module | `rodakos_modules/` | `camera_*`, `setup_qr_*`, `quirc` (moved from `components/`) | `esp_video`, `esp_sccb_intf`, `usb_host_uvc`, `quirc` |
| `rodakos_rtc` | Optional Module | `rodakos_modules/` | `webrtc_*`, `esp_peer` (moved from `components/`); camera peer (`camera`) and display peer (`ui` + `jpeg_alloc`) selected from `RODAKOS_FEATURES_CSV` | `esp_peer`, `esp_libsrtp` |
| `rodakos_apps` | Optional Module | `rodakos_modules/` | Built-in `PhoneApp` implementations, conditionally enabled by product features | Depends on `rodakos_ui` + enabled feature modules |
| `rodakos_jpeg_alloc` | Linker Shim | `rodakos_modules/` | `screen_jpeg_allocation.cc`, `--wrap=jpeg_calloc*` (`WHOLE_ARCHIVE`) | Owns `esp_new_jpeg` pin (shared by `ui`, `camera`, `display`) |
| `rodakos_release_diag` | Test-Only Module | `rodakos_modules/` | `release_test_wiring`, `lvgl_alloc_failure` (`--wrap=heap_caps_*_default`), `voice_feed_progress.lf` | Included only when `RODAKOS_RELEASE_TESTS=ON` |

Key architectural notes on core & link shims:

- **`rodakos_core` merges base + device**: No RodakOS product needs base without Board Manager / Wi-Fi / time (Recovery is a standalone project depending only on `rodak_ota_state`). Pure C++ portability inside `rodakos_core` is enforced by header-isolation host tests rather than extra component boilerplate. `rodakos_cloud` stays separate from `rodakos_core` so future offline-local products remain possible and `core ⊬ cloud` is machine-enforced.
- **Cycle-breaking extension points**: Before moving any source file, the 32 `#if RODAKOS_HEADLESS` blocks in `main/phone_os/` are replaced by registration interfaces inside `rodakos_cloud`: `MqttShadowContributor`, `OtaStagingBackend`, a formalized locked stream-transport interface for `MqttStreamHandler`, and a serial-diagnostics command registry.
- **LVGL custom heap**: `lvgl_psram_alloc.c` remains inside `rodakos_ui` with `-u lv_mem_init` on `rodakos_ui`'s `INTERFACE` (deterministic because `rodakos_ui` links before `lvgl`), guarded by a configure-time assertion that `CONFIG_LV_USE_CUSTOM_MALLOC=y` whenever `rodakos_ui` is enabled.
- **Managed-component patches & lock isolation**: All 7 `cmake/*_patch.cmake` scripts take a parameterized `--project-manifest` pointing to the module declaring that dependency, paired with a `check_dependency_pins.py` guard asserting every managed dependency is pinned in exactly one manifest. Vendored `cJSON.c` moves out of `tests/` into `third_party/cjson/`.

---

## 4. System Layer vs. User Code Layer

Application developers building products on RodakOS should not edit OS boot code, MQTT transport plumbing, OTA verification, or shared board definitions.

### 4.1 `app_main()` Placement & Fixed Stage Runner (No Linker Initcalls)

- **System components never define `app_main()`**: FreeRTOS passes `-u app_main` and silently selects the first archive defining the symbol. Each product owns a 3–5 line `products/<product>/main/app_main.cc` calling `rodak::Run(...)` or `rodak::RunStandardProduct(...)`.
- **Single fixed stage runner (`rodak::Run`)**: Replaces linker-section initcalls (which invert host vs. device `--gc-sections` retention, bloat 4 MiB flash with `WHOLE_ARCHIVE`, lose compile-time constructor DI, and cannot express intra-stage SRAM reservation constraints on BigSmart).

Fixed execution order inside `rodak::Run(const ProductHooks& hooks)`:

1. `NVS init` -> `RunPendingFactoryReset()`
2. `hooks.early_gate()` (BigSmart: USB MSC boot gate; may not return)
3. `hooks.shape_heap()` (BigSmart: interrupt line warming + GPIO ISR service)
4. `esp_board_manager_init()`
5. `hooks.display(ctx)` (optional: theme, `PhoneUi`, LVGL port, cached touch bridge, fonts, backlight)
6. `hooks.compose(ctx)` (plain C++ construction + compile-time reference DI)
7. `hooks.start(ctx)` (starts resident lightweight sensors with a bounded first-sample wait, e.g. `<= 300 ms`; heavy hardware such as codec/camera/IMU remains on-demand per `AGENTS.md`)
8. `[System]` Serial provisioning + `UnifiedMqttService::Start()` (reserves MQTT internal stack before heavy post-transport services)
9. `hooks.post_transport(ctx)` (BigSmart: Inbox + `VoiceWakeService` after MQTT stack reservation)
10. `[System]` `OtaUpdateService::ConfirmRunningImage()` (sensor probe failure does not block confirmation unless a product explicitly adds a health predicate)
11. `[System]` Wi-Fi auto-connect
12. `[System]` Main task event pump loop

**Stage vs. event distinction**: `OnCloudConnected` is a **repeatable event** (fires on initial connect and every reconnect), never a one-time boot stage. `UnifiedMqttService::OnConnected` already publishes telemetry and shadow by pulling current provider snapshots; user callbacks must not manually re-trigger an initial publish.

### 4.2 Two-Tier Product Integration

Both tiers execute through the exact same `rodak::Run()` runner so boot-order regression tests cover all products:

- **Tier 1 — Standard AIoT Product (`rodak::RunStandardProduct(kMyUserApp)`)**:
  - Target: headless sensor/actuator nodes (initial release; screen standard tier unlocks only after a second display board validates a generic display stage beyond BigSmart's GT911 bridge).
  - Configure step generates `rodakos_compose_generated.cc` from `product.json` with explicit topological `ComposeStandard(StandardCtx&)` calls (compiled identically by host tests).
  - Developer implements `rodak::UserApp` + static `constexpr UserAppDescriptor` (no dynamic allocation, no `std::function`, borrowed `std::string_view` / `std::span` views):
    - `commands[]` (`CmdResult::kDone` or `CmdResult::kDeferred` with move-only `DeferredReply`; `CommandLedger` adds an **`in-flight`** state so replayed command IDs cannot execute twice);
    - `shadow[]` (declarative `{key, apply, report}` fields; version tracking, delta handling, and reported echo are system-managed);
    - `OnTelemetry(AppCtx&, TelemetryWriter&)` (replaces hardcoded temp/humidity provider hooks);
    - `OnEvent(AppCtx&, const Event&)` (16-byte POD local sensor/button events for edge automation);
    - `OnSystemReady(AppCtx&)`.
  - Standard tier exposes only Command, Shadow, and Telemetry — raw `MqttTopicRoute` stays restricted to Advanced tier so unauthorized topic subscriptions cannot cause broker ACL disconnects.
- **Tier 2 — Advanced Custom Product (`rodak::Run(kBigSmartHooks)`)**:
  - Target: `rymcu_bigsmart` and complex multi-subsystem devices.
  - Reuses `ComposeStandard()` building blocks, expresses cross-domain preemption through host-testable `resource_arbiter.h` tables instead of ad-hoc lambdas, and registers LVGL `PhoneApp` instances explicitly on the LVGL task (communicating with business logic via snapshots or `PostToApp(Event)`).

### 4.3 Zero-Extra-Stack Actor Model On `app_main`

Rather than allocating an extra 4 KiB internal-RAM stack on tight 4 MiB no-PSRAM chips (`rymcu_esp32_devkitc`), all `UserApp` callbacks execute serially on the existing `app_main` task (8192 B internal RAM stack in both defaults; safe for NVS access). Five hard rules govern this loop:

1. **System work priority**: Every wakeup drains `PumpInternalWork()` (OTA / LAN handoffs) first, and re-checks the internal work slot after each user event.
2. **No blocking waits in callbacks**: Waiting synchronously on MQTT or system workers deadlocks; callbacks exceeding ~50 ms log a warning. Async operations must use `DeferredReply` / `PostToApp`.
3. **One doorbell, two input classes**: `ulTaskNotifyTake(pdTRUE, wait)` wakes the loop. Commands enter a bounded non-blocking queue (e.g. `8 x 16 B`; queue-full records `busy` in `CommandLedger` before ACKing so replays return the identical result). Sensor/button events coalesce in atomic bitflags. Each wakeup inspects every input source.
4. **Stack watermark gate**: `Main health` `stack_min_free` must hold a verified safety margin (target `>= ~1.5 KiB`, empirically tuned in Phase 1) under concurrent OTA + credential refresh + user command load.
5. **Injectable loop class**: Deadline scheduling (`min(led_tick, user_timer, health_log)`, preserving the 100 ms LED cadence in Phase 1) lives in a pure C++ class with injectable clock and doorbell for `std::thread` host tests.

### 4.4 Layered Configuration & Native Hardware Amendments

- **Compile-time config precedence** (enforced via per-product `build/<product>/` and `-D SDKCONFIG=build/<product>/sdkconfig`):
  1. `base.defaults` (lowest)
  2. `feature.defaults` (auto-appended per selected module)
  3. `boards/<vendor>/<board>/sdkconfig.defaults.board`
  4. `products/<product>/sdkconfig.defaults.user` (highest compile-time layer; CI builds clean so stale `sdkconfig` cannot mask overrides)
- **Runtime precedence**: `Compile-time defaults < NVS persisted config < Cloud Shadow desired`.
- **Hardware amendments**: Reuse vendored `esp_board_manager 0.5.15`'s native **`-a/--amend` + `board_amend.yaml` + `gen_skip`** instead of inventing a custom overlay format. `generate_board_config.ps1` must hash the amend directory in its board-switch dirty check, and orphan `sdkconfig.psram.overlay` is retired into a formal board/product variant.

---

## 5. Four-Phase Migration Plan & Acceptance Gates

No source files are moved before Phase 1 completes. Every phase is independently revertible.

| Phase | Scope | Acceptance Gates |
| --- | --- | --- |
| **Phase 0: Baseline & Scaffolding** (zero behavior change) | 1. Introduce logical source path map (`tests/cmake/rodak_sources.cmake` + `tools/rodak_paths.py`) across test CMakeLists and Python scripts; relocate vendored `cJSON.c` from `tests/` to `third_party/cjson/`.<br>2. Consolidate board metadata into single-truth `board.json` per board (CMake `string(JSON)`, PowerShell, Python) and generate `board_identity`.<br>3. Isolate per-product `build/<product>/`, `SDKCONFIG`, and `DEPENDENCIES_LOCK`.<br>4. Record 4-board baselines (`build_components`, `esp-idf-size`, BigSmart 3-boot `Main health` heap variance) and verify/fix S3 DevKitC heavy-dependency pull. | `tools/run_release_host_checks.sh` green; all 4 boards clean-build with ESP-IDF 6.0.2; `-ValidateOnly` passes; firmware section sizes and symbol sets unchanged. |
| **Phase 1: In-Place Decoupling** (no file moves) | 1. Replace 32 `#if RODAKOS_HEADLESS` blocks with cloud extension points.<br>2. Introduce `OtaStagingBackend` and formalize locked stream-transport callbacks.<br>3. Land `rodak::Run()` stage runner + boot-sequence host test + expanded `test_header_isolation.py` (`cloud ⊬ ui/media`).<br>4. Bring up 3 headless DevKits on hardware and record empirical stack/heap metrics. | All host suites green; BigSmart passes 9-marker boot check, heap variance gate, and `RELEASE_TESTS` concurrency checks; 3 DevKits complete provisioning -> MQTT -> command/shadow -> Direct A/B OTA & rollback -> long-press factory reset. |
| **Phase 2: Physical Component Extraction** (1 component = 1 commit) | Extract in DAG order: `core` + `cloud` -> `iot_kit` -> `storage` -> `usb_msc` -> `ui` (with `-u lv_mem_init` + `CONFIG_LV_USE_CUSTOM_MALLOC=y` assert) -> `jpeg_alloc` -> `audio` -> `voice` -> `camera` -> `rtc` -> `apps`. Relocate `esp_peer`, `quirc`, `rodak_appearance`, `rodakos_fonts` out of `components/`. Parameterize 7 `cmake/*_patch.cmake` manifests + add `check_dependency_pins.py`. | Every commit builds all 4 boards; **CI asserts `project_description.json` `build_components` on all 3 headless boards excludes `lvgl`, `esp-sr`, `esp_peer`, `esp_video`, `tinyusb`**; map diff limited to object paths; BigSmart smoke test passes. |
| **Phase 3: User Code Layer & First Hybrid Product** | Land `UserApp`, `app_main` actor pump, `CommandLedger` `in-flight` state, generated `rodakos_compose_generated.cc`, `products/` + external `EXTRA_COMPONENT_DIRS` support, and `board_amend.yaml` dirty-check integration. Convert ~15 UI `EXT_RAM_BSS_ATTR` sites to `RODAK_EXT_BSS`. Ship first hybrid product (small display + temp/humidity, no audio/camera/SD). | Hybrid product fits in 4 MiB no-PSRAM partition and passes 24 h soak with stable `internal_largest`; sample `UserApp` covered by host tests; BigSmart full regression green. |
| **Phase 4: Architecture V2 Closure & Stage B Actuator/Driver Trimming** | 1. Land Stage B Kconfig leaf-driver trimming (`CONFIG_RODAKOS_IOT_DRIVER_AHT20`, `CONFIG_RODAKOS_IOT_DRIVER_SHT3X`, `CONFIG_RODAKOS_IOT_DRIVER_RELAY`) and default poll/notify interval tunables in `rodakos_iot_kit`, plus `CONFIG_RODAKOS_UI_CJK_FONT` in `rodakos_ui`/`rodakos_fonts`.<br>2. Ship pure-C++20 zero-heap `ActuatorHub` (mechanical-chatter cooldown, timed pulse auto-off, emergency shutoff, `ThingCapability` `kToggle` projection) and pre-latched `GpioRelayDriver`, wired into `StandardProductSpec` (`relay_actuator` / `init_actuator_hub`).<br>3. Converge standalone `RunHeadlessRodakOs()` (`main/headless_runtime.cc`) onto `rodak::RunStandardProduct(...)` to eliminate duplicate boot/loop code, and align V2 architecture documentation. | Strict `sdkconfig` `#undef` Stage B permutation tests and pure-C++ `ActuatorHub` ASan/UBSan tests green; `headless_runtime` and `products/*` share one `StandardProductRuntime`; all 4 boards + 2 declarative products build cleanly. |

---

## 6. Empirical Measurements & Closure Notes

The following items are tracked with real build/hardware measurements rather than assumptions:

1. **Exact 4-board ESP-IDF 6.0.2 build baselines (Measured in Phase 0, clean builds)**:
   - `rymcu_esp32_devkitc` (`esp32`, isolated `build/rymcu_esp32_devkitc/`): `1,441,456 B` (`1.375 MiB` / `1.8125 MiB` slot, 24.1% free), `149` build components, 0 UI/media/voice components.
   - `rymcu_esp32c3_devkitm_1` (`esp32c3`, isolated `build/rymcu_esp32c3_devkitm_1/`): `1,571,824 B` (`1.499 MiB` / `1.8125 MiB` slot, 17.3% free), `148` build components, 0 UI/media/voice components.
   - `rymcu_esp32s3_devkitc_1` (`esp32s3`, isolated `build/rymcu_esp32s3_devkitc_1/`): `1,454,144 B` (`1.387 MiB` / `1.8125 MiB` slot, 23.5% free). Following Phase 2 physical extraction into `rodakos_modules/*`, all 3 headless boards exclude `lvgl`, `esp-sr`, `esp_peer`, `esp_video`, `tinyusb`, `esp_codec_dev`, `esp_websocket_client`, and `esp_libsrtp` from `project_description.json` `build_components` (enforced in CI by `firmware_ci.py`).
   - `rymcu_bigsmart` (`esp32s3`, default `build/`): `7,620,448 B` (`7.267 MiB` / `13.3125 MiB` `ota_0`, 45.4% free), `176` build components; JPEG allocator audit and Camera teardown audit both pass (`success=True`).
2. **`DEPENDENCIES_LOCK` isolation under ESP-IDF 6.0.2 (Verified in Phase 0–3)**:
   - Setting **both** `set(DEPENDENCIES_LOCK ...)` (read by `component.cmake:247`) and `idf_build_set_property(DEPENDENCIES_LOCK ...)` (read by `build.cmake:678`) before `project(rodakos)` isolates `build/<target>/dependencies.lock` and `build/<target>/sdkconfig` across per-board and per-product builds with zero diff on tracked root `dependencies.lock`.
   - Note: `idf.py bmgr` still clears root `sdkconfig` on board switch (backed up under `components/gen_bmgr_codes/sdkconfig.bmgr_board.old`) and shares `components/gen_bmgr_codes/`.
3. **Compatibility of `esp_board_manager -a/--amend` (`board_amend.yaml`) and Stage B Kconfig `bool=n` semantics (Verified in Phase 3–4)**:
   - `generate_board_config.ps1` includes SHA-256 hashing of `-AmendDir` (`board_amend.yaml`) in its board-switch dirty check, and `products/env_display_node` (`rymcu_esp32s3_devkitc_1` + SPI ST7789 240x240 compact display, no touch/CJK font) exercises native `-a` amendments on 4 MiB no-PSRAM flash (`CONFIG_RODAKOS_UI_CJK_FONT=n` omits the 1.2 MiB `font_puhui_16_4.c` TU).
   - Because ESP-IDF Kconfig omits disabled `bool` options (`#undef`) from `sdkconfig.h` rather than defining them to `0`, Stage B headers (`iot_kit_config.h`, `phone_fonts.cc`) check `defined(CONFIG_X) && CONFIG_X` under `ESP_PLATFORM` / strict-sdkconfig tests.
4. **Remaining physical hardware gates**:
   - Hardware-measured `stack_min_free` on the 8 KiB `app_main` stack under concurrent OTA + credential refresh + user command load, 24 h soak of `products/env_display_node` on physical ST7789 + AHT20/SHT3x wiring, and BigSmart 3-boot `Main health` heap variance remain physical device acceptance gates.
5. **V2.1 trimming closure**: Section 7 records the Stage A/Stage B rules as implemented. The static build results and the open device gates are in the [roadmap](roadmap.md#architecture-v21-trimming-closure).

---

## 7. V2.1 Feature Recipe Rules (Stage A) & Resolved Configuration Rules (Stage B)

V2.1 makes the two stages fail closed. Each rule below is in the root `CMakeLists.txt` (before `project()`), in `tools/generate_product_compose.py` (product manifests; `main/CMakeLists.txt` runs it during `project()` and stops with `FATAL_ERROR` when it exits non-zero) or in the post-`project()` assertion. All three reject a recipe in the CMake configure stage, before any source is compiled. Verification is software and static build only (ESP-IDF 6.0.2). Nothing in this section is hardware-verified.

### 7.1 Stage A Features And Prerequisites

Stage A has 12 feature names, in this canonical order: `iot_kit`, `storage`, `usb_msc`, `jpeg_alloc`, `ui`, `appearance`, `motion`, `audio`, `voice`, `camera`, `rtc`, `apps`. `appearance` (`rodak_appearance`) and `motion` (QMI8658 sources inside `rodakos_ui`) are now separate from `ui`. Only the default BigSmart `board.json` recipe keeps the earlier full meaning of `ui`: the root `CMakeLists.txt` expands exactly that recipe to include `appearance` and `motion`. Every other board, product and explicit `-DRODAKOS_FEATURES` list is used exactly as written; the root file then publishes the list to components as the `RODAKOS_FEATURES_CSV` build property. A product's explicit `-DRODAKOS_FEATURES` may only repeat its `product.json` `features`. Any other set is a configure error.

The root `CMakeLists.txt` gate applies to every board, product and explicit list. The quoted text is the root CMake diagnostic:

| Rule | Root CMake diagnostic (configure stage) |
| --- | --- |
| Feature name not in the 12 above | `Unknown RodakOS Stage A feature '<x>'` |
| `appearance`, `motion` or `apps` without `ui` | `RodakOS Stage A feature '<x>' requires 'ui'` |
| `ui` + `rtc` without `jpeg_alloc` (display peer) | `RodakOS Stage A features 'ui' and 'rtc' select the display peer, which requires 'jpeg_alloc'` |
| `rtc` without `camera` and without `ui` | `RodakOS Stage A feature 'rtc' has no transport: ...` |

For product manifests, `tools/generate_product_compose.py` also rejects the recipe in the configure stage, with its own messages:

- Unknown names (`unknown Stage A features [...]`), duplicate entries (`duplicate entries in 'features'`) and an empty list.
- A missing prerequisite, reported as `Stage A feature '<x>' requires [<missing>]`, from `FEATURE_PREREQUISITES`: `usb_msc` -> `storage`, `appearance`/`motion`/`apps` -> `ui`, `voice` -> `audio`, `camera` -> `audio` + `jpeg_alloc`. It repeats the two `rtc` transport rules.
- A claimed capability whose feature is not selected (`capability '<c>' requires Stage A feature '<f>'`): `status_led`, `temp_humidity_sensor` and `relay_actuator` need `iot_kit`; `compact_display` needs `ui`.

The six negative controls below ran against real ESP-IDF 6.0.2 CMake at `da745f21`. All six exited with status 2 and the expected root gate message: `apps_without_ui` (`apps`), `appearance_without_ui` (`iot_kit,appearance`), `motion_without_ui` (`iot_kit,motion`), `rtc_display_without_jpeg` (`ui,rtc`), `rtc_without_transport` (`jpeg_alloc,rtc`) and `unknown_feature` (`ui,display`).

### 7.2 Built And Audited Recipes

| Target | Class | Stage A features | Production build target |
| --- | --- | --- | --- |
| `rymcu_esp32_devkitc`, `rymcu_esp32c3_devkitm_1`, `rymcu_esp32s3_devkitc_1` | 4 MiB headless board (`board.json`) | `iot_kit` | Yes |
| `esp32s3_devkitc_psram_node` | Declarative product, headless | `iot_kit` | Yes |
| `env_display_node` | Declarative product, hybrid | `iot_kit`, `ui` (no `appearance`, no `motion`) | Yes |
| `rymcu_bigsmart` | Flagship (`board.json`, Advanced tier) | `storage`, `usb_msc`, `jpeg_alloc`, `ui`, `appearance`, `motion`, `audio`, `voice`, `camera`, `rtc`, `apps` | Yes |
| `recovery/` | Separate factory project | None (Stage A does not apply) | Yes |
| `ci_mid_ui_apps_probe` (`tests/product_compose/fixtures/mid_ui_apps_probe`) | CI-only link probe | `ui`, `apps` (no PSRAM) | **No**: test fixture, not a SKU |
| `ci_rtc_display_probe` (`tests/product_compose/fixtures/rtc_display_probe`) | CI-only link probe | `jpeg_alloc`, `ui`, `rtc` (no `camera`) | **No**: test fixture, not a SKU |

`firmware_ci.py` `TRIM_TARGETS` audits `env_display_node` and the two probes on their real build graph, compiled sources and linked ELF:

- **`ci_mid_ui_apps_probe`**: the linked ELF registers exactly 8 built-in apps: Calendar, Clock, Home, Messages, Settings, Smart, SystemInfo and Wol. `rodakos_audio`, `rodakos_voice`, `rodakos_camera`, `rodakos_rtc`, `rodakos_storage`, `rodakos_usb_msc`, `rodakos_jpeg_alloc`, `rodak_appearance`, `esp_peer`, `esp-sr`, `esp_codec_dev`, `esp_video`, `esp_websocket_client` and TinyUSB are absent from the build graph.
- **`ci_rtc_display_probe`**: the real `DisplayService` and `WebRtcDisplayService` link without Camera. The probe uses a display-encoder-only JPEG allocator audit (`scope_context=display-encoder`). This audit is separate from the BigSmart production audit. The BigSmart audit still runs in scope `full`, and the probe does not relax it.
- **Cross-recipe controls**: the audit also checks each target's evidence against the expectations of the other targets. All 6 cross-recipe pairings are rejected, so one recipe's evidence cannot satisfy another recipe's audit.

At `da745f21`, all C-family objects are `VALID` (each object is tied to its own build path and Ninja dependency record): 1,515 for `env_display_node`, 1,542 for `ci_mid_ui_apps_probe` and 1,533 for `ci_rtc_display_probe`.

### 7.3 Stage B Resolved-Configuration Rules

- After `project()`, the assertion compares the resolved `sdkconfig` with `BUILD_COMPONENTS` and `product.json`. A `CONFIG_RODAKOS_IOT_*`, `CONFIG_RODAKOS_UI_*`, `CONFIG_RODAKOS_BATTERY_*` or `CONFIG_RODAKOS_WAKE_*` symbol is valid only while its owning component (`rodakos_iot_kit`, `rodakos_ui`, `rodakos_core`, `rodakos_voice`) is built. A built owner must have resolved its listed leaves. A resolved `CONFIG_RODAKOS_*` symbol without an owner rule is a configure error.
- Each claimed product capability needs its components and Stage B leaves resolved to `y`. For example, `temp_humidity_sensor` needs AHT20 or SHT3x, `relay_actuator` needs `CONFIG_RODAKOS_IOT_DRIVER_RELAY` and `battery` needs `CONFIG_RODAKOS_BATTERY_ADC`. Unclaimed capabilities check nothing, so a product may turn a leaf off on purpose.
- Disabled Kconfig `bool` options are `#undef` in `sdkconfig.h`, never `0`. Stage B headers keep the `defined(CONFIG_X) && CONFIG_X` form.
- The declarative `battery=true` rules are in [Modular AIoT Design §2](modular-aiot-design.md#declarative-product-features-capabilities-and-the-battery-boundary).

### 7.4 Recorded SDK Boundary (Not Fixed)

With the locked `esp_lvgl_port 2.8.0~1`, if the second display DMA buffer allocation fails, the first buffer can remain allocated. Its size depends on the display configuration. For the `env_display_node` compact display recipe reviewed at Gate 3 (240 pixels × 12 rows × RGB565, two internal DMA buffers, 11,520 B together), that is one 5,760 B buffer. This boundary is in the existing SDK. V2.1 records it and does not fix it. The device check is in the roadmap's open work.
