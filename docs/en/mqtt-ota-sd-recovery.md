# Rodak MQTT And SD Recovery OTA

> [简体中文](../mqtt-ota-sd-recovery.md)

RodakOS uses Rodak's unified MQTT v2 bootstrap for device telemetry and OTA coordination. `OtaUpdateService` (`components/rodakos_cloud/phone_os/ota_update_service.h` and `components/rodakos_cloud/phone_os/ota_update_service.cc`) delegates staging, boot confirmation, and persisted outcome reporting to an `OtaStagingBackend` (`components/rodakos_cloud/phone_os/ota_staging_backend.h`).

## OTA Staging Backends

RodakOS ships two staging backends:

1. **SD-staged Recovery OTA** (`SdRecoveryOtaStagingBackend` in `rodakos_modules/rodakos_storage/phone_os/ota_sd_recovery.h` and `rodakos_modules/rodakos_storage/phone_os/ota_sd_recovery.cc`): targets 16 MiB `partitions_16m.csv` boards such as `rymcu_bigsmart`. The main image stages the candidate on the SD card, and an immutable factory recovery application writes it to the single internal `ota_0` slot.
2. **Direct A/B Flash OTA** (`DirectAbOtaStagingBackend` in `components/rodakos_cloud/phone_os/ota_direct_ab.h` and `components/rodakos_cloud/phone_os/ota_direct_ab.cc`): serves 4 MiB Direct A/B boards (`rymcu_esp32_devkitc`, `rymcu_esp32c3_devkitm_1`, `rymcu_esp32s3_devkitc_1`) and Standard `UserApp` products on `partitions_4m_ab.csv`. That table defines two `0x1d0000` (~1.81 MiB) application slots, `ota_0` and `ota_1`. The backend verifies the RSA-2048/SHA-256 v2 manifest via `VerifyDirectAbOtaSignature` and streams chunks to the passive slot with `esp_ota_begin/write/end`. It tracks state in the `ota_ab` NVS namespace with alternating 568-byte CRC32 records (`ab_slot_a` and `ab_slot_b`) and uses ESP-IDF bootloader rollback (`CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y`).

The sections below detail the 16 MiB SD-staged Recovery layout and hardware evidence for `rymcu_bigsmart`.

## Capacity Model

The 16 MiB flash layout (`partitions_16m.csv`) is:

| Partition | Offset | Size | Purpose |
| --- | ---: | ---: | --- |
| `nvs` | `0x9000` | `0x6000` | Device and application settings |
| `otadata` | `0xF000` | `0x2000` | Boot selection and rollback state |
| `phy_init` | `0x11000` | `0x1000` | PHY calibration |
| `ota_state` | `0x12000` | `0x6000` | Isolated OTA recovery journal |
| `recovery` | `0x20000` | `0x280000` | Immutable factory recovery image |
| `app` | `0x2A0000` | `0xD50000` | Main RodakOS image (`ota_0`) |
| `coredump` | `0xFF0000` | `0x10000` | Crash diagnostics |

The main slot is 13.3125 MiB. Release images should remain below 12.5 MiB so validation and future image-format overhead retain useful margin. A 10 MiB application image fits. A 16 MiB application image does not.

## Bootstrap And MQTT

[Rodak AIoT v1](rodak-aiot-contract-v1.md) defines the canonical identity and owner-approved onboarding flow. RodakOS uses `productKey = rymcu-bigsmart`, `protocol = rodak-aiot`, and Board Manager's separate `board.type = rymcu_bigsmart`. The device calls `bootstrap`, then `binding/request` and `binding/requests/{id}/status`. Only `confirmed` or `approved` returns the access token and unified MQTT configuration. A bound device may refresh through `auth/token` with its persisted secret. The older `register` and `activate` endpoints remain server compatibility paths rather than the RodakOS onboarding sequence.

RodakOS uses the returned access token as the MQTT password and HTTP Bearer credential. It accepts `unifiedMqtt` and `mqttConnectInfo` for the broker and topics payload, falling back to the server origin and standard device topics. A pending marker guards the commit of AIoT identity, MQTT, and realtime voice values. At boot, RodakOS ignores any candidate pair left incomplete by a reset and retries the binding or refresh flow.

