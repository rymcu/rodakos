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

## Uncovered Boundaries

- Physical USB Serial/JTAG and UART hardware DMA throughput, ST7789 panel refresh timing, and
  ESP-IDF `esp_lvgl_port` task scheduling remain firmware and physical device boundaries.
