# Dependency Maintenance

> [简体中文](../dependency-maintenance.md)

Owning component manifests (`components/*/idf_component.yml` and `rodakos_modules/*/idf_component.yml`) hold direct dependency pins, while `dependencies.lock` records the complete resolved graph. `tools/check_dependency_pins.py` enforces 21 single-owner managed pins and rejects duplicate pins, empty versions, or local `path`/`override_path`/`git` substitutes for any of the 26 Registry packages. It also verifies the board-layer `espressif/esp_lcd_touch_gt911` (`1.2.0~3`) pin in `components/rodakos_hal_boards/idf_component.yml`. In addition, it checks lock parity (excluding `idf` and Board Manager owned `esp_io_expander_pca9557`, `espressif/esp_io_expander`, and `espressif/esp_lcd_touch`). Finally, it enforces exact versions for the seven reviewed overlay pins: `espressif/mqtt` (`1.0.0`), `espressif/cjson` (`1.7.19~2`), `lvgl/lvgl` (`9.3.0`), `espressif/esp_new_jpeg` (`0.6.1`), `espressif/esp_codec_dev` (`1.5.7`), `espressif/esp_websocket_client` (`1.8.0`), and `espressif/esp_video` (`2.3.0`).

The 2026-10-09 board-component migration moved BigSmart and its PCA9557 driver into `components/rodakos_hal_boards/boards/rymcu/rymcu_bigsmart/`. Dependency resolution changed only that local driver path and the top-level `manifest_hash`. All versions and package hashes stayed unchanged. The Camera overlay updated its reviewed graph digest for this path change while keeping its full-graph rejection policy intact. The migration kept the board sources and license unchanged, and cold generation still sets `CONFIG_LV_USE_IMGFONT=y` through `sdkconfig.defaults`.

Migration checks passed the [board-generation regression](../../tests/board_generation/README.md) (4 tests at that commit), Board Manager generator tests (55), and Camera overlay tests (11). Two-pass cold generation kept the generated C tables and final `sdkconfig` unchanged, updating only the source path comment in generated defaults. An isolated ESP-IDF 6.0.2 build under `build/hal-boards-rename/` produced a 7,157,216-byte main image (SHA-256 `866e97e38a42b4c1027057a3c06c3d0088ab45dca01680e974af6f2416204d4c`) with passing JPEG and Camera link audits. That result records local build evidence rather than a signed OTA bundle or hardware run. Keep ESP-IDF 6.0.2 and pinned SDK versions unchanged unless an upgrade passes review. Component Manager owns `managed_components/`, so never edit files there manually.

## Opt-in modules, lock isolation, and vendored cJSON

- **Relocated opt-in modules (`rodakos_modules/*`).** `esp_peer`, `quirc`, `rodakos_fonts`, `rodak_appearance`, `rodakos_iot_kit`, `rodakos_storage`, `rodakos_usb_msc`, `rodakos_jpeg_alloc`, `rodakos_ui`, `rodakos_audio`, `rodakos_voice`, `rodakos_camera`, `rodakos_rtc`, `rodakos_apps`, `rodakos_miniapp`, and `rodakos_release_diag` live under `rodakos_modules/`. Root `CMakeLists.txt` adds selected modules to `EXTRA_COMPONENT_DIRS` before `project()` only when Stage A `features` enable them.
- **`DEPENDENCIES_LOCK` isolation.** Isolated 4 MiB board and product builds pass `-DRODAKOS_DEPENDENCIES_LOCK=build/<target>/dependencies.lock`. Root `CMakeLists.txt` maps that variable to `DEPENDENCIES_LOCK` and forwards it to `rodak_apply_cjson_patch` via `LOCK_FILE`. Trimmed builds resolve inside their own build directory without modifying the tracked root `dependencies.lock`.
- **Tracked cJSON copy (`third_party/cjson/`).** `third_party/cjson/cJSON.c`, `third_party/cjson/cJSON.h`, and `third_party/cjson/LICENSE` mirror the patched `espressif/cjson` `1.7.19~2` source for host `app_model` tests and `rodakos_modules/rodak_appearance/rodak_appearance_json.c`. Firmware configuration and `tests/cjson_patch` compare `third_party/cjson/cJSON.c` byte for byte against the generated overlay via `--vendored`.
- **Vendored CC0 MP3 decoder (`rodakos_modules/rodakos_audio/third_party/minimp3/`).** Single-header public-domain (CC0-1.0) `minimp3` replaces external `chmorgan/esp-libhelix-mp3` to remove RPSL/RCSL license risk. It compiles only with Stage A `audio` and `CONFIG_RODAKOS_AUDIO_MUSIC_PLAYER=y`, and includes the 8 kHz mixed-block fix, PSRAM scratch API, and single-precision clamp literals.
- **Vendored WAMR pure-interpreter subset (`rodakos_modules/rodakos_miniapp/third_party/wamr/`).** This trimmed WAMR `2.4.6` tree (Apache-2.0 WITH LLVM-exception) retains upstream `LICENSE` and `NOTICE`. It compiles only when Stage A selects `miniapp`, leaves `dependencies.lock` untouched, and adds chunked bulk-memory metering plus atomic `wasm_runtime_terminate_exec_env()`.