RodakOS stores MQTT values in the `unified_mqtt` NVS namespace. After WiFi obtains an IP address, ESP-MQTT connects, publishes telemetry every 30 seconds, and publishes the reported shadow. It subscribes to desired shadow, OTA notification, command, and PC status topics, and uses ESP-MQTT auto-reconnect.

On boards with Board Manager ADC peripherals (including `rymcu_bigsmart`), `BatteryMonitor` (`components/rodakos_core/phone_os/battery_monitor.cc`) compiles the ADC reader when `CONFIG_RODAKOS_BATTERY_ADC` is active (`depends on ESP_BOARD_PERIPH_ADC_SUPPORT` in `components/rodakos_core/Kconfig.projbuild`). Telemetry then reports the board-backed `battery` percentage and `charging` state whenever ADC readings are valid. The firmware samples the battery divider from ADC2 CH0 (GPIO11) through the board's 2:1 divider. ADC1 CH2 (GPIO3) serves as the charge detector and reads active below the charging threshold. If an ADC read fails, or if `CONFIG_RODAKOS_BATTERY_ADC` is off without an injected `BatteryStateProvider`, the cloud payload omits `battery` and `charging` instead of guessing. Regular reports always keep `wifi_rssi`, `volume`, firmware version, and health counters.

Unpinned legacy setups use plain TCP (`mqtt://`) on the local network. Do not expose port 1883 beyond the trusted LAN. Pinned trusted-server setups use MQTTS (`mqtts://`, port 8883 by default, see [trusted server discovery](trusted-server-discovery.md)).

## OTA State Machine

```text
MQTT notify
  -> request HTTP download ticket
  -> request canonical manifest
  -> back up the running image to SD
  -> stream artifact to pending.bin.part
  -> verify size and SHA-256, fsync, rename to pending.bin
  -> atomically write the RSA signature to pending.sig
  -> persist pending in ota_state
  -> reboot into recovery
  -> verify SD image again
  -> esp_ota_begin/write/end into ota_0
  -> persist ready_to_boot and boot ota_0
  -> main app health confirmation
  -> persist confirmed
  -> MQTT connected confirmation
  -> promote SD backup and report HTTP result
  -> persist report_acknowledged
  -> clear the completed journal task
```

If the new main image resets before health confirmation, ESP-IDF bootloader rollback returns to the factory recovery image. Recovery persists `restoring` before touching `ota_0`, restores `installed.bin`, and advances through `rollback_ready` and `rollback_booting`. A power loss in any of those phases either repeats the restore or resumes the boot handoff. The restored main image marks the rollback as `confirmed` and reports the failed task to Rodak.

Local application health and Rodak connectivity remain separate gates by design. Reaching the end of local service and UI startup cancels ESP-IDF bootloader rollback and persists `confirmed`. A later MQTT connection completes server-side confirmation, promotes `pending.bin` to the installed backup, and reports success. A temporary LAN outage therefore never rolls back healthy firmware, and the previous SD backup stays available until connectivity returns.

Successful local confirmation emits `OtaUpdate: Local boot confirmation complete`. The wired flash script waits for this marker before attaching an interactive monitor with `--no-reset`. Resetting a `PENDING_VERIFY` image before this marker makes the bootloader mark it aborted on the next boot.

Result delivery retries transport failures with capped exponential backoff. A terminal 4xx business rejection ends the local task so one missing server task cannot block future OTA work. After an HTTP acknowledgement, the device persists `report_acknowledged` before cleanup so cleanup retries never repeat an acknowledged report. Rodak also handles duplicate terminal reports idempotently to cover lost HTTP responses or resets before journal persistence.

The recovery journal sits outside default NVS as alternating A/B blobs with a schema version, generation number, and CRC32. Recovery selects the newest valid generation and fails closed when neither copy is valid. It never erases default NVS or silently repairs a damaged OTA journal. Journal wire schema v1, its phase codes, record size, and field limits belong to the immutable Recovery ABI. Normal OTA images must keep writing v1. Changing the journal schema requires a wired migration that replaces both Recovery and the main application. The package manifest records the required `otaJournalSchemaVersion`.

## OTA Image Authentication

Signed OTA uses `manifestVersion: 2`, `signatureType: "rsa2048-sha256"`, and 512 lowercase hex characters in `signatureValue`. RSA-2048 PKCS#1 v1.5 signs the SHA-256 digest of these UTF-8 lines, including the trailing newline:

```text
rodakos-ota-v2
rymcu-bigsmart
ota_0
rsa2048-sha256
<taskNo>
<version>
<fileSize as an unsigned decimal integer>
<lowercase SHA-256>
```

Task and version fields reject control characters, journal length overflows, and embedded newlines. File sizes must be integers that fit `ota_0`. The main application verifies the signature before backing up the running image or downloading a candidate. It writes 512 signature bytes to `pending.sig.part`, checks flush and close, and renames the file to `pending.sig` before persisting the journal. The staged handoff verifies both files again while preserving journal v1 layout and phase codes.

Recovery verifies the signature and the entire candidate file before setting `applying` and before calling `esp_ota_begin()`. Rejection from `pending` records a failure and leaves `ota_0` untouched. Rejection while resuming an interrupted `applying` phase restores the installed backup because an earlier boot may have erased the main slot. The write pass rehashes every flashed byte and rejects mismatches before `esp_ota_end()` accepts the image. Rollback checks the backup hash anchored in the internal journal, which the SD card alone cannot replace.

Configure both firmware builds with `-DRODAK_OTA_PUBLIC_KEY=<absolute PEM path>`. This option embeds only an RSA-2048 public key and its SHA-256 fingerprint. An unconfigured development build boots normally but rejects all signed OTA tasks because source contains no default trust root. Keep private keys outside the repository. Test keys belong in ignored build directories and never qualify a release for production.

`tools/sign_ota_manifest.ps1` checks that the private key matches `VerificationKeyPath`, hashes the image bytes, signs the metadata, and verifies the signature. Packaging requires matching trust fingerprints across the main image and Recovery, matching compiled and application versions, a valid signature, and zero fault-injection markers. The Rodak manifest endpoint must deliver the exact same `taskNo`, `version`, size, checksum, and signature. Changing a task requires signing again. Rodak attaches that per-task signature through `server:attachOtaTaskSignature` and never notifies an unsigned v2 task. Real Rodak OTA verification with this flow passed in 099.

Installing this verifier requires a wired Recovery migration even though the journal ABI remains v1. An unsigned factory Recovery cannot gain signature verification through a main-only OTA, and key rotation likewise requires a wired Recovery migration. Save a verified full flash backup before migrating. Never infer trust from a manifest version field alone.

See [OTA release readiness](../ota-release-readiness.md) for release fault tests. Software resets test state-machine resumption, whereas power-loss behavior across FAT and flash requires controlled power-cut testing.

## MQTT Worker Resources

MQTT reserves one 8 KiB internal-SRAM worker before local wake monitoring starts. Bootstrap, credential refresh, connected initialization, and message processing reuse this worker while telemetry timers only schedule work. NVS access requires an internal-SRAM stack. Incoming messages use an eight-entry queue with overflow diagnostics, while connection and refresh events use coalesced flags. `PUBACK` handling stays in the MQTT callback so a worker waiting on an acknowledgement never blocks delivery.

A WiFi IP address alone does not prove MQTT recovery. Check serial logs for `Unified MQTT connected`, incoming PC status, fresh Rodak connected and shadow events, and at least two telemetry reports. Earlier per-event 6 KiB task creation could fail silently when the largest free internal block dropped to 5 KiB after WiFi connected. The firmware now logs worker reservation failures and stack high-water marks. Passing this check still does not establish memory headroom for OTA download and report tasks or active AEC.

Trusted TLS runs consumed 5244 bytes of the old 6144-byte worker stack, leaving 900 bytes. The 8 KiB internal-SRAM worker restores stack margin for NVS operations. It runs separately from ESP-MQTT's 6 KiB MQTTS task, whose minimum free stack is logged from SDK callbacks. Two 24-row RGB565 display DMA buffers save 20 KiB compared with the earlier 40-row layout on this 320-pixel board.

The main firmware disables `ESP_WIFI_IRAM_OPT` and `ESP_WIFI_RX_IRAM_OPT` to return shared SRAM to runtime allocations. Static WiFi TX buffers stay at 8, while RX buffers and the receive BA window stay sized for PSRAM. This change trades peak WiFi throughput for internal SRAM headroom and does not alter wire protocol compatibility.

