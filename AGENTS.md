# AGENTS.md

This file gives rules for AI coding assistants working in this repository. Human contributors should read `README.md`.

## Required Reading

Read these files in order before you change anything:

1. `README.md` — project overview, build commands, and project layout.
2. `docs/architecture.md` and `docs/architecture-v2-blueprint.md` — components, two-stage trimming, services, and the `PhoneApp` / `UserApp` models.
3. `docs/firmware-download.md` — build, flash, and monitor workflow.
4. `TROUBLESHOOTING.md` — known build and runtime fixes.
5. `docs/roadmap.md` — current baseline and open work.

Do not repeat content from those files here. Keep this file focused on agent workflow rules.

## Repository Facts

- Default flagship target: `rymcu_bigsmart` (ESP32-S3, 16 MiB flash, 8 MiB PSRAM, `partitions_16m.csv`). It uses an immutable 2.5 MiB factory Recovery, an isolated `ota_state` journal, and a 13.3125 MiB `ota_0` main slot.
- Multi-board targets: three 4 MiB Direct A/B boards (`rymcu_esp32_devkitc`, `rymcu_esp32c3_devkitm_1`, `rymcu_esp32s3_devkitc_1`) use `partitions_4m_ab.csv`. Build them with `.\build_rodakos.ps1 -Board <board>` (add `-Isolated` for `build/<board>/`).
- Declarative products: `products/<product>/product.json` targets (`esp32_oled_button_node`, `esp32s3_devkitc_psram_node`, `env_display_node`). Build them with `.\build_rodakos.ps1 -Product <product>` into isolated `build/<product>/`. Two CI-only probes live under `tests/product_compose/fixtures/`, and the PSRAM MiniApp CI probe lives under `tests/miniapp_sandbox/idf_probe/`.
- Toolchain: ESP-IDF 6.0.2 with Xtensa and RISC-V toolchains from `tools/tools.json`. Project scripts reject other IDF versions. See `TROUBLESHOOTING.md`.
- Generated files: Git ignores `components/gen_bmgr_codes/` and `build/`. Run `.\generate_board_config.ps1` for Board Manager generation (including `-Amend` with `board_amend.yaml`), path normalization, and reconfiguration.
- Partition tables: `partitions_16m.csv` and `partitions_4m_ab.csv` live in the repo root and use hexadecimal sizes. Shorthand such as `1M` causes errors.
- Environment activation: `activate_idf.ps1` is the project-local ESP-IDF activator. Dot-source it once per shell: `. .\activate_idf.ps1 -Version v6.0.2`.

## Core Architectural Rules

- Two-stage compile-time trimming (no runtime plugin loading):
  - Mandatory core in `components/`: `rodakos_core`, `rodakos_cloud`, `rodak_ota_state`, `rodakos_hal_boards`, `esp_board_manager`. Enforce `rodakos_core ⊬ rodakos_cloud` and `rodakos_cloud ⊬ UI/media` (`tests/mqtt_cloud_integration/test_header_isolation.py`).
  - Opt-in Stage A modules live in `rodakos_modules/`: `rodakos_iot_kit`, `rodakos_storage`, `rodakos_usb_msc`, `rodakos_jpeg_alloc`, `rodakos_ui`, `rodakos_audio`, `rodakos_voice`, `rodakos_camera`, `rodakos_rtc`, `rodakos_apps`, `rodakos_miniapp`, `rodakos_fonts`, `rodak_appearance`, `esp_peer`, `quirc`, and test-only `rodakos_release_diag`.
  - Root `CMakeLists.txt` adds selected modules to `EXTRA_COMPONENT_DIRS` before `project()` from 13 Stage A features (`iot_kit`, `storage`, `usb_msc`, `jpeg_alloc`, `ui`, `appearance`, `motion`, `audio`, `voice`, `camera`, `rtc`, `apps`, `miniapp`). `appearance` and `motion` are separate from `ui`.
  - `rodakos_cloud` trims leaf units from `RODAKOS_FEATURES_CSV`: `inbox_*` and `wake_on_lan_*` need `apps`, `voice_assistant_transport.cc` needs `voice`, and `mqtt_stream_peer_commands.cc` (`RODAKOS_CLOUD_STREAM_PEERS=1`) needs `rtc`.
  - Stage B Kconfig trims leaf drivers and policies inside enabled modules (`CONFIG_RODAKOS_IOT_DRIVER_*`, `CONFIG_RODAKOS_UI_CJK_FONT`, `CONFIG_RODAKOS_BATTERY_ADC`, `CONFIG_RODAKOS_WAKE_*`). Disabled Kconfig `bool` options are `#undef` in `sdkconfig.h`, never `0`.
  - A post-`project()` CMake gate checks `BUILD_COMPONENTS`, resolved `sdkconfig`, and claimed product capabilities (including the `battery=true` rule). Mismatches fail with `FATAL_ERROR`.