## ESP-IDF 6.0.2 build checks and the CA bundle on 4 MiB targets

The three 4 MiB DevKits, `esp32_oled_button_node`, `env_display_node` and
`esp32s3_devkitc_psram_node` share [ConfigureServerTrustHttp](../../components/rodakos_cloud/phone_os/server_trust_transport.cc).
Public HTTPS uses `esp_crt_bundle_attach` when both private `server_trust` and the connection
address override are empty. Keep the full CA bundle. Root CMake rejects cross-signed bundle
verification on ESP-IDF versions before 6.0.3.

On ESP-IDF 6.0.2, the `env_display_node` image used 1,718,800 bytes of a 1,900,544-byte slot,
leaving 181,744 bytes. The difference between `_binary_x509_crt_bundle_start` and
`_binary_x509_crt_bundle_end` in the link map was 67,532 bytes, matching
`build/env_display_node/esp-idf/mbedtls/x509_crt_bundle`. This measures the certificate data
alone. We did not disable verification to measure the image difference. Other targets use
the same trust policy and need separate size measurements.

When `CONFIG_SPIRAM_MALLOC_RESERVE_INTERNAL` is positive, ESP-IDF reserves the internal DMA
pool during FreeRTOS startup. The link check rejects additional callers of
`esp_psram_extram_reserve_dma_pool`. With LVGL TJpgDec enabled, the build also checks the product
directory, compiler dependencies and link map for incompatible uses of the ROM decoder.

## esp_lvgl_port 2.8.0~1 partial DMA boundary

`rodakos_modules/rodakos_ui/idf_component.yml` pins `espressif/esp_lvgl_port` at `2.8.0~1`. In this release, if the second display DMA buffer allocation fails, the first buffer can stay allocated. Its size depends on the display configuration. For `env_display_node` (240 x 12 RGB565, two internal DMA buffers totaling 11,520 B), one 5,760 B buffer can remain allocated. Architecture V2.1 records this upstream SDK boundary without patching it, and device observation stays open in the [roadmap](roadmap.md).

## LAN discovery

`components/rodakos_core/idf_component.yml` pins `espressif/mdns` at `1.14.0` (Registry hash `b5b30022c46302eab89c1d2e3b6fb5918a627563a7462f0ee284b22b9a934967`). Its only dependency is ESP-IDF (`>=5.0`, resolved to `6.0.2`). The reviewed lock update adds only this package and refreshes `manifest_hash` without upgrading any other component. DNS-SD answers supply bounded routing hints that the installed TLS pin authenticates before connection. See [trusted server discovery](trusted-server-discovery.md).

## LVGL LodePNG decode overlay

