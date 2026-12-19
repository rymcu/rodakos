# RodakOS Firmware Build And Flash

This guide explains how to build RodakOS for supported boards and products, flash firmware, and check serial logs.

## Supported Targets And Partition Layouts

RodakOS builds two partition layouts under ESP-IDF 6.0.2:

| Target | Class | Chip & Toolchain | Flash Layout | Default Build Directory |
| --- | --- | --- | --- | --- |
| `rymcu_bigsmart` | Flagship board (`board.json`) | `esp32s3` (`xtensa-esp32s3-elf-gcc`) | 16 MiB Recovery (`partitions_16m.csv`) | `build/` (or `build/rymcu_bigsmart/` with `-Isolated`) |
| `rymcu_esp32_devkitc` | Headless board (`board.json`) | `esp32` (`xtensa-esp32-elf-gcc`) | 4 MiB Direct A/B (`partitions_4m_ab.csv`) | `build/` (use `-Isolated` for `build/<board>/`) |
| `rymcu_esp32c3_devkitm_1` | Headless board (`board.json`) | `esp32c3` (`riscv32-esp-elf-gcc`) | 4 MiB Direct A/B (`partitions_4m_ab.csv`) | `build/` (use `-Isolated` for `build/<board>/`) |
| `rymcu_esp32s3_devkitc_1` | Headless board (`board.json`) | `esp32s3` (`xtensa-esp32s3-elf-gcc`) | 4 MiB Direct A/B (`partitions_4m_ab.csv`) | `build/` (use `-Isolated` for `build/<board>/`) |
| `esp32s3_devkitc_psram_node` | Declarative product (`products/*/product.json`) | `esp32s3` (`xtensa-esp32s3-elf-gcc`) | 4 MiB Direct A/B (`partitions_4m_ab.csv`) | `build/esp32s3_devkitc_psram_node/` (always isolated) |
| `esp32_oled_button_node` | OLED and button product | `esp32` (`xtensa-esp32-elf-gcc`) | 4 MiB Direct A/B (`partitions_4m_ab.csv`) | `build/esp32_oled_button_node/` (isolated) |
| `env_display_node` | Declarative hybrid product (`products/*/product.json`) | `esp32s3` (`xtensa-esp32s3-elf-gcc`) | 4 MiB Direct A/B (`partitions_4m_ab.csv`) | `build/env_display_node/` (always isolated) |

Layout comparison:

- **16 MiB Recovery (`partitions_16m.csv`, BigSmart)**: reserves immutable `recovery` (`factory`, `0x20000`, `0x280000`, 2.5 MiB) and isolated `ota_state` (`0x12000`, `0x6000`). It also reserves one `app` slot (`ota_0`, `0x2a0000`, `0xd50000`, 13.3125 MiB). Package and flash this layout with `build_ota_bundle.ps1` and `flash_and_test.ps1`. Do not run root `idf.py flash` or `idf.py app-flash` on this layout.
- **4 MiB Direct A/B (`partitions_4m_ab.csv`, headless boards and 4 MiB products)**: reserves `nvs` (`0x9000`, `0x6000`), `otadata` (`0xf000`, `0x2000`), and `phy_init` (`0x11000`, `0x1000`). It also reserves symmetric `ota_0` (`0x20000`, `0x1d0000`, 1,900,544 B), `ota_1` (`0x1f0000`, `0x1d0000`, 1,900,544 B), and `coredump` (`0x3c0000`, `0x10000`). Direct A/B OTA uploads `build/<target>/rodakos.bin`.

## Environment

- Project path: `D:\workspace\rodakos`
- Default flagship target: `rymcu_bigsmart` (`esp32s3`, 16 MiB flash, default port `COM3`)
- Baseline toolchain: ESP-IDF 6.0.2 with its recommended Xtensa and RISC-V GCC toolchains from `tools/tools.json`

Activate the project-local script once per PowerShell session:

```powershell
. .\activate_idf.ps1                 # prefer the installed 6.0.2 baseline
. .\activate_idf.ps1 -Version v6.0.2 # pin the baseline explicitly
. .\activate_idf.ps1 -List           # show what's installed
```

