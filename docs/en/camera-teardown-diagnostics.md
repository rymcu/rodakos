# Camera Teardown Stage Diagnostics

> Language: [简体中文](../camera-teardown-diagnostics.md) | **English**

During a Camera → Photos transition on candidate 021, UART output stopped after `CloseStream: STREAMOFF begin` for 127.583 s. That log line alone could not prove `ioctl` hung, because `esp_cam_sensor` 2.3.0's extended DVP driver deleted its worker directly and standard logging could also block. Candidate 022 added a log-free DRAM stage recorder for post-hang JTAG forensics without altering teardown order. Candidate 028 added cooperative DVP worker shutdown and retryable staged owner release inside the checked overlay. Candidate 046 kept the 8,192 B IDF cap while preferring a 6,144 B non-JPEG ring with 4,096 B fallback (JPEG kept the configured ceiling first). Candidate 027 fault and debugger records remain preserved separately.

## Recorder Contract

`rodak_camera_teardown_diagnostics` is a fixed 536 B internal-DRAM struct per boot containing six 32-bit header fields and 32 slots. Each slot stores `phase`, `core`, `int32 status`, and `commit_seq`. One clean teardown traverses up to 24 stages across service `ioctl` logs, sensor stream stop, and controller stop/disable/delete. It also marks DVP worker teardown, GPIO release, capture stop, and GDMA cleanup. Full ABI and phase tables live in [teardown diagnostic tests](../../tests/camera_teardown_diagnostics/README.md).

Each write executes a single strong CAS with zero heap allocations, blocking waits, or logging calls. Contention or full capacity preserves earlier slots and sets a sticky drop bit without retries, ring wrap, or online resets. Writers publish `commit_seq` with release semantics after storing the payload, so an interrupted writer leaves a pending slot. DVP records only the first failure per stage while owner retries re-run unfinished stages, whereas upper-layer `ioctl` retries append new service records. Live readers take bounded snapshots, and JTAG dumps require halting both cores first. Records reset on reboot.

Sequence numbers reflect claim order rather than cross-core wall time, and `core` records the calling CPU rather than the IRQ registration core. `status` stores raw return codes (`ioctl=-1` omits `errno` and underlying `esp_err_t`, while `enter` and `void` returns record `0`). Missing phases after a pending or dropped slot do not prove execution stopped earlier, and standard `begin` logs still run prior to the first `ioctl` enter marker.

## Build and Dependencies

`cmake/camera_teardown_patch.cmake` replaces two build sources only: `esp_video` common stop and the extended DVP backend. Before generating patched C files, CMake verifies component versions, source/header hashes, project manifests, dependency graphs, and ESP-IDF 6.0.2 inputs (ignoring only platform-generated top-level `manifest_hash`), leaving `managed_components/` untouched. Component upgrades require re-auditing call boundaries rather than bumping hashes blindly ([overlay contract](../../patches/camera_teardown/2.3.0/README.md)).

ESP-IDF enables `CONFIG_STDATOMIC_S32C1I_SPIRAM_WORKAROUND` globally for PSRAM atomics while using native `S32C1I` on internal RAM. RodakOS appends `-mno-disable-hardware-atomics` strictly to the teardown diagnostic translation unit, whose atomic target resides solely in internal DRAM. Never copy this flag onto translation units touching PSRAM atomics. Compile-time lock-free static assertions pair with a final ELF audit gate.

`cmake/camera_teardown_diagnostics.cmake` audits the final linked ELF for object size, internal DRAM placement, IRAM recorder placement, and exact machine-code bytes. It verifies single CAS emission, zero calls/loops/backward branches, and literal RAM addresses, writing `build/camera-teardown-linked.json`. Object-only or host-only checks do not replace this linked ELF gate.

## 028 Worker Lifecycle Fix

The extended DVP backend keeps the 8,192 B IDF configuration ceiling. Prior to 046, allocation tried the configured size first before falling back to 6,144 B and 4,096 B. From 046 onward, non-JPEG mode prefers 6,144 B and falls back to 4,096 B, whereas JPEG tries `8,192 → 6,144 → 4,096 B`. At `320×240` RGB565, the three ring/half/events-per-frame tiers measure `7,680 / 3,840 / 40`, `6,144 / 3,072 / 50`, and `4,096 / 2,048 / 75`. Preferring 6,144 B adds 25% more RX events while keeping one DMA descriptor per half-ring. It keeps a 3,072 B worker stack, priority 23, and queue depth 3. That layout survives fragmentation windows where total free DMA exceeds 20 KiB while the largest block sits at 5–7 KiB.

