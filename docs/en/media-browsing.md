# Photos and Files Read Failures and Retry

> Language: [简体中文](../media-browsing.md) | **English**

Photos and Files separate directory-scan failures from genuinely empty folders. On failure, both apps clear stale or partial entries and expose explicit error text with a **Retry** action. Missing services, unmounted SD cards, missing folders, and read errors never render as empty directories. Generic read errors avoid guessing file corruption or out-of-memory causes without direct evidence.

Hardware baseline 025 is recorded in [MQTT credential client replacement](../ota-release-readiness.md#2026-10-07-mqtt-credential-client-replacement-025). Candidate 024 (`aebd5e6` / `20261007-180119`) added MQTT drop-reason diagnostics, observing 4 inbound queue rejections and 10 outbound depth-cap drops during signaling bursts. ACK-paced serial delivery achieved 19/19 ACKs, a `320×240` first frame, and 79.967 s of clean post-stop Home telemetry. Related windows live in [024 diagnostics](../ota-release-readiness.md#2026-10-07-mqtt-queue-diagnostics-and-pacing-comparison-024), [023 first-frame validation](../ota-release-readiness.md#2026-10-07-static-screen-first-frame-validation-023), [022 Camera diagnostics](../ota-release-readiness.md#2026-10-07-camera-teardown-diagnostics-022), and [021 scoped PSRAM JPEG results](#021-screen-jpeg-scoped-psram-allocation-and-device-boundaries). Overall release qualification remains **NO_GO**.

## Directory Scanning

`ImageLibrary::ScanPhotoLibrary` reads the SD root first to check whether optional `/photos` and `/DCIM` directories exist. It then scans album directories at the configured depth, falling back to root when albums are empty. Any directory read error discards partial results and surfaces an explicit error state.

Photos sort newest-first by file modification timestamp, breaking ties by case-insensitive descending filename. Files copied from a PC or captured before NTP clock sync may carry inaccurate timestamps.

Files records the target path and clears old rows before every scan. If opening a subfolder fails, **Retry** re-reads that subfolder while **Back** returns to the parent folder, preventing taps on stale rows. Empty folders show an empty-folder prompt with **Refresh**. Failures distinguish unavailable storage service, missing SD card (`ENODEV`), missing directory, and read failure, clearing `errno` beforehand.

## Previews and Resource Ownership

The Photos header places Back on the left, `Album · Count` in the center, and Refresh on the right. Firmware caps live LVGL grid tiles at six per page from candidate 077 onward (replacing the initial eight-tile `4×2` `78×78 px` grid). Footer indicators show page dots or `3 / 12` text. Pending slots draw gray placeholders, and failed thumbnails display an image icon plus format badge (such as `JPG`) while remaining tappable for single-photo inspection and retry.

Tapping a tile opens single-photo view scaled proportionally to full screen, with translucent top (`Back` and `Index / Total`), bottom (filename and modification time when year `>= 2020`), and side navigation overlays. Tapping the image toggles overlays without re-decoding. Horizontal swipes of at least `40 px` at `>= 1.5x` vertical travel flip photos or pages and cancel tap actions. Back returns to the grid page containing the last viewed photo.

`ImageLibrary` distinguishes success, unsupported format, file-read error, allocation failure, and generic decode failure. Files reuses the same full-screen viewer with an Info button opening key-value metadata (type, byte size, mtime) and a confirmed **Delete File** button. Delete calls `FileService::DeleteFile` directly, omitting `/rodakos` system files and avoiding outer `WithWriteLease` double-locking (`EBUSY`).

PNG loading runs `lodepng_decode32` under LVGL 9.3.0's checked arithmetic overlay, validating raw stride, ARGB8888 stride, and 16-bit dimensions. It retains decoded ARGB8888 pixels in the image handle without re-decoding on redraws. BMP loading validates headers, offsets, dimensions, and full pixel spans for 24/32-bit direct pixels and 16-bit RGB565 bitfields while rejecting palettes, RLE, and top-down layouts.

View transitions detach LVGL image sources before freeing cached buffers. Photos stops its thumbnail timer and frees grid thumbnails before opening a full photo, freeing the full photo before returning to the grid. Directory scans, SD mounts, and file reads remain synchronous without extra background workers.

## Verification and Open Boundaries

- `tests/photos_ui` compiles production `PhotosApp` and `ImageLibrary` across scan, read/decode failure, thumbnail, and retry paths over hardware and JPEG fakes.
- `tests/file_manager_ui` compiles production Files, `PhoneAppHost`, production fonts, and real LVGL 9.3 over controlled `FileService` fakes.
- `tests/camera_capture` and `tests/file_directory` exercise real host directories and injected `opendir`/`readdir`/`stat`/`closedir` faults.

Software tracking lives under [#35](https://github.com/rymcu/rodakos/issues/35), while live SD hot-unplug, slow cards, arbitrary OOM, concurrency, and eight-hour soak remain tracked under [#28](https://github.com/rymcu/rodakos/issues/28).

## Current Source Layout and Stage A Trimming (Architecture V2.1)

- **Module paths**: Photos and Files live in `rodakos_modules/rodakos_apps/apps/photos/` and `rodakos_modules/rodakos_apps/apps/file_manager/`. Image decoding and thumbnail helpers live in `rodakos_modules/rodakos_ui/phone_ui/image_library.h` and `rodakos_modules/rodakos_ui/phone_ui/image_library.cc`. SD storage adapters live in `rodakos_modules/rodakos_storage/rodakos_adapters/`, and scoped JPEG allocators live in `rodakos_modules/rodakos_jpeg_alloc/phone_os/`.
- **Stage A and Stage B trimming**: `rodakos_modules/rodakos_apps/apps/app_features.h` gates `RODAKOS_APP_PHOTOS` and `RODAKOS_APP_FILES` on `storage` + `jpeg_alloc` plus `CONFIG_RODAKOS_APP_PHOTOS` and `CONFIG_RODAKOS_APP_FILES`. In Settings, Web Files requires `storage` plus `CONFIG_RODAKOS_STORAGE_WEB_FILES`, and USB Disk requires `usb_msc` + `storage`.
- **Shared JPEG scratch and ELF audit (PR #97 and PR #98)**: `JpegEncodeGate` (`rodakos_modules/rodakos_jpeg_alloc/phone_os/jpeg_encode_gate.h`) shares a 16-byte-aligned PSRAM output buffer across `DisplayService::EncodeJpeg` and `CameraService::CaptureJpeg` under `ScratchLease`. `cmake/screen_jpeg_allocator.cmake` and `tools/check_screen_jpeg_allocator.py` enforce `full` three-caller (`DisplayService::EncodeJpeg`, `CameraService::CaptureJpeg`, `ImageLibrary::LoadMemoryImage`) audit mode on all product builds, allowing `display-encoder` single-caller mode strictly for the CI `rtc_display_probe` fixture.

## 2026-10-07 Initial Software Verification

Source commit: `8b0a03131549f2245dd7ce48ab1c3e91fa34b72c`.

| Suite | Passing cases per build | Coverage boundary |
| --- | ---: | --- |
| Photos / `ImageLibrary` | 23 | Production UI/loader, real PNG/BMP decoders, fault injection, fake ESP JPEG |
| Files UI | 15 | Production UI/lifecycle on real LVGL over fake `FileService` |
| Camera / `FileService` | 16 | Production adapter, real temp host dirs, unmounted/missing-dir propagation |
| Directory | 8 | Production reader over real POSIX files and `opendir`/`readdir`/`stat`/`closedir` faults |

All 62 cases passed both Debug and ASan/UBSan with leak detection. Incremental ESP-IDF 6.0.2 build produced a **7,106,432 B** `build/rodakos.bin` (SHA-256 `a6e2620fac3ac673dbc635e41a52385c9423b4aef79df22c2416583a1184b060`) inside the 13,959,168 B `ota_0` partition.

## 012–013 Hardware Run and Long-Name Truncation Fix

On NVS-preserving package 012 (`20261007-053630`), Photos indexed 41 images and rendered `a1.jpg`, while `A3.PNG` hit a load error and long folder names overlapped the `Folder` subtitle in Files. Commit `3504308ce13b631fe67727b5e120670899050c1f` fixed single-line elision and 6 px vertical padding across Files rows and headers.

On package 013 (`20261007-055040` / `media-browsing-layout-013`, 7,106,528 B, SHA-256 `91344e3508c4bada6f6dd05c5ec2145016317dc3d367c46333c93ea5460bbc60`), long folder names rendered cleanly and JPEG retry worked. However, `A3.PNG` Retry coincided with an uncaught `std::bad_alloc` inside concurrent `DisplayService` JPEG encoding. Pre-crash telemetry recorded a **335 B** historical internal-heap minimum during voice HTTPS preparation, summarized in [OTA Release Readiness](../ota-release-readiness.md).

## 014–016 Software Fixes, Package Identity, and Device Results

Candidate 014 converted frame-copy, RGB565→RGB888, JPEG scratch, and callback `bad_alloc` faults into recoverable rate-limited errors while retaining decoded ARGB8888 PNG buffers across redraws. Candidate 015 performed non-interlaced RGBA8 PNG unfiltering and compaction in place inside LodePNG's decompression buffer, eliminating the duplicate full-frame ARGB8888 allocation. Candidate 016 dropped the separate 153,600 B `DisplayService` RGB565 deep copy, copying RGB565 under lock into one 230,400 B buffer. Outside the lock, it expanded backward in place to RGB888 with a 100 KiB output cap, dropping application encoding peak RAM from ~614,400 B to 332,800 B.

LVGL 9.3.0 LodePNG continues running through the fail-closed 11-file build overlay ([Dependency Maintenance](dependency-maintenance.md)):

| Suite | Passing cases | Scope boundary |
| --- | ---: | --- |
| `DisplayService` | 24 | In-place RGB888 expansion, 100 KiB cap, OOM recovery over codec/RTOS fakes |
| Home UI | 43 | Real LVGL partial-flush mirroring and Home regressions |
| Photos / `ImageLibrary` | 24 | Real LodePNG/BMP single-decode retention over fake ESP JPEG |
| Camera / `FileService` | 21 | Frame release on last owner exit or failed `DQBUF`, stop ordering |
| LodePNG overlay | 11 + 2 | Eleven 8/16-bit and Adam7 variants (`471×423` RGBA8) plus 2 stride rejections |

On hardware:

- **014** (`89705604e6d84bdff5db62f1b98d623b19743267`, `20261007-092426`, 7,108,688 B, SHA-256 `44e2a1130e2d551d34e2971dc47ed59dda9dc8cfee86f6ca8e3179dc7ee631f4`) survived `/sdcard/photos/A3.PNG` (`69,200 B`, `471×423` 8-bit RGBA) with LodePNG error 83 (`Not enough image memory`) and zero panics.
- **015** (`bf1bf248056a47e9a902b111f163afb60b0c2718`, `20261007-100828`, 7,108,624 B, SHA-256 `3cf1e0b8566cf8f40f5fb9b0fefe9be699c26fe69bd8faecd4fac2be908f9eaa`) decoded `A3.PNG` in 190 ms (260 ms and 185 ms on retries). Resident PNG memory still starved pre-016 `DisplayService` JPEG encoding (`0 / 12` encoded).
- **016** (`dc2bff4d25b7b4637a010f600e68d4e3b90b0ccb`, `20261007-103517`, 7,108,752 B, SHA-256 `95ee90d27e97e39956e56f557e4d76c1ed1a4881df40315cc5bfb789151d0126`, Recovery SHA-256 `ffa412ebe30c714c691bba73c8ab6e4efcaaab14fce5229f595707a8a08f75fd`) decoded `A3.PNG` across all five opens (**186, 180, 202, 191, and 184 ms**). `DisplayService` sustained **34 attempts / 34 encoded / 0 failed** with zero reboots (PSRAM free ~532 KiB, largest 360–426 KiB, one pre-replace dip to 229,376 B).

## 017 Camera Teardown and PNG Peak Allocation

Candidate 017 (`860752e44474625fdbcd589b71e47b36374f4d21`, package `20261007-112648`, 7,108,864 B, SHA-256 `507eab226775a848afef1b4df3657b7d02f80d8d812b7a0597844ac052497175`) closed two PSRAM retention gaps. `CameraService` freed its cached frame `std::vector` capacity when the last preview owner stopped or `DQBUF` exited abnormally. LodePNG pre-reserved `expected_size + 260` bytes for Huffman end-code slack so `471×423` RGBA8 inflation stayed at **797,615 B** instead of growing 50% to **1,196,213 B**.

On hardware, launching Camera after stopping screen share ran two preview sessions (**32.304 s / 467 frames** and **21.960 s / 332 frames**). Afterward, `A3.PNG` decoded cleanly four times (**201, 203, 191, and 185 ms**) alongside **106 / 106** screen JPEGs. Post-Camera PSRAM free/largest reached **2,561,940 / 1,507,328 B** (versus error 83 at 1,081,344 B on 016). Opening Camera during active screen share still hit DVP DMA limits (`6,656 / 4,352 B`), and a later 88.576 s run saw a 4.006 s ACK delay, keeping status at **NO_GO**.

## 018 Camera Allocation Guards, ACK Retry, and Stage Diagnostics

Candidate 018 (`d2517914e22337880b1ba38ee5013f143f994733`, package `20261007-120809`, 7,116,480 B, SHA-256 `d2e4b2447834bd018a25530c7f93f57f8c81e12bb8948e50a8b730ab3a490db8`) wrapped `CameraService` allocation boundaries in RAII/catch guards. It added FIFO same-instance control-ACK retries (`WOULD_BLOCK`/`NO_MEM` up to **1 s or 50 attempts**) while pausing JPEG sends. It also logged per-stage JPEG DMA watermarks across 32 suites, 44 CTests, and 52 Python checks.

Hardware window 1 hung silently after `Closing app: camera` at 77,897 ms (addressed later in 022/028). Window 2 previewed 18.080 s / 243 frames and decoded `A3.PNG` three times (193, 190, 192 ms). Stage probes showed `esp_new_jpeg` transiently consuming **~8,084 B** of internal DMA RAM per frame (`14,983 B → 6,899 B` on open, `8,192 → 5,376 → 8,192 B` largest).

## 019 Cancelled Remote Gesture Fix and Artifacts

Candidate 019 (`42b12ccd183577a331433a69218c8fcc6191a0ee`, package `20261007-122610`, 7,119,152 B, SHA-256 `665fffea5212885d839290bebaec20500d7690367b80cfb89436281cd454e278`) fixed phantom LVGL `CLICKED` events when remote control disabled mid-press. Cancellation now advances the gesture generation unconditionally, delivers a cancelled release before new presses, and calls `lv_indev_reset` on active remote gestures (30 `RemoteInput` cases and 10 mutants).

On hardware, disabling remote control after a held `down93` rejected `up94` (`control_disabled` in 20 ms) with **zero spurious `Loading photo` or PNG decodes**. Re-enabling control restored normal `A3.PNG` clicks in 190 ms.

## 020 Control Latency and Concurrent Resource Diagnostics

Candidate 020 instrumented callback entry timing without changing JPEG allocation. Three delayed control messages entered device callbacks together after ~7.9 s and finished in ~1.5 ms each, ruling out multi-second peer-loop lock stalls and pointing to UDP/SCTP delivery. A 77.997 s / 1,197-frame Camera run followed by screen-share startup hit transient AES allocation failure and MQTT reconnect ([020 readiness](../ota-release-readiness.md#2026-10-07-peer-timing-diagnostics-020)).

## 021 Screen JPEG Scoped PSRAM Allocation and Device Boundaries

Candidate 021 (`6cb19f5bd3b0a50e30d6047c7edfc5673be876bc`, package `20261007-134645` / `media-jpeg-psram-021`, 7,125,712 B, SHA-256 `702cdb576c2fce3092b0e8857439afcbbc77dd3f561b2c200d2ad65132d98d8b`) added `ScreenJpegAllocationScope` on `DisplayService::EncodeJpeg` (extended to Camera and `ImageLibrary` in 082). It routed `esp_new_jpeg` allocations to PSRAM without internal fallback (30 `DisplayService`, 43 Home, 10 allocator, and 26 ELF-audit checks passing, `0 B` native TLS growth).

On hardware, screen JPEG `seq2` kept internal DMA free steady across all four encode stages (`14,527 → 14,527 → 14,563 → 14,563 B`, largest `8,192 B`, shifting 38,688 B onto PSRAM). Camera then opened cleanly **while screen share was already running** (`32,311 / 16,384 B` DMA free/largest). Switching directly to Photos exposed the 127.583 s `CloseStream: STREAMOFF begin` driver teardown stall subsequently instrumented and resolved in [Camera Teardown Stage Diagnostics](camera-teardown-diagnostics.md).
