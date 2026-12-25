# OpenOS Comparison And RodakOS Decisions

[简体中文](../openos-comparison.md)

This document records the July 21, 2026 source review of
[openplace1/OpenOS](https://github.com/openplace1/OpenOS). It serves as a design input, not a
dependency proposal. The review covers revision
[`9205751506fea3fca57ce2f16f0f4ccaff6745eb`](https://github.com/openplace1/OpenOS/commit/9205751506fea3fca57ce2f16f0f4ccaff6745eb),
committed on July 20, 2026.

## Executive Decision

RodakOS keeps its ESP-IDF 6.0.2, Board Manager, LVGL 9.3, `PhoneServices`, and Recovery or Direct
A/B OTA foundations. It implements Lock Screen, Control Center, and Home organization as native
RodakOS features. It does not import the OpenOS OSA runtime, package format, direct-drawing SDK, or
writable-SD privilege model.

OpenOS is an Arduino firmware that runs replaceable UI scripts from an SD card on a classic ESP32
CYD board. RodakOS is an ESP-IDF firmware with explicit board adapters, services, native app
lifecycles, two-stage compile-time trimming, and signed OTA layouts. Their useful overlap lies in
product behavior and package-install transaction design, not in runtime architecture.

## Platform Comparison

| Area | OpenOS at reviewed revision | RodakOS direction |
| --- | --- | --- |
| Target | Classic ESP32 CYD / ESP32-2432S028R | ESP32-S3 RYMCU BigSmart (`phone-os`) plus 4 MiB ESP32 / ESP32-C3 / ESP32-S3 AIoT nodes |
| Framework | Arduino with PlatformIO | ESP-IDF 6.0.2 |
| Display/input | ILI9341, TFT_eSPI, XPT2046 | ST7789, LVGL 9.3, cached GT911 bridge (plus compact SPI/I2C displays) |
| Memory assumption | No PSRAM required | 8 MiB PSRAM on BigSmart. Zero PSRAM required on 4 MiB Standard nodes |
| App delivery | SD-hosted OSA scripts and bytecode | Statically linked native apps with Stage A/B trimming. Future MiniApps stay separate |
| Hardware access | Runtime builtins call WiFi, SD, Bluetooth, and backlight directly | Apps call `PhoneServices` or `AppCtx`. Adapters own raw board APIs |
| Update layout | 3 MiB `huge_app.csv`, no OTA path | Immutable Recovery + SD staging on BigSmart, or signed Direct A/B on 4/8/16 MiB nodes |
| Bluetooth | Classic Bluetooth SPP | ESP32-S3 and ESP32-C3 do not support Classic Bluetooth |

OpenOS states its hardware and build setup in its
[README](https://github.com/openplace1/OpenOS/blob/9205751506fea3fca57ce2f16f0f4ccaff6745eb/README.md#L52-L63)
and [PlatformIO configuration](https://github.com/openplace1/OpenOS/blob/9205751506fea3fca57ce2f16f0f4ccaff6745eb/platformio.ini#L11-L19).
That configuration does not pin the framework package version. During an earlier PlatformIO 6.1.19
build check, PlatformIO reported `oplatform_packages` as an ignored option. The misspelled
toolchain override therefore has no effect.

## Runtime And Lifecycle

OpenOS routes four global states (`LOCKSCREEN`, `HOMESCREEN`, `IN_APP`, and `CONTROLCENTER`) in
[`main.cpp`](https://github.com/openplace1/OpenOS/blob/9205751506fea3fca57ce2f16f0f4ccaff6745eb/src/main.cpp#L222-L230).
The loop recycles one reusable `OSAApp` instance across Home, Lock Screen, and normal apps. It
allocates a second `OSAApp` on demand for Control Center
([overlay path](https://github.com/openplace1/OpenOS/blob/9205751506fea3fca57ce2f16f0f4ccaff6745eb/src/main.cpp#L564-L637)).
Closing Control Center reruns setup for the underlying app. OpenOS defines no native
`Create/Resume/Pause/Destroy` lifecycle
([`OSAApp`](https://github.com/openplace1/OpenOS/blob/9205751506fea3fca57ce2f16f0f4ccaff6745eb/src/Applications/OSAApp.cpp#L14-L90)).

OSA is a custom interpreter and bytecode VM with fixed caps of 512 lines, 96 variables, 24
functions, 8 KiB bytecode, and an instruction or time budget
([runtime limits](https://github.com/openplace1/OpenOS/blob/9205751506fea3fca57ce2f16f0f4ccaff6745eb/src/Runtime/OSARuntime.h#L6-L19)).
At the reviewed revision, `OSARuntime.cpp` spans about 6,213 lines and `PackageManager.cpp` spans
about 1,586 lines. Importing that runtime would add a second UI, lifecycle, service, and storage
model to RodakOS.

RodakOS enforces these lifecycle rules instead:

- `PhoneAppHost` alone owns `OnCreate`, `OnResume`, `OnPause`, and `OnDestroy`.
- Candidate app creation is transactional. A creation failure leaves the current app running.
- Lock Screen and Control Center run as `PhoneShell` overlays on `lv_layer_top()`, not as
  `PhoneApp` instances.
- Music playback, recording, synchronization, and continuous background tasks live in services
  rather than retained UI objects.

## Home And Shell Features

OpenOS Home demonstrates useful user interactions: long-press actions, drag ordering, folders, and
app removal. Its top level holds a fixed 16-slot 4x4 grid without pagination, and each folder holds
up to 12 entries
([`Home.h`](https://github.com/openplace1/OpenOS/blob/9205751506fea3fca57ce2f16f0f4ccaff6745eb/src/Applications/Home.h#L34-L50)).
`Home.cpp` serializes layout entries by display name rather than by a stable package ID
([`Home.cpp`](https://github.com/openplace1/OpenOS/blob/9205751506fea3fca57ce2f16f0f4ccaff6745eb/src/Applications/Home.cpp#L177-L263)).
Duplicate names and app renames can corrupt that layout.

RodakOS implements those product ideas under stricter invariants:

- Home projects 4x3 LVGL pages from `PhoneAppRegistry` and renders dynamic page indicators.
- Ordering and folders persist stable descriptor IDs in a versioned JSON schema. See
  [Home layout](home-layout-design.md).
- Registry reconciliation drops missing or duplicate IDs and appends newly registered apps.
- Long-press and tap-launch gestures stay distinct so releasing after an edit drag never starts an
  app.
- The model reports capacity overflow explicitly instead of dropping apps silently.

## Security And Capability Boundary

OpenOS sandboxing rewrites file paths at the script API layer rather than isolating processes,
FreeRTOS tasks, MPU regions, or memory
([filesystem sandbox](https://github.com/openplace1/OpenOS/blob/9205751506fea3fca57ce2f16f0f4ccaff6745eb/src/Runtime/OSARuntime.cpp#L3402-L3443)).
Sensitive runtime builtins still access WiFi, SD storage, Bluetooth, backlight, and system actions
directly. Privilege checks restrict root status to fixed system paths and official OPK entries
([privilege path](https://github.com/openplace1/OpenOS/blob/9205751506fea3fca57ce2f16f0f4ccaff6745eb/src/Runtime/OSARuntime.cpp#L3605-L3628)).
System scripts stored on a writable removable SD card still allow physical replacement. Stored WiFi
credentials and the lock code rely on fixed-key XOR obfuscation
([`Crypto.h`](https://github.com/openplace1/OpenOS/blob/9205751506fea3fca57ce2f16f0f4ccaff6745eb/src/Applications/Crypto.h#L5-L30)).

In RodakOS, native `PhoneCapability` flags remain descriptive metadata, not an enforcement
boundary. Any future untrusted MiniApp runtime must enforce six boundaries:

- Insert a capability broker between untrusted code and system services.
- Isolate per-app storage roots and settings namespaces.
- Bound memory, execution time, LVGL object count, and network requests.
- Never pass raw `PhoneServices`, board handles, LVGL root screens, or `PhoneNavigation`.
- Check package and manifest signatures against an immutable verification key.
- Enforce explicit policies for camera, microphone, network, notifications, and background work.

The current RodakOS swipe Lock Screen acts only as a privacy cover and accidental-touch barrier. It
does not authenticate the user. It does not protect the early USB MSC boot mode, removable SD card
files, external flash, or NVS without secure boot, flash encryption, and credential policies.

## Package Management Lessons

OpenOS package management includes sound local transaction mechanics: stable package ID and version
fields, path-traversal checks, per-file and total size limits, CRC/SHA checks, staging, backup, and
rollback before activation
([ZIP validation](https://github.com/openplace1/OpenOS/blob/9205751506fea3fca57ce2f16f0f4ccaff6745eb/src/Runtime/PackageManager.cpp#L810-L856)).

Its network trust chain does not meet RodakOS security requirements:

- Catalog and package downloads call `WiFiClientSecure::setInsecure()`
  ([TLS path](https://github.com/openplace1/OpenOS/blob/9205751506fea3fca57ce2f16f0f4ccaff6745eb/src/Runtime/PackageManager.cpp#L692-L700)).
- The same unauthenticated catalog supplies both the package URL and its expected SHA-256 digest.
- Packages carry neither a publisher signature nor a platform signature.
- A URL-prefix allowlist cannot stop an active network attacker from replacing the catalog, digest,
  and archive together.

RodakOS may adopt a similar staging-and-rollback transaction flow only with independent code,
authenticated TLS transport, signed metadata, signed payloads, persisted rollback state, and a
pinned trust root.

## Project Maturity And Reproducibility

At review time, OpenOS had 23 commits, one star, zero forks, zero releases, zero CI workflows, and
zero automated tests. The repository started in April 2026 and underwent a file removal and
re-upload pass before review. Its tracked `sd_content/` directory omits the Lock Screen and Home
scripts, yet the boot sequence still requires both paths on the SD card
([boot loading](https://github.com/openplace1/OpenOS/blob/9205751506fea3fca57ce2f16f0f4ccaff6745eb/src/main.cpp#L715-L725)).
Following the documented clean-SD setup therefore cannot reach Home or bootstrap OpenStore on its
own. That status matches its `1.0-alpha` tag and confirms its role as a design reference rather
than a dependency.

An earlier PlatformIO 6.1.19 check compiled OpenOS into a 2,024,560-byte `firmware.bin`. The linker
report used 100,780 of 327,680 bytes of RAM and 2,017,977 of 3,145,728 bytes of flash. Because
PlatformIO ignored `oplatform_packages`, that build does not prove toolchain pinning. We did not
flash or test a physical CYD board.

## License Handling

OpenOS uses the [MIT License](https://github.com/openplace1/OpenOS/blob/9205751506fea3fca57ce2f16f0f4ccaff6745eb/LICENSE).
RodakOS implements its shell and Home features independently without copying OSA runtime or script
code. Any future file copied or adapted from OpenOS must preserve the OpenOS copyright notice and
MIT license text.

RodakOS does not yet publish a root `LICENSE` file, while vendored components carry their own
licenses. Before importing third-party source files, the project must record a root license
decision and maintain a `THIRD_PARTY_NOTICES` inventory without overriding component-level terms.
