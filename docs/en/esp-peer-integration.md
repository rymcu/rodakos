# BigSmart WebRTC Peer Integration

> Language: [简体中文](../esp-peer-integration.md) | **English**

RodakOS uses an in-tree pure-C11 open-source `esp_peer` component as the WebRTC `PeerConnection` engine for BigSmart camera and display streams. This document covers component provenance, protocol security invariants, required Kconfig options, and resolved internal-heap fragmentation defects. Per-package hardware evidence lives in [OTA Release Readiness](../ota-release-readiness.md).

## Component Source

| Item | Value |
| --- | --- |
| Architectural reference | `sepfy/libpeer` (MIT) and WebRTC DataChannel RFCs 8445, 7983, 8827, 4960, 3758, and 8832 |
| Local path | `rodakos_modules/esp_peer` (selected via Stage A feature `rtc`) |
| Version | `2.0.0` (pure-C11 source stack, replacing the removed prebuilt `rodakos_modules/esp_peer/libs/esp32s3/libpeer_default.a` archive) |
| Build backends | ESP-IDF 6.0.2 (ESP32-S3 with Mbed TLS 4 PSA) and POSIX/Linux Host (Mbed TLS 3.6 with ASan, UBSan, and LSan) |
| Source units | `rodakos_modules/esp_peer/src/peer_pal.c`, `peer_stun.c`, `peer_sdp.c`, `peer_ice.c`, `peer_dtls.c`, `peer_sctp.c`, `peer_default.c`, and `esp_peer.c` |
| License | Apache-2.0 (`rodakos_modules/esp_peer/LICENSE`), MIT (`rodakos_modules/esp_peer/LICENSE.libpeer`), and `rodakos_modules/esp_peer/NOTICE` |

Every translation unit compiles directly from permissive C11 source without closed-source `.a` archives, silicon-vendor restrictions, or `MBEDTLS_DECLARE_PRIVATE_IDENTIFIERS`. The managed `esp_libsrtp` dependency retains its pinned version and license.

## Stack and Security Architecture

`rodakos_modules/esp_peer/src/` splits transport and protocol logic into four clean layers plus a dual-target platform abstraction layer:

1. **PSRAM-first heap routing and isolated wakeup (`peer_pal.c`)**: When `CONFIG_SPIRAM` is enabled, session state, DTLS queues, SCTP send rings, and reassembly buffers prefer `MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT`. Non-PSRAM builds such as `ci_rtc_display_probe` fall back to default heap automatically. Owner-loop wakeup uses a dedicated FreeRTOS binary semaphore on ESP-IDF and a `CLOCK_MONOTONIC` condition variable on POSIX, never touching FreeRTOS Task Notification Slot 0 reserved by `pthread_join`.
2. **Strict RFC 7983 demux and mutual HMAC ICE nomination (`peer_stun.c`, `peer_ice.c`)**: Single-port UDP classifies STUN (`0..3`), DTLS (`20..63`), and RTP (`128..191`) by the first byte and drops unknown packets. Hardware CSPRNG generates all ICE credentials, and a bounded 32-slot candidate table accepts both Bundled SDP Answers and Trickle ICE updates. Before mutual HMAC-SHA1 STUN verification completes nomination, ICE caches at most two early DTLS `ClientHello` packets and drains only packets matching the nominated remote address.
3. **Handshake-time DTLS 1.2 SHA-256 fingerprint enforcement (`peer_dtls.c`)**: The engine enforces DTLS 1.2 (`ECDHE-ECDSA-WITH-AES-128-GCM-SHA256`), anti-replay windows, and stateless server cookies. Because firmware disables `CONFIG_MBEDTLS_SSL_KEEP_PEER_CERTIFICATE` to save RAM, `mbedtls_ssl_conf_verify` hashes the peer leaf certificate during the handshake and compares it in constant time against SDP `a=fingerprint:sha-256`. Post-handshake checks also reject empty certificate chains so mismatched peers never reach SCTP.
4. **Bounded 64 KiB SCTP/DCEP reassembly and EOR recovery (`peer_sctp.c`, `peer_default.c`)**: The SCTP engine supports `RELIABLE` and `PARTIAL_RELIABLE_TIMEOUT` channels (`250 ms` lifetime with RFC 3758 `FORWARD-TSN` on `screen-jpeg`). It rejects fragmented `PPID=50` control chunks and caps DCEP message reassembly at `64 KiB` (`65,536 B`). If an inbound fragmented message exceeds `64 KiB`, SCTP discards the partial buffer and drops later fragments until `EOR` (`E=1`). SCTP keeps sending `SACK` frames so the next valid message recovers immediately.

When a single-channel sender such as `WebRtcCameraService` leaves `esp_peer_data_frame_t::stream_id` at `0`, `peer_sctp` routes the send to the sole open DataChannel across both odd and even RFC 8832 stream IDs. Multi-channel callers such as `WebRtcDisplayService` always route by explicit `stream_id`.

