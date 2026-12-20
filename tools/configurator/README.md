# RodakOS Visual Trim & Build Studio

`tools/configurator/` provides a zero-dependency local web workbench for visualizing RodakOS Architecture V2.3 two-stage fine-grained compile-time trimming, inspecting component and managed-package dependency DAGs, saving declarative `products/<product>/` manifests, and invoking local ESP-IDF 6.0.2 firmware builds.

## Quick Start

From the repository root on Windows PowerShell:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\rodakos_studio.ps1
```

Or run directly with Python 3.10+:

```powershell
python tools/configurator/server.py
```

Useful CLI options:

- `--port 8765` (or `--port 0` for an automatic free localhost port)
- `--no-browser` (start server without opening default browser)
- `--check-env` (print detected boards, products, and ESP-IDF 6.0.2 baseline JSON and exit)

## Reviewing changes and flashing

- The guided flow keeps file and device operations on the final step. Switching presets retains the last custom draft. Unsaved custom drafts are kept in browser storage, and Studio offers to restore them after a reload. A product save or product build clears the stored draft.
- The top bar has one compile button and one flash button. Validate, save and configure are in the menu next to the compile button.
- **Validate** stages product drafts under `build/_studio_validation/<id>/` and leaves `products/` untouched. Product saves, configuration and compilation show a file diff before writing.
- All device controls share one editable port and operation. Check the port and mode in the confirmation dialog. **VerifyOnly** performs a read-only device check. It may need to compile a local image first.
- Successful Studio builds record the evaluated configuration and firmware digest in `studio_build.json` next to the image. Quick flash rebuilds when the configuration or binary differs or that record is missing. The expert panel can use a historical image after explicit selection and confirmation. Rebuild after editing source files outside Studio, since the record covers Studio configuration and the binary, not the entire source tree.
- See the [configurator regression checks](../../tests/configurator/README.md) for host and browser validation.

## Capabilities

1. **Dual-Mode Experience (`✨ 引导配置` & `🎛 专家工作台`) + 3-Layer Hardware Module Spec Selector**:
   - **Guided Wizard**: 5-step progressive flow (1. Scenario, Board & Module Silkscreen Variant -> 2. Plain-Language Features, Sensor Drivers & Desktop Apps -> 3. Visual Peripherals & GPIO Pin Wiring -> 4. Smart Flash Slimming & Provisioning -> 5. Save Strategy & One-Click Compile).
   - **3-Layer Orthogonal Hardware Modeling (`Board` -> `Module Spec` -> `Product`)**: Generic DevKit carrier boards (`rymcu_esp32s3_devkitc_1`, `rymcu_esp32_devkitc`, `rymcu_esp32c3_devkitm_1`) expose one-click silkscreen module variants (`N4`, `N4R2`, `N8`, `N8R2`, `N8R8`, `N16R8`, `WROOM-32`, `WROVER`, `MINI-1`, `WROOM-02`) plus custom Flash (`4MB` / `8MB` / `16MB` Direct A/B via `partitions_4m_ab.csv` / `partitions_8m_ab.csv` / `partitions_16m_ab.csv`) and PSRAM (`None` / `Quad` / `Octal`) selectors, automatically updating slot capacity budgets, `CONFIG_SPIRAM_MODE_QUAD` / `OCT`, and `GPIO33..37` / `GPIO16..17` PSRAM pin DRC.
   - **Expert Workbench**: Full multi-pane IDE with collapsible/resizable Left Sidebar (`[` shortcut), collapsible Top Summary Strip, collapsible/maximizable Bottom Build Console (`` ` `` shortcut), one-click Zen Canvas (`⛶ 专注`), and accordion Stage A/B groups.
2. **Interactive 1:1 3D Core Board Preview (`board3d.js` & `convert_obj_to_glb.py`)**:
   - **Offline Three.js PBR Hardware Stage**: Serves vendored `Three.js` ES modules (`static/vendor/three/`: `three.module.js`, `three.core.js`, `OrbitControls`, `GLTFLoader`, `RoomEnvironment`, and geometry/skeleton helpers) and binary PBR `.glb` models for the 3 pin-header DevKit core boards (`rymcu_esp32c3_devkitm_1` 30-pin, `rymcu_esp32_devkitc` 38-pin, `rymcu_esp32s3_devkitc_1` 44-pin converted from EasyEDA Pro `.obj/.mtl` exports; hidden automatically on the enclosed `rymcu_bigsmart` handheld) with zero `node_modules` dependency.
   - **Bidirectional 2D/3D GPIO Pin Sync**: Renders 3D header pins aligned to exact through-hole coordinates and vector silkscreen numbering (`正面俯视` / `背面丝印` / `立体视角`), glowing dynamically by live DRC state (cyan = custom peripheral, purple = onboard bus/LED/BOOT, pulsing red = GPIO conflict) with hover synchronization between 3D header pins and the 2D GPIO matrix.