Construction moves only the worker stack onto `xTaskCreateWithCaps(..., MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)` without internal-stack fallback. The TCB, controller, DMA ring, descriptors, and queue stay in internal RAM. Target ELF DWARF shows the controller growing from 144 B to 148 B. IRAM text (+72 B) and alignment (+184 B) shift SRAM heap start by 256 B without altering `data`/`bss` or TLS sizes. Candidate 028 placed the diagnostic table at `0x3fca85e8` (always resolve exact symbol addresses from the matching ELF).

On teardown, the owner flags shutdown under the driver spinlock and pushes a non-blocking `STOP` event to the front of the queue. If the queue is full, existing queued events already wake the worker. The worker re-checks shutdown before and after queue reads, finishes any active callback or log call, and publishes `quiesced` under lock. Next, it releases the lock without touching driver state or logging again, and suspends. After observing `quiesced` under lock, the owner calls `vTaskDeleteWithCaps(saved_handle)` externally and runs GPIO, capture, GDMA, and memory cleanup. Self-delete attempts from inside a worker callback fail immediately before locking or logging.

Waiting for `quiesced` has no timeout-as-success escape, so permanently wedged third-party callbacks still block the owner. Windows Debug suites passed all 33 Camera teardown overlay CTests, 11/11 Python generator tests, and 11/11 Camera deinit source-contract tests, plus ESP-IDF 6.0.2 ELF and JPEG allocator audits.

## Forensics and Current Boundaries

Before hardware reproduction, freeze SHA-256 digests of the flashed package, sources, ELF, linker map, and audit JSON, and extract the diagnostic table address from that ELF. Keep JTAG disconnected during normal reproduction so OpenOCD halts do not alter ESP32-S3 watchdog state. Halt both cores and dump DRAM only after observing a UART hang, treating post-halt resumes as invalid for watchdog or soak qualification.

Installing the official Windows USB JTAG driver resolved MI02 `DeviceInterfaceGUID` enumeration while leaving `MI00/COM3` on `usbser` (OpenOCD matches uppercase serial `44:1B:F6:C3:B4:30`).