## Required Configuration

ESP-IDF 6.0.2 compiles `esp_peer` DTLS support only when these three options are enabled:

```ini
CONFIG_MBEDTLS_SSL_PROTO_DTLS=y
CONFIG_MBEDTLS_SSL_DTLS_SRTP=y
CONFIG_MBEDTLS_X509_CREATE_C=y
```

Firmware also sets `CONFIG_MBEDTLS_EXTERNAL_MEM_ALLOC=y` so DTLS record buffers, handshake state, and key material allocate in PSRAM. Without external allocation, concurrent voice wake capture and DVP camera DMA leave too little contiguous internal RAM for the DTLS input buffer, causing `esp_peer_open` to fail with `ESP_PEER_ERR_NO_MEM (-2)`. Peer session buffers, camera worker stacks, and JPEG worker stacks also allocate in PSRAM.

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
| DataChannel mode | ordered (`camera-jpeg` and `screen-control` reliable, `screen-jpeg` `250 ms` timed partial-reliable) |
| IPv6 candidates | disabled (valid IPv6, TCP, and `.local` Trickle candidates skip cleanly) |
| TCP candidates | disabled |

The pure-C11 ICE table defaults to `32` remote candidates (up to `64` candidates and `64` sorted pairs). Excess candidates beyond the configured cap drop cleanly without failing the active session. The SCTP outbound ring enforces a `160 KiB` byte budget and returns `ESP_PEER_ERR_WOULD_BLOCK (-9)` when full so callers yield the API mutex. Inbound PSRAM reassembly buffers grow on demand up to `64 KiB`.

## Implemented Features

- RodakOS MQTT signaling integration and the `esp_peer` main event loop.
- Chunked JPEG frame streaming over WebRTC DataChannels.
- `camera.stream.start` and `camera.stream.stop` remote camera commands.
- Bundled SDP and Trickle ICE session negotiation plus receiver-side JPEG frame reassembly.
- Screen sharing: `320 × 240` LVGL partial-flush composition, a dedicated JPEG worker, and a single-slot latest-frame queue.
- Dual Display DataChannels: `screen-jpeg` (view-only by default) and `screen-control` (explicitly authorized).
- Remote input: hardware touch priority, retained release coordinates, and UTF-8 text injection into focused visible inputs.
- Remote Home, Back, text commit, soft-keyboard dismiss, and automatic control revocation on stop or disconnect.

## Signaling Encoding

Mbed TLS Base64 output buffers must hold at least `4 * ceil(n / 3) + 1` bytes so the trailing NUL byte fits. Allocating only the raw encoded length causes every non-empty SDP or ICE payload to fail with `BUFFER_TOO_SMALL`.

Inbound MQTT SDP strings carry no guaranteed trailing NUL byte. Append a NUL terminator before calling `esp_peer_send_msg`, while keeping `message.size` equal to the text length excluding the terminator. `peer_sdp.c` also enforces the exact `message.size` bound and rejects embedded NUL bytes, invalid UTF-8, or SDP payloads reaching `8 KiB`.

## Camera Session Deadline

`WebRtcCameraService::Config::connect_timeout_ms` enforces a handshake deadline (20,000 ms default, rejecting `0` in `Start`):

1. `Start` arms the deadline before calling `esp_peer_new_connection`.
2. Opening the `camera-jpeg` DataChannel clears the deadline.
3. If the timer expires first, the peer worker aborts with `CONNECT_FAILED` via the standard failure path. It closes the peer, stops JPEG encoding and remote preview, and publishes `failed` over MQTT.

This 20 s deadline bounds half-open links or silent remote browser drops while staying above the 15 s desktop UI first-frame timeout.

## Display Session Deadline

`WebRtcDisplayService` enforces a fixed 20,000 ms internal connection deadline on display shares (not exposed in `Config` or MQTT):

1. Each `Start` arms its own 20,000 ms deadline before calling `esp_peer_new_connection`.
2. Only opening that session's `screen-jpeg` channel clears the timer. Opening `screen-control` alone does not clear it.
3. Channel-open callbacks and peer-worker expiry checks serialize on the service mutex so the first winner decides, ignoring late `screen-jpeg` opens after timeout claim.
4. `screen-jpeg` open must also hold the active stream lease. If an MQTT connection-epoch shift revoked the lease before `Stop` arrived, channel open refuses video startup and requests `DATA_CHANNEL_CLOSED` teardown.
5. On expiry, the peer worker flags stop and exits its loop without self-joining. Standard `FinishStop` closes the peer, halts screen capture and JPEG encoding, frees pending buffers, drops the privacy cover, and hands the task to the retiree pump.
6. `FinishStop` fires terminal callbacks outside both the service mutex and the peer API mutex while keeping the old worker registered, blocking premature `Start` replacement and letting external `Stop` join cleanly.
7. `esp_peer_new_connection` invokes `on_state(NEW_CONNECTION)` synchronously before returning and halts candidate gathering immediately if the callback disconnects. Because a `StateCallback` calling `Stop` at that instant runs before a worker task or retiree ticket exists, `Start` tags an active start generation from admission until worker publication:
   - Same-thread `Stop` inside `Start` records cancellation (terminal state, lease revocation, closed ACK queue) without closing the peer or joining a ticket.
   - Once `esp_peer_new_connection` returns, `Start` sees the cancel flag, releases the service mutex, and runs `FinishStop` before returning `false`. `FinishStop` locks the peer API mutex then the service mutex, and fires terminal callbacks unlocked.
   - The start-generation tag stays set until the terminal callback returns. Concurrent `Start` refuses replacement, cross-task `Stop` polls unlocked until the tag clears, and callback `Stop` returns immediately.

