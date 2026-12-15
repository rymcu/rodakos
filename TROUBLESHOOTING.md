# RodakOS Troubleshooting

This file is the single place for current build, flash, and runtime fixes. It merges earlier
migration notes, quick-fix cards, and touch or Clang one-off reports.

## ESP-IDF Environment Missing

Symptom:

```text
idf.py: command not found
```

Fix:

Run the project-local activator from the repository root, then check the session:

```powershell
cd D:\workspace\rodakos
. .\activate_idf.ps1
echo $env:IDF_PATH
idf.py --version
```

If you have more than one ESP-IDF version, list and select one explicitly:

```powershell
. .\activate_idf.ps1 -List
. .\activate_idf.ps1 -Version v6.0.2
```

## Board "rymcu_bigsmart" Not Found

Symptom:

```text
Board "rymcu_bigsmart" not found
```

Cause: Board Manager generation is missing, stale, or ran without the project extension path.

Fix:

```powershell
. .\activate_idf.ps1 -Version v6.0.2
.\generate_board_config.ps1
idf.py build
```

For another board or declarative product, pass `-Board <board>`, `-Product <product>`, or
`-Amend <dir>` (with `board_amend.yaml`).

## Generated Paths Point To managed_components

Symptoms include `override_path` errors or CMake failing to find `setup_device.c`.

Cause: the gitignored generated component predates the current local Board Manager or IDF baseline.

Fix:

```powershell
. .\activate_idf.ps1 -Version v6.0.2
.\generate_board_config.ps1
idf.py build
```

Check these files if needed:

- `components/gen_bmgr_codes/idf_component.yml`
- `components/gen_bmgr_codes/CMakeLists.txt`

The generated CMake dependency must name `rodakos_hal_boards`. Local driver paths must resolve
inside `components/rodakos_hal_boards/boards/rymcu/rymcu_bigsmart/`. Regenerate after the board
component migration. The next run overwrites any edit that you make only to the gitignored output.
Do not restore the removed upstream board collection to satisfy a stale generated dependency.

## Stage A Or Post-Project CMake Configure Failure

Symptoms include:

```text
Unknown RodakOS Stage A feature '<x>'
RodakOS Stage A feature '<x>' requires 'ui'
Stage A violation on board '...': disabled feature '...' still pulled component '...'
Post-project violation on ...: capability '...' requires ...
```

Cause: Architecture V2.1 makes Stage A feature recipes and Stage B resolved configuration fail
closed during CMake configure. `appearance` and `motion` are separate from `ui`. Products cannot
pass an explicit `-DRODAKOS_FEATURES` list that differs from `product.json`. A declarative product
that claims `battery=true` fails if its profile is `headless-aiot`, if it uses an `amend_dir`, or
if `gen_board_metadata.yaml` lacks a oneshot `adc_battery_voltage` peripheral.

Fix:

