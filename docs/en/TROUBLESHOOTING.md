# RodakOS Troubleshooting

[简体中文](../../TROUBLESHOOTING.md)

This guide collects current build, flash, and runtime fixes in one place. It consolidates earlier migration notes, quick-fix cards, and touch or toolchain reports.

## ESP-IDF Environment Missing

Symptom:

```text
idf.py: command not found
```

Fix:

Run the project-local activator from the repository root, then verify the shell environment:

```powershell
cd D:\workspace\rodakos
. .\activate_idf.ps1
echo $env:IDF_PATH
idf.py --version
```

If multiple ESP-IDF versions are installed, list them and select `v6.0.2` explicitly:

```powershell
. .\activate_idf.ps1 -List
. .\activate_idf.ps1 -Version v6.0.2
```

## Board "rymcu_bigsmart" Not Found

Symptom:

```text
Board "rymcu_bigsmart" not found
```

Cause: Board Manager generation is missing, stale, or ran without the project board-extension path.

Fix:

```powershell
. .\activate_idf.ps1 -Version v6.0.2
.\generate_board_config.ps1
idf.py build
```

For another board or declarative product, pass `-Board <board>`, `-Product <product>`, or `-Amend <dir>` (containing `board_amend.yaml`).

## Generated Paths Point to managed_components

Symptoms include `override_path` errors or CMake failing to locate `setup_device.c`.

Cause: the gitignored `components/gen_bmgr_codes/` directory predates the current local Board Manager or ESP-IDF 6.0.2 baseline.

Fix:

```powershell
. .\activate_idf.ps1 -Version v6.0.2
.\generate_board_config.ps1
idf.py build
```

Inspect these generated files if needed:

- `components/gen_bmgr_codes/idf_component.yml`
- `components/gen_bmgr_codes/CMakeLists.txt`

The generated CMake dependency must name `rodakos_hal_boards`. Local driver paths must resolve inside `components/rodakos_hal_boards/boards/rymcu/rymcu_bigsmart/`. The next generation pass overwrites manual edits inside `components/gen_bmgr_codes/`. Do not restore the removed upstream board collection to satisfy a stale generated file.

## Stage A or Post-Project CMake Configure Failure

Symptoms include:

```text
Unknown RodakOS Stage A feature '<x>'
RodakOS Stage A feature '<x>' requires 'ui'
Stage A violation on board '...': disabled feature '...' still pulled component '...'
Post-project violation on ...: capability '...' requires ...
```

Cause: Architecture V2.1 through V2.3 enforces fail-closed Stage A feature rules and post-`project()` Stage B rules during CMake configure. `appearance` and `motion` are independent Stage A features separate from `ui`. Declarative products reject a command-line `-DRODAKOS_FEATURES` list that differs from `product.json`. When a product claims `battery=true`, CMake checks `CONFIG_ESP_BOARD_PERIPH_ADC_SUPPORT=y` and `CONFIG_RODAKOS_BATTERY_ADC=y`. It also checks `amend_dir/board_amend.yaml` confinement, `.rodakos_amend_hash`, and a oneshot `adc_battery_voltage` (`type=adc`, `role=oneshot`) in `gen_board_metadata.yaml`.

Fix:

- Check the 12 valid Stage A feature names and prerequisites in [Architecture V2 blueprint](architecture-v2-blueprint.md).
- Edit `products/<product>/product.json` (or use `rodakos_studio.ps1`) instead of overriding `RODAKOS_FEATURES` on the command line.
- Re-run `.\generate_board_config.ps1` (with `-Product <product>` for products) when `components/gen_bmgr_codes/` or `.rodakos_amend_hash` is stale.

## Missing partitions_16m.csv

Symptom:

```text
FileNotFoundError: partitions_16m.csv
```

Fix: keep `partitions_16m.csv` in the repository root. The 16 MiB BigSmart layout is:

```csv
# Name,    Type, SubType, Offset,   Size,     Flags
nvs,       data, nvs,     0x9000,   0x6000,
otadata,   data, ota,     0xf000,   0x2000,
phy_init,  data, phy,     0x11000,  0x1000,
ota_state, data, nvs,     0x12000,  0x6000,
recovery,  app,  factory, 0x20000,  0x280000,
app,       app,  ota_0,   0x2a0000, 0xd50000,
coredump,  data, coredump,0xff0000, 0x10000,
```

