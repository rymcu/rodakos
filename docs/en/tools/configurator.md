# RodakOS Visual Trim and Build Studio

[简体中文](../../../tools/configurator/README.md)

`tools/configurator/` provides a zero-dependency local web workbench for RodakOS Architecture V2.3 two-stage compile-time trimming. Use it to inspect component and managed-package dependency DAGs, edit declarative `products/<product>/` manifests, and run local ESP-IDF 6.0.2 builds and guarded flashes.

## Quick Start

Run the launcher from the repository root in Windows PowerShell:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\rodakos_studio.ps1
```

You can also start the server directly with Python 3.10 or newer:

```powershell
python tools/configurator/server.py
```

Common CLI options:

- `--port 8765` (pass `--port 0` to pick an unused localhost port automatically)
- `--no-browser` (start the HTTP server without opening a browser tab)
- `--check-env` (print detected boards, products, and ESP-IDF 6.0.2 environment JSON, then exit)

## Draft Recovery, Diff Review, and Guarded Flashing

- **Isolated browser draft backups**: Studio saves unsaved custom drafts in browser `localStorage` under per-page keys. After a reload, the restore bar offers to restore the draft, wizard step, and workspace mode. Identical drafts merge into one restore entry, and Studio drops drafts older than 14 days. Studio clears a stored draft only after `tools/configurator/builder.py` logs a product save during `configure`, `build`, or `build_and_flash`. Flash-only, failed, and cancelled jobs keep the draft backup.
- **Single-row top bar**: The top bar stays on one row down to `900 px` width. It provides a primary **Compile** button, a keyboard-accessible **Validate / Save / Configure** menu on every step, a **Stop** button in both guided and expert modes, and a quick-flash button.
- **Staged validation and file diffs**: **Validate** stages drafts under `build/_studio_validation/<id>/` without touching `products/`. Product saves, configuration, and builds display a file diff before writing to disk.
- **Card-grid flash modes and risk warnings**: Guided step 5 and the flash confirmation dialog share one serial port and card-grid mode selector. `VerifyOnly` runs a read-only device check. `EraseAll` shows a red border and warning badge before selection, and backs up `0x9000` NVS to `build/device-backup/` before erasing flash.
- **Build digest tracking**: Successful Studio builds write the evaluated configuration and binary digest to `studio_build.json` next to the firmware image. Quick flash rebuilds automatically if the configuration or binary changed or `studio_build.json` is missing. Rebuild manually after editing C or C++ sources outside Studio. See [configurator regression checks](../../../tests/configurator/README.md) for host and browser smoke tests.

## Capabilities

1. **Dual-Mode Workspace and 3-Layer Hardware Module Modeling (`Board` -> `Module Spec` -> `Product`)**:
   - **5-Step Guided Wizard**: Walks through scenario and module silkscreen variant, features and apps, peripheral and GPIO wiring, flash slimming and provisioning, and save/build/flash actions. Steps with errors or warnings show status badges. Clicking the top status pill jumps to the first issue, and leaving a step with unresolved conflicts triggers a warning.
   - **Unified PSRAM Source**: Generic DevKit boards (`rymcu_esp32s3_devkitc_1`, `rymcu_esp32_devkitc`, `rymcu_esp32c3_devkitm_1`) offer silkscreen presets (`N4`, `N4R2`, `N8`, `N8R2`, `N8R8`, `N16R8`, `WROOM-32`, `WROVER`, `MINI-1`, `WROOM-02`). They also expose custom Flash (`partitions_4m_ab.csv`, `partitions_8m_ab.csv`, `partitions_16m_ab.csv`) and PSRAM (`None`, `Quad`, `Octal`) selectors. Studio derives PSRAM strictly from the module spec. Step 4 shows a read-only PSRAM summary, expert `CONFIG_SPIRAM` switches stay locked, and chips without PSRAM hide the edit control.
   - **Expert Workbench**: Provides a collapsible and resizable left sidebar (`[` shortcut), top summary strip, bottom build console (`` ` `` shortcut), one-click Zen canvas, and Stage A/B accordion groups.
