# RodakOS Host Test CI

> [简体中文](../host-ci.md)

Current baseline (`main` `05ac48c`, Architecture V2.3 with Studio and voice AEC updates): [RodakOS host checks](../../.github/workflows/host-checks.yml) runs on every pull request, push to `main`, and manual `workflow_dispatch` trigger.

The workflow defines four jobs. `host` runs Debian 13 container ASan/UBSan/LSan tests, Ruff, contracts, and negative controls. `cjson-tsan` runs native Linux strict TSan, `host-gate` requires both Linux jobs, and `powershell` parses Windows PowerShell 7 syntax. GitHub Actions provide a regression signal rather than a delivery gate. Software acceptance relies on local runners, syntax checks, and source/log audits. Unavailable Actions never block delivery, while test failures and hardware gates stay separate.

Historical status (2026-10-14): `host-checks` failed after 2026-10-07 (`6666a3e`) on missing ESP-IDF sparse-checkout paths until `c91f608` and `f3f8405` fixed it ([Actions 38524039977](https://github.com/rymcu/rodakos/actions/runs/38524039977)). Dated records below belong only to their respective historical candidates. See the [release record](../ota-release-readiness.md#2026-10-07-mqtt-credential-client-replacement-025) for local 025 results and [#26](https://github.com/rymcu/rodakos/issues/26) for audited `main` and PR artifacts.

## Environment and Dependencies

- The `host` job runs on `ubuntu-24.04` inside `debian:13-slim` (`timeout-minutes: 65`). It installs Debian GCC/G++, CMake, Ninja, `libmbedtls-dev` (Mbed TLS 3.x), Python 3, `python3-venv`, `python3-cryptography`, and `zstd`. Container tags and Debian packages receive updates, so the job claims no bit-for-bit reproducibility and records actual tool versions in `identities.log`.
- An isolated virtual environment at `/opt/rodakos-host-python` pins `idf-component-manager==3.0.3` and `ruff==0.15.12`. CI helpers call `SolvedComponent`, `ComponentFetcher`, and directory-hash validation from that pinned manager version. Re-verify [prepare_host_dependencies.py](../../.github/workflows/scripts/prepare_host_dependencies.py) before upgrading the manager.
- The job runs `python3 tools/check_dependency_pins.py` first to verify all 21 single-owner managed pins, the board-layer GT911 pin, all 26 Registry package source types, and `dependencies.lock` parity. It then runs `prepare_host_dependencies.py` to fetch and hash-check the **9** host Registry packages: `espressif/cjson`, `espressif/esp-sr`, `espressif/esp_codec_dev`, `espressif/esp_cam_sensor`, `espressif/esp_sccb_intf`, `espressif/esp_video`, `espressif/esp_websocket_client`, `espressif/mqtt`, and `lvgl/lvgl`. Neither step modifies `dependencies.lock` or any `*idf_component.yml`.
- The main checkout uses `fetch-depth: 0` so negative controls can compile frozen baselines through `git show <commit>:<path>`. The component cache key hashes `dependencies.lock` and the helper script, and cached downloads still pass full directory hash verification. Build directories, generated overlays, and signing fixtures regenerate from scratch on every run.
- ESP-IDF `v6.0.2` (`7101770dc6db2667b3c477cc31365dd1acd6db4e`) uses a sparse checkout at `.host-idf` and initializes `.host-idf/components/heap/tlsf` for `mqtt_event_patch`. The sparse tree includes `esp_event`, `tcp_transport`, `esp_common`, `esp_driver_cam`, `esp_driver_dma`, `esp_driver_gpio`, `esp_hal_cam`, `esp_hw_support`, `xtensa`, `freertos`, `mbedtls`, `soc/esp32s3`, `.host-idf/tools/cmake`, `nvs_flash`, `esp_rom`, `protocomm` (`srp6a`), and `heap`. The host job installs no cross-compiler and builds no device firmware.
- The `cjson-tsan` job runs directly on native `ubuntu-24.04` (`timeout-minutes: 20`) because default container seccomp blocks `setarch -R` (`ADDR_NO_RANDOMIZE`), which strict TSan requires. The `host-gate` job (`if: always()`, `needs: [host, cjson-tsan]`) fails unless both Linux jobs succeed.
- Third-party Actions pin full reviewed commit SHAs, workflow permissions grant only `contents: read`, checkouts drop credentials, and pull requests never use `pull_request_target`. Inside the container, `pwd -P` resolves the live workspace path into `GITHUB_ENV`, and Git `safe.directory` trusts only the main repository and `.host-idf`.

## Check Coverage

### 1. Ruff Static Lint and `run_release_host_checks.sh`

Root [`ruff.toml`](../../ruff.toml) lints all repository Python files. It uses `extend-exclude` only for vendored, generated, and CI checkout paths, with no global `ignore` and no added `# noqa`. The [release host runner](../../tools/run_release_host_checks.sh) runs `ruff check --config ruff.toml .` (`ruff==0.15.12`) first and stops immediately on any lint error.

The `host` job runs `tools/run_release_host_checks.sh` with `RODAKOS_HOST_CHECK_SCOPE=container`. It builds and runs **55 CMake targets** under ASan/UBSan/LSan (`ASAN_OPTIONS=detect_leaks=1:halt_on_error=1`, `UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1`), alongside standalone `tests/apps_trimming`:

- **Shared-LVGL UI aggregate target (`ui_shared_lvgl`).** Links the **15 UI suites** that share `tests/home_ui/lv_conf.h`: `home_ui`, `smart_ui`, `calendar_ui`, `gyro_ui`, `messages_ui`, `music_ui`, `navigation_ui`, `system_info_ui`, `themes_ui`, `wol_ui`, `camera_ui`, `file_manager_ui`, `recorder_ui`, `assistant_ui`, and `remote_input`. One LVGL archive backs all 15 suites while checking that private fakes and `--wrap` symbol sets never interfere. Every suite also builds standalone, while `photos_ui` and `lodepng_decode` keep their own `lv_conf.h` builds.
- **Cloud, header-isolation, and Stage A/B gates (`mqtt_cloud_integration`, `display_service`, `env_display_node`, `user_app_actor`, `iot_sensor_kit`)**:
  - `mqtt_cloud_integration` covers voice token refresh, credential attachment, USB generations, persistence errors, legacy MQTT-only compatibility, and Battery Stage B injection (on, off, and guessed-zero negative control). It also runs `mqtt_cloud_header_isolation` (`rodakos_core ⊬ rodakos_cloud` and `rodakos_cloud ⊬ UI/media`), `mqtt_cloud_leaf_selection`, `mqtt_cloud_post_project_gate`, and `mqtt_cloud_fence_negative_controls`.
  - `display_service` covers frame allocation, lifecycle, retirement negative controls (`rodakos_display_retirement_negative_controls`), and the Stage A gate (`tests/display_service/run_stage_a_gate.py`). That gate evaluates unmodified root, `rodakos_ui`, and `rodakos_rtc` CMake rules under ESP-IDF 6.0.2 `component_get_requirements.cmake`.
  - `user_app_actor`, `env_display_node`, `iot_sensor_kit`, `task_retirement`, `system_work_queue`, and `resource_arbiter` cover modular AIoT `UserApp`, `AppActorLoop`, hybrid display nodes, and background arbitration.
  - **Standalone `tests/apps_trimming` suite.** Covers `rodakos_apps` CMake trimming, the `built_in_apps.cc` registration matrix, `app_features.h` compile-fail macro guards, trimmed `Settings`/`SystemInfo` LVGL screens, and `-Os --gc-sections` symbol collection. Run it standalone with CMake and CTest.
- **Checked overlays and subsystem suites.** Covers `app_model`, `ota_security`, `codec_volume`, `cjson_patch`, `mqtt_event_patch` (TLSF stack layout), `mqtt_volume_service`, `mqtt_dispatch`, `websocket_redirect_patch`, `serial_provisioning`, `setup_qr_decoder`, `camera_calibration`, `server_trust`, `server_trust_nvs_storage` (real `nvs_flash`), `lan_trust_setup`, and `wifi_adapter`. It also covers 9 voice wake/AEC/priority suites, file and recording suites, `camera_*`, `board_periph_lifecycle`, `dvp_deinit`, `dvp_rcc`, `aes_dma_cleanup`, `display_control_ack_service`, `light_service`, `appearance`, `screen_jpeg_allocator`, `lodepng_decode`, and `lunar_calendar`.
- **Voice negative controls.** Runs `tests/voice_volume_service/run_retirement_controls.py` (6 full-TU retirement mutations) and `tests/voice_volume_service/run_capture_controls.py` (5 capture mutations).
- **Static repository checks and 12 Python `unittest` groups.** Runs `tools/check_dependency_pins.py`, `tools/check_ui_glyphs.py`, and **12** `unittest` suites: `tests/ota_security`, `tests/codec_volume`, `tests/cjson_patch`, `tests/mqtt_event_patch`, `tests/websocket_redirect_patch`, `tests/camera_deinit_lifecycle`, `tests/voice_serial_tool`, `tests/camera_serial_tool`, `tests/product_compose`, `tests/cmake`, `tests/configurator`, and `tools/test_run_qemu_smoke.py`.

Checked source overlays invoke the production generators directly. Any upstream source, lock, manifest, or ESP-IDF file mismatch fails at configure time without editing `managed_components/`. See [dependency maintenance](dependency-maintenance.md).

### 2. Contract Validation, Board Generation, and JPEG Negative Controls

After `run_release_host_checks.sh` completes, the `host` job runs three extra gates:

- **Machine-readable contract validation.** Runs `python -I tools/check_aiot_contract.py` in an isolated venv (`jsonschema==4.23.0`, `PyYAML==6.0.2`, `cryptography==44.0.0`). It checks JSON Schema 2020-12 definitions, fixtures, OpenAPI/AsyncAPI `$ref` targets, OTA signatures, and public-text boundaries across `contracts/rodak-aiot/v1` and `contracts/rodak-realtime-voice/v1`.
- **Board generation regressions.** Runs `python -m unittest discover -s tests/board_generation -p 'test_*.py'` across YAML parsing, board amendments, partition tables, and path normalization for all 4 boards and declarative products.
- **Screen JPEG allocator negative controls.** Runs `python3 tests/screen_jpeg_allocator/run_negative.py --output "$RODAKOS_CHECKS/jpeg-negative"`. It verifies that all 5 allocator mutations (global boolean flag, scope bypass, internal SRAM fallback, missing `EncodeJpeg` scope, and missing `CaptureJpeg` scope) fail explicitly.

### 3. Native Linux cJSON Strict TSan and PowerShell Syntax Check

- **`cjson-tsan` job**: runs `tools/run_release_host_checks.sh` on native `ubuntu-24.04` with `RODAKOS_HOST_CHECK_SCOPE=cjson-tsan`, `setarch "$(uname -m)" -R`, and `TSAN_OPTIONS=halt_on_error=1:second_deadlock_stack=1`. It verifies through `ctest --show-only=json-v1` that `rodakos_cjson_patch` and `rodakos_cjson_upstream_race_negative` both register once, and checks JUnit XML output to confirm both ran and passed.
- **`powershell` job**: parses all Git-tracked `*.ps1` scripts (currently 10 scripts) with the PowerShell 7 AST parser on `windows-2025` without executing them. Syntax parsing does not test Windows serial drivers, Board Manager generation, or flashing.

Regardless of pass or fail, `host` uploads `rodakos-host-<SHA>` (identities, dependency logs, CTest logs, negative-control logs, and `production-sources.json`) with 14-day retention. `cjson-tsan` uploads `rodakos-cjson-tsan-<SHA>` as well. Inspect `<suite>.log` for configure or build errors and `Testing/Temporary/LastTest.log` for test failures. CI holds no serial ports, device credentials, or production keys, and its test fixtures never produce release firmware bundles.

## Local Reproduction

On native Linux or WSL Debian 13 with matching `managed_components/`, `ruff==0.15.12`, and ESP-IDF 6.0.2, run the full `all` scope. It covers 55 ASan/UBSan targets, strict TSan cJSON, 11 voice negative controls, and 12 Python `unittest` groups:

```bash
export RODAKOS_IDF_PATH=/path/to/esp-idf-v6.0.2
export UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1
bash tools/run_release_host_checks.sh "$HOME/.cache/rodakos-release"
```

Inside a container that blocks `setarch -R`, set `RODAKOS_HOST_CHECK_SCOPE=container` and run `RODAKOS_HOST_CHECK_SCOPE=cjson-tsan` separately on a native Linux host. On a fresh checkout, run `python3 tools/check_dependency_pins.py` and `python3 .github/workflows/scripts/prepare_host_dependencies.py` (supports `--destination` for isolated verification) inside a venv with `idf-component-manager==3.0.3` first. Then run the contract, board-generation, JPEG negative-control, and standalone `tests/apps_trimming` checks:

```bash
python3 -I tools/check_aiot_contract.py
python3 -m unittest discover -s tests/board_generation -p 'test_*.py'
python3 tests/screen_jpeg_allocator/run_negative.py --output "$HOME/.cache/rodakos-jpeg-negative" --idf-path "$RODAKOS_IDF_PATH"
cmake -S tests/apps_trimming -B "$HOME/.cache/rodakos-apps-trimming" -G Ninja -DCMAKE_BUILD_TYPE=Debug \
  '-DCMAKE_C_FLAGS=-fsanitize=address,undefined -fno-omit-frame-pointer' \
  '-DCMAKE_CXX_FLAGS=-fsanitize=address,undefined -fno-omit-frame-pointer'
cmake --build "$HOME/.cache/rodakos-apps-trimming" -j 6
ASAN_OPTIONS=detect_leaks=1:halt_on_error=1 ctest --test-dir "$HOME/.cache/rodakos-apps-trimming" --output-on-failure
```

### 2026-10-07 Local Verification

From an LF archive snapshot of `0ef848f`, WSL Debian 13 passed the release runner and five supplementary checks. All 26 CMake projects, 30 CTest targets, and 40 Python tests at that baseline passed under ASan/UBSan with leak detection. The workflow passed `actionlint` 1.7.7 and YAML/Bash checks, and all 11 tracked PowerShell scripts at that commit passed PowerShell 7.6.5 parsing.

Component Manager 3.0.3 downloaded and verified the 6 required components in an isolated cold cache, and a tampered cJSON copy failed directory hash verification. When exporting snapshots from Windows, use `git -c core.autocrlf=false archive` so LF certificate fixtures do not convert to CRLF.

### 2026-10-07 First Actions Failure and Fix

Candidate `897bcce` ([Actions 37506516770](https://github.com/rymcu/rodakos/actions/runs/37506516770)) passed the PowerShell job, but the Linux container job exited with Git code `128` (`dubious ownership`) while recording source identities. Job-level `github.workspace` also expanded to host `/home/runner/work/rodakos/rodakos` instead of container `/__w/rodakos/rodakos`.

The fix resolved paths at runtime through `pwd -P` into `GITHUB_ENV`, registered exact `safe.directory` entries for the repository and `.host-idf` only, and switched artifact uploads to workspace-relative paths.

### 2026-10-07 Post-Fix Actions Pass

Candidate `ed63790ec628724711e93db260521292992b2e31` ([Actions 37507174582](https://github.com/rymcu/rodakos/actions/runs/37507174582)) passed both the Linux host and PowerShell jobs for that commit baseline. Candidate `38d79bb` ([Actions 37510590660](https://github.com/rymcu/rodakos/actions/runs/37510590660)) subsequently passed both jobs as well, covering numeric routing, Wi-Fi recovery, and WebSocket redirect rejection.

### 2026-10-07 Authority v3 Candidate and Artifact Review

Candidate `9a093c57b8f3026c2f9e1c5523e4d600181593b1` ([Actions 37514192380](https://github.com/rymcu/rodakos/actions/runs/37514192380)) passed all jobs with matching source and ESP-IDF identities. All 29 CMake projects, 41 CTest targets, 767 harness cases, and 52 Python tests at that baseline passed under ASan/UBSan with leak detection. Those runs included 29 authority v3 `server_trust` cases and 6 real-SDK `server_trust_nvs_storage` cases.

Downloaded artifact `rodakos-host-9a093c57b8f3026c2f9e1c5523e4d600181593b1` (ID `11436647432`, 86,906 bytes, GitHub archive SHA-256 `f9c6d0806371d42bd8b4eaebf20e72ac1160a0dbebde3cc073f7f7fa92d8e091`) matched its recorded identity. For the paired firmware build and bundle audit on the same commit, see [firmware CI](firmware-ci.md#2026-10-07-full-build-and-artifact-review-passed).

## Espressif QEMU Firmware Boot and Stack Smoke

Host CI runs the [runner unit tests](../../tools/test_run_qemu_smoke.py). Run the [QEMU smoke test](../../tools/run_qemu_smoke.py) separately to check 32-bit firmware startup and the FreeRTOS stack margin.

### Build and run the ESP32-S3 target

Use a separate Git worktree for the current commit. Board Manager can change the root `sdkconfig` and rewrites shared files in `components/gen_bmgr_codes/`. Build one board at a time in each worktree. QEMU firmware skips Wi-Fi radio, RMT light strip, and BOOT button initialization. **Never flash a QEMU image to a device.**

Install ESP-IDF 6.0.2. Open a new PowerShell session at the repository root. The function below generates the board configuration for each target. The `-B` option alone cannot select a board.

```powershell
git worktree add --detach ../rodakos-qemu HEAD
if ($LASTEXITCODE -ne 0) { throw "Cannot create the QEMU worktree" }
Set-Location -LiteralPath ../rodakos-qemu -ErrorAction Stop
. .\activate_idf.ps1 -Version v6.0.2
python "$env:IDF_PATH/tools/idf_tools.py" install qemu-xtensa

function Invoke-RodakQemuBuild([string]$board) {
    .\generate_board_config.ps1 -Board $board -BuildDir "build/qemu/$board"
    $dir = (Resolve-Path -LiteralPath "build/qemu/$board").Path.Replace('\', '/')
    idf.py -B $dir `
        -D "SDKCONFIG=$dir/sdkconfig" `
        -D "RODAKOS_DEPENDENCIES_LOCK=$dir/dependencies.lock" `
        -D RODAKOS_QEMU_SMOKE=ON -D RODAKOS_QEMU_SMOKE_FAULT= reconfigure build
    if ($LASTEXITCODE -ne 0) { throw "QEMU build failed for $board" }
}

Invoke-RodakQemuBuild rymcu_esp32s3_devkitc_1
python tools/run_qemu_smoke.py --build-dir build/qemu/rymcu_esp32s3_devkitc_1
```

### Optional ESP32-C3 test

The C3 runner defaults to `-icount shift=3,align=off,sleep=off`. The guest clock advances by instruction count to reduce the effects of host scheduling jitter during boot. The timeout still uses host elapsed time.

Run these commands in the same session. The function generates separate `sdkconfig` and `dependencies.lock` files for the C3. Each board retains its image under `build/qemu/<board>/`.

```powershell
python "$env:IDF_PATH/tools/idf_tools.py" install qemu-riscv32
Invoke-RodakQemuBuild rymcu_esp32c3_devkitm_1
python tools/run_qemu_smoke.py --build-dir build/qemu/rymcu_esp32c3_devkitm_1
```

### Acceptance criteria and negative controls

The runner assembles a 4 MiB flash image from `flasher_args.json` and `partition-table.bin`. Inspect `qemu_smoke_serial.log` and `qemu_smoke_report.json` in the build directory. A successful run requires exit code `0` and all of the following results.

- The firmware initializes NVS. SensorHub completes at least one probe and reports `sensor_sequence > 0` and `sensor_offline=1`.
- The test runs 100 rounds on `app_main` with separate `AppActorLoop` and `MqttCommandLedger` instances. Each round checks the `busy` receipt for a full queue, `in-flight` replay, and atomic signal coalescing. The `busy_rejections`, `inflight_replays`, and `coalesced_batches` counters must each equal `100`. Each round must trigger one runtime dispatch through `SignalUserBits`, so `runtime_coalesced` must also equal `100`.
- `heap_caps_check_integrity_all(true)` succeeds. The firmware must report `stack_min_free` for `app_main` and `actor_lowest_stack` separately. Both values measure the same task stack and must each reach at least `1,536 B`. Earlier health logs cannot supply missing metrics.
- The firmware prints one `RODAKOS_QEMU_SMOKE_METRICS` line. It then prints `RODAKOS_QEMU_SMOKE_PASS` on a separate line.

Use `--inject-fault` to test one fault per run. This example simulates an incomplete sensor probe.

```powershell
python tools/run_qemu_smoke.py --build-dir build/qemu/rymcu_esp32s3_devkitc_1 `
    --inject-fault sensor_unprobed
```

Repeat with `sensor_not_started`, `low_stack`, `assert_fail`, and `infinite_loop`. All five controls must return a nonzero exit code. Check the failure reason after each run. The next run overwrites the default report and serial log. You can also set `RODAKOS_QEMU_SMOKE_FAULT` at build time.

This test covers 32-bit ABIs, `--gc-sections` link results, startup, and event dispatch. It excludes end-to-end MQTT command processing. The [roadmap](roadmap.md) still requires hardware tests for Wi-Fi/TLS, I2S audio, GT911 touch, LCD DMA, and power loss.

## Current Local Verification and Release Scope

See [firmware CI](firmware-ci.md) for the standalone ESP-IDF container pipeline and development-bundle boundaries across BigSmart, Recovery, 4 MiB headless boards, declarative products, and CI probes. Host dependency bootstrap fetches the 9 Registry packages above while `tools/check_dependency_pins.py` enforces all 21 single-owner managed pins and 26 Registry package sources.

Newer candidates continue to record source identities and local host, PowerShell syntax, and firmware build results. PR Actions badges and branch protection rules are not required as delivery gates. Passing host tests never closes physical power-cut, device resource-exhaustion, acoustic, roaming, or soak gates in [OTA release readiness](../ota-release-readiness.md).