The activator scans `C:\esp\<vX.Y.Z>\esp-idf\`, reads `C:\Espressif\tools\eim_idf.json`, and falls back to `$env:IDF_PATH`. It selects tool versions from the chosen IDF `tools/tools.json`. After activation, `idf.py` is on `PATH` and `$env:IDF_PATH` points to ESP-IDF 6.0.2. The project scripts (`build_rodakos.ps1`, `generate_board_config.ps1`, `build_ota_bundle.ps1`, `flash_and_test.ps1`, `flash_rodakos.ps1`) then work directly without the official Microsoft `*PowerShell_profile.ps1`.

Check the environment:

```powershell
echo $env:IDF_PATH
idf.py --version
```

Owning component manifests (`components/*/idf_component.yml` and `rodakos_modules/*/idf_component.yml`) hold 22 single-owner managed pins enforced by `tools/check_dependency_pins.py`. Keep `dependencies.lock` under review as the authoritative resolved graph. Make dependency upgrades explicitly, never as a side effect of board generation.
The root CMake build generates checked build-copy overlays for pinned components after dependency resolution. Each generator checks source provenance and rejects unreviewed dependency drift. Do not patch `managed_components/` manually. See [dependency maintenance](dependency-maintenance.md).

## First Build, Multi-Board, And Product Builds

Build the default flagship BigSmart target in `build/`:

```powershell
cd D:\workspace\rodakos
. .\activate_idf.ps1
.\build_rodakos.ps1
```

Build a 4 MiB headless board in an isolated `build/<board>/` directory:

```powershell
.\build_rodakos.ps1 -Board rymcu_esp32_devkitc -Isolated
.\build_rodakos.ps1 -Board rymcu_esp32c3_devkitm_1 -Isolated
.\build_rodakos.ps1 -Board rymcu_esp32s3_devkitc_1 -Isolated
```

Build a declarative product in its isolated `build/<product>/` directory:

```powershell
.\build_rodakos.ps1 -Product esp32s3_devkitc_psram_node
.\build_rodakos.ps1 -Product env_display_node
.\build_rodakos.ps1 -Product esp32_oled_button_node
```

Use `-Isolated` for a board build or `-Product` for a product build. Each target gets its own
`sdkconfig` and `dependencies.lock` in `build/<target>/`. Use `-BuildDir` to choose another
isolated directory. The root `dependencies.lock` stays unchanged.

**Save local changes to the root `sdkconfig` before switching boards.** Board Manager can move
that file to `components/gen_bmgr_codes/sdkconfig.bmgr_board.old`. Later generation can clear
that shared directory. Build one target at a time in each checkout.

Each clean build removes its output directory first. The default BigSmart build clears all
of `build/`, including other targets under it. Use `-Board rymcu_bigsmart -Isolated` to keep
those outputs. Pass `-BuildDir build/rymcu_bigsmart` to `build_ota_bundle.ps1`,
`flash_and_test.ps1`, or `flash_rodakos.ps1` when packaging or flashing an isolated BigSmart build.

The build script runs five steps:

1. Check the ESP-IDF 6.0.2 environment, target compiler, partition file, and required defaults.
2. Clear the target build directory.
3. Run `generate_board_config.ps1` for Board Manager generation, path normalization, and reconfiguration.
4. Check `components/gen_bmgr_codes/CMakeLists.txt` and `<buildDir>/rodakos_selected_board.cmake`.
5. Run `idf.py build` for the selected target.

### Board Manager Generation And Protection Diagnostics

`generate_board_config.ps1` accepts `-Board`, `-Product`, `-Amend`, `-ValidateOnly`, `-BuildDir`, and `-Isolated`.

- With `-Product`, the script reads `products/<product>/product.json` and loads its `board`, optional `amend_dir`, and optional `sdkconfig_defaults_user`.
- With `-Amend <dir>` (or `amend_dir`), the script requires `<dir>/board_amend.yaml` and hashes every file in that directory with SHA-256 (`RODAKOS_AMEND_HASH`, or `none`). It then passes `-a <amendDir>` to `idf.py bmgr`.
- Before regeneration, a read-only protection diagnostic ("Board Manager guard") checks eight recorded fields across three sources. It checks `rodakos_selected_board.cmake` (`RODAKOS_BOARD`, `RODAKOS_AMEND_HASH`, `RODAKOS_PRODUCT`), `sdkconfig` (`CONFIG_ESP_BOARD_NAME`, `CONFIG_IDF_TARGET`, `CONFIG_PARTITION_TABLE_CUSTOM_FILENAME`), and `components/gen_bmgr_codes/` (`gen_board_info.c` board name and `.rodakos_amend_hash`).
- If any recorded value differs from the selected target, the script prints `Board Manager guard: <field> recorded '<old>', selected '<new>'`. It then clears the stale generated board directory or build directory before running Board Manager.
- Run `.\generate_board_config.ps1 -Board <board> -ValidateOnly` (or `-Product <product> -ValidateOnly`) to check board metadata, defaults, and amendment paths without changing files or activating ESP-IDF.

Manual equivalent for BigSmart:

```powershell
cd D:\workspace\rodakos
. .\activate_idf.ps1
.\generate_board_config.ps1
idf.py build
```

For an isolated 4 MiB board or product, pass the same `-B`, `-DSDKCONFIG`, `-DRODAKOS_DEPENDENCIES_LOCK`, and `-DRODAKOS_PRODUCT` flags to `idf.py` that `generate_board_config.ps1` prints and writes to `build/<target>/rodakos_selected_board.cmake`.

## Daily Build

For ordinary BigSmart app or service changes after board generation:

```powershell
cd D:\workspace\rodakos
. .\activate_idf.ps1
idf.py build
```

This builds the main `ota_0` application in `build/`. It is not a safe first-flash command for the 16 MiB Recovery partition layout.

For incremental rebuilds of an isolated 4 MiB product:

```powershell
idf.py -B build/env_display_node `
  -DSDKCONFIG=build/env_display_node/sdkconfig `
  -DRODAKOS_DEPENDENCIES_LOCK=build/env_display_node/dependencies.lock `
  -DRODAKOS_PRODUCT=env_display_node build
```

