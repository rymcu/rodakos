# RodakOS Firmware Build CI

> [简体中文](../firmware-ci.md)

The [firmware workflow](../../.github/workflows/firmware-build.yml) runs independently on pull requests, pushes to `main`, and manual `workflow_dispatch` triggers. It runs offline unit tests first, then builds and audits 10 targets under ESP-IDF 6.0.2 (4 boards, 3 declarative products, `recovery/`, and 2 CI-only link probes). Finally, it generates development-signed BigSmart baseline and refresh packages.

GitHub Actions provide a regression signal rather than a delivery gate. Firmware delivery relies on the [local build and flash guide](firmware-download.md) to verify sources, dependency graphs, final ELFs, signed packages, and recorded device windows. Unavailable Actions never block delivery. After Architecture V2.1 merged into `main` (`efa154b` / PR #98), hosted [firmware Actions 49438043250](https://github.com/rymcu/rodakos/actions/runs/49438043250) and [host checks 49438043267](https://github.com/rymcu/rodakos/actions/runs/49438043267) both passed. Architecture V2.2 (`7ea3030`), V2.3 (`a3ca068`), and voice diagnostic and session-end updates (`d0a0e95`, `afa3a69`) later expanded `firmware_ci.py` to 18 Stage A negative controls and full Stage B audits.

Historical status (2026-10-14): after the board layer moved to `components/rodakos_hal_boards`, `firmware-build` failed on the old board path until `b57375c` fixed it ([Actions 38524039928](https://github.com/rymcu/rodakos/actions/runs/38524039928)). Dated records below remain historical baselines. Issue [#26](https://github.com/rymcu/rodakos/issues/26) tracks exact `main` and PR Actions artifact audits, while the [025 release record](../ota-release-readiness.md#2026-10-07-mqtt-credential-client-replacement-025) documents the historical development-root device package. Ephemeral CI packages never equal flashed device packages, required branch checks are not mandated, and production release gates stay separate.

## Pinned Inputs and Environment

The job runs on `ubuntu-24.04` inside the official `espressif/idf:v6.0.2` container. At startup, it verifies ESP-IDF commit `7101770dc6db2667b3c477cc31365dd1acd6db4e` and version `6.0.2`. It also verifies the install path and version output of the recommended Xtensa GCC from `$IDF_PATH/tools/tools.json`. Because a container tag is not a digest lock, any ESP-IDF or compiler mismatch fails immediately instead of accepting silent image drift. Tool identities and the candidate SHA enter the saved evidence.

`idf-component-manager` is pinned to `3.0.3`, and `PyYAML` for Board Manager is pinned to `6.0.2`. All 27 locked Registry `service` dependencies download at their pinned versions and pass directory hash verification. Only `https://components.espressif.com` and `https://components.espressif.com/` are accepted. Any other scheme, port, userinfo, path, query, fragment, or mirror URL fails without rewriting `dependencies.lock`. The post-build dependency graph must match the tracked lock. Only the platform-computed top-level `manifest_hash` may change. Dependency names, sources, versions, `component_hash`, `direct_dependencies`, and `target` must not drift. The cache holds only downloaded component archives and `ccache`, never generated sources, `sdkconfig`, CMake build trees, firmware binaries, or signing keys.

To stop cold manifest generation from upgrading transitive packages during version solving, CI builds exact version constraints from all 27 locked `service` entries. It passes those constraints to every `idf.py` command through `IDF_COMPONENT_CONSTRAINT_FILES`. The constraint file never adds, removes, or loosens dependencies. CI compares the full dependency graph after `reconfigure` and after the full build, allowing only `manifest_hash` to differ. It saves both the original and resolved lock files before checking parity and writes `dependency-diff.txt` on any drift.

## Linux Build Pipeline and Target Matrix

Before building firmware, the workflow (`timeout-minutes: 120`) runs offline unit tests:

```bash
python -m unittest discover -s .github/workflows/scripts -p 'test_firmware_ci.py'
```

[test_firmware_ci.py](../../.github/workflows/scripts/test_firmware_ci.py) covers Registry URL validation, the 27 locked service constraints, dependency drift rejection, and board-only device isolation. It also tests Camera teardown diagnostics, headless exclusions, and `TRIM_TARGETS` Stage A and Stage B audits. Additional tests check built-in app class absence, Ninja `VALID` object dependencies, 4 MiB A/B slot bounds, negative controls, worktree hygiene, and failure evidence.

The workflow then runs [firmware_ci.py](../../.github/workflows/scripts/firmware_ci.py) `build`, mirroring the local entry points:

| Local Entry or Gate | CI Execution |
| --- | --- |
| `assert_idf6_environment.ps1` | Verifies ESP-IDF 6.0.2 and recommended Xtensa GCC under `$IDF_TOOLS_PATH/tools/...` without faking Windows EIM paths |
| `generate_board_config.ps1` | Runs `idf.py bmgr -b <board> -c <board-dir>` (with optional `-a <amend-dir>`) twice on cold start and writes `components/gen_bmgr_codes/.rodakos_amend_hash` |
| `fix_gen_paths.ps1` | Normalizes generated local board paths and rejects absolute workspace paths or removed legacy `brookesia_hal_boards` references |
| Root `CMakeLists.txt` overlays and link audits | Enforces source provenance, `screen-jpeg-linked.json`, `camera-teardown-linked.json`, and Stage A/Stage B gates without modifying `managed_components/` |
| `build_ota_bundle.ps1` | Checks BigSmart partitions, flash settings, rollback, journal schema v1, flavor, slot capacity, and 16 MiB merged image regions |
| `tools/ota_security.py` | Generates the compile-time trust anchor, signs manifests, and runs `verify-package` without reimplementing cryptography |

### 10 Build Targets

| Target | Class | Chip & Partition Layout | Build Directory | Audit Focus |
| --- | --- | --- | --- | --- |
| `rymcu_bigsmart` | Flagship board (`board.json`) | `esp32s3`, 16 MiB `partitions_16m.csv` | `build/` | Full dependency graph and board devices (`esp_io_expander_pca9557`, GT911), normal flavor, 16 default apps and `bigsmart-stage-b.json`, board/voice symbols, 6 overlays, `screen-jpeg-linked.json` (`scope_context=full`), `camera-teardown-linked.json` |
| `recovery/` | Standalone factory project | `esp32s3`, 2.5 MiB `factory` | `<worktree>/recovery/build/` | Shares the ephemeral RSA-2048 public key with main, unsets `IDF_EXTRA_ACTIONS_PATH`, packages immutable assets into `development-baseline` and `development-refresh` |
| `rymcu_esp32_devkitc` | 4 MiB headless board | `esp32`, `partitions_4m_ab.csv` | `build/rymcu_esp32_devkitc/` | Isolated `sdkconfig` and `RODAKOS_DEPENDENCIES_LOCK`, `ota_0` fit, keeps `rodakos_core`/`rodakos_cloud`/`rodakos_iot_kit`/`main`, excludes `lvgl`/`esp-sr`/`esp_peer`/`esp_video`/`tinyusb` and BigSmart board devices |
| `rymcu_esp32c3_devkitm_1` | 4 MiB headless board | `esp32c3`, `partitions_4m_ab.csv` | `build/rymcu_esp32c3_devkitm_1/` | Same headless isolation, capacity, and exclusion checks |
| `rymcu_esp32s3_devkitc_1` | 4 MiB headless board | `esp32s3`, `partitions_4m_ab.csv` | `build/rymcu_esp32s3_devkitc_1/` | Same headless isolation, capacity, and exclusion checks |
| `esp32s3_devkitc_psram_node` | Declarative headless product | `esp32s3`, `partitions_4m_ab.csv` | `build/esp32s3_devkitc_psram_node/` | Headless and board-device exclusions, `CONFIG_SPIRAM=y`, `CONFIG_SPIRAM_MODE_OCT=y` |
| `esp32_oled_button_node` | OLED and button product | `esp32`, `partitions_4m_ab.csv` | `build/esp32_oled_button_node/` | Uses `products/esp32_oled_button_node/amend`, excludes LVGL, verifies `CONFIG_SPIRAM`, `CONFIG_RODAKOS_IOT_DRIVER_RELAY`, and `CONFIG_RODAKOS_IOT_ACTUATOR_HUB` are off, checks generated OLED and button bindings |
| `env_display_node` | Declarative hybrid display product | `esp32s3`, `partitions_4m_ab.csv` | `build/env_display_node/` | Uses `products/env_display_node/amend` (`iot_kit` + `ui`), verifies `CONFIG_SPIRAM`, 5 optional UI fonts, `RELAY`, `SSD1306`, and `ACTUATOR_HUB` are off, runs full `TRIM_TARGETS` audit |
| `ci_mid_ui_apps_probe` | CI-only link probe (non-SKU) | `esp32s3`, `partitions_4m_ab.csv` | `build/ci_mid_ui_apps_probe/` | `tests/product_compose/fixtures/mid_ui_apps_probe/product.json` (`ui` + `apps`), verifies exact 8 base apps with zero class symbols from the 8 trimmed apps, excludes media/storage/appearance/motion/RTC/JPEG |
| `ci_rtc_display_probe` | CI-only link probe (non-SKU) | `esp32s3`, `partitions_4m_ab.csv` | `build/ci_rtc_display_probe/` | `tests/product_compose/fixtures/rtc_display_probe/product.json` (`jpeg_alloc` + `rtc` + `ui`), links `DisplayService` and `WebRtcDisplayService` without Camera, checks `screen-jpeg-linked.json` (`scope_context=display-encoder`) |

Every isolated build passes its own `SDKCONFIG` and `RODAKOS_DEPENDENCIES_LOCK` and verifies that the tracked root `dependencies.lock` remains byte-identical.

### BigSmart, Recovery, and Link Audits

CI verifies that `build/`, `recovery/build/`, and `components/gen_bmgr_codes/` do not exist (`does not exist`) at checkout start. Tracked `sdkconfig` and `recovery/sdkconfig` files move into the evidence folder first so Board Manager and project defaults regenerate them from scratch. `inspect_builds` checks BigSmart as follows:

- `build/compile_commands.json` must include generated `components/gen_bmgr_codes/gen_board_device_config.c`, `components/gen_bmgr_codes/gen_board_periph_config.c`, and `components/rodakos_hal_boards/boards/rymcu/rymcu_bigsmart/setup_device.c`. `build/rodakos.elf` must define `g_esp_board_devices` and `g_esp_board_peripherals`.
- The build must compile all 6 checked overlays under `build/rodak_patches/` (`build/rodak_patches/esp_codec_dev/esp_codec_dev.c`, `build/rodak_patches/esp_codec_dev/platform/audio_codec_data_i2s.c`, `build/rodak_patches/esp_mqtt/mqtt_client.c`, `build/rodak_patches/esp_websocket_client/esp_websocket_client.c`, `build/rodak_patches/camera_teardown/esp_video_device_common.c`, and `build/rodak_patches/camera_teardown/esp_cam_ctlr_dvp_cam.c`). None of the original `managed_components/` counterparts may compile.
- The linked voice model span (`_binary_rodakos_voice_models_start` to `_binary_rodakos_voice_models_end`) must match the byte size of `build/srmodels/srmodels.bin`. `verify_bigsmart_stage_b` also audits all default Stage B leaves, cross-component units, and 16 registered apps, writing `bigsmart-stage-b.json`.
- **`build/screen-jpeg-linked.json` audit.** BigSmart always runs under `scope_context=full` across `DisplayService::EncodeJpeg`, `CameraService::CaptureJpeg`, and `ImageLibrary::LoadMemoryImage`. Only `ci_rtc_display_probe` uses `scope_context=display-encoder` on its own ELF, without relaxing any production `full` gate.
- **`build/camera-teardown-linked.json` audit (`inspect_camera_teardown`).** CI checks that `CONFIG_STDATOMIC_S32C1I_SPIRAM_WORKAROUND=y` stays active. Only `rodakos_modules/rodakos_camera/phone_os/camera-teardown-diagnostics.cc` overrides with trailing `-mno-disable-hardware-atomics` after response-file expansion, while other Camera units keep `-mdisable-hardware-atomics`. The report must bind the current ELF and `sdkconfig` SHA-256 digests. The 536 B DRAM table must stay within `0x3FC88000..0x3FD00000`, and the IRAM recorder must stay within `0x40370000..0x403E0000`. Finally, `native_cas_count == 1` must hold with zero external calls or backward branches.

Main and Recovery build with the same ephemeral RSA-2048 public key. CI checks that test CMake options are off, test markers are absent, both partition tables match, and rollback is active. Main must fit the 13.3125 MiB `ota_0` slot, and Recovery must fit the 2.5 MiB `factory` slot. CI then builds a 16 MiB merged image with `parttool.py`, `check_sizes.py`, and `esptool` and compares every region byte for byte.

CI packages `development-baseline` first and reuses its immutable assets in `development-refresh`. Both bundles pass `tools/ota_security.py verify-package` and the manifest schema checks required by `flash_and_test.ps1`. CI skips `flash_and_test.ps1 -VerifyOnly` because that mode accesses and resets a serial device. Inside the manifest, `buildFlavor: production` denotes normal feature flags, whereas `developmentPackage: true` and `CI-DEVELOPMENT-ONLY.txt` mark an ephemeral trust root that never qualifies a production release.

### `TRIM_TARGETS` Audits, Negative Controls, and Worktree Hygiene

`audit_trimmed_target` runs identical static checks on `env_display_node`, `ci_mid_ui_apps_probe`, and `ci_rtc_display_probe`, writing `<target>-trim-audit.json` and `<target>-symbols.txt`:

1. **Recipe, graph, and Stage B owner parity.** CI checks manifest identity, `CMakeCache.txt`, `components/gen_bmgr_codes/gen_board_info.c`, `.rodakos_amend_hash`, trailing defaults, and isolated lock parity against the root lock. It verifies exact build components (allowing SDK transitive dependencies such as `fatfs` while rejecting disabled Stage A modules and BigSmart board devices). It also checks `STAGE_B_OWNERS`, zero orphan `CONFIG_RODAKOS_*` symbols, and `BOARD_ADC`/`BATTERY_ADC` pairing.
2. **Ninja `VALID` objects and gated translation units.** CI runs `ninja -C <build_dir> -t deps` and checks every C/C++ entry in `compile_commands.json`. Each entry must map to a unique, unlinked regular object file inside that build directory with a non-empty `VALID` record led by its own source. `GATED_TRANSLATION_UNITS`, `STAGE_B_LEAF_UNITS`, `CROSS_COMPONENT_STAGE_B_UNITS`, and `CLOUD_FEATURE_UNITS` must compile once when active and zero times when off, with zero disabled headers.
3. **ELF symbols, built-in app classes, and 4 MiB A/B slots.** CI checks `nm -C --defined-only` output for required symbols, forbidden feature symbols, and `esp_psram_get_size` absence. It rejects every class, vtable, typeinfo, thunk, or mangled symbol from unregistered built-in apps, confirming `ci_mid_ui_apps_probe` registers only the 8 base apps. It also checks that the binary partition table holds only `ota_0@0x20000/0x1d0000` and `ota_1@0x1f0000/0x1d0000` and fits both slots.
4. **JPEG link receipt.** CI requires and verifies `screen-jpeg-linked.json` (`scope_context=display-encoder`) when the recipe includes `jpeg_alloc` (`ci_rtc_display_probe`), and requires its absence otherwise.
5. **Cross-recipe negative controls (`cross_negative_controls`).** CI evaluates each trimmed target's real build outputs against the other two targets' rules across all 6 pairs. Every pair must fail on component graphs, sources, headers, or ELF symbols rather than identity fields alone.
6. **Stage A negative controls (`stage_a_negative_controls`).** CI runs real root `idf.py reconfigure` on **18** invalid recipes: 6 D2 cases in `tests/product_compose/fixtures/invalid_recipes.json` and 12 `STAGE_A_CI_NEGATIVE_CASES`. Those 12 cases test module prerequisites, USB OTG/PSRAM/`esp32s3` chip limits, `IDF_TARGET` mismatches, and diagnostic priority, requiring exact root `CMakeLists.txt` errors.
7. **Worktree hygiene (`worktree_hygiene`).** CI inspects `git status --porcelain=v1 -z` and rejects any unexpected change outside regenerated `sdkconfig`, `recovery/sdkconfig`, `dependencies.lock` (`manifest_hash` only), and `firmware-ci-results/`.

## Keys and Outputs

Each run generates an ephemeral RSA-2048 private key under `$RUNNER_TEMP` with `0600` permissions and deletes it when leaving the signing scope. Uploaded artifact paths exclude `$RUNNER_TEMP`, and `verify-package` rejects any `.pem` or `.key` file containing a private-key header. Public `ota-public.pem` remains in each bundle for independent verification. CI never accepts production keys, opens serial ports, publishes releases, or flashes hardware.

Artifacts stay retained for 14 days. They include `identity.json`, `result.json`, `bigsmart-stage-b.json`, `negative-controls.json`, `worktree-hygiene.json`, per-target `*-trim-audit.json` and `*-symbols.txt`, logs, lock files, constraints, `sdkconfig` snapshots, and CMake metadata. They also include `build/rodakos.{elf,map}`, `recovery/build/rodakos_recovery.{elf,map}`, `build/screen-jpeg-preflight.json`, `build/screen-jpeg-linked.json`, `build/camera-teardown-linked.json`, `generated-board/`, `camera-generated/`, and both development bundles. On failure, CI writes `failure.json` and `failure-evidence.json`. Check `build.log` and `failure.json` first.

To verify an existing local development package alone, run:

```bash
python .github/workflows/scripts/firmware_ci.py verify-package /path/to/development-package
```

The `build` subcommand runs only inside an ephemeral GitHub Actions checkout so it cannot overwrite local builds. Use `build_rodakos.ps1` and `build_ota_bundle.ps1` locally. Production keys, wired migrations, power-cut tests, resource exhaustion, and soak gates remain tracked in [OTA release readiness](../ota-release-readiness.md).

## Espressif QEMU Boot and Stack Smoke Scope

Default builds keep `RODAKOS_QEMU_SMOKE=OFF` and exclude the smoke workload. Firmware CI and `flash_rodakos.ps1` reject normal images that contain `RODAKOS_QEMU_SMOKE_METRICS`. Follow the [host CI instructions for QEMU](host-ci.md#espressif-qemu-firmware-boot-and-stack-smoke) to install the tools. Use a separate worktree to build the ESP32-S3 target first and the optional ESP32-C3 target next. Generate the board configuration each time you switch boards. QEMU firmware skips Wi-Fi radio, RMT light strip, and BOOT button initialization. **Never flash a QEMU image to a device.**

After you build both headless targets with `RODAKOS_QEMU_SMOKE=ON`, rerun both tests in the same PowerShell session. For the S3 alone, omit `--optional-build-dir` and its argument. This option permits a skip only when the corresponding emulator is missing. You must still build the C3 image before you use this option.

```powershell
python tools/run_qemu_smoke.py `
    --build-dir build/qemu/rymcu_esp32s3_devkitc_1 `
    --optional-build-dir build/qemu/rymcu_esp32c3_devkitm_1
```

The [runner](../../tools/run_qemu_smoke.py) assembles a 4 MiB flash image in each build directory. Each target must initialize NVS and complete a sensor probe that reports `offline`. The test runs 100 rounds on `app_main` with separate `AppActorLoop` and `MqttCommandLedger` instances. It excludes end-to-end MQTT command processing.

Each run must report `heap_integrity=1`. Both `stack_min_free` and `actor_lowest_stack` must reach at least `1,536 B`. The firmware must print `RODAKOS_QEMU_SMOKE_PASS` on a separate line after the metrics. The runner returns a nonzero exit code on a timeout, panic, Guru Meditation error, watchdog event, or assertion failure. A `SKIP` result does not count as a pass.

Under the [roadmap](roadmap.md), QEMU checks 32-bit ABIs, `--gc-sections` link results, startup, event dispatch, and the FreeRTOS stack margin. Wi-Fi/TLS, I2S audio, GT911 touch, LCD DMA, and power loss still require hardware tests.

## 2026-10-07 Local Verification Scope

The workflow passed `actionlint` 1.7.7, YAML/Bash syntax checks, and Python AST parsing. Isolated fixtures verified board path normalization and absolute-path rejection. Read-only checks on existing local main and Recovery outputs verified partition capacities, normal flavor, board and voice ELF symbols, model span, and the four initial compiled overlays. Those checks neither rebuilt nor modified existing local artifacts.

Existing development package `20261007-010516` passed both the CI verifier and `tools/ota_security.py verify-package`. Flavor tampering and Recovery region tampering on temporary copies failed even after updating the merged image hash. Those checks verified the audit logic rather than a fresh Linux cold build, which awaited the first hosted Actions run.

## 2026-10-07 First Actions Failure and Fix

Candidate `38d79bb` ([Actions 37510590510](https://github.com/rymcu/rodakos/actions/runs/37510590510)) passed the ESP-IDF commit, version, and recommended Xtensa GCC checks, but cold component preparation failed at `espressif/dl_fft`. The initial check accepted only the trailing-slash Registry URL, whereas `dependencies.lock` holds both root URL spellings. That run stopped before building firmware.

The fix allowed only those two exact root strings while keeping source, version, and directory hash checks intact. Offline regressions were added before the build to test all 27 locked `service` entries and 21 malformed URL negatives. Both workflows passed `actionlint` again.

## 2026-10-07 Second Dependency Drift and Fix

Candidate `f72cb79` ([Actions 37512599635](https://github.com/rymcu/rodakos/actions/runs/37512599635)) passed Registry validation and compiled main and Recovery, but failed the dependency-graph gate. Cold re-solving upgraded `espressif/usb` from pinned `1.5.0` to `1.6.0`. The gate rejected that version drift before producing a verified package.

The fix added the 27 exact constraints via `IDF_COMPONENT_CONSTRAINT_FILES` and a pre-build graph check while keeping all provenance and full-graph comparisons. Six offline tests confirmed that the Component Manager 3.0.3 solver kept `espressif/usb` at `1.5.0` and rejected all 8 classes of version, hash, Registry, local-path, removal, edge, direct-dependency, and target mutations.

## 2026-10-07 Full Build and Artifact Review Passed

Candidate `9a093c57b8f3026c2f9e1c5523e4d600181593b1` ([Actions 37514192397](https://github.com/rymcu/rodakos/actions/runs/37514192397)) completed cold builds of the normal-flavor main application and Recovery and verified both development packages. The ESP-IDF commit and recommended GCC matched the pinned inputs. All 27 Registry directory hashes, the 30-entry dependency graph, Board Manager generation and linking, the 4 initial overlays, the voice model span, partition capacities, and flavor checks passed. The original and resolved locks differed only in `manifest_hash`, keeping `espressif/usb` at `1.5.0`.

Downloaded artifact `rodakos-development-firmware-9a093c57b8f3026c2f9e1c5523e4d600181593b1` (ID `11435973303`, 48,823,592 bytes, GitHub archive SHA-256 `63370d0bd560d54a632314fa18891074ba8afcdfba91b90a647b509dd3b515b9`) passed both `firmware_ci.py verify-package` and `tools/ota_security.py verify-package` again for `development-baseline` and `development-refresh`. Their bootloader, partition table, `otadata`, Recovery, and public key files matched byte for byte.

The main image was 7,095,392 bytes (SHA-256 `588f2f1d29c9d9a675d0f48d7e6a17c1e1d5568134eb2e7d4d4042ff8020d07a`) and Recovery was 338,592 bytes. Host tests for the same commit passed in [Actions 37514192380](https://github.com/rymcu/rodakos/actions/runs/37514192380). Those bundles used an ephemeral CI trust root and were never flashed to hardware, so they do not replace installed-Recovery compatibility, offline production signing, power-cut tests, or soak acceptance.