- Board layer: keep board definitions in `components/rodakos_hal_boards/boards/<vendor>/<board>/` with Espressif Board Manager. Do not add a hand-written `main/board/`.
- On-demand hardware: open heavy hardware (codec, camera, voice) on demand, not at boot.
- WiFi credentials: store WiFi credentials in NVS through `WiFiConfig`. Auto-connect starts after `PhoneSystem::Start()` (or Stage 11 in `rodak::Run`).
- Touch input: GT911 touch uses `InputRouter` (`rodakos_modules/rodakos_ui/phone_os/input_router.cc`). Do not call I2C inside the LVGL task. Guard touch-specific headers with `CONFIG_ESP_BOARD_DEV_LCD_TOUCH_SUPPORT`.
- USB MSC gate: USB MSC mode is an early-boot, one-shot gate in `rodakos_modules/rodakos_usb_msc/usb_msc_mode.cc`. Run it before `PhoneSystem` starts.

## App & Product Authoring

- **BigSmart `PhoneApp`s**:
  - Place each app in `rodakos_modules/rodakos_apps/apps/<app>/` and subclass `PhoneApp` (`OnCreate`, `OnDestroy`, `OnResume`, `OnPause`).
  - Register it in `built_in_apps.cc` (gated by `app_features.h` if feature-dependent) and add sources to `rodakos_modules/rodakos_apps/CMakeLists.txt`.
  - Use `rodakos_theme.h`, `rodakos_layout.h`, and `phone_components.h`. Wrap LVGL calls in `PhoneUiLock lock(ui);`.
- **Declarative AIoT `Product`s (`UserApp`)**:
  - Place each product in `products/<product>/` with `product.json` and a static `constexpr rodak::UserAppDescriptor`.
  - `rodak::RunStandardProduct` runs callbacks serially on `app_main` through `AppActorLoop` with zero extra task stacks (`10,240 B` stack in `sdkconfig.defaults.headless`).
  - Keep callback waits under 50 ms. Use `DeferredReply` for asynchronous commands and `CompactDisplaySession` (`main/standard_product_runtime.h`) for compact displays.

## Service Authoring

- Place core platform services in `components/rodakos_core/phone_os/` and cloud services in `components/rodakos_cloud/phone_os/`.
- Place feature services in their owning `rodakos_modules/rodakos_*/` component. Expose them through `PhoneServices` (`rodakos_modules/rodakos_ui/phone_os/phone_services.h`) or `StandardCtx::RegisterService` / `AppCtx::GetService<T>`.
- Adapt raw Board Manager devices in `rodakos_adapters/` inside the owning component. Inject adapters during the `compose` stage.
- Put Board Manager and ESP-IDF driver API references in adapter comments, not in service headers.

## Code Style

- Match surrounding code for comment density, naming, and idioms.
- Use `ESP_LOGI`, `ESP_LOGW`, and `ESP_LOGE` with component TAGs.
- Use `std::unique_ptr` for app and large object ownership.
- Use `static_cast` for type conversions. Avoid C-style casts.
- Do not add comments that describe what the code does. Document only non-obvious reasons.

## Boot Order