Flash the 4 MiB Direct A/B target over USB or UART immediately after the build.
If you built another target in between, run `build_rodakos.ps1` again for the intended target.
The flash command can rebuild sources from the shared Board Manager directory.

```powershell
idf.py -B build/env_display_node -p COM7 flash monitor
```

## Recovery And OTA Package (BigSmart 16 MiB)

Activate ESP-IDF 6.0.2, then build both images and create the handoff package with the signing
arguments below.

Signed packaging requires explicit private/public keys, a Rodak task, and the exact compiled
application version. This form signs on the build host and is for development keys only. Private
key material never enters the firmware or package:

```powershell
.\build_ota_bundle.ps1 `
  -SigningKeyPath C:\secure\ota-dev-private.pem `
  -VerificationKeyPath C:\secure\ota-dev-public.pem `
  -SigningTaskNo ota-20260928-001 `
  -SigningVersion 0.1.7 -DevelopmentPackage
```

For the production root, the private key stays on an offline host: package with
`-OfflineSigning` and the public key only, then sign and attach as described in
[production signing](production-signing.md).

Use `-DevelopmentPackage` for isolated test keys. To flash those packages, you must also give
`-AllowDevelopmentPackage`. Neither switch bypasses signature or Recovery trust-anchor checks.
The main application and Recovery both receive the public key through CMake. `-SkipBuild` still
checks the compiled fingerprints and refuses mismatched or unconfigured images. The manifest
endpoint must return `manifestVersion: 2`, `signatureType`, and `signatureValue` along with the
unchanged OTA task fields. Existing unsigned packages cannot be reused as signed Recovery baselines.

The packaging script always regenerates the Board Manager component before building so a stale
gitignored generated component cannot enter a release package.

Use the generated merged image for the first wired migration. Normal Rodak OTA releases upload only
the generated `rodakos.bin`, never the merged flash image.

