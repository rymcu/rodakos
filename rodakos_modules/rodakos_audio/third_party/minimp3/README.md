# Vendored minimp3 Decoder

This directory vendors upstream single-header [`minimp3`](https://github.com/lieff/minimp3) for `rodakos_audio` MP3 file playback (`CONFIG_RODAKOS_AUDIO_MUSIC_PLAYER=y`).

- **Upstream**: `https://github.com/lieff/minimp3`
- **Base commit**: `eeac2cfdd459f29581132419f870c55cb76c1ddc` (2026-12-14)
- **License**: CC0-1.0 Universal (public domain). See [`LICENSE`](LICENSE).

## Documented Local Patches in `minimp3.h`

1. **8 kHz MPEG-2.5 mixed-block scale-factor table (`g_scf_mixed[1]`)**:
   Upstream starts row `g_scf_mixed[1]` with `12,12,12,4,4,4,8,8,8` (48 long lines), while `L3_decode()` starts short-block reordering at line 72 (`4 * 18` at 8 kHz), causing `L3_reorder()` to write 96 bytes past the 576-float channel buffer. The row is corrected to six 12-line long bands (72 lines) followed by the short bands from `g_scf_short[1]` (504 lines, total 576 lines).
2. **Caller-provided scratch buffer API (`mp3dec_scratch_size()` / `mp3dec_decode_frame_with_scratch()`)**:
   Stock `mp3dec_decode_frame()` places `mp3dec_scratch_t` (~16.2 KiB) on the call stack, which overflows RodakOS's 6,144-byte `audio_play` FreeRTOS task stack. `mp3dec_decode_frame_with_scratch()` accepts a caller-allocated scratch buffer (allocated in PSRAM by `AudioService`), while keeping `mp3dec_decode_frame()` available for callers with larger stacks. Under `MINIMP3_ONLY_MP3`, non-Layer-III frames also call `mp3dec_init(dec)` before returning `0` so callers can distinguish bit-reservoir underflow from rejected frames.
3. **Single-precision PCM clamp literals (`32766.5f` / `-32767.5f`)**:
   Added `f` suffixes in `mp3d_scale_pcm()` and `mp3dec_f32_to_s16()` so ESP32-S3 uses its single-precision hardware FPU instead of software `double` emulation on every output sample.