Headless 4 MiB boards and declarative products default to `partitions_4m_ab.csv` in the repository root (`partitions_8m_ab.csv` and `partitions_16m_ab.csv` support larger Direct A/B modules).

## Partition Table Exceeds 16MB

Symptom:

```text
Partitions table occupies ... which does not fit in configured flash size 16MB
```

Fix: write exact hexadecimal byte sizes rather than shorthand `1M` or `15M`. The Recovery partition is `2.5 MiB` (`0x280000`), and the main `ota_0` partition is `13.3125 MiB` (`0xd50000`).

## Recovery Rejects the Main Image or the Screen Stays Blank

Symptoms include:

```text
RodakRecovery: Bootloader rejected the main image; refusing an automatic retry
PhoneAppRegistry: App identity 'voice' conflicts between 'recorder' and 'assistant'
PhoneSystem: App registry validation failed
RodakOS: PhoneSystem start failed
```

An `ESP_OTA_IMG_ABORTED` state means the main image entered its first `PENDING_VERIFY` boot and reset before `OtaUpdateService::ConfirmRunningImage()` finished. It does not by itself prove corrupt bytes in `ota_0`. A blank screen can also occur when LVGL starts, then Registry, Shell, or Home initialization fails before building desktop widgets.

When Registry validation fails, inspect the preceding `PhoneAppRegistry` line. The registry normalizes and checks app IDs, titles, and aliases globally, and stops Home on any collision. An earlier Recorder/Assistant blank-screen bug occurred because both descriptors claimed the `voice` alias. Recorder now uses recording-specific aliases while Assistant keeps `voice`. Clearing NVS cannot fix a compile-time descriptor collision, so rebuild and flash updated firmware.

Build a fresh package and run the guarded refresh flow on a device that already has the Recovery layout:

```powershell
. .\activate_idf.ps1 -Version v6.0.2
.\build_ota_bundle.ps1 `
  -SigningKeyPath C:\secure\ota-dev-private.pem `
  -VerificationKeyPath C:\secure\ota-dev-public.pem `
  -SigningTaskNo <new-rodak-task> -SigningVersion <compiled-version>
