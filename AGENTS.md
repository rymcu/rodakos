# AGENTS.md

Guidance for AI coding assistants (Codex, Claude Code, etc.) working in this repository. Human contributors should prefer `README.md`.

## Required Reading

Before changing anything, read these in order:

1. `README.md` — project overview, build commands, project layout.
2. `docs/architecture.md` — layers, services, and app model.
3. `docs/firmware-download.md` — build, flash, monitor workflow.
4. `TROUBLESHOOTING.md` — known build and runtime fixes.
5. `docs/roadmap.md` — current baseline and milestones.

Do not duplicate content from those files here. Keep this file focused on agent workflow rules.

## Repository Facts

- ESP32-S3 target, 16MB flash, 8MB PSRAM, RYMCU BigSmart board.
- Toolchain: ESP-IDF 6.0.2 with the recommended Xtensa GCC selected by its `tools/tools.json`.
  Project scripts reject other IDF versions; see `TROUBLESHOOTING.md`.
- `components/gen_bmgr_codes/` is generated and gitignored. Use `.\generate_board_config.ps1`,
  which owns Board Manager generation, generated-path normalization, and reconfiguration.
- `build/` is gitignored.
- `partitions_16m.csv` lives at the repo root and uses hex sizes; shorthand like `1M` causes errors.
- Partition table: immutable 2.5MiB Recovery, isolated OTA journal, and a 13.3125MiB `ota_0` main
  slot. OTA artifacts are staged on SD. Treat the current size reported by a successful build as
  authoritative; the embedded speech models make older 3.2 MiB estimates obsolete.
- `activate_idf.ps1` is the project-local ESP-IDF activator. It scans `C:\esp\<vX.Y.Z>\esp-idf\`, reads `C:\Espressif\tools\eim_idf.json`, and falls back to `$env:IDF_PATH`. Dot-source it once per shell: `. .\activate_idf.ps1`. The official Microsoft `*PowerShell_profile.ps1` is no longer required to run project scripts.

## Core Architectural Rules

- The board layer is RodakOS-owned `components/rodakos_hal_boards/` + Espressif Board Manager.
  Only `boards/rymcu/rymcu_bigsmart/` is currently supported; future board definitions belong under
  `boards/<vendor>/<board>/` with explicit build selection. Do not reintroduce a hand-written `main/board/`.
- RodakOS services open heavy hardware (codec, camera, voice) on demand, not at boot.
- WiFi credentials live in NVS via `WiFiConfig`; auto-connect starts after `PhoneSystem::Start()`.
- GT911 touch uses a cached polling bridge in `main.cc`. Do not call I2C inside the LVGL task.
- USB MSC mode is an early-boot, one-shot path in `main/usb_msc_mode.cc`. It must run before `PhoneSystem` starts.

## App Authoring

- Apps live in `main/apps/<app>/` and expose a `PhoneApp` subclass with `OnCreate / OnDestroy / OnResume / OnPause`.
- Register apps in `main/apps/built_in_apps.cc` through a `Register<App>App(registry)` helper.
- Add new app sources to `main/CMakeLists.txt`.
- Use the theme (`rodakos_theme.h`), layout helpers (`rodakos_layout.h`), and shared components (`phone_components.h`) instead of ad-hoc styling.
- Wrap LVGL calls in `PhoneUiLock lock(ui);`.

## Service Authoring

- New system services live in `main/phone_os/` and are exposed via `PhoneServices` (see `main/phone_os/phone_services.h`).
- Adapt raw Board Manager devices in `main/rodakos_adapters/` and inject them into services from `main.cc`.
- Document Board Manager and ESP-IDF driver API references in adapter comments, not in service headers.

## Code Style

- Match surrounding code: comment density, naming, idioms.
- Use `ESP_LOGI / ESP_LOGW / ESP_LOGE` with component TAGs.
- Prefer `std::unique_ptr` for app and large object ownership.
- Use `static_cast` for type conversions; avoid C-style casts.
- Do not add comments that describe what the code does. Only document non-obvious WHY.

## Boot Order

`main.cc` must follow this sequence:

1. NVS
2. Pending factory reset (`RunPendingFactoryReset`, before any other NVS reader)
3. USB MSC boot gate
4. `esp_board_manager_init()`
5. Theme + `PhoneUi`
6. LVGL port + display
7. Cached touch polling bridge
8. Fonts
9. Backlight
10. Services (registered into `PhoneServices`)
11. `PhoneSystem::Start()`

If you change this order, expect LVGL lock failures, blank screen, or touch hangs. Verify against `TROUBLESHOOTING.md`.

## Validation

After non-trivial changes, expect to:

1. Activate the ESP-IDF 6.0.2 environment: `. .\activate_idf.ps1 -Version v6.0.2`.
2. Run `idf.py build`.
3. Check `build/rodakos.bin` against `ota_0` and Recovery against the factory partition. Use
   `build_ota_bundle.ps1`; root `idf.py flash/app-flash` must not be used for the Recovery layout.
4. Flash with `.\flash_and_test.ps1 -Port COM<n> -Erase` for the first migration, then confirm a healthy boot log:
   - `RodakOS: Starting RodakOS with Board Manager HAL`
   - `Board manager initialized`
   - `Touch input registered with cached polling`
   - `LVGL port initialized`
   - `BacklightAdapter: Backlight adapter initialized`
   - `PhoneSystem: Starting Phone OS`
   - `HomeApp: Phone desktop ready with N apps`
   - `OtaUpdate: Local boot confirmation complete`
   - `RodakOS: RodakOS started successfully`

If you cannot flash or observe the device, say so explicitly in the final report instead of claiming success.

The `RODAKOS_HOME_HARDWARE_TEST_POPULATION` CMake option is test-only. Its package requires
`-AllowHomeHardwareTestPopulation`, uses isolated Home NVS, and must be disabled and rebuilt before
leaving a device on the production flavor.

## Git Workflow

- Branch: `main` is the default.
- Commit messages: short imperative summary, optional body. Match the existing style.
- Never commit `components/gen_bmgr_codes/`, `build/`, `sdkconfig.old`, screenshots, or `.vscode/settings.json`.
- Never run `git reset --hard`, `git push --force`, or skip hooks unless explicitly asked.
- Prefer a fresh commit over `--amend`.

## Non-Goals

- Runtime plug-in loading on ESP32-S3.
- Direct execution of application images from SD card.