RodakOS pins `lvgl/lvgl` at `9.3.0` in `rodakos_modules/rodakos_ui/idf_component.yml`. Upstream LodePNG integration allocates the final ARGB8888 row width before PNG unfiltering, whereas 16-bit RGB or RGBA inputs require six or eight bytes per pixel during unfiltering. The project overlay allocates the larger raw or final stride, rejects dimensions outside LVGL 16-bit fields, and preserves compact ARGB8888 output. For non-interlaced RGBA8 inputs with matching raw layout, it unfilters and compacts in place inside the decompression buffer and adopts it as the LVGL draw buffer. Both normal and Adam7 PNG inputs remain supported.

The predicted inflate reserve also adds the 260-byte spare margin checked by the pinned Huffman loop even after the end symbol. Without that margin, the valid 471 x 423 RGBA8 host fixture grows from 797,355 to 1,196,213 bytes near completion. The overlay reserves 797,615 bytes once, checks both additions for overflow, and returns error `83` immediately if reservation fails.

This decoder defect is distinct from the historical package-013 `A3.PNG` abort, which threw `std::bad_alloc` in `DisplayService` JPEG encoding. Package 014 showed that `A3.PNG` is a 69,200-byte, 471 x 423, 8-bit RGBA image whose opens returned LodePNG error `83` while JPEG streaming stayed online. Package 015 enabled the RGBA8 in-place path and rendered `A3.PNG`, while package 016 lowered the separate display JPEG allocation peak.

`patches/lvgl/9.3.0/provenance.json` records LF-normalized SHA-256 digests for 11 upstream files:

- `managed_components/lvgl__lvgl/CMakeLists.txt` and `managed_components/lvgl__lvgl/env_support/cmake/esp.cmake`
- `managed_components/lvgl__lvgl/src/draw/lv_draw_buf.c`, `managed_components/lvgl__lvgl/src/draw/lv_draw_buf.h`, and `managed_components/lvgl__lvgl/src/draw/lv_image_dsc.h`
- `managed_components/lvgl__lvgl/src/libs/lodepng/lodepng.c`, `managed_components/lvgl__lvgl/src/libs/lodepng/lodepng.h`, and `managed_components/lvgl__lvgl/src/libs/lodepng/lv_lodepng.c`
- `managed_components/lvgl__lvgl/src/lv_api_map_v9_0.h`, `managed_components/lvgl__lvgl/idf_component.yml`, and `managed_components/lvgl__lvgl/LICENCE.txt`

`tools/prepare_lodepng_patch.py` verifies all 11 files, every digest, the `9.3.0` pin in `rodakos_modules/rodakos_ui/idf_component.yml`, lock metadata, and exact source transformation anchors before writing `<build>/rodak_patches/lvgl/lodepng.c`. `cmake/lodepng_patch.cmake` replaces only that one source on the resolved LVGL target while leaving `managed_components/` untouched. Any version, digest, or target drift stops CMake configuration immediately.

Focused host checks pass in Debug and ASan/UBSan with leak detection across 11 valid PNG variants and 2 geometry rejections in `tests/lodepng_decode`. They also pass 24 Photos/ImageLibrary cases, 43 Home/LVGL cases, and 24 `DisplayService` cases. Under a 1,081,344-byte allocation cap, the 471 x 423 synthetic fixture tests IDAT aggregation, inflate reservation, and buffer adoption rejections. Each rejection returns `83`, frees all tracked memory, and recovers cleanly on the next decode. Restoring the old reserve logic requests 1,196,213 bytes and fails the same cap, whereas the patched maximum request is 797,615 bytes. The 818,804-byte synthetic decoder-ledger peak must not stand in for hardware measurements.

`DisplayService` allocates one 230,400-byte buffer instead of an extra 153,600-byte `DisplayFrame` copy. It copies the RGB565 snapshot into the first 153,600 bytes under the service lock, then expands RGB565 to RGB888 backward in place after releasing the lock. A fixed 100 KiB JPEG output scratch bound drops oversized frames safely. The application peak therefore drops from about 614,400 bytes to 332,800 bytes, plus roughly 46,080 bytes of codec PSRAM. On package 016 after a clean restart, five `A3.PNG` decodes completed in 186, 180, 202, 191, and 184 ms while display JPEG encoded 34 of 34 frames with zero panics. Free PSRAM stayed near 532 KiB (largest block typically 360–426 KiB, versus one pre-replacement sample at 229,376 bytes). Wider resource, concurrency, and soak gates remain open.