## Known Defects

### Legacy DTLS CTR_DRBG Mutex Leak and Pure-Source Replacement

- **Status**: Fixed in the removed legacy `rodakos_modules/esp_peer/src/dtls_srtp_v6.c` wrapper and superseded by the pure PSA Crypto path in `rodakos_modules/esp_peer/src/peer_dtls.c`.
- **Legacy symptom**: In the former prebuilt stack, stopping the first remote Camera session permanently dropped the largest free internal RAM block from `8,192 B` to `6,144–6,656 B`.
- **Legacy cause**: The former wrapper seeded `mbedtls_ctr_drbg_seed` twice on the same context without calling `mbedtls_ctr_drbg_free` first. With `MBEDTLS_THREADING_C` enabled, the second seed leaked an 84 B FreeRTOS mutex queue that split the 8,296 B internal span into 6,232 B and 1,972 B.
- **Current elimination**: Under ESP-IDF 6.0.2 (Mbed TLS 4), `rodakos_modules/esp_peer/src/peer_dtls.c` generates ephemeral ECDSA P-256 certificates directly through public PSA Crypto APIs (`psa_generate_key`, `psa_hash_compute`, and `mbedtls_pk_wrap_psa`) with zero `mbedtls_ctr_drbg_context` state. The POSIX host backend pairs `mbedtls_ctr_drbg_init` and `mbedtls_ctr_drbg_free` symmetrically across 100-round LSan stress tests.

Preserving the full `>= 8,192 B` contiguous internal block after remote Camera teardown still relies on the two boot-time pre-allocations below in `main/main.cc`.

### GPIO ISR Table in the Largest Free Block

- **Status**: Fixed locally in `main/main.cc` (boot initialization ordering, not an `esp_peer` bug).
- **Symptom**: First Camera teardown left a `6,144 B` largest free internal block with a permanent 400 B allocation at the end of the 8 KiB span.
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

`tests/webrtc_peer` compiles all production C units in `rodakos_modules/esp_peer/src/` under ASan, UBSan, and LSan inside `tools/run_release_host_checks.sh`. It verifies POSIX loopback `20 KiB` and `10 KiB` chunked DataChannel transfers, odd/even single-channel `stream_id = 0` routing, and candidate-free Trickle ICE with 32-candidate bounds. It also verifies zero-byte rejection on DTLS SHA-256 fingerprint mismatch, RFC 7983 demux, two-packet early `ClientHello` caps, and DTLS replay rejection. Finally, it exercises `> 64 KiB` DCEP drop-until-`EOR` recovery, non-Slot-0 `pthread_join` coexistence, 100-round zero-leak and zero-fd-leak cycles, and deterministic STUN/SDP/SCTP malformed-input corpora.

`tests/display_control_ack_service` compiles production `webrtc_camera_service.cc` and `webrtc_display_service.cc` against SDK fakes, verifying config propagation, failure cleanup, ICE candidate forwarding, 20 s connection deadlines, start-generation cancellation, and external task retirement. `tests/remote_input` exercises the remote input controller and gesture-cancellation resets against real host LVGL 9.3. Host suites do not replace on-device Wi-Fi throughput, DMA block recovery, or visual quality checks.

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
| 087: legacy DTLS `CTR_DRBG` mutex leak isolation | [Camera Teardown Stage Diagnostics](camera-teardown-diagnostics.md) and [OTA Release Readiness](../ota-release-readiness.md) |
| 091: boot-time GPIO ISR table pre-installation | [Camera Teardown Stage Diagnostics](camera-teardown-diagnostics.md) and [OTA Release Readiness](../ota-release-readiness.md) |
| 094: boot-time dual-core interrupt descriptor warm-up | [Camera Teardown Stage Diagnostics](camera-teardown-diagnostics.md) and [OTA Release Readiness](../ota-release-readiness.md) |
| #122: pure-C11 open-source WebRTC DataChannel stack and Host ASan suite | `rodakos_modules/esp_peer` and `tests/webrtc_peer` |