- Check the 12 valid Stage A feature names and prerequisites in
  [Architecture V2 blueprint §7](docs/architecture-v2-blueprint.md#7-v21-feature-recipe-rules-stage-a--resolved-configuration-rules-stage-b).
- Edit `products/<product>/product.json` instead of overriding `RODAKOS_FEATURES` on the command
  line.
- Regenerate Board Manager output with `.\generate_board_config.ps1` if `gen_bmgr_codes/` is stale
  or holds an old `.rodakos_amend_hash`.

## Missing partitions_16m.csv

Symptom:

```text
FileNotFoundError: partitions_16m.csv
```

Fix: keep `partitions_16m.csv` in the project root. The current 16 MiB layout is:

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

Headless 4 MiB boards and declarative products use `partitions_4m_ab.csv` in the project root.

## Partition Table Exceeds 16MB

Symptom:

```text
Partitions table occupies ... which does not fit in configured flash size 16MB
```

Fix: use exact hexadecimal sizes, not shorthand `1M` or `15M`. The current Recovery partition is
2.5 MiB, and the main `ota_0` partition is 13.3125 MiB.

## Recovery Rejects The Main Image Or The Screen Stays Blank

Symptoms include:

```text
RodakRecovery: Bootloader rejected the main image; refusing an automatic retry
PhoneAppRegistry: App identity 'voice' conflicts between 'recorder' and 'assistant'
PhoneSystem: App registry validation failed
RodakOS: PhoneSystem start failed
```

An `ESP_OTA_IMG_ABORTED` entry means the main image reached its first `PENDING_VERIFY` boot, then
reset before `OtaUpdateService::ConfirmRunningImage()` completed. It does not by itself prove that
the bytes in `ota_0` are corrupt. A blank screen can also mean LVGL started, then Registry, Shell,
or Home initialization failed before it built the desktop.

When Registry validation fails, inspect the preceding `PhoneAppRegistry` message. The registry
normalizes and checks app IDs, titles, and aliases globally. A collision stops Home from starting.
The Recorder/Assistant blank-screen regression occurred because both descriptors claimed the
`voice` alias. Recorder now uses recording-specific aliases, and Assistant keeps `voice`. This is
a compile-time descriptor conflict, so clearing NVS does not fix it. Rebuild and flash fixed
firmware.

Build the latest package and use the guarded refresh flow on a device that already has the Recovery
layout:

```powershell
. .\activate_idf.ps1 -Version v6.0.2
.\build_ota_bundle.ps1 `
  -SigningKeyPath C:\secure\ota-dev-private.pem `
  -VerificationKeyPath C:\secure\ota-dev-public.pem `
  -SigningTaskNo <new-rodak-task> -SigningVersion <compiled-version>
.\flash_and_test.ps1 -Port COM3 -VerifyOnly
.\flash_and_test.ps1 -Port COM3 -NoMonitor
```

`-VerifyOnly` runs the same partition-table and Recovery hash gate without writing flash. The
default refresh checks those regions again, then updates only `otadata` and `ota_0`. It keeps NVS
and the isolated OTA journal. Use `-Erase` only for the first Recovery-layout migration or when
you intend to clear all device state. The script captures the first boot without a log gap,
requires the OTA boot-valid marker, and refuses to open a monitor after a failed or incomplete
boot. Do not use a default `idf.py monitor` while an image may still be pending. It resets the
target on startup. Use `idf.py -p COM3 monitor --no-reset` only after a healthy boot.

When you diagnose an existing aborted image, read back and hash the installed image before you
rewrite it. If it matches the package, restore only the package's `ota_data_initial.bin`, then
capture the full Recovery-to-main sequence. Save the first failure log. A later reset replaces the
useful startup error with the generic Recovery rejection.

## Wrong ESP-IDF Or GCC Toolchain

Symptom:

Symptoms include an environment-gate failure, an unexpected compiler path, or errors from building
with an IDF version other than the locked 6.0.2 baseline.

Fix:

```powershell
. .\activate_idf.ps1 -Version v6.0.2
.\assert_idf6_environment.ps1
.\generate_board_config.ps1
idf.py build
```

The gate checks the exact IDF version and the recommended Xtensa GCC from `tools/tools.json`.
Building `rymcu_esp32c3_devkitm_1` also requires `riscv32-esp-elf-gcc` from the same installation.
The old ESP-IDF 5.5.4 Clang response-file workaround is no longer part of the current build path.

## LCD Config Field Errors

Symptom:

```text
dev_display_lcd_config_t has no member named x_max
dev_display_lcd_config_t has no member named y_max
```

Fix: use `lcd_width` and `lcd_height` from `dev_display_lcd_config_t`.

```cpp
static PhoneUi ui(lcd_cfg->lcd_width, lcd_cfg->lcd_height);
```

## Backlight LEDC API Errors

Symptom: missing `dev_ledc_ctrl_set_brightness_percent` or invalid cast errors.

Cause: the Board Manager LEDC device layer exposes handles. RodakOS controls brightness through
ESP-IDF LEDC APIs.

Pattern:

```cpp
auto handle = static_cast<periph_ledc_handle_t*>(ledc_handle);
uint32_t duty = (brightness * 8191) / 100;
ledc_set_duty(handle->speed_mode, handle->channel, duty);
ledc_update_duty(handle->speed_mode, handle->channel);
```

## LVGL Lock Or Blank Screen

Checks:

- Run `esp_board_manager_init()` before LCD handle lookup.
- Run `lvgl_port_init()` and `lvgl_port_add_disp()` before `PhoneSystem::Start()`.
- Initialize and restore backlight after LVGL LCD setup.
- LVGL uses two internal RGB565 DMA buffers of `lcd_width * 24` pixels each on BigSmart. On that
  320-pixel board this takes 30,720 bytes total, saving 20,480 bytes compared with the previous
  40-row buffers for wake audio and authenticated MQTT. Keep the row-count and byte-budget startup
  log when you investigate memory pressure. Larger buffers consume internal DMA memory, while
  smaller buffers split redraws into more flush operations.
- LCD config uses RGB565 byte swapping through `.flags.swap_bytes = true`.

Expected order in `main.cc`:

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

## Internal SRAM, Task Stacks, And PSRAM Pressure

The internal-RAM limit is the largest contiguous internal block, not total free heap or PSRAM.
Check `Main health` (`internal_largest`, `dma_largest`) before and after Camera and a voice turn.

- A task stack may live in PSRAM (`xTaskCreate*WithCaps(..., MALLOC_CAP_SPIRAM)`) only if the
  task never reaches NVS, OTA, or direct flash/partition access (`esp_partition_read()` and
  `esp_flash_read()` included). Those calls turn the flash cache off, and IDF asserts if the
  current stack is outside internal RAM. `touch_poll`, `voice_light`, `btn_bind`,
  `qmi8658_motion`, and `camera_capture` use PSRAM stacks. `btn_bind` therefore reads button
  bindings from a RAM cache that `Init` loads and `SetBinding`/`ResetBinding` update.
  `mqtt_worker`, `serial_prov`, and `wake_notify` reach NVS through cloud-config, WiFi, and
  provisioning paths and keep internal stacks.
- Stack budgets (PR #96): `serial_prov` uses `8,192 B` (`kProvisioningTaskStackBytes`, raised from
  `6,144 B` after an ESP32 DevKitC overflow during fresh `server_trust` provisioning, measured
  `stack_min_free=1,944 B` on COM7). `sdkconfig.defaults.headless` sets
  `CONFIG_ESP_MAIN_TASK_STACK_SIZE=10240` (raised from `8,192 B` after observing `884 B` watermark
  on the headless `app_main` loop). BigSmart keeps `CONFIG_ESP_MAIN_TASK_STACK_SIZE=8192`.
- Camera capture PSRAM peak during remote screen control (PR #97): `webrtc-peer-config.h` lowers
  `esp_peer` SCTP send/recv cache config from `800 KiB` (`400 KiB` / `400 KiB`) to `224 KiB`
  (`160 KiB` send / `64 KiB` recv). The actual change in the largest contiguous PSRAM block awaits
  COM6 measurement. `CameraService::PreviewTask` reuses `latest_frame_.rgb565` and rotates 180
  degrees in place, removing `150 KiB` per-frame churn.
  `JpegEncodeGate` (`rodakos_modules/rodakos_jpeg_alloc/phone_os/jpeg_encode_gate.h`) shares one
  aligned JPEG output scratch buffer across `DisplayService` and `CameraService::CaptureJpeg`.
- A WithCaps task that exits must use the shared task retirement path.
  `vTaskDeleteWithCaps(nullptr)` creates an internal-RAM cleanup task and aborts if that fails.
  The self-exit branches left in `touch_poll` and `btn_bind` are unreachable today.
- Large `app_main` service objects use `RODAK_EXT_BSS` (`EXT_RAM_BSS_ATTR` when `CONFIG_SPIRAM` is
  on). Keep a new static in internal RAM if an IRAM ISR or a cache-disabled path touches it.
- LVGL uses `CONFIG_LV_USE_CUSTOM_MALLOC` with
  `rodakos_modules/rodakos_ui/phone_ui/lvgl_psram_alloc.c`. It prefers PSRAM and falls back to the
  default internal heap, never the `CONFIG_SPIRAM_MALLOC_RESERVE_INTERNAL` DMA pool. The LCD DMA
  buffers come from `esp_lvgl_port`, not from this heap. The LCD SPI completion ISR writes the
  panel object. It is not IRAM-safe. Making it IRAM-safe requires the full completion callback
  chain (code and data, including the panel object) to run with the flash cache off. Under
  `RODAKOS_RELEASE_TESTS`, the allocator calls the LVGL failure injector directly because
  `heap_caps_*_prefer` bypasses the wrapped `heap_caps_*_default`.
- WiFi static RX buffers are hardware DMA buffers in internal RAM (about 1.6 KiB each, 16 by
  default with `CONFIG_SPIRAM_TRY_ALLOCATE_WIFI_LWIP`). Only dynamic buffers prefer PSRAM.
  Reducing `CONFIG_ESP_WIFI_STATIC_RX_BUFFER_NUM` would return internal DMA RAM, but needs a
  throughput and packet-loss test during WebRTC and voice. IDF recommends `RX_BA_WIN` 16 in this
  mode. On 2026-11-24, disabling `CONFIG_ESP_WIFI_SOFTAP_SUPPORT` and
  `CONFIG_ESP_WIFI_ENTERPRISE_SUPPORT` moved `.dram0.data` by 16 B and the idle/after-voice
  `internal_free` by under 200 B, so both stay enabled. Trusted-server discovery and numeric IPv6
  routes require `CONFIG_LWIP_IPV6`.

## Touch Not Responding

Current design: `InputRouter` (`rodakos_modules/rodakos_ui/phone_os/input_router.cc`), wired by
`main.cc` when `CONFIG_ESP_BOARD_DEV_LCD_TOUCH_SUPPORT` is on, drives GT911 touch through a cached
polling bridge instead of direct `lvgl_port_add_touch()`.

Why: earlier direct LVGL-task polling could hang the I2C bus on hardware without a GT911 interrupt
pin.

Healthy log:

```text
Touch input registered with cached polling
```

If touch does not work:

- Check that `lcd_touch` exists in the generated Board Manager config.
- Check the GT911 I2C address and bus health.
- Look for repeated `Touch read failed` warnings.
- Keep I2C reads out of LVGL callbacks. Update the cached bridge instead.

## SD Card Or Photos Show Empty

Symptoms:

```text
sdmmc_init_ocr ... returned 0x107
Photos app shows no photos
```

Checks:

- Insert a FAT-formatted SD card.
- Put images under `/photos` or `/DCIM`. Photos also runs a shallow fallback scan from root.
- Supported image formats: `.jpg`, `.jpeg`, `.png`, `.bmp`.
- `FileService` mounts the Board Manager `fs_sdcard` device on demand.
- USB MSC mode uses the early-boot path in `rodakos_modules/rodakos_usb_msc/usb_msc_mode.cc`.

Photos and Files show storage, service, and read failures separately from a valid empty list. Use
the visible Retry button after you restore storage. Files retries the open folder, and Back opens
its parent. Refresh failures discard the old list instead of letting stale rows open. Image
failures remain visible with a retry path. See [media browsing](docs/media-browsing.md) for the
synchronous I/O and hardware limits.

### Music reports unavailable or playback fails

Music distinguishes an empty supported library from unavailable storage or a failed directory scan.
Use **Songs → Refresh / Retry** after you insert or fix the SD card. Failed scans clear the old
playable list. A retained filename is historical playback state, not proof that storage is
available. The scan worker does not run SD reads from the Refresh button's LVGL callback.

WAV must contain complete 16-bit PCM mono or stereo frames with valid RIFF lengths. MP3 must
contain complete decodable frames. The decoder separates accepted ID3/APE metadata from audio. A
loading request can still fail later, and Music shows the asynchronous error rather than a generic
progress percentage. A failed hardware resume cancels the paused worker so a new play request can
retry. See [music playback](docs/music-playback.md) for software tests and hardware limits.

### Recorder shows an error after stopping

`Start` only accepts an asynchronous recording task. Recorder shows **Saved** only after it
rewrites the WAV data length and RIFF length and the file's seek, final header write, flush, and
close all succeed. A read/write, focus, task, finalization, or cleanup error remains visible with
its specific message and can retry. A cancellation with a flush, close, or remove failure is also
an error. Recorder does not downgrade it to **Cancelled**.

Recorder creates the recording path exclusively. A timestamp collision tries a bounded suffix. A
path lease protects the file from cooperating `FileService` `Delete`/`Rename`/upload operations
until final cleanup. `library_error` describes a later directory scan and does not invalidate an
already Saved recording. Check [media save boundaries](docs/media-save.md) when the list is empty
while the last save still says Saved.

### Camera capture or upload reports a file conflict

Camera capture uses a short `FileService` I/O lock and `WriteNewFile`. It publishes a result only
after it closes the complete file. Web upload holds a path lease through receive, flush, close,
and failure cleanup. A cooperating writer on the same or a parent/child path may return a
conflict. Retry after the other operation finishes. A conflict or write failure does not mean that
an older successful photo is lost. Real SD removal, slow-card behavior, and hardware resource
pressure still require device validation.

## Out Of Memory Loading Images

Checks:

- Check that `sdkconfig` enables `CONFIG_SPIRAM` on BigSmart.
- Reduce very large source images.
- Check `ImageLibrary::LoadImage()` return value.
- Use scanned `FileService` paths rather than hard-coded local paths.

## WiFi Does Not Auto-Connect

Checks:

- Settings must save credentials through `WiFiConfig`.
- Auto-connect starts after `PhoneSystem::Start()`, so early boot logs may show UI before WiFi
  connects.
- Clear credentials from Settings or clear flash if NVS holds stale test state.

## Audio, Assistant, Or Camera Unavailable

These services intentionally open heavy hardware paths on demand. If an app says unavailable:

- Check Board Manager device names: `audio_dac`, `audio_adc`, `camera`, `fs_sdcard`.
- Check I2C errors from codec or camera setup.
- Check that SD card files exist for Music and Photos.
- For Assistant wake and runtime, check that the embedded MultiNet model symbols exist,
  `components/json` is present, and the log reports the `ni hao da ke` command as loaded. Idle
  mode must not show a `VoiceWs` connection. That transport opens only after the device detects
  "你好达克".
- If ESP-SR 2.2.x fails to link with `undefined reference to '_ctype_'` on IDF 6, keep the linker
  alias `_ctype_=_ctype_b+127` in `rodakos_modules/rodakos_voice/CMakeLists.txt`. Do not replace
  it with a C pointer variable or patch the prebuilt library under `managed_components/`.

If GC0308 detection succeeds but camera startup reports `no mem for CAM DVP DMA receive buffer`
and `Failed to start camera stream: Not enough space`, check contiguous internal DMA SRAM, not
total free heap or PSRAM. The ESP32-S3 DVP driver copies through an internal receive ring even
when the full image buffers live in PSRAM. Its default 32,768-byte limit requires a 30,720-byte
contiguous allocation for 320x240 RGB565. The resident voice and network runtime can leave only a
20,480-byte block.

Keep `CONFIG_CAM_CTRL_DVP_DMA_BUFFER_SIZE=8192` in both `sdkconfig` and `sdkconfig.defaults`.
That supported setting uses a 7,680-byte receive ring at the current preview resolution. Rebuild
and check on hardware with wake monitoring enabled: `Starting camera stream` reports the DMA
budget, and `Camera first frame ready` shows actual reception. Reopen Camera after a voice
interaction and check sustained preview for DVP overflow or dequeue errors. A smaller ring
increases how often the driver's copy task must run.

If the voice WebSocket reaches Rodak but the handshake returns HTTP 401 with an
expired-device-token reason, the endpoint is reachable, but its cached AIoT credential is no
longer valid. The current Rodak server issues 600-second tokens. New voice interactions check the
token's advertised `expiresIn` and refresh it with the existing paired device secret before opening
the stream. The service tracks freshness with a monotonic clock in RAM and re-establishes it after
each boot. A rejected refresh ends the attempt without opening a WebSocket or starting a new
pairing request.

MQTT refreshes bootstrap before its first connection after boot, so the configured server's
current address can replace a cached broker address from a previous LAN. Check `MQTT health:
connected=1`, `Realtime voice session ready`, and `Sent speech input start`. A serial simulated
wake proves connection setup, while acoustic wake and a complete spoken answer require a
real-person test.

### Volume reports a value while speaker behavior differs

Reported volume is the shared runtime configuration. A closed codec accepts changes without
opening audio hardware. The device applies the change at the next playback open. If the codec API
reports a failed write while open, the shared output and playback/UI caches retain their prior
values. Failure of the initial volume call also fails and cleans up the open attempt for retry.

The project's checked build overlay fixes the pinned codec setter to propagate driver errors and
preserve its cache on failure. If configuration reports `Codec volume overlay refused`, resolve
the source or version mismatch using [dependency maintenance](docs/dependency-maintenance.md).
Do not bypass the check or edit the managed source. A successful return still does not prove an
I2C write or audible output. Check codec/I2C logs and playback on hardware before you claim that
result. An ordinary MQTT shadow report has no volume effect ID or applied desired revision and
cannot acknowledge a specific Agent Runtime effect. See the
[shadow contract](docs/aiot-implementation-notes.md#volume-configuration-and-evidence).

## USB Disk Mode

USB disk mode is not a normal app runtime state. Settings requests a one-shot boot flag, then the
next boot enters TinyUSB MSC before the normal UI and services start.

If it does not appear on the host:

- Reboot after you enable the mode.
- Check SD card presence.
- Check that the USB cable supports data.
- Use the board's MSC startup button path only if the board configures that hardware input.

## MQTT Keeps Retrying While Voice Works

For a device provisioned with server trust, first check the pinned stable `.local` name and
HTTPS/MQTTS listeners in Rodak. Firmware must advertise `server_trust:1` in its provisioning READY
line before the desktop sends a certificate. DNS-SD `_rodak._tcp` results are candidate routes.
A matching server ID in TXT does not bypass TLS. Failed TLS or authentication preserves the
existing binding and does not justify unbinding or replacing its secret. See
[trusted server discovery](docs/trusted-server-discovery.md) for diagnosis and evidence boundaries.

An unreadable or missing authority after the pin latch turns on fails closed. Normal network
retries cannot fix that record, and explicit physical recovery remains open. Do not clear NVS or
accept a new key as an automatic workaround. Independent numeric address/port candidates are
implemented and host-tested. Package 009 also passed same-port unreachable→genuine address
selection and numeric MQTTS/WSS after restart. Scoped/link-local IPv6 remains unsupported. Real
subnet changes selected through USB WiFi configuration have separate 006 evidence. Package 009
also recovered from a 45-second known-hotspot outage without USB provisioning or a reboot.
New-server-IP roaming, wider candidate/AP failures, and physical power-cut gates remain open.
Preserve NVS and use a reader supporting the stored authority version: 006 cannot read v2, and
007/008 cannot read compact v3. The outage evidence below predates pinning.

### Device pinned to a server that no longer exists

Serial logs repeat `couldn't get hostname for :rodak-<16 hex>.local` and
`ServerDiscovery: Found 0 candidate route(s)`. Rodak itself is reachable, but it presents a
different server identity. Compare the pinned name in the log with the certificate name of the
running Rodak. A common cause is a device that a temporary Rodak instance USB-provisioned with its
own data directory. USB provisioning cannot replace a pinned trust, and unbinding keeps it.

If the original server's data still exists, start that instance again, and the device reconnects.
Otherwise use **Settings → 恢复出厂设置** and hold the IO10 key for about 2 seconds. This clears
the whole default `nvs` partition at the next boot: WiFi, server trust and binding, device
identity, Home layout, and all preferences. The device keeps the firmware, Recovery, the
`ota_state` journal, and the SD card. If the server is reachable, the device asks it to unbind
first. Otherwise remove the stale device record on the server. Then provision the device again
over USB. This is the supported way for a pinned device to change servers. It is a deliberate,
physically approved user action, not an automatic recovery for the cases above.

As of 2026-09-28, the MQTT worker counts TCP transport failures independently from authentication
rejection. After three consecutive TCP failures, the MQTT worker may refresh bootstrap
configuration, with at least 60 seconds between TCP recovery attempts. A successful MQTT
connection clears the failure count. Authentication rejection keeps priority over TCP recovery.

Voice activity defers refreshed settings and a required safety restart. Pending snapshots return
to the worker loop. Thus waiting for voice to finish does not block queued MQTT messages and
telemetry. The bootstrap HTTP call itself remains synchronous. Session identity or outbox changes
still use the existing restart policy once voice is idle. Rebinding a device also restarts the
MQTT service if unbinding previously stopped it.

Historical baseline (2026-09-28): package `build/packages/ota/20260928-072926` passed 197
app-model host tests, an ESP-IDF 6.0.2 build, and a COM3 protected non-erasing refresh. Main
SHA-256: `a006b10af123feae9aceae4c2516d01afa507a2d49e22f10f373e03c35530740`. It stays here for
diagnosing that run. Use the current signed package and
[appearance verification](docs/appearance-verification.md) for the 2026-10-01/02 device baseline.

Hardware evidence: a 75-second local service outage produced one TCP recovery schedule and one
bootstrap attempt. After service restoration, MQTT reconnected and telemetry resumed without
reset, panic, or watchdog. A subsequent USB-injected silent wake/stop session kept MQTT connected
after voice ended. This checks connection lifecycle, not acoustic wake, speech quality, or speaker
output. Stale-address changes and simultaneous HTTP/voice races remain covered by policy tests and
review rather than this hardware fault injection.

## Signed OTA Release Work

The release work introduces manifest v2 and a configurable RSA-2048 public key. Both firmware
builds need the same `RODAK_OTA_PUBLIC_KEY`. An unconfigured build refuses OTA authentication.
Use the signing arguments in `docs/firmware-download.md`. Existing immutable Recovery needs a
wired migration. Changing manifest fields cannot upgrade its verifier. The build embeds no
production key by default, and a test key does not establish release readiness.

Board Manager's default recursive scan does not reach
`components/rodakos_hal_boards/boards/rymcu/rymcu_bigsmart` on a clean checkout.
`generate_board_config.ps1` passes the supported `--customer-path` explicitly, then normalizes
generated paths and reconfigures as before. Do not fix missing `g_esp_board_devices` linker
symbols by adding handwritten board tables.

Owning module manifests pin transitive dependencies (`esp_sccb_intf`, `usb_host_uvc`, and `usb` in
`rodakos_modules/rodakos_camera/idf_component.yml`, and `tinyusb` in
`rodakos_modules/rodakos_usb_msc/idf_component.yml`), checked by `tools/check_dependency_pins.py`.
This prevents a fresh IDF install from silently upgrading them. Release host checks run under
Linux with `tools/run_release_host_checks.sh`. Install CMake, Ninja, a C++ compiler,
`libmbedtls-dev`, `ruff==0.15.12`, and Python `cryptography`. The script uses a persistent cache
directory instead of WSL's temporary directory, which can disappear when the distro stops. Set
`RODAKOS_IDF_PATH` (or `IDF_PATH`) to the Linux-visible ESP-IDF 6.0.2 source tree for the MQTT
event-overlay checks, for example `/mnt/c/esp/v6.0.2/esp-idf` in this Windows/WSL workspace.

Test-only one-shot resource failures exercise cleanup at named boundaries. They do not demonstrate
arbitrary LVGL heap exhaustion recovery. Keep that gate, real power interruption, the signed COM13
migration, and the eight-hour release soak open until device runs record their evidence in
`docs/ota-release-readiness.md`.