2. **Zero-Dependency 3D Core Board Preview (`tools/configurator/static/board3d.js` and `tools/configurator/convert_obj_to_glb.py`)**:
   - **Vendored Minimal Three.js Runtime**: Serves `three.module.js`, `OrbitControls`, `GLTFLoader`, and `RoomEnvironment` directly from `tools/configurator/static/vendor/three/` with zero `node_modules` dependency. Loads binary PBR `.glb` models from `tools/configurator/static/models/` for the three pin-header DevKit boards (`rymcu_esp32c3_devkitm_1`, `rymcu_esp32_devkitc`, and `rymcu_esp32s3_devkitc_1`). Hides the 3D pin stage automatically on the enclosed `rymcu_bigsmart` handheld.
   - **Bidirectional 2D/3D GPIO Sync**: Supports top, bottom-silkscreen, and 3D perspective views. Header pins highlight live DRC states (custom peripheral, onboard bus or button, and pulsing red conflict) and sync hover state with the 2D GPIO matrix.
3. **Board Manager Peripheral and GPIO DRC (`tools/configurator/peripherals.py`)**:
   - **Clickable GPIO Conflict Locator**: Checks onboard peripheral pins, SPI Flash/PSRAM pins, `esp32` `GPIO34..39` input-only limits, and boot strapping pins across `esp32`, `esp32c3`, and `esp32s3`. Also checks ADC1/ADC2 channel validity, controller port collisions, and I2C 7-bit address collisions. Wiring errors with flagged pins link directly to the conflicting pin row.
   - **Custom Peripheral Builder and `amend/` Round-Trip**: Configures `UART` (including RS485), `ADC` (`oneshot`), `LEDC PWM`, secondary `I2C`/`SPI` buses, and `type: custom` devices. Generates matching C++20 `dev_custom_<name>_config_t` snippets. Loads and emits `board_amend.yaml`, `peripherals_amend.yaml`, `devices_amend.yaml`, and `setup_panel.c`. Preserves custom C hooks and raw YAML blocks in `products/<id>/amend/`.
4. **Two-Stage Fine-Grained Trimming (Architecture V2.3)**:
   - **Stage A (Pre-`project()` Module Graph)**: Controls the 12 opt-in feature modules (`iot_kit`, `storage`, `usb_msc`, `jpeg_alloc`, `ui`, `appearance`, `motion`, `audio`, `voice`, `camera`, `rtc`, `apps`). Supports cross-chip `ui`, `motion`, and `apps` on `esp32`, `esp32c3`, and `esp32s3`, PSRAM-target gating for `appearance`, `camera` decoupled from `audio`, and automatic prerequisite resolution.
   - **Stage B (Intra-Module Kconfig Leaves)**: Controls 40 leaf options across 10 groups. Groups cover IoT drivers, storage recovery, web files, and UI font subsets (`CJK_FONT` ~1.2 MiB). Additional leaves cover audio player and recorder, camera QR and calibration, and voice wake (`LOCAL_WAKE` ~2.1 MiB `srmodels.bin`). You can trim 14 built-in `PhoneApp` leaves independently (`Home` and `Settings` stay resident), select cloud provisioning channels, and enable `battery=true` with `adc_battery_voltage` checks.
5. **Interactive 4-Column Dependency DAG, Isolated Builds, and Guarded Flashing (`flash_rodakos.ps1`)**:
   - Renders a 4-column SVG graph (`Target Entry` -> `Stage A Modules` -> `Mandatory Core & HAL` -> `Pinned Managed Packages`) with upstream and downstream path highlighting.
   - Supports persistent `products/<id>/` builds, temporary isolated recipes under `build/studio_<id>/`, and isolated board builds under `build/<board>/`.
   - Reports `rodakos.bin` byte size, SHA-256 digest, `ota_0` slot headroom, and resolved `build_components`. Enumerates local serial ports and runs `flash_rodakos.ps1` (`PreserveNvs`, `AppOnly`, `SignedBundle`, `VerifyOnly`, `EraseAll`, and optional `-VerifyBoot` first-boot capture).
