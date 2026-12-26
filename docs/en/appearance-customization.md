# Device Appearance Resources

> [简体中文](../appearance-customization.md)

RodakOS loads a signed local package containing a boot logo, Home wallpaper, and theme. Rodak compiles text, TTF, and PNG/JPEG sources on the desktop, while ESP32-S3 receives compiled pixels and a bounded timeline. Firmware retains its built-in EDIX `RODAKOS` animation. Appearance resources never modify the main firmware, immutable Recovery, or flash partitions.

Under Architecture V2.1 (`rodakos_modules/rodakos_ui/CMakeLists.txt`), `appearance` is a Stage A feature separate from light `ui` and `motion`. Enabling `appearance` compiles `rodakos_modules/rodakos_ui/phone_ui/boot_animation.cc`, `rodakos_modules/rodakos_ui/phone_ui/theme_presets.cc`, and `rodakos_modules/rodakos_ui/phone_os/appearance_service.cc`, links `rodakos_modules/rodak_appearance/`, and defines `RODAKOS_APP_THEMES` plus `RODAKOS_SETTINGS_THEMES` (`rodakos_modules/rodakos_apps/apps/app_features.h`). The default `rymcu_bigsmart` board recipe enables `appearance` and `motion`. Declarative product recipes must list `appearance` explicitly.

This page describes the current firmware implementation. Host tests, compiler checks, and firmware builds do not prove wireless hardware acceptance. Physical touch approval, download, reboot adoption, power-cut recovery, SD card timing, and panel readability require dedicated device evidence.

## Device workflow and publisher pinning

1. Pair BigSmart with Rodak and configure a reachable device-service origin. The supported product key is `rymcu-bigsmart`.
2. In Rodak, edit the appearance, generate a preview, and publish that previewed release. The default preset uses EDIX `RODAKOS`, 2500 ms duration, and letter entrance.
3. Open the device **Themes** app, tap **Publisher**, tap **Read / Refresh**, and compare **Publisher Fingerprint** with Rodak. Exit remote control, then physically touch **Fingerprint Matches, Confirm Trust**. Both press and click events must come from physical touch hardware while the displayed key stays unchanged. Remote pointer events and serial commands cannot grant trust.
4. Wait for `pending_reboot`, then restart the device. Downloading never restarts an active application. Check the device's `applied` status and `activeRevision` report after reboot to confirm adoption.

Deployments use RSA-2048/SHA-256 signatures, where `keyId` is the SHA-256 digest of SPKI DER. The screen displays the first 32 hexadecimal characters in groups of four. Firmware saves the full key ID, public key, and origin in the `appearance` NVS namespace. This mechanism pins a public key rather than using a numeric PIN. Any new key or changed origin requires fresh physical touch approval, and device identity revocation clears publisher trust.

Rodak's legacy service uses HTTP on a trusted LAN. Signatures authenticate package integrity and origin without encrypting Bearer tokens, download tickets, or package contents, and firmware enforces no private-IP filter. Plaintext public HTTP is unacceptable for production deployments. The optional [trusted server transport](trusted-server-discovery.md) supplies a direct Rodak HTTPS listener and a USB-installed certificate and hostname pin. In pinned mode, every Appearance API and artifact request uses the pinned HTTPS origin with no public-CA or plaintext fallback.

Switching from HTTP to HTTPS changes the publisher origin and requires physical touch approval once. Ordinary LAN IP changes keep the stable logical hostname, whereas changing the HTTPS port changes the origin again. Automated server discovery never rewrites `appearance` publisher trust on the owner's behalf.

Every request requires device authentication. Download tickets bind the device, deployment, and `tokenVersion`, expire after ten minutes, and reject superseded deployments. Firmware builds fixed paths under its configured origin and disables HTTP redirects:

- `GET /api/v1/aiot/appearance/publisher`
- `POST /api/v1/aiot/appearance/download-ticket`
- `GET /api/v1/aiot/appearance/manifests/:deploymentId?ticketId=…`
- `GET /api/v1/aiot/appearance/artifacts/:deploymentId?ticketId=…`

The server supports single-range requests. Firmware starts with a full `GET` and resumes valid partial files with `Range: bytes=N-`. An HTTP 206 reply must match the exact start, end, total size, and remaining byte count, while an HTTP 200 reply resets the partial file before writing. Transient errors retry after 5, 15, and 60 seconds for at most three retries. An HTTP 401 refreshes device authentication once, and a second rejection fails permanently. Exhausted retries require fixing the cause and publishing a new revision.