For an intentional LVGL upgrade:

1. Update `rodakos_modules/rodakos_ui/idf_component.yml`, resolve `dependencies.lock`, and confirm Component Manager selected the reviewed Registry release.
2. Audit the new decoder allocation logic and all 11 provenance files, updating package hashes, repository refs, and normalized digests together.
3. Rebase or retire the overlay only after verifying unique source anchors, keeping generated files outside `managed_components/` with a single target substitution.
4. Run `tests/lodepng_decode`, `tests/photos_ui`, `tests/home_ui`, and `tests/display_service` under Debug and ASan/UBSan, then run release host checks, an ESP-IDF 6.0.2 build, and on-device Retry plus JPEG capture checks.

Retire the overlay only when a reviewed upstream LVGL release preserves raw-row safety and geometry rejections natively, and retain the host regressions.

## Codec volume and I2S failure overlay

RodakOS pins `espressif/esp_codec_dev` at `1.5.7` in `rodakos_modules/rodakos_audio/idf_component.yml`. Upstream `esp_codec_dev_set_out_vol` ignores hardware and software `set_vol` return codes and updates its cached volume before calling either driver. Checked replacements under `patches/esp_codec_dev/1.5.7/` preserve Apache-2.0 attribution, software-volume priority, automatic software gain without a hardware codec, volume curves, and readiness checks. They return exact driver error codes (including negative values) and update cached volume only on `ESP_CODEC_DEV_OK`, without falling back from a failing software handler to hardware.

The overlay also propagates `esp_codec_dev_open` errors across data-format, data-enable, codec-format, codec-enable, and software-volume setup. It sets open flags only after every step succeeds and cleans up partially enabled resources while preserving the first error. Device run `20261007-004058` exposed an I2S DMA failure during paired TX slot reconfiguration. Upstream `set_fs` still enabled TX after ESP-IDF 6.0.2 freed its DMA descriptors. The overlay checks paired reconfiguration results and latches the physical I2S port atomically on any driver format error. It disables known channels and rejects later format changes, enables, reads, and writes until a **system restart** (recreating the codec handle alone never clears the latch). Port bounds use `I2S_LL_GET(INST_NUM)` rather than the removed `SOC_I2S_NUM` macro.

When Stage A includes `audio`, `cmake/codec_volume_patch.cmake` runs `tools/prepare_codec_volume_patch.py` after `project()`. Before writing output, the generator verifies:

- The `1.5.7` pin in `rodakos_modules/rodakos_audio/idf_component.yml`, lock version, Registry source, and component hash.
- The resolved `.component_hash` and component manifest, including the upstream commit.
- LF-normalized SHA-256 digests of original `esp_codec_dev.c`, `platform/audio_codec_data_i2s.c`, and `device/es7210/es7210.c` against `patches/esp_codec_dev/1.5.7/provenance.json`.

CMake substitutes `<build>/rodak_patches/esp_codec_dev/esp_codec_dev.c`, `platform/audio_codec_data_i2s.c`, and `device/es7210/es7210.c` on the codec target while leaving `managed_components/` untouched. `esp_codec_dev_set_in_gain` and `esp_codec_dev_set_in_channel_gain` keep fractional dB values and propagate errors, and ES7210 register update paths abort on read errors instead of writing zeroed control bits. Repeated runs stay idempotent, and any unreviewed drift halts configuration.

## MQTT custom-event queue overlay

Pinned `espressif/mqtt` `1.0.0` (in `components/rodakos_cloud/idf_component.yml`) shares a single default one-slot queue between native lifecycle events and custom events. A queued custom event can occupy the slot needed for a disconnect event while synchronous dispatch ignores post failures, leaving connection state stale. Enlarging the shared queue alone never reserves a lifecycle slot.

`cmake/mqtt_event_patch.cmake` and `tools/prepare_mqtt_event_patch.py` generate checked copies from `patches/esp_mqtt/1.0.0/` without modifying `managed_components/`. The overlay places custom events in a separate bounded queue. Under the SDK API lock, the event loop pops one custom event at a time and dispatches it immediately through the native queue so custom producers never block lifecycle events.

