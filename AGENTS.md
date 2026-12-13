# AGENTS.md

Guidance for AI coding assistants (Codex, Claude Code, etc.) working in this repository. Human contributors should prefer `README.md`.

## Required Reading

Before changing anything, read these in order:

1. `README.md` — project overview, build commands, project layout.
2. `docs/architecture.md` & `docs/architecture-v2-blueprint.md` — physical components, two-stage trimming, services, and `PhoneApp` / `UserApp` models.
3. `docs/firmware-download.md` — build, flash, monitor workflow.
4. `TROUBLESHOOTING.md` — known build and runtime fixes.
5. `docs/roadmap.md` — current baseline and milestones.

Do not duplicate content from those files here. Keep this file focused on agent workflow rules.

## Repository Facts

- Default flagship target: `rymcu_bigsmart` (ESP32-S3, 16 MiB flash, 8 MiB PSRAM, `partitions_16m.csv` with immutable 2.5 MiB factory Recovery, isolated `ota_state` journal, and 13.3125 MiB `ota_0` main slot).
- Multi-board & declarative product targets: 4 MiB Direct A/B boards (`rymcu_esp32_devkitc`, `rymcu_esp32c3_devkitm_1`, `rymcu_esp32s3_devkitc_1` using `partitions_4m_ab.csv`) and `products/<product>/product.json` targets (`esp32s3_devkitc_psram_node`, `env_display_node`), built via `.\build_rodakos.ps1 -Board <board>` or `-Product <product>` into isolated `build/<target>/`.
- Toolchain: ESP-IDF 6.0.2 with Xtensa and RISC-V toolchains selected by `tools/tools.json`. Project scripts reject other IDF versions; see `TROUBLESHOOTING.md`.
- `components/gen_bmgr_codes/` and `build/` are generated and gitignored. Use `.\generate_board_config.ps1`, which owns Board Manager generation (including `-AmendDir` `board_amend.yaml`), generated-path normalization, and reconfiguration.
- Partition tables (`partitions_16m.csv`, `partitions_4m_ab.csv`) live at the repo root and use hex sizes; shorthand like `1M` causes errors.
- `activate_idf.ps1` is the project-local ESP-IDF activator. Dot-source it once per shell: `. .\activate_idf.ps1 -Version v6.0.2`.

## Core Architectural Rules

- Two-stage compile-time trimming (no runtime plugin loading):
  - Always-discovered mandatory core in `components/`: `rodakos_core`, `rodakos_cloud`, `rodak_ota_state`, `rodakos_hal_boards`, `esp_board_manager`. Enforce `rodakos_core ⊬ rodakos_cloud` and `rodakos_cloud ⊬ UI/media` (`tests/mqtt_cloud_integration/test_header_isolation.py`).
  - Opt-in heavy modules in `rodakos_modules/` (`rodakos_iot_kit`, `rodakos_storage`, `rodakos_usb_msc`, `rodakos_jpeg_alloc`, `rodakos_ui`, `rodakos_audio`, `rodakos_voice`, `rodakos_camera`, `rodakos_rtc`, `rodakos_apps`, `rodakos_fonts`, `rodak_appearance`, `esp_peer`, `quirc`, `rodakos_release_diag`) enter `EXTRA_COMPONENT_DIRS` before `project()` only when selected by `board.json` or `product.json` `features`.
  - Leaf drivers and policies within an enabled module trim via Stage B Kconfig (`CONFIG_RODAKOS_IOT_DRIVER_*`, `CONFIG_RODAKOS_UI_CJK_FONT`); remember disabled Kconfig `bool` options are `#undef` in `sdkconfig.h`, never defined to `0`.
- The board layer is `components/rodakos_hal_boards/boards/<vendor>/<board>/` + Espressif Board Manager. Do not reintroduce a hand-written `main/board/`.
- RodakOS services open heavy hardware (codec, camera, voice) on demand, not at boot.
- WiFi credentials live in NVS via `WiFiConfig`; auto-connect starts after `PhoneSystem::Start()` (or Stage 11 in `rodak::Run`).
- GT911 touch uses `InputRouter` (`rodakos_modules/rodakos_ui/phone_os/input_router.cc`). Do not call I2C inside the LVGL task, and guard touch-specific headers behind `CONFIG_ESP_BOARD_DEV_LCD_TOUCH_SUPPORT`.
- USB MSC mode is an early-boot, one-shot gate in `rodakos_modules/rodakos_usb_msc/usb_msc_mode.cc`. It must run before `PhoneSystem` starts.

## App & Product Authoring

- **BigSmart `PhoneApp`s**: live in `rodakos_modules/rodakos_apps/apps/<app>/`, expose a `PhoneApp` subclass (`OnCreate / OnDestroy / OnResume / OnPause`), register in `built_in_apps.cc`, add sources to `rodakos_modules/rodakos_apps/CMakeLists.txt`, use `rodakos_theme.h` / `rodakos_layout.h` / `phone_components.h`, and wrap LVGL calls in `PhoneUiLock lock(ui);`.
- **Declarative AIoT `Product`s (`UserApp`)**: live in `products/<product>/` with `product.json` and static `constexpr rodak::UserAppDescriptor` (`rodak::RunStandardProduct` on `app_main` via `AppActorLoop`; zero extra task stacks, no blocking waits > 50 ms in callbacks, use `DeferredReply` for async commands).

## Service Authoring

- Core platform/cloud services live in `components/rodakos_core/phone_os/` or `components/rodakos_cloud/phone_os/`; feature-specific services live in their owning `rodakos_modules/rodakos_*/` component (exposed to Phone UI via `PhoneServices` in `rodakos_modules/rodakos_ui/phone_os/phone_services.h`, or to `UserApp` via `StandardCtx::RegisterService` / `AppCtx::GetService<T>`).
- Adapt raw Board Manager devices in `rodakos_adapters/` within the owning component and inject them during the `compose` stage.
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