On NVS-preserving package 022, two Camera runs completed cleanly (28.300 s / 380 frames and 88.744 s / 1,171 frames). Attaching JTAG after the first clean close read 24 committed, 0 pending, and 0 dropped records, though a subsequent OpenOCD halt hit cache-error and semihosting panic breakpoints. A later JTAG-free reset window exited Camera to Home and streamed UART logs for 147.311 s ([022 readiness](../ota-release-readiness.md#2026-10-07-camera-teardown-diagnostics-022), alongside [023 static first-frame validation](../ota-release-readiness.md#2026-10-07-static-screen-first-frame-validation-023)).

### 027: Post-ioctl Logging Boundary

On commit `3ff55ab7ec3d46cd7a1e2c41fca5d700505c0a06` (package `20261008-004814`), remote Camera delivered zero remote frames. Free/largest DMA stood at `1,907 / 1,792 B` before peer open and `943 / 832 B` after open. Nine hundred milliseconds later, AES allocation failed, TLS write returned `-0x0084`, MQTT dropped, and UART went silent for 492.499 s after `STREAMOFF begin`.

Dumping 134 words via JTAG from `0x3fca84e8` after closing the unperturbed capture window revealed 23 committed, 0 pending, and 0 dropped records (`core=0`, `status=0`). Recorded phases ended at `... 24, 12, 2, 3`, where phase `2` proved `ioctl` returned `0`. Phase `3` sat right before completion logging (`esp_log_timestamp` / `esp_log`), and phase `4` never committed. The hang thus occurred inside post-`ioctl` logging rather than inside `ioctl`, matching unsafe direct worker deletion under a log lock. Official `esptool` USB reset restored main/Home/OTA/MQTT cleanly without reflashing (`analysis.json` SHA-256 `e685929a360c7629132afec2306c85a7f93137515782e070943c0968401c106c`, package record in [OTA Release Readiness](../ota-release-readiness.md)). Release remained **NO_GO**.

## 044: Device Window on Updated Package

Commit `a9c68bd454d697df6bc2120bd884fb44daebcf29` (`20261009-174828` / `camera-dvp-release-044`) passed ESP-IDF 6.0.2 build, signature verification, `VerifyOnly`, and NVS-preserving flashing. Three Camera launches each rendered a preview first frame and executed all six teardown stages (`STREAMOFF`, `fd close`, `device release`, `preview stop`, `preview destroy`, `audio release`) on Home return. Each run then sustained 65 s of healthy MQTT/Main/Voice telemetry.

Status stayed **NO_GO** because all three stops emitted raw partial-frame `E:RX` during `STREAMOFF`. Active-app largest internal blocks dropped below 4.5 KiB, and pre-launch 16 KiB DMA blocks never exercised the 6,144/4,096 B fallback branches.

## 045: Active Stream-Stop Partial-Frame Isolation

Commit `85538b0` (`20261009-193618` / `camera-stream-stop-045`) moved controller stop ahead of sensor `STREAMOFF` and published `stream_stop_requested` under the DVP FSM spinlock. Queued stop-time events skip callbacks, error logs, capture restarts, and VSYNC re-arms while genuine mid-stream `E:RX` errors remain active. Host suites (Camera capture 7/7, teardown 33/33, worker 17/17, 7 negative mutants) passed Debug and ASan/UBSan.

Across three hardware Camera → Home runs, total `E:RX` dropped to `0` with clean six-stage teardown and 65 s health windows. Status remained **NO_GO** because active-app largest internal blocks measured 4,096 B and post-stop DMA largest measured 7,680 B.

## 046: Non-JPEG DMA Headroom Candidate

Candidate 046 (`0e29b14`, package `20261009-202156` / `camera-dma-headroom-046`, `rodakos.bin` 7,158,464 B, SHA-256 `fe29de1ef0410876bccdb34dfcc4584cf791f7a4facf3758bea407dcdfcccd9d`) switched non-JPEG ring selection to `6,144 → 4,096 B`. It kept `CONFIG_CAM_CTRL_DVP_DMA_BUFFER_SIZE=8192` for JPEG and logged `configured`, `selected`, `actual`, `half`, and `desc_half`. Host suites passed (teardown 38/38, worker 17/17 + 7 mutants, capture 7/7, device lifecycle 4/4, DVP deinit 13/13, DVP RCC 6/6).

On hardware, one standalone run and a five-cycle loop consistently logged `selected=6144 actual=6144 half=3072 desc_half=1` with zero `E:RX`, overflows, DQBUF faults, or heap median drop. Status stayed **NO_GO** (6,144 B post-stop DMA largest and untested 4,096 B fallback).

## 047: Controlled 4,096 B Fallback Hardware Coverage

Commit `4bf341f` added default-OFF `RODAKOS_CAMERA_DMA_FORCE_4096` (requiring explicit fault-allow packaging flags) to skip the 6,144 B tier on non-JPEG builds and emit `RODAKOS_RELEASE_FAULT_INJECTION_ACTIVE`. Host teardown 39/39, generator 13/13, and worker 17/17 passed.

Fault package `20261009-205201` (`camera-dma-fallback-047`) logged `selected=4096 actual=4096 half=2048 desc_half=1`, delivered a preview first frame, and completed six-stage teardown. It held 65.000 s of zero-error telemetry (`heap median drop = 0`), closing the 4,096 B coverage gap before restoring standard package 046. Resource status stayed **NO_GO** (6,656 B post-stop DMA largest, 2,388 B wake-supervisor stack minimum).

## 059/060: GC0308 Test-Pattern Isolation and Standard Restoration

Commit `5972684` added default-OFF `RODAKOS_CAMERA_TEST_PATTERN` (`V4L2_CID_TEST_PATTERN` color bars). On 059, Remote Camera delivered `320×240` color-bar JPEGs (RGB std dev ~`102.38 / 111.83 / 106.62`) in 125 ms across 258 frames on a 6,144 B ring. That run proved SCCB control plus the DVP, RGB565, JPEG, and WebRTC pipeline carry dynamic pixels intact.

Restoring `RODAKOS_CAMERA_TEST_PATTERN=OFF` in standard package `20261010-003215` (`camera-test-pattern-off-060`) delivered a 91 ms first frame and clean teardown. Live sensor frames still matched 058's dark frame byte-for-byte, keeping optical quality at **NO_GO**.

## 062/063: GC0308 Register Settling and Standard Restoration

Commit `c73c08f` added default-OFF `RODAKOS_CAMERA_SENSOR_DIAGNOSTICS` (`20261010-011055` / `camera-register-settled-062`). It sampled GC0308 page 0/1 registers across configuration, `STREAMON`, frame 1 (94 ms), and frame 60 (328 frames, `failures=0`), restoring page 0 after each read:

| Stage | Page 0 exposure registers | Page 1 dynamic registers |
| --- | --- | --- |
| `configured` | `03=00 04=96` | `62=81 63=21 64=69 65=69` |
| `streaming` | `03=00 04=96` | `62=81 63=21 64=69 65=69` |
| `first-frame` | `03=00 04=96` | `62=69 63=1f 64=56 65=5f` |
| `settled` (frame 60) | `03=01 04=e0` | `62=1c 63=1c 64=1c 65=1c` |

Sensor AEC/AGC actively adjusted exposure registers while output JPEGs still matched dark digest `7b68a3de4667b8288ebd434177f0344b58e198e53c67bef7fc51dfb5851b5f46`, narrowing investigation to the analog front end, lens/occlusion, or module power rail. Standard OFF package `20261010-064533` (`camera-register-off-063`, 7,161,264 B, SHA-256 `846b585769b96b6c6e77cc996d5442fabd19435bb30ab93d2f278d0b58b52ec3`) was restored afterward.

## Post-062 Build-Input Audit

An input audit verified that software configuration matched reviewed baselines:

- `managed_components/espressif__esp_cam_sensor/sensors/gc0308/gc0308.c` matched `patches/dvp_deinit/2.3.0/provenance.json` (`36f221ef43559c9fc222a1dc23b91a5eb64fb899d521a8fbb11a08b305c2052a`).
- BigSmart Board Manager pins GC0308 DVP to 20 MHz XCLK (`GPIO5`), VSYNC `GPIO44`, DE `GPIO46`, PCLK `GPIO7`, and 8-bit data `16/18/8/17/15/6/4/9` (no dedicated reset/pwdn GPIOs).
- PCA9557 active-low `DVP_EN` defaults to `[1, 1, 0]` (camera rail enabled), and all three diagnostic Kconfig/CMake switches were verified `OFF` on 063.

Further dark-frame checks belong on bench hardware (lens cover, `DVP_EN`, XCLK/PCLK/VSYNC waveforms, and sensor replacement) rather than speculative register edits.

## 2026-10-10 First-Failure Camera OOM Retry 073d and Restoration 074

Candidate 073d (`20261010-120147` / `camera-dma-fail-retry-073d`) injected a one-shot first-launch non-JPEG DVP ring failure and routed the next launch to a 3,840 B recovery ring (`half=1920`, `desc_half=1`). Host teardown 41/41, `camera_deinit_lifecycle` 13/13, and `camera_serial_tool` 13/13 passed. On hardware, launch 1 failed cleanly with `Not enough space`, and launch 2 opened at `selected=3840` with first frame and six-stage close. Its 65.047 s health window held an 8,192 B largest internal/DMA block (serial SHA-256 `815eaa1c51a6f3884ec73ca3764fd820e169b454ad1c668c820b3e93ad111493`).

Restoring standard OFF package `20261010-121519` (`camera-dma-recovery-normal-074`, SHA-256 `73964f7763169bc4f9e476a91602e74d272a7afef16a64a8845f135686c9ae43`) passed Camera preview and close. Its 65 s health window dropped to a 6,656 B largest block, keeping status at **NO_GO**.

## 2026-10-10 Same-Request Automatic OOM Retry 075 and Restoration 076

Candidate 074 showed that raising the pre-launch reserve-release floor to 8,192 B freed the Home-return reserve too early, forfeiting post-close block coalescing. Candidate 076 restored the 4,096 B pre-launch threshold and added a single automatic same-request retry that releases any remaining reserve only when Camera open actually hits `Camera OOM` or `Not enough space`.

Fault package `20261010-130731` (`camera-dma-auto-retry-075`) recovered automatically within one Camera launch onto `selected=3840` and held an 8,192 B post-stop largest block across 65.094 s (serial SHA-256 `f0feb6818e9c2620cfb90089cb9e2bd1c036c82cf4b2ab1bd230941d598c068c`). Standard OFF package `20261010-131648` (`camera-dma-auto-retry-normal-076`, SHA-256 `f0c39cdc47c7052190abc5b4193bead896bea7c13503e64f32ee6726d4940dd1`) then passed two 6,144 B Camera → Home cycles. Both cycles held an 8,192 B post-stop largest block and 4,432 B wake-supervisor stack minimum (serial SHA-256 `cca7f77ea32090090196488238ffd107d24be2c6cca8ad8c22d38570328c0cc2`).

## 2026-10-10 Camera + Photos Internal-Heap Stress Window

Overlapping remote Camera with a 41-photo SD scan on 076 completed 161 frames and six-stage teardown. However, it logged two `CameraService: Camera OOM` errors, six `esp-aes` failures, six `PEER_DEF: Write fail -84` errors, and a 127 B voice `internal_min` (`48b61e1895103193797068af09f846c52d828829c127f0d90e1222013bddd0d3`).

Photos was subsequently refactored to cap live LVGL tiles at six per page, freeing off-page widgets, thumbnails, and timers on page flips. Host Photos tests passed 25/25 under Debug and ASan/UBSan prior to hardware re-verification in 077–082.

## 2026-10-10 Camera + Photos Follow-Up 077–079

Candidate 077 (six-tile Photos paging alone) still logged three Camera OOMs and six AES/peer-write failures, proving LVGL tile count was not the primary internal-RAM consumer. Candidate 078 dropped full-frame pre-copies in the Camera JPEG worker, converting strided RGB565 directly into one PSRAM RGB888 buffer. It encoded into a 96 KiB heap-caps scratch buffer, passing Camera capture 46/46 + 8 probes and Photos 25/25. On hardware, 078 reduced Camera OOMs to `0` across 182 frames, leaving two AES/`-84` failures and an 83 B `internal_min` (serial SHA-256 `a02c0865cb1d65175445a905bb7ff3d3505cbc414ebd927b85ebaf23eb2fbdfa`). Candidate 079 (pausing JPEG during Photos) dropped the WebRTC session prematurely and was reverted, leaving the board on 078 (`c2d8acfd1b556b13dd2527bd147a9ba21ad3b5fe99de7082cefd0ca6b3142c9e`).

## 2026-10-10 Camera + Photos AES Allocation Failure Root Cause 080–082

Candidates 080 and 081 shrank Camera DataChannel chunks from 10,000 B to 2,048 B and 1,024 B. Smaller chunks worsened AES failures (18 and 6 failures, dropping sampled DMA largest to 248 B) and were discarded uncommitted.

Root-cause analysis showed ESP-IDF 6.0.2 `esp_aes_dma_core.c` allocates up to 1,600 B of internal DMA bounce buffers per AES-DMA call on PSRAM buffers. Meanwhile, `esp_new_jpeg` 0.6.1 `jpeg_calloc_inner` / `jpeg_calloc_align_inner` defaulted to `MALLOC_CAP_INTERNAL` (~10 KiB per open across Camera encodes and two-per-tick Photos thumbnails).

Candidate 082 extended `ScreenJpegAllocationScope` across `CameraService::CaptureJpeg` and `ImageLibrary::LoadMemoryImage` (`noinline`), routing codec state and outputs strictly to PSRAM without internal fallback. `tools/check_screen_jpeg_allocator.py` enforced exact three-caller (`DisplayService`, `CameraService`, `ImageLibrary`) entry/exit pairs across 26 audit tests, Camera 47/47, Photos 25/25, and 5/5 mutants. Package `20261010-230340` (`camera-photos-jpeg-psram-082`, 7,165,360 B, SHA-256 `7cb2eb4c69bd452166876687d63f6c9a93b3c25f25832c796`) passed 41-photo Photos → Home smoke with zero AES/`-84` errors and an 8,192 B largest block (`cd1cf8cba89837797f6e1d2fc92ccccbd27ff7b8039e50dd264ebc8cde57e198`).

## 2026-10-11 082 Camera + Photos Overlap Retest

Running the full Camera + Photos overlap window on 082 produced two contrasting results:

- **After 8.2 h continuous uptime without reset**: peer connect found only `3,328 / 400 B` internal/DMA largest, immediately logging 13 AES allocation failures, 12 `Write fail -84` errors, and 1 MQTT transport drop (`47a2391f03a5a42c0f184f5e507ca0c6cbcf9b3c84cac397ef6798b5df5b2034`).
- **8 minutes after RTS reset**: the overlap window passed cleanly with a 7.0 s UI first frame, 41 photos, 143 Camera frames, and six-stage close. It logged **zero Camera OOM, AES, `-84`, MQTT, or panic errors** and a 3,840 B peer minimum DMA largest (`e412e05014adce646d62075e713641e65fc289073a99edbbe26e9f8d6bdd07ce`).

Candidate 082 solved concurrent JPEG internal-heap contention while exposing a separate long-uptime internal-heap drain plus post-remote-Camera 6,144–6,656 B largest-block retention.

## 2026-10-11 Long-Uptime Internal-Heap Fragmentation Root Cause: mDNS Task Stack 083

A broker-drop experiment on 082 showed TLS reconnects alone did not consume internal heap (`24,347 B` → `24,547 B` across 25 s of retries). On the third TCP failure, `DiscoverServerTrustRoutes` called `mdns_init()`, logging `mDNS task will be created from internal RAM` and permanently consuming ~5 KiB (`19,583 B`, `53be9b1df60ba308abd444563be0d5120c305b9bafadd4dba3dcad470c312a0b`). Triggering one broker drop after boot reproduced DTLS `-0x008d` (`MBEDTLS_ERR_SSL_ALLOC_FAILED`) on Camera + Photos immediately (`2ae8761dab4eb74ec507139a4157b6494393e71ac9f2dec9db7e836f463c68db`).

Candidate 083 (`20261011-085035` / `camera-mdns-psram-083`, 7,165,344 B, SHA-256 `f699e0ea557233c8f7303d6a1f5657f7b513fc9cc51ab89eab973187182db`) enabled `CONFIG_MDNS_TASK_CREATE_FROM_SPIRAM=y` and `CONFIG_MDNS_MEMORY_ALLOC_SPIRAM=y`. Repeating the exact broker-drop A/B sequence logged `mDNS task will be created from SPIRAM`, retained `26,459 B` internal free RAM after reconnect (vs. `21,783 B` on 082), and passed the full 41-photo Camera + Photos overlap with **zero AES, `-84`, DTLS, or Camera OOM errors** (`e9de2f003e3a69247eb947c7ef12dbf92edc3db8b4f4f2ef5ffa27c6a22c335e`).

## 2026-10-11 Camera WebRTC Connection Deadline 084

In the 082 mDNS-fragmented reproduction, DTLS failed with `-0x008d` and retried `-0x7700` while `esp_peer` never emitted `CONNECT_FAILED`, stranding the Camera session indefinitely. Candidate 084 (`20261011-100244` / `camera-connect-deadline-084`, 7,165,520 B, SHA-256 `6270df4608e8624f57e9a4f42b288e5762af89ca3ab6b20f9b82097aeaee1ef0`) added `WebRtcCameraService::Config::connect_timeout_ms` (20,000 ms default, cleared on `camera-jpeg` open, covered by 64/64 `display_control_ack_service` host tests).

Withholding the desktop SDP answer on hardware fired `Camera channel did not open within 20000 ms; closing session` at 20.8 s. Full `STREAMOFF`, `fd close`, and `device release` completed, delivering `failed` to the desktop UI at 21.6 s with zero errors (`b7fd72e9a744da61a9511ae72bc79e310c18a712fffc90a0d443abb899762c2f`).

## 2026-10-11 DTLS Failure Reproduction and Post-Stop Contiguous-Block Attribution (084diag / 085)

Temporarily reverting mDNS to internal RAM (`084diag`) reproduced `PSA_ERROR_INSUFFICIENT_MEMORY (-141)` on `mbedtls_ssl_read`, which `esp_peer` closed within 0.5 s (`b88ef8f15d3a9557ca224bc5b6d5f03266f005d7cc895e38b7bbdd00db40f5ba`).

Candidate 085 added TEST-only `RODAK_RELEASE_TEST_V1 heap_map` (`heap_caps_walk` into PSRAM):

- Two local Camera → Home cycles restored the 8,296 B span (`0x3fcc780c`) to `8,192 B` (`1940926234d2dd09e5d5b91da3768ace9bc6d4e61ad4435748c0463f73994099`).
- Six remote WebRTC Camera cycles showed session 1 splitting that 8 KiB span with an 84 B resident block (`6,804 B + 1,296 B`). Sessions 2–6 held steady at `6,656 B` largest and `13.6–14.4 KB` free, proving one-time first-session allocations rather than a per-session leak (`a773b9e57e101cb99ea25c4fd47802df3e4fb04517791bfd54db31ec4db41ad2`).

## 2026-10-11 Post-Remote-Camera 8,192 B Recovery 087–094

Heap tracing, allocation hooks, and JTAG `vector_desc_head` inspection isolated all three one-time internal allocations landing inside the 8,296 B span during the first remote Camera session:

1. **84 B DTLS `CTR_DRBG` mutex leak (087, `esp_peer` bug)**: `dtls_srtp_try_gen_cert` seeded `ctr_drbg` and `dtls_srtp_selfsign_cert` re-seeded it without `free + init`, leaking one 84 B FreeRTOS mutex queue per boot. Fixed in the removed `rodakos_modules/esp_peer/src/dtls_srtp_v6.c` wrapper (also present upstream in `espressif/esp-webrtc-solution`).
2. **392 B GPIO ISR handler table (091)**: First `VIDIOC_STREAMON` installed `gpio_install_isr_service` (`GPIO_NUM_MAX × 8 = 392 B`) inside the 8 KiB span. Fixed by pre-installing `gpio_install_isr_service(ESP_INTR_FLAG_LOWMED | ESP_INTR_FLAG_IRAM)` in `app_main` before `esp_board_manager_init`.
3. **16 B CPU interrupt vector descriptor (094)**: First `VIDIOC_STREAMON` allocated a permanent 16 B `vector_desc_t` for CPU 1 interrupt 11 inside the 8 KiB span. Candidate 093's shared-interrupt anchor failed because ESP32-S3 GDMA RX interrupts are non-shared. Fixed in `app_main` via `esp_ipc_call_blocking` warm-up across all free non-shared lines (10 on CPU 0, 15 on CPU 1), pinning descriptors at `0x3fce9xxx`.

| Candidate | Active fixes | Post-stop largest across 3 remote runs (B) | Serial SHA-256 |
| --- | --- | --- | --- |
| 087 | DTLS | `6,144 / 6,144 / 6,144` | `c108c543a5bce6b056658dfb39697437ef1f74f45f083818623777ef8b504261` |
| 090 | DTLS | `6,144 / 6,144 / 6,144` | `760257ba8cfaa130bda69ef60a9587206ce7253a05e358c1c290c875a3080a3d` |
| 092 | DTLS + GPIO ISR | `6,144 / 6,144 / 6,144` | `8f071ebfa59e7a95434832ca52caa6dc0a276cf6069d4d5055cd948f09e05844` |
| 093 | + shared IRQ anchor (ineffective) | `6,144 / 6,144 / 6,144` | `643b5ebd40b2ab1181ae4ca003b3269306aba124ded38c1785df98a31e5690eb` |
| 094 | DTLS + GPIO ISR + IRQ warm-up | **`8,192 / 8,192 / 8,192`** | `cf1915c92b56edf030440d5909e874ffe1cf9aee593d7994efe842dabfda68a8` |

Standard OFF package `20261011-235020` (`camera-heap-fixes-094`, 7,166,176 B, SHA-256 `daae64bf69f02a685a8c8bbf6efbe6850d7ceae3c419cf213fa345a7cdbdf093`) restored **`8,192 / 8,192 B`** internal/DMA largest within 0.2 s of stop. It held `8,192 B` across 90 s (`18e5a54e7e4d9bd9c180d9854493660a8d5eef3e7613532554b700ab5e4a74ce`), turning the post-remote-Camera 8,192 B gate to **GO**.

## 2026-10-12 Release-Test Single-Point Allocation Failure Matrix 095

On release-test package `20261012-005343` (`fault-matrix-095`, SHA-256 `f4e603a50d0164eace89c2f68f666c8114f0474aae3e8379f513ad95798bfaed`), `RODAK_RELEASE_TEST_V1 fail_alloc` armed each of five named targets once and verified immediate retry recovery:

| Target | Trigger path | Failure handling | Immediate retry |
| --- | --- | --- | --- |
| `camera_task` | `camera_preview` spawn fails after `STREAMON` | Logs failure, runs full `STREAMOFF`, `fd close`, and `device release` | Next Camera launch hits 8,192 B DMA largest and 64 ms first frame |
| `image` | Photos thumbnail buffer fails during 41-photo load | Marks one tile `Preview failed` while keeping Photos interactive | Re-opening Photos renders all tiles normally |
| `home_page` | Home grid creation fails on Clock → Home | Logs `HomeApp OnCreate failed; keeping current app`, stays on Clock (`ok=false`) | Next Home request renders 2/2 pages with 8,192 B largest |
| `voice_task` | `assistant_io` spawn fails on `wake` | Ends interaction cleanly with 8,192 B internal largest | Next `wake` streams uplink audio and stops at 8,192 B |
| `mqtt_config` | Refresh snapshot fails during broker restart | Logs allocation error, skips refresh, keeps ESP-MQTT reconnect alive | Reconnects cleanly (`Unified MQTT connected: generation=1`) |

All six `heap_map` snapshots preserved `8,192 B` internal largest with zero panics or AES errors (`3830be1acc71b083db28c8133e3cf8ec59d4a6a8de72e79e3f7b1bd99ff2b304`), and standard package 094 was restored afterward.

## 2026-10-12 Real STREAMON Memory Failure and Retry 096

To close `#28`'s real-driver `STREAMON` OOM gate without synthetic `fail_alloc` hooks, candidate 096 (`14dccd6`, package `20261012-011908` / `streamon-oom-096`, SHA-256 `9c9d71fe9bdfd17c7dec944616111c2507446f8143b7404684b58a121a73fda8`) held live DMA chunks from Clock via `RODAK_RELEASE_TEST_V1 hold_dma <limit>` before launching Camera:

| Run | Held DMA largest | Camera open under pressure | After `release_dma` | Camera retry |
| --- | --- | --- | --- | --- |
| 1 | `992 B` (`1,536 B` pre-`STREAMON`) | `no mem for CAM DVP DMA ring` → `Not enough space`, clean `fd close` + `device release` + UI pause | `8,192 B` | `3,840 B` recovery ring, 86 ms first frame |
| 2 | `736 B` | Same clean driver and UI rollback | `8,192 B` | `3,840 B` recovery ring, 89 ms first frame |

All five `heap_map` snapshots and 70 s post-run health windows preserved `8,192 B` internal/DMA largest with zero panics or `E:RX` (`a3aa419ef9eb0616af30cc6b0aa80ed2ea0017f71911a5822d98d9ba188aca8c`), before restoring standard package 094.

## 2026-10-12 Arbitrary LVGL Allocation Failures 097

Candidate 097 (`e41878e`) added TEST-only `RODAK_RELEASE_TEST_V1 lvgl_alloc_fail <skip> <count>`, wrapping `heap_caps_malloc_default` / `heap_caps_realloc_default` on `taskLVGL` across `skip = 0/3/10/30/80` app transitions, uncovering and fixing two firmware bugs:

1. **Per-frame heap allocation in `TouchReadCallback` (`f0ed644`)**: Capturing multiple references overflowed `std::function` small-buffer storage, calling `operator new` on every LVGL input poll and throwing `std::bad_alloc` → `abort()` at `skip=0` (`a1fcd2b903c04e2ea00f1eb9300ccb5a7fb0f5c304e1f291edaeb46b25bd522c`). Fixed by capturing a single stack-struct pointer with zero heap allocations.
2. **Infinite `while(1)` UI freeze on LVGL `LV_USE_ASSERT_MALLOC` (`7dd12f6`)**: A 6-byte `lv_label_set_text` failure spun `taskLVGL` forever without rebooting (`5dde9df2130a316c158fd88951872ca868e23e6d29711a374e41f9c425447158`). Fixed by disabling `CONFIG_LV_USE_ASSERT_MALLOC` and routing remaining LVGL assertions to `__builtin_trap()`.

On patched TEST package `20261012-091002` (`lvgl-oom-097c`), `skip=0` recovered in place. Runs at `skip=3/10/30` hit unguarded NULL dereferences in LVGL 9.3.0 (`lv_draw_add_task`, `lv_draw_buf_from_image`, `lv_obj_class_create_obj`). All three rebooted cleanly back to Home and MQTT within ~2 s without tripping Recovery (`6a1d6ee3acbd09749abda2ca4d0605c55dbe870726ae5dd9f31f5646a80b2ce4`). Panic-reboot recovery is accepted by design for unpatched LVGL core OOMs. Standard OFF package `20261012-095037` (`lvgl-oom-fixes-097`, 7,164,288 B, SHA-256 `b8b7545b9c3a91d5a16fa98187ecc859c940be29701c0102604c4b9e01838966`) verified 49 ms remote Camera first frame and 90 s of `8,192 B` post-stop health (`ea504836ef4526e20b9dbe774101da77e68e45ad70801fb3d75a4e9bc461d1bf`).

## Architecture V2 / V2.1 and PR #97–#98 Source Synchronization

Historical 021–097 digests and qualification boundaries remain unchanged above. On current `main`, source layout and memory optimizations map as follows:

- **Module paths**: Camera diagnostics and services live in `rodakos_modules/rodakos_camera/phone_os/` (`camera-teardown-diagnostics.h`, `camera-teardown-diagnostics.cc`, `camera_service.h`, and `camera_service.cc`). Shared JPEG gates and scoped PSRAM allocators live in `rodakos_modules/rodakos_jpeg_alloc/phone_os/` (`jpeg_encode_gate.h`, `screen_jpeg_allocation.h`, and `screen_jpeg_allocation.cc`). WebRTC peers live in `rodakos_modules/rodakos_rtc/phone_os/` and `rodakos_modules/esp_peer/`, while Display encoding lives in `rodakos_modules/rodakos_ui/phone_os/display_service.cc`.
- **PR #97 (PSRAM peak and fragmentation reduction during remote-controlled Camera capture)**:
  - `rodakos_modules/rodakos_rtc/phone_os/webrtc-peer-config.h` reduced WebRTC DataChannel SCTP caches from `800 KiB` (`400 / 400 KiB`) to `224 KiB` (`160 KiB` send / `64 KiB` receive).
  - `rodakos_modules/rodakos_camera/phone_os/camera_service.cc` reuses `latest_frame_.rgb565` with in-place 180-degree rotation inside `CameraService::PreviewTask`, eliminating 150 KiB per-frame temporary allocations.
  - `rodakos_modules/rodakos_jpeg_alloc/phone_os/jpeg_encode_gate.h` reuses 16-byte-aligned PSRAM input and output scratch buffers across `DisplayService::EncodeJpeg` and `CameraService::CaptureJpeg` under `ScratchLease`, covered by `tests/camera_capture/`, `tests/display_service/`, and `tests/display_control_ack_service/`.
- **PR #98 (Architecture V2.1 JPEG allocator audit contexts and Stage A trimming)**:
  - `cmake/screen_jpeg_allocator.cmake` and `tools/check_screen_jpeg_allocator.py` enforce `full` audit mode across all product builds, requiring `noinline` entry/exit scopes on `DisplayService::EncodeJpeg`, `CameraService::CaptureJpeg`, and `ImageLibrary::LoadMemoryImage`.
  - `display-encoder` single-caller audit mode is restricted fail-closed to the CI probe `tests/product_compose/fixtures/rtc_display_probe/product.json` (`rymcu_esp32s3_devkitc_1`, `ui+rtc+jpeg_alloc`).
  - `rodakos_modules/rodakos_apps/apps/app_features.h` gates built-in apps on Stage A features and Stage B Kconfig leaves. Camera requires `camera + storage + jpeg_alloc` and `CONFIG_RODAKOS_APP_CAMERA` (`audio` focus is optional in Architecture V2.3). Settings QR provisioning requires `camera` and `CONFIG_RODAKOS_CAMERA_SETUP_QR`.