RodakOS shares one pending wake notification between command results and effect receipts while keeping per-queue bounds and connection-epoch checks. Command ACKs publish directly at QoS 0, whereas effect receipts keep their outbox and server correlation rules.

Standalone `tests/mqtt_event_patch` compiles extracted dispatch and event-pump routines across 7 C/C++ scenarios (upstream failure control, split queues, nested disconnect, and allocation retry). Nine Python checks test source drift and task-storage hooks, while service fakes live in `tests/mqtt_volume_service`:

```powershell
$env:RODAKOS_IDF_PATH = 'C:/esp/v6.0.2/esp-idf'
python -m unittest discover -s tests/mqtt_event_patch -p 'test_*.py'
wsl -d Debian -- cmake -S /mnt/d/workspace/rodakos/tests/mqtt_event_patch `
  -B /home/ronger/.cache/rodakos-mqtt-event-patch -G Ninja `
  -DRODAKOS_IDF_PATH=/mnt/c/esp/v6.0.2/esp-idf
wsl -d Debian -- cmake --build /home/ronger/.cache/rodakos-mqtt-event-patch
wsl -d Debian -- ctest --test-dir /home/ronger/.cache/rodakos-mqtt-event-patch --output-on-failure
```

`tools/run_release_host_checks.sh` runs both the sanitizer CTest target and the Python checks (pass Linux-visible `RODAKOS_IDF_PATH` or `IDF_PATH` in WSL). Re-verify event-loop semantics and rerun these checks plus a firmware build before upgrading MQTT or ESP-IDF.

### Task stack placement

Upstream `esp_mqtt_client_start` allocates its 6 KiB task stack dynamically and lets the idle task free it after self-deletion. During Wi-Fi route changes, RodakOS creates a replacement client before the idle task runs, splitting internal SRAM around long-lived neighbors. One replacement reduced the largest internal block to 5,888 B, starving the 6,144 B voice WebSocket task.

`patches/esp_mqtt/1.0.0/task_storage.c` changes task stack ownership:

- `esp_mqtt_client_init` allocates the task stack and TCB immediately after the client struct, and `destroy` frees them last so replacements reuse the retired span.
- The task runs statically and suspends itself on exit. Another task removes it during `start` or `destroy` before reusing or freeing storage, bypassing idle-task cleanup.
- `start` sets `run` and clears `STOPPED_BIT` before creating the task and refuses to start while an older task has not stopped.
- Calling `destroy` from the MQTT task itself returns `ESP_FAIL` without freeing memory, and stack requests larger than the reserved stack fail immediately.

`tests/mqtt_event_patch/task_storage_layout_test.cc` replays six client replacements on the unmodified ESP-IDF 6.0.2 TLSF heap (`multi_heap.c` and `tlsf.c`). Under the upstream negative control, the largest free block drops from 11,776 B to 6,144 B. With reserved storage, the stack reuses the exact address every time and keeps the largest block at 11,776 B. See [trusted server discovery](trusted-server-discovery.md) for device records.

## WebSocket redirects

The checked `espressif/esp_websocket_client` `1.8.0` overlay (pinned in `rodakos_modules/rodakos_voice/idf_component.yml`) rejects every `3xx` handshake before the SDK can rewrite its URI and reconnect with the original `Authorization` header. It also re-checks the HTTP status code when the transport reports success, enforcing the pinned logical-origin and numeric-route contract.

The generator verifies package metadata, upstream digests, and ESP-IDF 6.0.2 transport files before substituting one generated build source without touching `managed_components/`. Host tests include three unpatched negative controls and run under `tools/run_release_host_checks.sh`. See the [overlay contract and commands](../../patches/esp_websocket_client/1.8.0/README.md).

## Screen JPEG allocation boundary

