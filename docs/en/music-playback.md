# Music Scanning and Playback Results

> Language: [简体中文](../music-playback.md) | **English**

Music builds on the shared `MusicPlayerService` and asynchronous `AudioService` in `rodakos_modules/rodakos_audio/phone_os/`. The app UI lives in `rodakos_modules/rodakos_apps/apps/music/` and compiles when Stage A enables both `audio` and `storage` (`RODAKOS_APP_MUSIC` in `rodakos_modules/rodakos_apps/apps/app_features.h`). Admitting a play request means the worker thread launched, while playback completion comes from the audio output state machine. Neither state by itself proves audible speaker output, SD hot-unplug recovery, or power-cut preference durability.

## Library and Retry

Library state separates an unscanned or actively scanning library, a ready track list, a genuinely empty library, a missing `FileService`, unmounted storage, and directory read failures. Scanning checks `/music` first before falling back to a shallow root scan for `.wav` and `.mp3` filenames. Matching an extension does not guarantee a decodable stream.

`FileService` (`rodakos_modules/rodakos_storage/rodakos_adapters/file_service.cc`) publishes directory entries only after `opendir`, `readdir`, all `stat` calls, and `closedir` succeed. Any error discards partial or stale lists. Music likewise rejects failed subfolder scans and clears its previous playable list rather than exposing a partial scan as a valid refresh.

## Music App UI

The player follows the `320×240` layout specification. A `96 px` media-coral cover tile sits beside the track title and artist parsed from `"Title-Artist"` filenames (filenames without a hyphen display as title only). Three control chips below toggle loop mode, open the volume sheet showing the current percentage, and stop playback. Shuffle and repeat-one highlight in the theme accent color, with repeat-one adding a `"1"` badge. A read-only progress bar shows elapsed and total time above previous, solid-circle play/pause, and next transport keys. Whenever a track loads or plays, a muted-microphone icon in the header indicates that local wake listening is paused, disappearing on pause or stop.

`AudioPlaybackState` reports `position_ms` and `duration_ms`. WAV duration is exact, while MP3 duration reads the first-frame Xing/Info frame count when present and estimates from first-frame bitrate otherwise.

Playback errors render in warning color on the artist line and turn the play button into a retry icon. Tapping retry resolves the track by path and verifies the library revision before starting. Rejections while a track is already playing or paused display the message without resetting the play/pause key. Empty libraries, missing SD cards, and scan errors share a gray-cover layout whose primary button triggers a rescan.

The Songs list header displays total track count, and rows show track index, title, and artist (highlighting the active track with a play icon). Seven pooled LVGL row widgets rebind during scrolling so widget count never scales with library size. The list snapshots tracks on open and on revision bumps, freeing snapshots on close. While the background monitor scans outside LVGL, the UI disables Refresh and shows explicit error text with **Retry** on scan or worker-spawn failure.

Volume control opens as a bottom sheet over the dimmed player, created on app open and freed on close. Failed volume writes revert the slider and percentage label to the shared output state, while outside taps or Back dismiss the sheet without disturbing playback.

## Playback and Errors

- Admission rejection, storage faults, empty libraries, competing audio focus, decode errors, and codec output failures surface distinct messages, with async runtime errors taking precedence over progress text.
- WAV parsing validates RIFF/chunk bounds, PCM encoding, and full sample frames so truncated files or read errors never report 100% completion. Only PCM bytes written to the codec advance playback position.
- MP3 streaming separates I/O errors from clean EOF, strips ID3 and APE tags ahead of audio frames, and runs the vendored CC0 `minimp3` decoder in host tests.
- The MP3 loop drops isolated corrupt frames (such as invalid side-info frames, ~26 ms) and continues playing, aborting with `"MP3 decode failed"` only after more than eight consecutive bad frames. MP3 decoder state, scratch workspace, and PCM staging buffers prefer PSRAM because resident wake listening fragments internal RAM.
- Failed hardware resume cancels the paused worker and retains its error for clean retry. State queries never trigger implicit track advances, and service destruction drains in-flight storage and codec I/O before freeing state.

## Shared I2S Bus and Wake Listening

On BigSmart, ES8311 playback and ES7210 capture share one I2S clock. Always-on wake capture locks the bus at `16 kHz`, causing `esp_codec_dev` to reject `44.1 kHz` music opens with `conflict sample_rate`. Rather than resampling on CPU, Music claims the bus cleanly:

- Every music output open calls `VoiceWakeService::ReleaseInputForMedia()` first to close the wake microphone synchronously.
- While a track loads or plays—or while audio output stays open—the wake supervisor holds local wake paused, disabling `"你好达克"` (`ni hao da ke`) during active music playback.
- Pausing closes audio output on the worker's next poll, and resuming reopens the saved sample format from the paused byte offset. Completion, stop, and errors also close output, allowing the wake supervisor to re-arm local wake on its next ~1 s tick.

## Software Verification and Remaining Gates

- [Directory tests](../../tests/file_directory/README.md): exercise the shared POSIX directory reader under injected filesystem faults.
- [Audio playback tests](../../tests/audio_playback_service/README.md): compile production `AudioService` with real audio files and the vendored CC0 `minimp3` decoder over codec/RTOS fakes.
- [Music UI tests](../../tests/music_ui/README.md): compile production `MusicApp`, audio services, and real LVGL 9.3 across row pooling, error states, and retry flows.

Dated build digests live in [OTA Release Readiness](../ota-release-readiness.md), while live SD hot-unplug, slow-card, low-memory, and multi-app preemption gates remain tracked in the [Roadmap](roadmap.md). On 2026-11-21, BigSmart hardware verified `44.1 kHz` stereo MP3 playback, local wake detection while paused, and exact-offset resume.