.\flash_and_test.ps1 -Port COM3 -VerifyOnly
.\flash_and_test.ps1 -Port COM3 -NoMonitor
```

`-VerifyOnly` runs the read-only partition-table and Recovery digest gate without writing flash. The default refresh checks those regions again, then writes only `otadata` and `ota_0` while keeping `nvs` and `ota_state` (you can also use `.\flash_rodakos.ps1 -Mode PreserveNvs` during development). Pass `-Erase` only for the first Recovery-layout migration or a full state reset. The script captures the first boot without a log gap, requires the OTA boot-valid marker, and refuses to open a monitor after an incomplete boot. Do not run bare `idf.py monitor` while an image may still be pending, because it resets the board on attach. Run `idf.py -p COM3 monitor --no-reset` only after confirming a healthy boot.

When diagnosing an aborted image on device, read back and hash the installed slot before overwriting it. If the hash matches the package, restore only `ota_data_initial.bin` and capture the full Recovery-to-main boot log. Save that first failure log, because a second reset replaces the root error with the generic Recovery rejection.

## Wrong ESP-IDF or GCC Toolchain

Symptom: environment-gate failure, unexpected compiler path, or build errors caused by an IDF version other than 6.0.2.

Fix:

```powershell
. .\activate_idf.ps1 -Version v6.0.2
.\assert_idf6_environment.ps1
.\generate_board_config.ps1
idf.py build
```

`assert_idf6_environment.ps1` checks the exact ESP-IDF 6.0.2 version and the recommended Xtensa GCC from ESP-IDF `tools/tools.json`. Building `rymcu_esp32c3_devkitm_1` also requires `riscv32-esp-elf-gcc` from the same installation. The retired ESP-IDF 5.5.4 Clang response-file workaround is no longer part of the build path.

## LCD Config Field Errors

Symptom:

```text
dev_display_lcd_config_t has no member named x_max
dev_display_lcd_config_t has no member named y_max
```

Fix: read `lcd_width` and `lcd_height` from `dev_display_lcd_config_t`:

```cpp
static PhoneUi ui(lcd_cfg->lcd_width, lcd_cfg->lcd_height);
```

## Backlight LEDC API Errors

Symptom: missing `dev_ledc_ctrl_set_brightness_percent` or invalid handle-cast errors.

Cause: the Board Manager LEDC device layer exposes peripheral handles, and RodakOS drives duty brightness through native ESP-IDF LEDC APIs.

Pattern:

```cpp
auto handle = static_cast<periph_ledc_handle_t*>(ledc_handle);
uint32_t duty = (brightness * 8191) / 100;
ledc_set_duty(handle->speed_mode, handle->channel, duty);
ledc_update_duty(handle->speed_mode, handle->channel);
```

## LVGL Lock or Blank Screen

Checks:

- Run `esp_board_manager_init()` before looking up the LCD handle.
- Run `lvgl_port_init()` and `lvgl_port_add_disp()` before calling `PhoneSystem::Start()`.
- Initialize and restore backlight brightness after LVGL LCD setup finishes.
- On BigSmart, LVGL allocates two internal RGB565 DMA buffers of `lcd_width * 24` pixels each (`30,720 B` total on a 320-pixel panel). This saves `20,480 B` versus earlier 40-row buffers for wake audio and TLS MQTT. Keep the row-count and byte-budget startup log when investigating memory pressure. Larger buffers consume internal DMA RAM, whereas smaller buffers split redraws into more SPI flush transfers.
- Enable RGB565 byte swapping with `.flags.swap_bytes = true` in the LCD config.

Expected initialization sequence in `main/main.cc`:

```text
NVS
Pending factory reset (clears and re-initializes NVS)
USB MSC boot gate
Board Manager
Theme and PhoneUi
LVGL port and LCD
Touch cached polling
Fonts
Backlight
Services
PhoneSystem
```

## Internal SRAM, Task Stacks, and PSRAM Pressure

The practical internal-RAM ceiling is the largest contiguous internal block (`internal_largest` and `dma_largest`), not total free heap or PSRAM. Inspect `Main health` logs before and after Camera sessions and voice turns.

- **PSRAM task-stack rule**: place a task stack in PSRAM (`xTaskCreate*WithCaps(..., MALLOC_CAP_SPIRAM)`) only when the task never accesses NVS, OTA, or direct flash/partition reads (`esp_partition_read()` and `esp_flash_read()`). Flash operations disable the cache, and ESP-IDF aborts if the active stack resides in external RAM. `touch_poll`, `voice_light`, `btn_bind`, `qmi8658_motion`, and `camera_capture` use PSRAM stacks. `btn_bind` reads button bindings from a RAM cache populated by `Init` and updated by `SetBinding`/`ResetBinding`. `mqtt_worker`, `serial_prov`, and `wake_notify` reach NVS through cloud-config, WiFi, and provisioning paths and keep internal stacks.
- **Stack and on-demand SRAM budgets**: `serial_prov` uses `8,192 B` (`kProvisioningTaskStackBytes`, raised from `6,144 B` after an ESP32 DevKitC overflow during fresh `server_trust` provisioning, with `stack_min_free=1,944 B` measured on COM7). `sdkconfig.defaults.headless` sets `CONFIG_ESP_MAIN_TASK_STACK_SIZE=10240`, while BigSmart keeps `8192`. Dual-band `WakeEchoFilter` stores static `State::hot` in aligned PSRAM and acquires internal-SRAM hot tables on demand only during active strong playback.
- **Camera capture PSRAM peak during remote screen share**: `rodakos_modules/rodakos_rtc/phone_os/webrtc-peer-config.h` lowers `esp_peer` SCTP send/recv cache budgets from `800 KiB` (`400 KiB` / `400 KiB`) to `224 KiB` (`160 KiB` send / `64 KiB` recv). `CameraService::PreviewTask` reuses `latest_frame_.rgb565` and rotates 180 degrees in place, eliminating `150 KiB` per-frame churn. `JpegEncodeGate` in `rodakos_modules/rodakos_jpeg_alloc/phone_os/jpeg_encode_gate.h` shares one aligned JPEG scratch buffer across `DisplayService` and `CameraService::CaptureJpeg`.
- **WithCaps task retirement**: any `WithCaps` task that exits must use the shared task-retirement helper. Calling `vTaskDeleteWithCaps(nullptr)` allocates an internal-RAM cleanup task and aborts if internal memory is tight.
- **Large static service objects**: `app_main` places large service instances in `RODAK_EXT_BSS` (`EXT_RAM_BSS_ATTR` when `CONFIG_SPIRAM` is enabled). Keep new static variables in internal RAM whenever an IRAM ISR or cache-disabled path accesses them.
- **LVGL custom allocator**: LVGL uses `CONFIG_LV_USE_CUSTOM_MALLOC` backed by `rodakos_modules/rodakos_ui/phone_ui/lvgl_psram_alloc.c`. It prefers PSRAM and falls back to the general internal heap without consuming the `CONFIG_SPIRAM_MALLOC_RESERVE_INTERNAL` DMA pool. `esp_lvgl_port` allocates LCD DMA flush buffers separately. Under `RODAKOS_RELEASE_TESTS`, the allocator invokes the LVGL failure injector directly.
- **WiFi static RX buffers and IPv6**: WiFi static RX buffers occupy internal hardware DMA RAM (about `1.6 KiB` each, 16 by default with `CONFIG_SPIRAM_TRY_ALLOCATE_WIFI_LWIP`), while dynamic buffers prefer PSRAM. Trusted-server discovery and numeric IPv6 candidate routes require `CONFIG_LWIP_IPV6`.

## Touch Not Responding

Current design: when `CONFIG_ESP_BOARD_DEV_LCD_TOUCH_SUPPORT` is enabled, `main/main.cc` connects `InputRouter` (`rodakos_modules/rodakos_ui/phone_os/input_router.cc`) to drive GT911 touch through a cached polling bridge instead of `lvgl_port_add_touch()`. Earlier direct LVGL-task polling could stall the I2C bus on boards without a GT911 interrupt pin.

Healthy startup log:

```text
Touch input registered with cached polling
```

If touch does not respond:

- Confirm that `lcd_touch` exists in the generated Board Manager configuration.
- Check the GT911 I2C address and bus health.
- Check serial logs for repeated `Touch read failed` warnings.
- Never issue I2C reads inside LVGL callbacks. Read from the cached bridge instead.

## SD Card or Photos Show Empty

Symptoms:

```text
sdmmc_init_ocr ... returned 0x107
Photos app shows no photos
```

Checks:

- Insert a FAT-formatted SD card.
- Place images under `/photos` or `/DCIM` (Photos also runs a shallow root fallback scan). Supported formats are `.jpg`, `.jpeg`, `.png`, and `.bmp`.
- `FileService` mounts the Board Manager `fs_sdcard` device on demand.
- USB MSC mode runs through the early-boot gate in `rodakos_modules/rodakos_usb_msc/usb_msc_mode.cc`.

Photos and Files separate storage errors, service failures, and read errors from a valid empty folder. Tap Retry after restoring the SD card. Failed refreshes clear stale rows so deleted entries cannot open. See [Photos and Files browsing](media-browsing.md) for synchronous I/O and hardware boundaries.

### Music Reports Unavailable or Playback Fails

Music separates an empty library from missing storage or a failed directory scan. Tap **Songs → Refresh / Retry** after inserting or fixing the SD card. Failed scans clear the playable list, and a remembered track title does not prove that storage is mounted. A background worker runs directory scans outside LVGL callbacks.

WAV files need complete 16-bit PCM mono or stereo frames with valid RIFF lengths. MP3 files need complete decodable frames, and the decoder strips supported ID3/APE metadata tags. If asynchronous loading or hardware resume fails, Music shows the specific error and cancels the paused worker so a new play request can retry. See [music playback](music-playback.md).

### Recorder Shows an Error After Stopping

Tapping `Start` queues an asynchronous recording job. Recorder displays **Saved** only after rewriting the WAV data and RIFF lengths and completing `seek`, header write, `flush`, and `close`. Read/write, audio-focus, task, finalization, or cleanup failures stay visible with specific error messages for retry. If cancelling a recording fails during `flush`, `close`, or file removal, Recorder reports an error rather than downgrading it to **Cancelled**.

Recorder creates target paths exclusively and retries bounded suffixes on timestamp collisions. It holds a path lease until cleanup finishes so cooperating `FileService` `Delete`, `Rename`, or upload calls cannot overwrite the active file. A `library_error` affects only the follow-up directory scan and does not invalidate a recording that already reported **Saved**. See [media save boundaries](media-save.md).

### Camera Capture or Upload Reports a File Conflict

Camera capture acquires a short `FileService` I/O lock, calls `WriteNewFile`, and publishes success only after closing the file. Web uploads hold a path lease across receive, flush, close, and error cleanup. Concurrent cooperating writers on the same path or a parent/child path return a conflict error. Retry once the other transfer completes. A conflict or single write error leaves earlier saved photos intact.

## Out of Memory Loading Images

Checks:

- Confirm that `sdkconfig` enables `CONFIG_SPIRAM` on BigSmart.
- Downscale oversized source images before copying them to the SD card.
- Check the `ImageLibrary::LoadImage()` return status.
- Pass paths returned by `FileService` scans instead of hard-coded paths.

## WiFi Does Not Auto-Connect

Checks:

- Save credentials through `WiFiConfig` in Settings.
- Auto-connect starts after `PhoneSystem::Start()`, so early boot logs may show the UI before WiFi associates.
- Clear credentials in Settings or erase flash when NVS holds stale test state.

## Audio, Assistant, or Camera Unavailable

These subsystems open heavy hardware devices on demand. When an app reports unavailable:

- Check Board Manager device names: `audio_dac`, `audio_adc`, `camera`, and `fs_sdcard`.
- Inspect serial logs for I2C errors during codec or camera initialization.
- Confirm that media files exist on the SD card for Music and Photos.
- For Assistant wake and realtime sessions, confirm that embedded MultiNet model symbols and `components/json` are present, and check the log for the loaded `ni hao da ke` command. Idle standby must not open a `VoiceWs` socket. That connection opens only after the frontend detects `"你好达克"`.
- If ESP-SR 2.2.x fails to link on ESP-IDF 6 with `undefined reference to '_ctype_'`, keep the linker alias `_ctype_=_ctype_b+127` in `rodakos_modules/rodakos_voice/CMakeLists.txt`. Do not replace it with a C pointer variable or edit prebuilt archives under `managed_components/`.

If GC0308 probe succeeds but preview startup logs `no mem for CAM DVP DMA receive buffer` and `Failed to start camera stream: Not enough space`, inspect contiguous internal DMA SRAM rather than total heap or PSRAM. The ESP32-S3 DVP driver copies through an internal DMA ring even when frame buffers reside in PSRAM. Its default `32,768 B` setting requests a `30,720 B` contiguous block at 320x240 RGB565, whereas resident voice and network services can leave only `20,480 B`.

Keep `CONFIG_CAM_CTRL_DVP_DMA_BUFFER_SIZE=8192` in both `sdkconfig` and `sdkconfig.defaults` (`7,680 B` receive ring at 320x240). Verify on hardware with wake listening active: `Starting camera stream` logs the DMA budget, and `Camera first frame ready` confirms frame delivery. Reopen Camera after a voice turn and check sustained preview for DVP overflow or dequeue warnings.

If the voice WebSocket reaches the server but fails the handshake with HTTP 401 (expired device token), the cached AIoT access token expired (default server lifetime is 600 seconds). New voice turns check `expiresIn` against a monotonic RAM clock and refresh the token with the paired device secret before opening WSS. A rejected refresh aborts the turn cleanly without opening a WebSocket or starting a new pairing flow.

MQTT refreshes bootstrap configuration before its first post-boot connection so the server's current address replaces stale cached LAN addresses. Check `MQTT health: connected=1`, `Realtime voice session ready`, and `Sent speech input start`. Serial-simulated wake verifies session setup only, while acoustic wake accuracy and spoken playback require live human testing.

### Volume Reports a Value While Speaker Behavior Differs

Reported volume reflects shared runtime configuration. When the codec is closed, volume updates store the target value without opening audio hardware and apply it on the next playback open. If an open codec write fails, output and UI caches keep their previous values, and a failed initial volume write aborts and cleans up the open attempt.

The checked build overlay patches the pinned codec driver so setter errors propagate and failed writes preserve cached state. If CMake reports `Codec volume overlay refused`, resolve the upstream drift using [dependency maintenance](dependency-maintenance.md) rather than bypassing the check or editing `managed_components/`. Standard MQTT shadow reports carry no volume `effectId` or applied desired revision, so they cannot acknowledge a correlated server command. See [AIoT implementation notes](aiot-implementation-notes.md).

## USB Disk Mode

USB disk mode is not a regular app runtime state. Enabling it in Settings writes a one-shot boot flag, and the next reboot enters TinyUSB MSC before regular UI and background services start.

If the host computer does not mount the drive:

- Reboot the device after enabling the mode in Settings.
- Confirm that an SD card is inserted.
- Confirm that the USB cable carries data lines rather than power only.
- Use a hardware MSC boot button only on boards whose configuration wires that input.

## MQTT Keeps Retrying While Voice Works

On a device provisioned with `server_trust`, check the server's pinned `.local` host name and HTTPS/MQTTS listeners first. Firmware must advertise `server_trust:1` in its provisioning `READY` line before the host sends a certificate. DNS-SD `_rodak._tcp` records act only as candidate routes, and a matching TXT server ID never bypasses TLS verification. Failed TLS or authentication preserves the existing binding instead of unbinding or overwriting secrets. See [trusted server discovery](trusted-server-discovery.md).

Once the pin latch turns on, a missing or unreadable trust authority fails closed. Normal network retries cannot repair it, and firmware must never clear NVS or accept a new key automatically. Independent numeric IP/port candidates pass host tests and device outage checks, while scoped link-local IPv6 remains unsupported. Keep NVS intact across upgrades and use firmware compatible with the stored trust-record version.

### Device Pinned to a Server That No Longer Exists

If serial logs repeat `couldn't get hostname for :rodak-<16 hex>.local` and `ServerDiscovery: Found 0 candidate route(s)`, a temporary server instance with its own data directory likely provisioned the device over USB earlier. USB provisioning cannot overwrite a latched trust root, and normal unbinding preserves that trust root.