`DisplayService::EncodeJpeg`, `CameraService::CaptureJpeg`, and `ImageLibrary::LoadMemoryImage` wrap `espressif/esp_new_jpeg` `0.6.1` (pinned in `rodakos_modules/rodakos_jpeg_alloc/idf_component.yml`) inside `ScreenJpegAllocationScope`. Linker `--wrap` hooks intercept `jpeg_calloc`, `jpeg_calloc_inner`, `jpeg_calloc_align`, and `jpeg_calloc_align_inner`. Inside the scope, they require `PSRAM/8BIT` and return null on failure without falling back to internal SRAM (rejecting heap-abort builds). Outside the scope, they forward the original policy, keeping `task_enable=false`.

This scope governs only those four codec entry points while caller buffers keep their own allocation policies. Each caller opens the scope before constructing the codec handle and closes it after cleanup, storing a trivial native TLS flag per task.

`cmake/screen_jpeg_allocator.cmake` runs ABI preflight and mandatory final ELF/map verification (`tools/check_screen_jpeg_allocator.py`) across target, ESP-IDF version, archive, headers, manifest, lock, allocator signatures, call sites, wrappers, and native TLS. Every production build enforces `scope_context=full` (all three callers). Only the CI display-only probe (`ci_rtc_display_probe` at `tests/product_compose/fixtures/rtc_display_probe/product.json`) uses `scope_context=display-encoder` on its own ELF. See [screen JPEG tests](../../tests/screen_jpeg_allocator/README.md) and [media browsing](media-browsing.md).

## cJSON parse-error overlay

Pinned `espressif/cjson` `1.7.19~2` (in `components/rodakos_cloud/idf_component.yml`) wrote a file-static `global_error` struct on every `cJSON_Parse*` call, causing data races across tasks and cores. `cmake/cjson_patch.cmake` and `tools/prepare_cjson_patch.py` generate `<build>/rodak_patches/cjson/cJSON.c` and substitute it on the target without touching `managed_components/`. Callers read error offsets through `return_parse_end`, while `cJSON_GetErrorPtr()` preserves ABI compatibility and returns `NULL`.