Root `idf.py flash` and `idf.py app-flash` are unsafe for this layout because they select the small
factory partition. See [Rodak MQTT and SD Recovery OTA](mqtt-ota-sd-recovery.md).

### Three-page Home hardware gate

In these commands, `$signing` is a PowerShell hashtable containing the four signing arguments
shown above, with a new task number and the compiled version for this test build.

The production-off `RODAKOS_HOME_HARDWARE_TEST_POPULATION` CMake option adds isolated test tiles
until Home has 25 visible apps. It uses the separate `home_hwtest` NVS namespace, so Arrange tests
do not change the production `home/layout` value. The packaging script marks test packages in `manifest.json`, and
`flash_and_test.ps1` refuses them unless you pass `-AllowHomeHardwareTestPopulation`.

```powershell
idf.py -DRODAKOS_HOME_HARDWARE_TEST_POPULATION=ON reconfigure
idf.py build
.\build_ota_bundle.ps1 @signing -SkipBuild `
  -ImmutableRecoveryPackage .\build\packages\ota\<verified-package> `
  -AllowHomeHardwareTestPopulation
.\flash_and_test.ps1 -Port COM3 -VerifyOnly -AllowHomeHardwareTestPopulation
.\flash_and_test.ps1 -Port COM3 -NoMonitor -AllowHomeHardwareTestPopulation
```

After the gate, restore and rebuild the production flavor before leaving the device in normal use:

```powershell
idf.py -DRODAKOS_HOME_HARDWARE_TEST_POPULATION=OFF reconfigure
idf.py build
.\build_ota_bundle.ps1 @signing -SkipBuild `
  -ImmutableRecoveryPackage .\build\packages\ota\<verified-package>
.\flash_and_test.ps1 -Port COM3 -VerifyOnly
.\flash_and_test.ps1 -Port COM3 -NoMonitor
```

## Flash And Monitor (BigSmart 16 MiB)

The examples in this section assume a standard signed package. For the development package above,
add `-AllowDevelopmentPackage` to each `flash_and_test.ps1` command, including `-VerifyOnly`.

Before changing device state, check whether the installed partition table and immutable Recovery
match the latest package:

```powershell
.\flash_and_test.ps1 -Port COM3 -VerifyOnly
```

This mode reads and hashes both regions, writes nothing, resets the device, and exits. A mismatch
requires the explicit first-migration `-Erase` path below.

```powershell
cd D:\workspace\rodakos
. .\activate_idf.ps1
.\flash_and_test.ps1
```

The default path targets a device that already has the current Recovery layout. It reads and
checks the installed partition table and immutable Recovery, then writes only the packaged
`ota_data_initial.bin` at `0xF000` and `rodakos.bin` at `0x2A0000`. It does not touch default NVS,
the isolated OTA journal, Recovery, or coredump.

For the first Recovery-layout migration, explicitly erase and write the complete 16 MiB image:

```powershell
.\flash_and_test.ps1 -Port COM3 -Erase -NoMonitor
```

Both paths flash with `--after no-reset`, open one serial connection before releasing reset, and
check the Recovery-to-main handoff. The script starts the interactive monitor only after all boot
health markers and the local OTA confirmation marker appear. A failure or timeout exits
nonzero without causing a second reset.

For automated checks without an interactive monitor:

```powershell
.\flash_and_test.ps1 -Port COM3 -NoMonitor
```

`-CaptureSeconds` changes the first-boot timeout. Its default is 45 seconds.

Choose another port:

```powershell
.\flash_and_test.ps1 -Port COM5
```

After a checked boot, attach the ESP-IDF monitor without resetting the device:

```powershell
idf.py -p COM3 monitor --no-reset
```

Exit monitor with:

```text
Ctrl+]
```

## Expected Boot Signals (BigSmart)

Healthy BigSmart boot logs should include messages like:

```text
RodakOS: Starting RodakOS with Board Manager HAL
Board manager initialized
Touch input registered with cached polling
LVGL port initialized
BacklightAdapter: Backlight adapter initialized
Audio services ready - focus, assistant, and playback open codec on demand
Web file system ready - start from Settings when needed
Camera service ready - camera opens on demand
PhoneSystem: Starting Phone OS
HomeApp: Phone desktop ready with N apps
OtaUpdate: Local boot confirmation complete
RodakOS: RodakOS started successfully
```

`N` depends on which apps `rodakos_modules/rodakos_apps/apps/built_in_apps.cc` registers.

## Firmware Artifacts

After a successful BigSmart build in `build/` (or an isolated build in `build/<target>/`):

- `build\bootloader\bootloader.bin`
- `build\partition_table\partition-table.bin`
- `build\rodakos.bin`
- `build\rodakos.elf`

Historical signed device package `20261001-234748` contains a 6,897,584-byte main image
(about 6.58 MiB). See [appearance verification](appearance-verification.md). [OTA release
readiness](ota-release-readiness.md) records the current source, package identities, and
deployment evidence. A later local build has its own size and hash
and does not replace an earlier device observation. The BigSmart `ota_0` partition is 13.3125 MiB,
and its Recovery image must fit the 2.5 MiB `factory` partition. Each 4 MiB Direct A/B target must
fit its 1,900,544-byte (`0x1d0000`) `ota_0` and `ota_1` slots.

## Unified Cross-Layout Safe Flash (`flash_rodakos.ps1`)

For isolated Studio builds (`build/<board>/`, `build/<product>/`, `build/studio_<id>/`) and Direct
A/B boards/products (`partitions_4m_ab.csv`, `partitions_8m_ab.csv`, `partitions_16m_ab.csv`), use
`flash_rodakos.ps1` (also invoked by `rodakos_studio.ps1`):

```powershell
# Smart NVS-preserving incremental flash + first-boot verification (Direct A/B or migrated BigSmart):
.\flash_rodakos.ps1 -BuildDir build/env_display_node -Port COM8 -Mode PreserveNvs -VerifyBoot
.\flash_rodakos.ps1 -BuildDir build/rymcu_bigsmart -Port COM6 -Mode PreserveNvs -VerifyBoot