Keep internal heap, DMA free and largest-block counts, and worker stack diagnostics in the serial `MQTT health` line. Placing Mbed TLS I/O buffers in PSRAM does not remove internal DMA allocations inside hardware SHA and AES drivers. Any crypto allocation failure invalidates stability acceptance even if telemetry still arrives. `battery` and `charging` are declared read-only properties in the `rymcu-bigsmart` Thing Model, and undeclared telemetry fields trigger Rodak validation warnings.

The MQTT gate passes only when serial logs show `Unified MQTT connected`, incoming PC status, two telemetry reports, and a reported shadow. Captured logs must retain internal free heap, largest free block, and worker stack headroom from `MQTT health`. This gate does not prove headroom for OTA download or report tasks, active AEC, credential rotation, or peak traffic.

## Build Artifacts

Activate ESP-IDF, then run:

```powershell
. .\activate_idf.ps1 -Version v6.0.2
.\build_ota_bundle.ps1 -SigningKeyPath C:\secure\ota-private.pem `
  -VerificationKeyPath C:\secure\ota-public.pem `
  -SigningTaskNo <rodak-task> -SigningVersion <compiled-version>
```

The script regenerates the Board Manager component before every package build so stale generated code never enters Recovery or OTA artifacts.

The package contains:

- `rodakos_sd_recovery_merged.bin`: 16 MiB first wired migration image, flashed at `0x0`.
- `rodakos.bin`: sole image uploaded to a standard Rodak OTA package.
- `rodakos_recovery.bin`, bootloader, and partition table for factory servicing.
- `manifest.json` with authenticated main-image metadata and `ota-public.pem` with its verification key.

Do not run root `idf.py flash` or `idf.py app-flash` with this partition layout. ESP-IDF targets the factory partition for those commands, whereas the root project builds the main image for `ota_0`.

## First Migration

The legacy application cannot migrate from the old factory and storage partition table in place. Back up required settings, then run a wired flash erase and write the merged image. The erase clears legacy NVS and internal FAT contents by design.

## Security Boundary

SHA-256 detects corruption without authenticating the image publisher. Unsigned builds must stay confined to a trusted local network. Production rollout requires signed application images and signature verification in Recovery before `esp_ota_begin()`.

### 2026-10-12 End-to-end Rodak OTA (098)

Run 098 fixed three defects that blocked live Rodak OTA. First, the device received `ota/notify`, but allocating a 10 KiB internal-RAM `ota_download` stack failed when the largest block was 8,192 bytes, dropping the notification. `ota_download` now allocates its stack in PSRAM and dispatches flash or NVS steps to the `app_main` internal stack via task notification. A static 10 KiB internal stack was rejected because it broke the 8 KiB remote Camera gate. Second, OTA HTTP requests never renewed the 10-minute AIoT access token and failed with HTTP 401 after ten minutes of uptime. Requests now renew tokens near expiry and invalidate cached tokens on HTTP 401 before retrying. Third, the 6 KiB `ota_report` task overflowed during post-401 credential refresh, so refresh now runs on the internal stack, and SD backup time dropped from 225 s to 14 s. Package `20261012-192434` (main SHA-256 `6750ed82…`) updated to `dev.2` via Rodak 20 minutes after boot with an expired token, ending `succeeded` without 401, overflow, or panic (serial SHA-256 `d7d2cdfb…`). Remote Camera kept its 8,192-byte largest internal/DMA block. Stale server `firmwareVersion` after OTA and per-task signing remained open until 099 below, so release stayed **NO_GO**.

### 2026-10-12 Rodak per-task signing and firmware version (099)

Rodak closed both server gaps from 098 in Rodak server commits `d7c41b3e` and `dd8bad4c`. First, Rodak previously recorded `firmwareVersion` only at registration. It now updates `firmwareVersion` from the `firmware` field in telemetry and reported shadow after OTA, Recovery rollback, or wired flashing without re-registration. Second, because v2 signatures cover `taskNo` assigned at task creation, the `server:attachOtaTaskSignature` IPC accepts the signed manifest from `tools/ota_security.py sign`. Rodak checks task ID, version, size, and SHA-256 against the release snapshot, verifies the RSA signature with the public key, and serves it in manifest responses. The private key stays offline. Any `manifestVersion: 2` task without an attached signature remains `pending`, emits no `ota/notify`, and returns HTTP `409` on manifest fetches.