The generator checks `patches/cjson/1.7.19~2/provenance.json` against `dependencies.lock` (or `RODAKOS_DEPENDENCIES_LOCK` via `LOCK_FILE`), `components/rodakos_cloud/idf_component.yml`, `.component_hash`, upstream LF-normalized SHA-256 digests, and `third_party/cjson/cJSON.c`. `tests/cjson_patch` and `tools/run_release_host_checks.sh` (`cjson-tsan` under `setarch -R`) verify both patched safety and upstream race detection. Follow [Updating or removing the overlay](#updating-or-removing-the-overlay) for upgrades.

## AES DMA allocation-failure cleanup overlay

In ESP-IDF 6.0.2 AES DMA processing, input can require a DMA bounce buffer while output requires an aligned bounce buffer. Upstream allocates the input buffer first and the output buffer second. If the second allocation fails, upstream zeroes output and returns `-1` directly, leaking the input bounce buffer. The project overlay routes that failure into the existing `cleanup` path to free the input buffer. It preserves the `-1` return code, output zeroing, lock and clock release, and the 1,600-byte block cap.

Provenance digests live in [`patches/aes_dma_cleanup/6.0.2/provenance.json`](../../patches/aes_dma_cleanup/6.0.2/provenance.json). [`tools/prepare_aes_dma_cleanup_patch.py`](../../tools/prepare_aes_dma_cleanup_patch.py) checks LF-normalized SHA-256 digests for nine ESP-IDF files (AES sources, headers, version header, ESP32-S3 capability header, and mbedTLS CMake rules) plus the unique patch site before writing `<build>/rodak_patches/aes_dma_cleanup/esp_aes_dma_core.c`. [`cmake/aes_dma_cleanup_patch.cmake`](../../cmake/aes_dma_cleanup_patch.cmake) replaces only that single source on the ESP32-S3 `tfpsacrypto` static library without writing to ESP-IDF or `managed_components/`.

[`tests/aes_dma_cleanup`](../../tests/aes_dma_cleanup/README.md) compiles full `esp_aes_dma_core.c`, `esp_aes.c`, and `esp_aes_common.c` units and runs six CTest cases across Debug, Release, and ASan/UBSan (including an upstream leak negative control) inside `tools/run_release_host_checks.sh`. Re-audit cleanup semantics when upgrading ESP-IDF, and retire the overlay only when upstream preserves identical cleanup behavior.

## Camera teardown diagnostics and DVP overlays

The checked `espressif/esp_video` and `espressif/esp_cam_sensor` `2.3.0` overlay (pinned in `rodakos_modules/rodakos_camera/idf_component.yml`) records stream-stop and extended-DVP removal steps in a boot-local internal DRAM table. It also hardens DVP sensor-before-controller startup, VSYNC interrupt gating, spinlock-guarded `stream_generation` checks, and IRAM event-queue posting while verifying full locked dependency provenance outside `managed_components/`.

Only the recorder unit enables native atomics for its constant internal-DRAM table while the global SPIRAM atomic workaround remains active. A mandatory final-ELF audit verifies the DRAM address, IRAM code bounds, and single bounded native CAS instruction. See [Camera diagnostics](camera-teardown-diagnostics.md) and the [overlay contract](../../patches/camera_teardown/2.3.0/README.md).

When Stage A includes `camera`, root `CMakeLists.txt` also applies two DVP build overlays without modifying `managed_components/` or ESP-IDF:

- [DVP staged deinit](../../patches/dvp_deinit/2.3.0/README.md) (`cmake/dvp_deinit_patch.cmake`): unregisters video/VFS nodes before releasing SCCB, sensor, and DVP port resources in `esp_video_init.c`.
- [DVP RCC refcount](../../patches/dvp_rcc/2.3.0/README.md) (`cmake/dvp_rcc_patch.cmake`): replaces the unmatched `PERIPH_RCC_ACQUIRE_ATOMIC` in `esp_cam_ctlr_dvp_deinit()` with `PERIPH_RCC_RELEASE_ATOMIC`.

## Codec checks

Resolve pinned dependencies through a normal [firmware build](firmware-download.md) first. Host target `tests/codec_volume` compiles generated `esp_codec_dev.c` and `platform/audio_codec_data_i2s.c` alongside real `audio_codec_sw_vol.c` and `esp_codec_dev_if.c` with I2S/RTOS fakes. It tests software PCM gain without a hardware codec, I2S DMA failure propagation, latched read/write/enable rejection across handle recreation, and shared TX DMA ring sizing in `AudioCodecOutput`.

All 20 C/C++ cases pass under Debug and ASan/UBSan with leak detection alongside 15 Python drift and generation checks, whereas untouched upstream source triggers 11 expected failures:

```powershell
wsl -d Debian -- bash -lc '
  cmake -S /mnt/d/workspace/rodakos/tests/codec_volume \
        -B ~/.cache/rodakos-codec-volume -G Ninja -DCMAKE_BUILD_TYPE=Debug &&
  cmake --build ~/.cache/rodakos-codec-volume &&
  ctest --test-dir ~/.cache/rodakos-codec-volume --output-on-failure
'
python -m unittest discover -s tests/codec_volume -p 'test_*.py'
```

`tools/run_release_host_checks.sh` runs this target under sanitizers together with the generator tests. Host-only `-DRODAKOS_CODEC_VOLUME_USE_UPSTREAM=ON` reproduces the upstream failures for diagnosis, while service adapter fixtures remain in `tests/app_model/`.

## Updating or removing the overlay

When a patch generator halts configuration, inspect its diagnostic and compare the owning manifest, `dependencies.lock`, resolved package metadata, and upstream files against `provenance.json`. Restore accidental changes through Component Manager rather than disabling CMake hooks, editing checksums, or copying stale generated files.

For an intentional dependency upgrade, review upstream callers and sources, update the owning manifest, `dependencies.lock`, and `provenance.json` together, and rerun focused host tests, sanitizers, and an ESP-IDF 6.0.2 build. Confirm `compile_commands.json` still compiles the generated overlay source. Retire an overlay only when a reviewed upstream release preserves every tested guarantee while keeping runtime regressions active. Software driver checks never replace hardware I2C, speaker, or correlated MQTT receipt verification tracked in the [roadmap](roadmap.md).