# Fast app-slot-only refresh (requires device bootloader + partition table to match already):
.\flash_rodakos.ps1 -Product env_display_node -Port COM8 -Mode AppOnly -VerifyBoot

# Package isolated BigSmart build with dev keys and run flash_and_test.ps1 guarded refresh:
.\flash_rodakos.ps1 -BuildDir build/rymcu_bigsmart -Port COM6 -Mode SignedBundle -DevelopmentPackage
```

`flash_rodakos.ps1` inspects `<BuildDir>/partition_table/partition-table.bin` with `parttool.py` so
`partitions_16m.csv` builds write `rodakos.bin` only to `0x2a0000` (`app` / `ota_0`, never `0x20000`
`recovery`) after verifying the installed partition table and Recovery header, while Direct A/B
builds skip `0x9000` (`nvs`) and automatically omit redundant Bootloader/partition-table writes when
the device already matches. With `-Erase`, it backs up `0x9000` NVS to `build/device-backup/` before
erasing.

## Direct Esptool Flash

For the legacy single-image layout, `idf.py -p COM3 flash` was sufficient. The first Recovery-layout
migration uses the merged package generated above:

```powershell
python -m esptool --chip esp32s3 -p COM3 -b 460800 `
  --before default-reset --after hard-reset write-flash `
  0x0 build\packages\ota\<timestamp>\rodakos_sd_recovery_merged.bin
```

On an already migrated device, the equivalent settings-preserving refresh writes only the OTA
selector and main slot after checking the installed partition table and Recovery. Prefer
`flash_and_test.ps1` because it runs those checks and captures the complete first boot.

## Resetting Device State

To clear NVS settings, WiFi credentials, and OTA state, erase and restore the complete merged
image:

```powershell
.\flash_and_test.ps1 -Port COM3 -Erase
```

Use this only when you intentionally want to reset device state.

## Common Problems

See [TROUBLESHOOTING.md](../TROUBLESHOOTING.md) for Board Manager recovery, toolchain checks,
partition errors, touch polling notes, SD card errors, and runtime diagnostics.