If the original server data directory still exists, start that server instance again and the device reconnects. Otherwise open **Settings → Factory Reset** on the device and hold the IO10 button for about 2 seconds. At the next boot, firmware erases the default `nvs` partition (WiFi, server trust, binding, identity, Home layout, and preferences). It preserves firmware, immutable Recovery, the `ota_state` journal, and the SD card. If the old server is reachable, the device requests unbind first. Otherwise delete the stale device entry on the server and re-provision over USB. This physically confirmed reset is the only supported way to re-pin a device to a new server identity.

The MQTT worker counts TCP transport failures separately from authentication rejections. After three consecutive TCP failures, it may refresh bootstrap configuration with at least 60 seconds between TCP recovery attempts, and clears the counter on connect. Authentication rejection always takes priority over TCP recovery. Active voice sessions defer refreshed settings and safety restarts until voice becomes idle without blocking queued MQTT messages or telemetry. Historical 2026-09-28 package `build/packages/ota/20260928-072926` (main SHA-256 `a006b10af123feae9aceae4c2516d01afa507a2d49e22f10f373e03c35530740`) remains documented for that 75-second outage run. Use [appearance verification](appearance-verification.md) for the 2026-10-01/02 hardware baseline.

## Signed OTA Release Work

Signed OTA uses manifest v2 and a configurable RSA-2048 public key. Both the main firmware and immutable Recovery must embed the same `RODAK_OTA_PUBLIC_KEY`, and unconfigured builds refuse OTA verification. See [firmware build and flash](firmware-download.md) for signing arguments. Updating an already-flashed immutable Recovery verifier requires a wired flash migration rather than manifest changes alone. Builds embed no production key by default, and passing with a development test key does not establish production release readiness.