## RAP1 and signed manifest

Each package contains a 16-byte header, UTF-8 JSON metadata, and contiguous pixel data. Resource offsets measure from the start of the pixel payload, and all header integers after the ASCII magic use little-endian byte order.

| Offset | Bytes | Value |
| --- | ---: | --- |
| 0 | 4 | ASCII `RAP1` |
| 4 | 2 | Version `1` |
| 6 | 2 | Width `320` |
| 8 | 2 | Height `240` |
| 10 | 2 | Resource count |
| 12 | 4 | JSON byte count |

Schema `rodak-appearance-v1` defines animation kind, template, colors, duration, units, optional wallpaper, theme, and resources. Units specify `resourceId/x/y/startMs/durationMs` using upper-left coordinates and SmoothStep easing. `letters` and `rise` translate upward from `y + 10`, whereas `fade` fades in place. After the configured display duration and system readiness, the root layer fades out over 220 ms. A 33 ms LVGL timer advances frames by real elapsed ticks. Desktop preview timing does not guarantee hardware boot time.

| Format | Layout |
| --- | --- |
| `a4` | `ceil(width/2)` bytes per row, left pixel in high nibble, expanded `× 17` to A8 |
| `rgb565` | Little-endian RGB565, two bytes per pixel |
| `rgb565a8` | Contiguous RGB565 color plane followed by a full one-byte alpha plane |

The manifest envelope `{ signedPayload, signature, keyId }` signs the raw Base64-decoded UTF-8 payload bytes using RSA-2048/SHA-256. Callers must verify the signature over those exact bytes without parsing and reserializing first. The signed payload binds deployment ID, device ID/Key, product key, revision, mode, release ID, package byte size, SHA-256 digest, dimensions, and key ID. Firmware rechecks the file digest and metadata bounds when loading from SD.

Desired shadow delivers `appearance.{deploymentId,releaseId,revision,mode,keyId}`. Reported shadow publishes capabilities, active and pending revisions, status and progress, trusted publisher, failure reason, theme source, and boot timings. Partial desired-shadow updates (such as light controls) leave appearance fields intact. Appearance state and signing keys remain independent of firmware OTA.

## Startup, memory and SD budgets

| Limit | Value |
| --- | --- |
| Display | 320 × 240 |
| Package / JSON | 512 KiB / 16 KiB |
| Decoded resource data | ≤ 384 KiB, including animation and wallpaper |
| Private JSON allocations | ≤ 96 KiB shared across appearance JSON nodes and print buffers, including 16-byte allocation headers |
| Input / staging buffers | Metadata ≤ 16 KiB, small file / HTTP input ≤ 8193 bytes each, download IO 4096 bytes |
| Desired appearance JSON | ≤ 1024 bytes, exactly five protocol fields, projected by MQTT into a fixed 384-byte buffer |
| Animation units | Up to 32 units, plus one wallpaper |
| Duration | 1000–5000 ms, default 2500 ms |
| Wallpaper | RGB565, 153600 bytes (150 KiB) |
| Boot-load acceptance | 1500 ms from `BeginBootLoad()` |
| Free SD space before download | Remaining package bytes + 8192 bytes |

Desktop imports accept files up to 16 MiB and images up to 4096 × 4096. Text inputs allow one line of up to 32 Unicode code points at 16–80 px using a font that covers every character. Boot logos require PNG input, while wallpapers accept PNG or JPEG. No font parser or script engine runs on the device.

`BeginBootLoad()` starts right after Board Manager initialization and overlaps display setup, while built-in mode skips SD waiting. `WaitBootAssets()` waits only for the remaining budget window. Missing, corrupt, or slow assets fall back to built-in appearance for the current boot, and late reads cannot replace an active UI. This deadline bounds main-thread waiting and adoption without preempting blocking SD-driver calls. Pixel buffers allocate in PSRAM. Firmware frees non-wallpaper animation buffers after playback, while `PhoneUi` retains the shared Home wallpaper.