Live OTA verification ran without direct database edits on package `20261012-194546`. Rodak held task `ota_1791813228456_b1864b48` while unsigned, then started the campaign after signature attachment and updated the device from `0.1.2-dev.1` to `dev.2`. The task ended `succeeded`, telemetry updated `firmwareVersion` to `dev.2`, and serial logs showed zero panics (serial SHA-256 `a0b09508…`). Before that OTA, the first post-restart telemetry also corrected the stale `dev.2` record from 098 back to `dev.1`. Power-cut faults, concurrent TLS and NVS faults, production signing, and the eight-hour soak remained open, so release stayed **NO_GO**.

### 2026-10-13 Main-side OTA interruption matrix (100)

All six Main-side reset boundaries in the interruption matrix passed on hardware with one signed Rodak OTA each (`dev.1` → `dev.2`, zero direct database writes). Each trial used a one-shot software reset (`esp_restart`) rather than a power cut. Every task finished `succeeded` on `dev.2` with zero panics in serial logs.

| Trial | Boundary | Result |
| ----- | -------- | ------ |
| m100a | `after_download_fsync` | Reboots on `dev.1` without entering Recovery. After the server fix below, the resent task downloads again and updates. |
| m100b | `after_pending_sidecar` | Reboots on `dev.1` without entering Recovery. With no journal entry yet, the device accepts the resent task and updates. |
| m100c | `after_pending_journal` | Reboots on `dev.1`, resumes staged acknowledgement, and hands off to Recovery to flash `dev.2`. |
| m100e | `after_boot_confirmation` | Resets on first `dev.2` boot after persisting `confirmed`. The next boot keeps `dev.2` and reports completion. |
| m100f | `after_result_http_ack` | Resets after Rodak records the HTTP result. The next boot clears local state without double-counting on Rodak. |
| m100g | `after_report_acknowledged` | Resets after persisting `report_acknowledged`. The next boot removes the completed journal entry and signature sidecar. |

Trial `m100a` exposed one server defect. When a device reset before writing its OTA journal, it forgot the task while Rodak resent only `pending` or `notified` tasks, stranding `in_progress` tasks. Rodak now resends an in-progress task when the device resubscribes (Rodak server commit `bfdbe0c2`). The device journal still rejects duplicate notifications for any task already staged, installing, or awaiting report delivery.

Trial `m100d` is void because serial capture closed during USB re-enumeration on Recovery reboot. The capture tool now reopens the port automatically, and `m100e` repeated that boundary cleanly. Serial log SHA-256 digests were `218ee072…` (`m100a`), `c3d50adf…` (`m100a` resume), `eab4d51c…` (`m100b`), `e89d0c01…` (`m100c`), `2148e62e…` (`m100e`), `ff4ac133…` (`m100f`), and `61bf3a77…` (`m100g`). Afterward, the device returned to baseline `dev.1` package `20261012-192434`.

Both-side and Recovery-side rows remained open after 100 because the normal flash script rejects any Recovery differing from the immutable baseline. Real power cuts during download, FAT flush or rename, and flash erase or write still require a power-switching fixture. Release stayed **NO_GO**.

### 2026-10-13 Recovery-side OTA interruption matrix (101)

All 15 Both-side and Recovery-side reset boundaries passed on hardware, completing hardware evidence for every software-reset row in the interruption matrix. Each trial ran one per-task signed Rodak OTA without database edits using a temporary fault-injection Recovery build. Every trial used a one-shot software reset rather than a physical power cut, and zero panics occurred.

- Before testing, `esptool` read back and saved the full 2.5 MiB Recovery partition. For each trial, the runner erased Recovery, wrote the fault-injection Recovery, restored `ota_0` to baseline `dev.1` package `20261012-192434`, and verified all three regions.
- Image-write boundaries (`r101a`–`r101f`): `after_applying_state`, `before_image_erase`, `after_image_erase`, `during_image_write`, `after_image_write`, and `after_ready_to_boot` each triggered one reset. Recovery re-verified and reflashed the candidate (or resumed first boot at `after_ready_to_boot`), and all six tasks ended `succeeded` on `dev.2`.
- Journal A/B boundaries (`r101g`–`r101i`): Recovery injected a reset at `before_journal_set`, `after_journal_set`, and `after_journal_commit`. On reboot, Recovery selected the newest valid generation and completed all three updates (`succeeded`).
- Restore boundaries (`r101j`–`r101o`): a `dev.2` image with one flipped byte in flash-mapped code matched its signed size and SHA-256 manifest, passing SD verification before failing `esp_ota_end` with `ESP_ERR_OTA_VALIDATE_FAILED`. Across all six restore reset points, Recovery restored `dev.1` and Rodak recorded `failed` with `RECOVERY_FLASH_FAILED` ("New firmware failed to boot, previous version restored"). A pre-trial baseline Recovery run produced the same rollback.