On a clean checkout, Board Manager's default recursive scan does not reach `components/rodakos_hal_boards/boards/rymcu/rymcu_bigsmart`. `generate_board_config.ps1` passes `--customer-path` explicitly, normalizes generated paths, and reconfigures CMake. Never work around missing `g_esp_board_devices` symbols by adding hand-written board tables.

Module manifests pin transitive dependencies (`esp_sccb_intf`, `usb_host_uvc`, and `usb` in `rodakos_modules/rodakos_camera/idf_component.yml`, plus `tinyusb` in `rodakos_modules/rodakos_usb_msc/idf_component.yml`), enforced by `tools/check_dependency_pins.py`. Linux release checks run via `tools/run_release_host_checks.sh` and require CMake, Ninja, a C++ compiler, `libmbedtls-dev`, `ruff==0.15.12`, and Python `cryptography`. Set `RODAKOS_IDF_PATH` (or `IDF_PATH`) to the reviewed ESP-IDF 6.0.2 source tree (for example `/mnt/c/esp/v6.0.2/esp-idf`).

Test-only one-shot resource fault injections exercise cleanup at named boundaries only and do not prove recovery from arbitrary LVGL heap exhaustion. Keep that gate, real power cuts, wired signed migration, and the eight-hour qualification soak open until device runs record evidence in [OTA release readiness](../ota-release-readiness.md).