3. **Board Manager Peripheral & GPIO Pinout Configurator (`peripherals.py`)**:
   - **Visual Chip GPIO Matrix & Electrical DRC**: Real-time pin assignment and conflict detection across `esp32`, `esp32c3`, and `esp32s3` (flagging pin collisions against onboard peripherals, SPI Flash/PSRAM reserved pins, `esp32` `GPIO34..39` input-only pins without internal pull-ups, boot strapping pins, ADC1/ADC2 pin validity + Wi-Fi arbiter notes, controller port/channel collisions, and I²C 7-bit address collisions).
   - **Generic Custom Peripheral Builder**: Visual builders for `UART` (`UART_NUM_0..2`, RS485), `ADC` (`oneshot`, automatic GPIO -> `ADC_UNIT_x` / `channel_id` resolution), `LEDC PWM`, secondary `I²C` and `SPI` buses, generic `type: custom` devices (with peripheral handle bindings, dynamic typed `int`/`hex`/`float`/`bool`/`string` `config:` parameters, and generated C++20 `dev_custom_<name>_config_t` + `esp_board_manager_get_periph_handle` helper code), external ESP-IDF driver dependencies (`requires` / `extra_component_dirs`), and lossless raw `amend/*.yaml` pass-through.
   - **Native `amend/` Generation & Reverse-Parsing**: Loads existing `products/<id>/amend/` definitions (preserving custom C hooks and raw YAML blocks) and generates Board Manager `-a/--amend` overlays (`board_amend.yaml`, `peripherals_amend.yaml`, `devices_amend.yaml`, and `setup_panel.c` for ST7789 SPI LCDs on headless boards).
4. **Two-Stage Fine-Grained Trimming Model (Architecture V2.3)**:
   - **Stage A (Pre-`project()`)**: Toggles the 12 opt-in feature modules (`iot_kit`, `storage`, `usb_msc`, `jpeg_alloc`, `ui`, `appearance`, `motion`, `audio`, `voice`, `camera`, `rtc`, `apps`) with cross-chip `ui` / `motion` / `apps` support (`esp32`, `esp32c3`, `esp32s3`), `PSRAM_TARGETS` gating for `appearance` (`esp32`, `esp32s3`), `camera` decoupled from `audio` (`camera` requires only `jpeg_alloc`), and prerequisite auto-resolution.
   - **Stage B (Intra-Module `Kconfig`)**: Toggles 40 fine-grained leaf switches across 10 groups, including IoT leaves (`AHT20`, `SHT3x`, `Relay`, `SSD1306`, `ACTUATOR_HUB`, `STATUS_LED`), Storage leaves (`OTA_SD_RECOVERY`, `WEB_FILES`), UI font & icon subsets (`CJK_FONT` ~1.2 MiB, `LUNAR_FONT`, `BOOT_LOGO_FONT`, `ICON_FONT`, `LARGE_ICON_FONT`), Audio leaves (`MUSIC_PLAYER`, `RECORDER`), Camera leaves (`SETUP_QR`, `CALIBRATION` with cross-leaf dependency validation), Voice leaves (`LOCAL_WAKE` ~2.1 MiB `srmodels.bin`, `DIAGNOSTICS`, `WAKE_AEC`, `WAKE_AGC`, `WAKE_CHIME`), all 14 independently trimmable built-in `PhoneApp` leaves (`Home` and `Settings` remain core resident), cloud provisioning channels, `battery=true` with base or `amend/` `adc_battery_voltage`, and `-Os` / PSRAM build options.
5. **Interactive Dependency DAG**:
   - 4-column interactive SVG graph (`Target Entry` -> `Stage A Modules` -> `Mandatory System Core & HAL` -> `Pinned Managed Registry Packages`).
   - Click any node to highlight upstream dependents and downstream dependencies, or toggle Stage A modules in place.
6. **Target Persistence & Isolated Local Builds**:
   - **Declarative Product (`products/<id>/`)**: Generates validated `product.json`, Layer 4 `sdkconfig.defaults.user`, optional `amend/*` Board Manager overlays, and starter `main/app_main.cc` (without overwriting existing C++ sources), then invokes `activate_idf.ps1 -Version v6.0.2` + `build_rodakos.ps1 -Product <id>`.
   - **Temporary Isolated Recipe (`build/_studio_recipes/<id>/`)**: Compiles custom Stage A + Stage B + `amend/` recipes into `build/studio_<id>/` without modifying `products/`.
   - **Board Mode**: Builds shipped boards into isolated `build/<board>/` directories with optional Stage B leaf overrides.
7. **Artifact, Partition Slot & Guarded Incremental Flashing (`flash_rodakos.ps1`)**:
   - Reports exact `rodakos.bin` byte size, SHA-256 digest, `ota_0` partition slot headroom, and resolved `project_description.json` `build_components` (including automatic detection of pre-compiled `build/<target>/rodakos.bin` on disk).
   - Auto-enumerates local serial ports (`GET /api/ports`) and drives `flash_rodakos.ps1` directly from the web UI (`PreserveNvs` smart incremental flash preserving `0x9000` NVS and BigSmart `0x20000` Recovery while writing BigSmart `rodakos.bin` to `0x2a0000`, `AppOnly` fast slot-only refresh, `SignedBundle` via `build_ota_bundle.ps1 -BuildDir` + `flash_and_test.ps1`, `VerifyOnly` read-only check, `EraseAll` with automatic pre-erase NVS backup to `build/device-backup/`, and optional `-VerifyBoot` first-boot health capture).