After the trials, `esptool` restored baseline Recovery (`ffa412eb…`) and confirmed a byte-identical partition readback (SHA-256 `c69e24d6…`). `flash_and_test.ps1 -VerifyOnly` passed with the device back on baseline `dev.1`. Full serial SHA-256 digests appear in [OTA release readiness](../ota-release-readiness.md).

Physical power cuts during download, FAT flush or rename, and flash erase or write still require a controlled power fixture. Release stayed **NO_GO**.

### 2026-10-13 TLS/NVS concurrent failures and Camera-time AES (102-104)

Four one-shot fault-injection trials passed on hardware: mid-download TLS read failure, credential-refresh TLS failure, OTA journal write reported as failed, and MQTT credential write reported as failed. In ESP-IDF 6, `nvs_set_*` writes flash immediately while `nvs_commit` is a no-op, so an injected save error can leave new bytes persisted despite returning failure.

This round fixed three firmware defects. First, a `kPending` journal persisted before a simulated error previously stranded the device on the old image until reboot (`e6502cd`). Second, spawning a 6 KiB retry task failed under internal-RAM fragmentation, so the retry worker now runs handoff on its own stack (`00ffd9a`). Third, an unsaved-result report loop previously held the SD lock indefinitely and now stops after 2 minutes (`e6502cd`).

During remote Camera streaming, hardware AES failed allocation 316 times. WebRTC encrypts SRTP in place in PSRAM, and ESP-IDF allocated unaligned-output bounce buffers from internal DMA RAM. Commit `3def20e` allocates those bounce buffers from 64-byte-aligned PSRAM instead, yielding zero AES failures across a 74 s Camera stream.

MQTT reconnect cannot coexist with remote Camera because MQTT disconnect revokes the video stream lease by design. Triggering voice wake during remote Camera failed WebSocket task creation (3.3–3.5 KB internal free, 1,600 B largest block), leaving an open Camera-time memory defect. Release stayed **NO_GO**.

### 2026-10-14 Voice takes priority over the remote Camera (105)

Commit `78a5c82` stops an active remote Camera stream before a voice session opens its WebSocket. During Camera streaming, the largest free internal block drops near 1 KB and blocks voice WebSocket task creation. The new `SetBeforeTransportCallback` hook stops remote Camera after audio capture starts and before WebSocket transport opens.

On hardware (`105a`, `105e`), stopping remote Camera took 320–440 ms and raised the largest free internal block to 6.1–6.6 KB. Voice WSS connected across all four rounds with zero AES allocation errors, WebSocket task failures, or panics.

One fragmentation residue remained open after 105. After the first voice session following a remote Camera session, an 84 B allocation split the 8 KiB free span and capped the largest block at 6,144 B. Camera alone, voice alone (`105d`), and voice before Camera (`105e`) did not leave that split. The local on-screen Camera app holds exclusive audio focus by code inspection (not hardware-tested here) and blocks voice wake. Release stayed **NO_GO**.

### 2026-10-14 Residue after the first voice session that follows Camera (106)

Heap tracing identified the 84 B block splitting the 8 KiB span as the lwIP per-thread semaphore for the long-lived `wake_notify` task. lwIP allocates that semaphore from internal RAM on the task's first socket write and retains it for the life of the task. When that first write followed a Camera session, heap fragmentation placed the 84 B block inside the 8 KiB span.

Commit `a75ecba` calls `netconn_thread_init()` during `wake_notify` startup so lwIP allocates the semaphore at boot. On hardware, a cold boot followed by remote Camera and a voice session ended with an 8,192 B largest internal block (`106b`, versus 6,144 B in `106a`). Two additional rounds also ended at 8,192 B (`106c`). Release stays **NO_GO**.