A bounded private JSON allocator isolates appearance parsing without altering global cJSON hooks. Firmware streams RGB assets directly into target PSRAM buffers and expands A4 rows through a ≤ 160-byte internal buffer. Decoding never holds a full package buffer or full package JSON tree in RAM. Boot verification frees its cloud configuration copy, manifest text, and signature scratch state before allocating pixels. The download worker starts only after boot loading and animation playback finish, so HTTP buffers never overlap boot animation pixels. State persistence and shadow reporting may still use the private JSON budget while wallpaper pixels remain loaded. The two controlled budgets total 480 KiB, and a full-screen RGB565A8 logo plus RGB565 wallpaper uses 384000 bytes within the 384 KiB pixel cap.

These counters cap decoded pixels and private JSON allocations rather than total system PSRAM consumption. Descriptors, STL strings and containers, serialized JSON copies, global MQTT JSON, SDK transport buffers, heap metadata, and other services sit outside those counters. Current builds allow ordinary `malloc` calls above 512 bytes to allocate in PSRAM, so actual peak overhead requires live free-PSRAM measurements on hardware.

SD directory `/rodakos/appearance/` holds dual slots `a.rap` and `b.rap`, matching `.manifest` files, temporary `.rap.part` downloads, and `a.part.meta` / `b.part.meta` resume metadata carrying the origin and signed manifest. Before resuming, the worker checks the new download ticket against that saved binding. Valid partial prefixes survive retries and reboots, while bad signatures, hash mismatches, invalid byte ranges, or superseded deployments discard the partial file. The worker verifies, syncs, and renames the inactive slot before committing pending state in NVS. Two installed slots take roughly 1 MiB plus manifests, and an active download may add one temporary package. NVS namespace `appearance`, key `state`, stores publisher trust, active/pending/previous revisions, trial/rejected revisions, and the local theme override.

Firmware records a pending revision as a persisted boot trial before rendering it, and the main loop marks it healthy once startup and boot animation complete. An unconfirmed trial rolls back on the next boot, falling back to the previous valid package or built-in assets. Power-cut atomicity across SD file pairs and NVS transitions still requires dedicated hardware fault testing.

## States and local theme

Reported states are `idle`, `awaiting_trust`, `waiting_device`, `deferred_busy`, `downloading`, `pending_reboot`, `applied`, `failed`, `fallback`, and `superseded`. Only `applied` confirms adoption, while `error` and `fallbackReason` explain failures. Firmware defers downloads during active boot trials, firmware OTA, voice or recording sessions, screen or camera streaming, or whenever the largest free internal RAM block drops below 8192 bytes. Once MQTT connects, the main loop retries deferred scheduling periodically.

Picking a theme preset in the **Themes** app applies that preset and its default primary color immediately as a local override while keeping the active boot animation and wallpaper. Normal reboots preserve the local override, whereas adopting a newer online deployment clears it. Global RodakOS widgets and `PhoneUi` share the same color tokens, and primary button text picks dark or light foregrounds for contrast.

**Restore Built-in** publishes a signed built-in deployment without downloading a `.rap` package. The built-in baseline uses the EDIX animation, no custom wallpaper, the Dark preset, and primary `#79cbff`. Adopting it clears any prior local theme override, though the user may pick a local preset again afterward.

## Implementation and verification

- [AppearanceService](../../rodakos_modules/rodakos_ui/phone_os/appearance_service.h): download worker, publisher pinning, dual-slot SD storage, and NVS state machine.
- [AppearanceStatusSnapshot](../../components/rodakos_cloud/phone_os/appearance_status.h): shared snapshot struct exposed to UI and Device Cloud layers.
- `rodakos_modules/rodak_appearance/`: RAP1 metadata parser, RSA signature verification, and revision policy.
- [BootAnimation](../../rodakos_modules/rodakos_ui/phone_ui/boot_animation.h): LVGL animation layer and elapsed-tick playback.
- [PhoneUi](../../rodakos_modules/rodakos_ui/phone_ui/phone_ui.h), Home, Themes, and Settings apps: Home wallpaper, unified theme tokens, and physical-touch trust confirmation.
- `tests/home_ui/`: production LVGL rendering and lifecycle host suite (using a host stub font for the built-in logo).

The Rodak desktop application provides the appearance editor and publishing UI. Host test suites do not replace physical touch approval, ST7789 panel output, slow-SD timing, or wireless delivery verification on hardware.
