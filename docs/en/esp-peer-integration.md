# BigSmart WebRTC Peer Integration

> Language: [简体中文](../esp-peer-integration.md) | **English**

RodakOS uses the Espressif `esp_peer` component as the WebRTC `PeerConnection` engine for BigSmart camera and display streams. This document covers component provenance, local firmware patches, required Kconfig options, and resolved internal-heap fragmentation defects. Per-package hardware evidence lives in [OTA Release Readiness](../ota-release-readiness.md).

## Component Source

| Item | Value |
| --- | --- |
| Upstream repository | https://github.com/espressif/esp-webrtc-solution |
| Local path | `rodakos_modules/esp_peer` (selected via Stage A feature `rtc`) |
| Version | `1.5.6` |
| Target SoC | ESP32-S3 |
| Prebuilt archive | `rodakos_modules/esp_peer/libs/esp32s3/libpeer_default.a` |
| Archive SHA-256 | `6b2f3856b9a1639b0480c011688c070c132b6399e9863a74d20d20a271dc7da3` |
| License | Espressif Modified MIT (`rodakos_modules/esp_peer/LICENSE`) |

The license permits deployment on Espressif silicon only. BigSmart runs on ESP32-S3 and satisfies that requirement, while `esp_libsrtp` carries its own component license. The module vendors upstream `include/`, `src/`, `LICENSE`, and per-target `libs/` archives selected by `IDF_TARGET`.

## Local Changes

`rodakos_modules/esp_peer/src/` carries four local patches for ESP-IDF 6.0.2 and PSRAM budgeting that must stay intact across upstream upgrades:

1. CMake compiles `rodakos_modules/esp_peer/src/dtls_srtp_v6.c` on ESP-IDF 6.0+ (`rodakos_modules/esp_peer/src/dtls_srtp.c` on older releases) with explicit Mbed TLS 4 private-identifier access.
2. The PSA ECDSA algorithm identifier matches the certificate curve selected by the TLS stack.
3. `rodakos_modules/esp_peer/src/media_lib_weak.c` routes media allocations to PSRAM.
4. `rodakos_modules/esp_peer/src/dtls_srtp_v6.c` frees and re-initializes the `CTR_DRBG` context before re-seeding on the self-signed certificate path (see [DTLS CTR_DRBG Mutex Leak](#dtls-ctr_drbg-mutex-leak)).

After upgrading `esp_peer`, verify that `src/` and `libpeer_default.a` come from the exact same upstream release tag.

## Required Configuration

ESP-IDF 6.0.2 compiles `esp_peer` DTLS-SRTP support only when these three options are enabled:

```ini
CONFIG_MBEDTLS_SSL_PROTO_DTLS=y
CONFIG_MBEDTLS_SSL_DTLS_SRTP=y
CONFIG_MBEDTLS_X509_CREATE_C=y
```

Firmware also sets `CONFIG_MBEDTLS_EXTERNAL_MEM_ALLOC=y` so DTLS record buffers, handshake state, and key material allocate in PSRAM. Without external allocation, concurrent voice wake capture and DVP camera DMA leave too little contiguous internal RAM for the DTLS input buffer, causing `esp_peer_open` to fail with `ESP_PEER_ERR_NO_MEM (-2)`. Media buffers, camera worker stacks, and JPEG worker stacks also allocate in PSRAM.

## Stage A Peer Decoupling

`rodakos_modules/rodakos_rtc/CMakeLists.txt` compiles each WebRTC peer independently based on `RODAKOS_FEATURES_CSV`:

- `camera` compiles `webrtc_camera_service.cc` and links `rodakos_camera`.
- `ui` compiles `webrtc_display_service.cc` and links `rodakos_ui`.
- Combining `ui` and `rtc` also requires `jpeg_alloc`. CMake fails closed with `FATAL_ERROR` if `jpeg_alloc` is missing or if `rtc` enables neither peer.

`components/rodakos_cloud/CMakeLists.txt` compiles `phone_os/mqtt_stream_peer_commands.cc` and defines `RODAKOS_CLOUD_STREAM_PEERS=1` only on full BigSmart builds or recipes containing `rtc`. When `rtc` is omitted, `phone_os/mqtt_stream_handler.cc` still enforces scope, ledger, and replay checks before returning `camera_stream_unavailable` or `display_stream_unavailable`.

The CI composition probe `ci_rtc_display_probe` (`tests/product_compose/fixtures/rtc_display_probe/product.json`, features `["jpeg_alloc", "ui", "rtc"]` on `rymcu_esp32s3_devkitc_1`) verifies that display-only `rodakos_rtc` compiles and links without `camera`, `audio`, `storage`, `voice`, or `apps`.

## Peer Configuration

`rodakos_modules/rodakos_rtc/phone_os/webrtc-peer-config.h` defines shared settings for both Camera and Display peers:

| Setting | Value |
| --- | --- |
| `max_candidates` | `32` via `extra_cfg` |
| ICE agent receive timeout | `50 ms` |
| DataChannel send cache | `160 KiB` |
| DataChannel receive cache | `64 KiB` |
| DataChannel mode | reliable, ordered |
| IPv6 candidates | disabled |
| TCP candidates | disabled |

Disassembly and DWARF inspection of `libpeer_default.a` show that passing `max_candidates = 0` selects `10` on ESP32-S3 (despite a header comment stating `16`). Inside the 68-byte SDK config struct, `max_candidates` sits at byte offset 55. Raising it from 10 to 32 adds 5,984 B per peer across candidate, pair, and sort tables while keeping the 64-pair cap. The 176 B sort table prefers internal RAM, whereas the larger tables prefer PSRAM with internal-RAM fallback.

## Implemented Features

- RodakOS MQTT signaling integration and the `esp_peer` main event loop.
- Chunked JPEG frame streaming over WebRTC DataChannels.
- `camera.stream.start` and `camera.stream.stop` remote camera commands.
- SDP and ICE session negotiation plus receiver-side JPEG frame reassembly.
- Screen sharing: `320 × 240` LVGL partial-flush composition, a dedicated JPEG worker, and a single-slot latest-frame queue.
- Dual Display DataChannels: `screen-jpeg` (view-only by default) and `screen-control` (explicitly authorized).
- Remote input: hardware touch priority, retained release coordinates, and UTF-8 text injection into focused visible inputs.
- Remote Home, Back, text commit, soft-keyboard dismiss, and automatic control revocation on stop or disconnect.

## Signaling Encoding

Mbed TLS Base64 output buffers must hold at least `4 * ceil(n / 3) + 1` bytes so the trailing NUL byte fits. Allocating only the raw encoded length causes every non-empty SDP or ICE payload to fail with `BUFFER_TOO_SMALL`.

Inbound MQTT SDP strings carry no guaranteed trailing NUL byte. Append a NUL terminator before calling `esp_peer_send_msg`, while keeping `message.size` equal to the text length excluding the terminator.

## Camera Session Deadline

`WebRtcCameraService::Config::connect_timeout_ms` enforces a handshake deadline (20,000 ms default, rejecting `0` in `Start`):

1. `Start` arms the deadline before calling `esp_peer_new_connection`.
2. Opening the `camera-jpeg` DataChannel clears the deadline.
3. If the timer expires first, the peer worker aborts with `CONNECT_FAILED` via the SDK failure path. It closes the peer, stops JPEG encoding and remote preview, and publishes `failed` over MQTT.

This deadline guards against silent `esp_peer` handshake stalls. In hardware testing, a DTLS server handshake hit `MBEDTLS_ERR_SSL_ALLOC_FAILED` and looped on `MBEDTLS_ERR_SSL_UNEXPECTED_MESSAGE` with no terminal callback. Choosing 20 s keeps the device deadline above the 15 s desktop UI first-frame timeout.

## Display Session Deadline

`WebRtcDisplayService` enforces a fixed 20,000 ms internal connection deadline on display shares (not exposed in `Config` or MQTT):

1. Each `Start` arms its own 20,000 ms deadline before calling `esp_peer_new_connection`.
2. Only opening that session's `screen-jpeg` channel clears the timer. Opening `screen-control` alone does not clear it.
3. Channel-open callbacks and peer-worker expiry checks serialize on the service mutex so the first winner decides, ignoring late `screen-jpeg` opens after timeout claim.
4. `screen-jpeg` open must also hold the active stream lease. If an MQTT connection-epoch shift revoked the lease before `Stop` arrived, channel open refuses video startup and requests `DATA_CHANNEL_CLOSED` teardown.
5. On expiry, the peer worker flags stop and exits its loop without self-joining. Standard `FinishStop` closes the peer, halts screen capture and JPEG encoding, frees pending buffers, drops the privacy cover, and hands the task to the retiree pump.
6. `FinishStop` fires terminal callbacks outside both the service mutex and the peer API mutex while keeping the old worker registered, blocking premature `Start` replacement and letting external `Stop` join cleanly.
7. On ESP32-S3, `esp_peer_new_connection` invokes `on_state(NEW_CONNECTION)` synchronously before returning and touches the peer afterward. Because a `StateCallback` calling `Stop` at that instant runs before a worker task or retiree ticket exists, `Start` tags an active start generation from admission until worker publication:
   - Same-thread `Stop` inside `Start` records cancellation (terminal state, lease revocation, closed ACK queue) without closing the peer or joining a ticket.
   - Once `esp_peer_new_connection` returns, `Start` sees the cancel flag, releases the service mutex, and runs `FinishStop` before returning `false`. `FinishStop` locks the peer API mutex then the service mutex, and fires terminal callbacks unlocked.
   - The start-generation tag stays set until the terminal callback returns. Concurrent `Start` refuses replacement, cross-task `Stop` polls unlocked until the tag clears, and callback `Stop` returns immediately.

## Known Defects

### DTLS CTR_DRBG Mutex Leak

- **Status**: Fixed locally in `rodakos_modules/esp_peer/src/dtls_srtp_v6.c` (pending upstream report).
- **Symptom**: After the first remote Camera session stops, the largest free internal RAM block drops from `8,192 B` to `6,144–6,656 B` and stays there across later sessions.
- **Cause**: `dtls_srtp_try_gen_cert` seeds `dtls_srtp->ctr_drbg` via `mbedtls_ctr_drbg_seed`. On the first boot connection without a cached certificate, it calls `dtls_srtp_selfsign_cert`, which seeds the same context again. With `MBEDTLS_THREADING_C` enabled, `mbedtls_ctr_drbg_seed` allocates a new 84 B FreeRTOS mutex queue in internal RAM each time. The second call overwrites the first pointer without freeing it. Mbed TLS requires calling `mbedtls_ctr_drbg_free` and `mbedtls_ctr_drbg_init` before re-seeding.
- **Fix**: Call `mbedtls_ctr_drbg_free` followed by `mbedtls_ctr_drbg_init` prior to `dtls_srtp_selfsign_cert`.
- **Evidence**: A 12-frame heap trace (`xQueueCreateMutex ← pthread_mutex_init ← mbedtls_mutex_init ← mbedtls_ctr_drbg_seed ← dtls_srtp_try_gen_cert ← peer_open ← esp_peer_open ← WebRtcCameraService::Start`) isolated the leak. The 84 B queue split the 8,296 B span into 6,232 B and 1,972 B. Upstream `espressif/esp-webrtc-solution` (`esp-webrtc-solution/components/esp_peer/src/dtls_srtp_v6.c`) carries the same bug.

Restoring the full `8,192 B` block after remote Camera stop also requires the two boot-time pre-allocations below in `main/main.cc`.

### GPIO ISR Table in the Largest Free Block

- **Status**: Fixed locally in `main/main.cc` (boot initialization ordering, not an `esp_peer` bug).
- **Symptom**: With the DTLS leak fixed, the first Camera session still left a `6,144 B` largest free internal block. A permanent 400 B allocation sat at the end of the old 8 KiB span.
- **Cause**: Buttons use polling and the touch IRQ pin is unconnected on BigSmart, so no driver installed the GPIO ISR service at boot. On first `VIDIOC_STREAMON`, `esp_cam_new_dvp_ctlr_ext` called `gpio_install_isr_service`, permanently placing a 392 B (`GPIO_NUM_MAX × 8`) handler table inside the largest free internal block.
- **Fix**: `app_main` calls `gpio_install_isr_service(ESP_INTR_FLAG_LOWMED | ESP_INTR_FLAG_IRAM)` before `esp_board_manager_init`, matching the DVP driver flags so DVP reuses the low-address boot table after receiving `ESP_ERR_INVALID_STATE`.

### Interrupt Vector Descriptor in the Largest Free Block

- **Status**: Fixed locally in `main/main.cc` (ESP-IDF `intr_alloc` lifetime behavior, not an `esp_peer` bug).
- **Symptom**: With both fixes above, the first Camera session still left a permanent 16 B block at the end of the 6,144 B span.
- **Cause**: ESP-IDF `intr_alloc` allocates a 16 B `vector_desc_t` the first time a CPU core claims a given interrupt line, and `esp_intr_free` never frees that descriptor. First `VIDIOC_STREAMON` allocated a non-shared GDMA RX interrupt on an unvisited CPU 1 line (line 11, confirmed via JTAG `vector_desc_head` walk), stranding 16 B inside the 8 KiB span.
- **Fix**: Before `esp_board_manager_init`, `app_main` runs `esp_ipc_call_blocking` on each core to allocate disabled low/medium-priority non-shared interrupts from unused peripherals. Once all free lines are visited (10 on CPU 0, 15 on CPU 1), `app_main` frees them all. Every `vector_desc_t` stays pinned in low memory (`0x3fce9xxx`), preserving the `>= 8,192 B` span after remote Camera teardown.

## Release-Test Diagnostics

These serial commands compile only when `RODAKOS_RELEASE_TESTS=ON` and are absent from standard firmware:

| Command | Behavior |
| --- | --- |
| `RODAK_RELEASE_TEST_V1 heap_map` | Lists every internal free span `>= 512 B` with adjacent used-block sizes |
| `RODAK_RELEASE_TEST_V1 heap_trace_start` | Starts standalone leak tracing (requires `CONFIG_HEAP_TRACING_STANDALONE=y`) |
| `RODAK_RELEASE_TEST_V1 heap_trace_dump` | Stops tracing and dumps live internal allocations |
| `RODAK_RELEASE_TEST_V1 hold_dma <limit>` | Holds internal DMA chunks until the largest free block drops below `limit` bytes |
| `RODAK_RELEASE_TEST_V1 release_dma` | Frees all chunks held by `hold_dma` |

Both `heap_map` and trace buffers allocate in PSRAM so they never perturb the internal heap under test. Never commit `CONFIG_HEAP_TRACING_STANDALONE=y` to `sdkconfig`.

## Test Coverage

`tests/display_control_ack_service` compiles production `webrtc_camera_service.cc` and `webrtc_display_service.cc` against SDK fakes, verifying config propagation, failure cleanup, ICE candidate forwarding, 20 s connection deadlines, start-generation cancellation, and external task retirement.

`tests/remote_input` exercises the remote input controller and gesture-cancellation resets against real host LVGL 9.3.

## History

Package hashes, serial logs, and qualification boundaries live in the linked readiness and domain records:

| Change | Record |
| --- | --- |
| 2026-10-01: initial integration, screen share, remote text input | Git history of this file |
| 2026-10-06 (026): stream instance isolation and exact stop | [MQTT Command Semantics](mqtt-command-semantics.md) |
| 027: explicit 32-candidate capacity and resource sampling | [OTA Release Readiness](../ota-release-readiness.md) |
| 018: bounded ACK retry, cancel, and device limits | [Photos and Files Browsing](media-browsing.md#018-camera-allocation-guards-ack-retry-and-stage-diagnostics) |
| 019: cancelled remote gesture reset fix | [Photos and Files Browsing](media-browsing.md#019-cancelled-remote-gesture-fix-and-artifacts) |
| 084: Camera 20 s connection deadline | [OTA Release Readiness](../ota-release-readiness.md) |
| Wave 3 3C1: Display `screen-jpeg` 20 s connection deadline | Display Session Deadline section above |
| 087: DTLS `CTR_DRBG` mutex leak fix | [Camera Teardown Stage Diagnostics](camera-teardown-diagnostics.md) and [OTA Release Readiness](../ota-release-readiness.md) |
| 091: boot-time GPIO ISR table pre-installation | [Camera Teardown Stage Diagnostics](camera-teardown-diagnostics.md) and [OTA Release Readiness](../ota-release-readiness.md) |
| 094: boot-time dual-core interrupt descriptor warm-up | [Camera Teardown Stage Diagnostics](camera-teardown-diagnostics.md) and [OTA Release Readiness](../ota-release-readiness.md) |
