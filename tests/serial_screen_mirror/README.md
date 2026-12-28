# Serial Screen Mirror Host Tests

This suite compiles the real production diagnostic units directly under AddressSanitizer,
UndefinedBehaviorSanitizer, and LeakSanitizer:

- `rodakos_modules/rodakos_release_diag/phone_os/screen_mirror_codec.cc`
- `rodakos_modules/rodakos_release_diag/phone_os/screen_mirror_diagnostic.cc`

## Covered Contracts

- Lossless `RSM1` binary packet & `<<RSM1:...>>` Base64 chunk codec (`Rle565StreamEncoder` full-frame
  and strip-streaming modes, `kRawRgb565Le` high-entropy fallback, IEEE 802.3 CRC-32, and malformed
  RLE bounds rejection).
- Streaming demultiplexer recovery across high-frequency interleaved `ESP_LOG*` lines, sticky
  back-to-back packets, 1-byte split chunks, truncated frames, and corrupt CRC-32 packets.
- Zero-byte idle footprint before viewer handshake, single-frame `snap` immediate teardown,
  5-second viewer lease renewal and `> 5 s` timeout auto-expiry freeing 100% of PSRAM buffers,
  `internal_largest >= 8,192 B` admission/post-allocation floor, OOM rollback, and macro-off
  translation-unit symbol absence (`verify_macro_off.py`).
- Simulated 32 KiB/s backpressure, stale starts and renewals, stop during a partial frame,
  snapshot write timeout, and a snapshot requested while a preview frame is still draining.
  The host tests use a virtual clock. The firmware checks elapsed time between complete chunk
  lines and yields after 8 lines or 6 ms. A single console write can exceed that budget.
- The diagnostic variant of [the display suite](../display_service) checks both capture orders
  and verifies that a rejected caller cannot stop the active owner. The Python suite
  (`tools/test_serial_screen_mirror.py`) checks split and coalesced preview and snapshot replies.

## Uncovered Boundaries

- Physical USB Serial/JTAG and UART hardware DMA throughput, ST7789 panel refresh timing, and
  ESP-IDF `esp_lvgl_port` task scheduling remain firmware and physical device boundaries.