`main.cc` must run these steps in order through `rodak::Run`:

1. NVS
2. Pending factory reset (`RunPendingFactoryReset`, before any other NVS reader)
3. USB MSC boot gate
4. `esp_board_manager_init()`
5. Theme and `PhoneUi`
6. LVGL port and display
7. Cached touch polling bridge
8. Fonts
9. Backlight
10. Services (registered into `PhoneServices`)
11. `PhoneSystem::Start()`

Changing this order causes LVGL lock failures, blank screens, or touch hangs. Check `TROUBLESHOOTING.md`.

## Validation

After non-trivial changes, run these steps:

1. Activate ESP-IDF 6.0.2: `. .\activate_idf.ps1 -Version v6.0.2`.
2. Build the target with `idf.py build` or `.\build_rodakos.ps1`.
3. Check `build/rodakos.bin` against `ota_0` and Recovery against `factory`. Use `build_ota_bundle.ps1`. Do not use root `idf.py flash` or `idf.py app-flash` for the Recovery layout.
4. Flash with `.\flash_and_test.ps1 -Port COM<n> -Erase` for the first migration. Then check for this healthy boot log:
   - `RodakOS: Starting RodakOS with Board Manager HAL`
   - `Board manager initialized`
   - `Touch input registered with cached polling`
   - `LVGL port initialized`
   - `BacklightAdapter: Backlight adapter initialized`
   - `PhoneSystem: Starting Phone OS`
   - `HomeApp: Phone desktop ready with N apps`
   - `OtaUpdate: Local boot confirmation complete`
   - `RodakOS: RodakOS started successfully`

If you cannot flash or observe the device, state that explicitly in your final report. Do not claim hardware success.

`RODAKOS_HOME_HARDWARE_TEST_POPULATION` is a test-only CMake option. Its package needs `-AllowHomeHardwareTestPopulation` and uses isolated Home NVS. Disable it and rebuild before you leave a device on the production flavor.

## Documentation & Bilingual Governance

Load `.agents/skills/rodakos-bilingual-docs/SKILL.md` whenever you add or edit repository documentation, `site/content/**`, `README.md`, `TROUBLESHOOTING.md`, component/tool READMEs, or `contracts/**`:

- **Directory isolation (zero language-suffix files)**: never create `*.en.md`, `*.zh.md`, `*_CN.md`, or `*_EN.md` files. Root entry docs, `docs/<name>.md`, and `site/content/zh/docs/**` use controlled Chinese (`ste-zh` with zero calques, zero fake `物理` on software constructs, and `0` `zh-nominalized-verb`). Counterparts live 1:1 under `docs/en/**` and `site/content/en/docs/**` in controlled English (`ASD-STE100` `en-flavored`, `<= 30` words per sentence, zero `;` in prose/lists), registered in `docs/bilingual-manifest.json` with matching `h1Count`, `h2Count`, and `codeFenceCount`.
- **Wire-only public contracts**: `contracts/**/*.md` uses `ASD-STE100` `en-strict` (`<= 25` words per sentence, zero synonym verb rotation). Because `rymcu/rodakos` is public, `contracts/**` and repository docs must describe wire behavior and firmware sources only—never cite private `rymcu/rodak` server `.ts`/`.vue` paths or `src/main/`.
- **Mandatory doc verification**: run `node scripts/check-doc-text.mjs <paths...>`, `node --test site/tests/bilingual-docs-guard.test.mjs`, and `python -I tools/check_aiot_contract.py` before finishing any documentation or contract change.

## Git Workflow

- `main` is the default branch.
- Write commit messages with a short imperative summary and an optional body. Match the existing style.
- Never commit `components/gen_bmgr_codes/`, `build/`, `sdkconfig.old`, screenshots, or `.vscode/settings.json`.
- Never run `git reset --hard`, `git push --force`, or skip hooks unless the user asks explicitly.
- Create a fresh commit instead of using `--amend`.

## Non-Goals

- Runtime plug-in loading on ESP32-S3.
- Direct execution of application images from an SD card.
