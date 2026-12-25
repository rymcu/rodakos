# Media Save and Asynchronous Result Boundaries

> Language: [简体中文](../media-save.md) | **English**

Starting from RodakOS `b29d8375`, media-save consistency covers voice recording, Camera photo capture, `FileService` writes, and Web file uploads. Firmware separates **task accepted**, **file write completed**, and **library refresh succeeded** into distinct states—no single state implies the other two.

## Shared File-Write Constraints

Voice recording and Web file uploads acquire per-path write leases via `FileService::WithWriteLease`. The lease table normalizes mount-relative paths, rejects embedded NUL bytes and `..` segments, and blocks parent/child path collisions. Leases reserve target paths without holding the global SD I/O mutex across long transfers. Concurrent reads continue while overlapping `Delete`, `Rename`, `WriteFile`, `WriteNewFile`, and upload calls on leased paths fail.

The recording worker performs exclusive file creation, PCM writes, final WAV header updates, `flush`, `close`, and failure cleanup inside its lease scope. Web uploads preserve overwrite semantics within their lease scope so error cleanup never unlinks a same-named file created later by another cooperative `FileService` caller. On name collisions or active leases, Recorder probes the base name plus up to 256 numeric suffixes before reporting an error.

`main/main.cc` owns static `FileService` and `CameraService` instances that outlive every worker thread. Source files live in `rodakos_modules/rodakos_storage/` (`FileService`, `WebFileSystemService`), `rodakos_modules/rodakos_audio/` (`RecordingService`), `rodakos_modules/rodakos_camera/` (`CameraService`), and `rodakos_modules/rodakos_jpeg_alloc/` (`JpegEncodeGate`). Under Architecture V2.3, `rodakos_modules/rodakos_apps/apps/app_features.h` gates Camera on `camera + storage + jpeg_alloc` and `CONFIG_RODAKOS_APP_CAMERA` (`audio` focus is optional). Recorder requires `audio + storage`, `CONFIG_RODAKOS_AUDIO_RECORDER`, and `CONFIG_RODAKOS_APP_RECORDER`, while Settings Web Files requires `storage` and `CONFIG_RODAKOS_STORAGE_WEB_FILES`.

## Voice Recorder

`RecordingService::Start()` returning `true` confirms worker admission only. The worker writes PCM frames and rewrites final WAV data and RIFF lengths on stop: status reaches `Completed` / `Saved` only after `seek`, final header write, `flush`, and `close` all succeed. Early cancellation shows `Cancelled` unless `flush`, `close`, or unlink fails, in which case the error surfaces explicitly.

Recordings open exclusively so existing files are never overwritten, holding the path lease across the entire recording session. Directory scan errors store in a separate `library_error` field so a failed post-save scan never marks a completed WAV as failed or renders an unreadable directory as empty.

The Recorder UI renders capture errors and library errors separately. Capture or finalize failures show a failure status and detail card, whereas post-save scan errors keep **Saved** and show a list warning. Saved entries remain playable, and failed UI timer or theme rebuilds clean up partial widgets cleanly.

## Camera Capture and Web Upload

Camera photo capture calls `WriteNewFile` inside a short `WithIoLock` scope and publishes the saved path only after write, `flush`, and `close` succeed. Failures unlink the partial file while preserving earlier photos. Camera UI consumes results via a generation-guarded timer so workers never touch LVGL, and page destruction drops UI delivery without aborting `CapturePhoto`. From PR #97 onward, `CameraService::PreviewTask` rotates `latest_frame_.rgb565` 180 degrees in place, and `CameraService::CaptureJpeg` reuses the shared 16-byte-aligned PSRAM output buffer under `JpegEncodeGate`.

`CameraApp` mounts the SD card before starting preview streaming. Active DVP DMA streaming consumes internal DMA blocks, and deferring initial SD mount until first shutter press can fail SDMMC DMA descriptor allocation (`no mem for dma descriptors`). In ESP-IDF 6.0.2, `sd_host_create_sdmmc_controller()` leaks its claimed host slot on that error path, causing subsequent Photos, Music, and Camera mounts to fail with `no available sd host controller` until reboot. Pre-mounting before `STREAMON` avoids that failure path.

The Camera UI renders a `266×200` `4:3` uncapped viewfinder alongside a `54 px` right shutter strip (expanding to `320 px` during calibration). Bottom-left toast badges show saving progress, a 2 s saved confirmation, or a 4 s SD failure hint while logging full paths over UART only.

Web uploads hold a path lease across open, receive, write, `flush`, `close`, and failure cleanup. Lease conflicts return HTTP `409` and I/O failures return HTTP `500` (overwrite uploads truncate in place without atomic rename swaps).

## Host Software Evidence and Open Boundaries

Host suites exercise real files, threads, LVGL, and production services under injected short writes, I/O errors, `flush`/`close` faults, timer faults, and lease collisions. They do not replace live SD power-cut, hot-unplug, or eight-hour soak gates (see [Photos and Files Read Failures and Retry](media-browsing.md)):

- [`tests/recording_service`](../../tests/recording_service/README.md)
- [`tests/recorder_ui`](../../tests/recorder_ui/README.md)
- [`tests/camera_capture`](../../tests/camera_capture/README.md)
- [`tests/camera_ui`](../../tests/camera_ui/README.md)
- [`tests/file_writer`](../../tests/file_writer/README.md)
- [`tests/file_path_lease`](../../tests/file_path_lease/README.md)
- [`tests/web_file_upload`](../../tests/web_file_upload/README.md)
- [`docs/en/music-playback.md`](music-playback.md)

Test counts, source hashes, and firmware digests live in [2026-10-06 media save validation](../ota-release-readiness.md#2026-10-06-media-save-validation), and open hardware gates live in the [Roadmap](roadmap.md).
