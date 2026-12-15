# Dependency Maintenance

Owning component manifests (`components/*/idf_component.yml` and `rodakos_modules/*/idf_component.yml`) hold direct dependency pins. `dependencies.lock` records the complete resolved graph. `tools/check_dependency_pins.py` enforces 22 single-owner managed pins and rejects duplicate or empty pins. It also checks parity with `dependencies.lock`, excluding `idf` and three HAL-owned entries (`esp_io_expander_pca9557`, `espressif/esp_io_expander`, and `espressif/esp_lcd_touch`). In addition, it enforces exact versions for the seven reviewed overlay pins: `espressif/mqtt` (`1.0.0`), `espressif/cjson` (`1.7.19~2`), `lvgl/lvgl` (`9.3.0`), `espressif/esp_new_jpeg` (`0.6.1`), `espressif/esp_codec_dev` (`1.5.7`), `espressif/esp_websocket_client` (`1.8.0`), and `espressif/esp_video` (`2.3.0`).

The 2026-10-09 board-component migration moved BigSmart and its PCA9557 driver into `components/rodakos_hal_boards/boards/rymcu/rymcu_bigsmart/`. Dependency resolution changed only that local driver path and the generated top-level manifest hash. All versions and package hashes stayed unchanged. The Camera overlay updated its reviewed graph digest for this path change while keeping its full-graph rejection policy intact. The migration kept the board sources and license unchanged. Cold generation also keeps `CONFIG_LV_USE_IMGFONT=y` through `sdkconfig.defaults`.

Migration checks passed the [board-generation regression](../tests/board_generation/README.md) (4 tests), existing Board Manager generator tests (55), and Camera overlay tests (11). Two-pass cold generation kept the generated C tables and final `sdkconfig` unchanged. Only the source path comment changed in the generated board defaults. The ESP-IDF 6.0.2 isolated build under `build/hal-boards-rename/` produced a 7,157,216-byte main image (SHA-256 `866e97e38a42b4c1027057a3c06c3d0088ab45dca01680e974af6f2416204d4c`). That build kept an unchanged partition table, one BigSmart setup source, and three strong factory symbols. The linked JPEG and Camera audits passed. This is local build evidence, not a signed OTA package or hardware acceptance. The ongoing soak retains its original firmware identity.
Keep ESP-IDF 6.0.2 and the existing SDK versions unless a dependency change passes review. The component manager owns `managed_components/`. Local edits there are not a durable fix.

## Opt-in modules, lock isolation, and vendored cJSON

- **Relocated opt-in modules (`rodakos_modules/*`)**: `esp_peer`, `quirc`, `rodakos_fonts`, `rodak_appearance`, `rodakos_iot_kit`, `rodakos_storage`, `rodakos_usb_msc`, `rodakos_jpeg_alloc`, `rodakos_ui`, `rodakos_audio`, `rodakos_voice`, `rodakos_camera`, `rodakos_rtc`, `rodakos_apps`, and `rodakos_release_diag` live under `rodakos_modules/`. Root `CMakeLists.txt` adds selected modules to `EXTRA_COMPONENT_DIRS` before `project()` only when Stage A `features` enable them.
- **`DEPENDENCIES_LOCK` isolation**: isolated 4 MiB board and product builds pass `-DRODAKOS_DEPENDENCIES_LOCK=build/<target>/dependencies.lock`. Root `CMakeLists.txt` maps that value to `DEPENDENCIES_LOCK` and forwards it to `rodak_apply_cjson_patch` via `LOCK_FILE`. Trimmed builds resolve into their own build directory without changing the tracked root `dependencies.lock`.
- **Tracked cJSON copy (`third_party/cjson/`)**: `third_party/cjson/cJSON.c`, `cJSON.h`, and `LICENSE` mirror the patched `espressif/cjson` `1.7.19~2` revision for host app-model tests and `rodakos_modules/rodak_appearance/rodak_appearance_json.c`. Firmware configure and `tests/cjson_patch` compare `third_party/cjson/cJSON.c` byte-for-byte against the generated overlay via `--vendored`.

## esp_lvgl_port 2.8.0~1 partial DMA boundary

`rodakos_modules/rodakos_ui/idf_component.yml` pins `esp_lvgl_port` at `2.8.0~1`. In this locked release, if the second display DMA buffer allocation fails, the first buffer can remain allocated. Its size depends on the display configuration. For `env_display_node` at Gate 3 (240 x 12 RGB565, two internal DMA buffers totaling 11,520 B), one 5,760 B buffer can remain allocated. Architecture V2.1 records this upstream SDK boundary and does not patch it. Physical device observation remains open in [roadmap.md](roadmap.md).

## LAN discovery

`components/rodakos_core/idf_component.yml` pins `espressif/mdns` at 1.14.0 (registry component hash `b5b30022c46302eab89c1d2e3b6fb5918a627563a7462f0ee284b22b9a934967`). Its only added dependency is the existing ESP-IDF baseline (`>=5.0`, resolved to 6.0.2). The reviewed lock change adds this component and updates `manifest_hash`. It does not upgrade other components. DNS-SD responses provide bounded routing hints that the USB-installed TLS pin authenticates before use. See [trusted server discovery](trusted-server-discovery.md).

## LVGL LodePNG decode overlay

RodakOS pins `lvgl/lvgl` at 9.3.0 in `rodakos_modules/rodakos_ui/idf_component.yml`. Its bundled LodePNG integration allocates the final ARGB8888 row width before PNG unfiltering. A 16-bit RGB or RGBA source needs six or eight bytes per pixel during unfiltering. The upstream buffer can therefore be too small even though the final image uses four bytes per pixel. The project-owned overlay allocates the larger raw or final stride. It rejects dimensions or strides outside LVGL 16-bit image fields and preserves compact ARGB8888 output. For non-interlaced RGBA8 input with matching raw output, it unfilters and compacts in the decompression allocation. It then adopts that allocation as the LVGL draw buffer. Normal and Adam7 inputs remain supported.

The predicted inflate reserve also includes the pinned Huffman loop 260-byte spare requirement. The loop checks that spare room even after its end symbol. Without this spare capacity, the valid 471 x 423 RGBA8 host fixture grows from 797,355 to 1,196,213 bytes near completion. The overlay reserves 797,615 bytes once, checks both size additions for overflow, and returns error 83 immediately if that reserve fails. It does not change pixel format or narrow the supported PNG variants.

This reviewed decoder defect is separate from the package-013 `A3.PNG` incident. The recorded Retry abort failed in the `DisplayService` JPEG path on `std::bad_alloc`. The package-014 hardware rerun later established that `A3.PNG` is a 69,200-byte, 471 x 423, 8-bit color-type-6 (RGBA) image. Its first open and two Retry attempts all returned LodePNG error 83 while the display JPEG stream continued and the device kept running. The 16-bit fix therefore does not describe this input. Package 015 then used the RGBA8 in-place path. Its first open and two Retries displayed `A3.PNG`, but the retained image left the old display JPEG peak unable to encode sustained frames. Package 016 keeps that decoder path and fixes the separate display-stream peak.

`patches/lvgl/9.3.0/provenance.json` records LF-normalized SHA-256 values for exactly 11 reviewed upstream files:

- `CMakeLists.txt` and `env_support/cmake/esp.cmake`
- `src/draw/lv_draw_buf.c`, `src/draw/lv_draw_buf.h`, and `src/draw/lv_image_dsc.h`
- `src/libs/lodepng/lodepng.c`, `src/libs/lodepng/lodepng.h`, and `src/libs/lodepng/lv_lodepng.c`
- `src/lv_api_map_v9_0.h`, `idf_component.yml`, and `LICENCE.txt`

`tools/prepare_lodepng_patch.py` checks that exact file set, every digest, and the 9.3.0 pin in `rodakos_modules/rodakos_ui/idf_component.yml`. It also checks the lock version, registry source, component hash, and resolved `.component_hash`. Before writing output, it requires exact allocation, dimension-check, and inflate-reserve boundaries, including the Huffman loop 260-byte requirement.
`cmake/lodepng_patch.cmake` writes `<build>/rodak_patches/lvgl/lodepng.c` and replaces exactly one LodePNG source on the resolved LVGL target. It leaves managed component files, remaining LVGL sources, headers, and compile settings unchanged. The build rule regenerates missing output. Any version, source-set, digest, or target-layout drift stops configuration instead of compiling an unchecked fallback.

The focused software evidence passes in Debug and ASan/UBSan with leak detection. It covers 11 valid PNG variants plus 2 geometry rejections in `tests/lodepng_decode`, 24 Photos/ImageLibrary cases, 43 Home/LVGL cases, and 24 `DisplayService` cases. That last suite covers the package-013 abort boundary and the package-016 allocation layout, not decoder provenance. At that historical baseline, the release host runner passed 30 suites and 42 CTest cases. It also passed four Python groups of 17, 15, 8, and 12 cases, and ESP-IDF 6.0.2 built cleanly.

The 471 x 423 synthetic fixture also exercises the production decoder with a 1,081,344-byte maximum allocation request. It tests three independent rejection points: IDAT aggregation, inflate reserve, and the adopted-buffer descriptor. Each rejection returns 83, releases every tracked allocation, and recovers on the next decode with exact pixels. Restoring only the old reserve logic in the generated build source acts as a negative control: it requests 1,196,213 bytes and fails the same ceiling. The new maximum request is 797,615 bytes. Its 818,804-byte decoder-ledger peak belongs to the 9,673-byte synthetic PNG. That figure excludes caller-owned input and other services. Operators must not reuse it as a peak measurement for the real 69,200-byte A3 image or hardware.

`DisplayService` no longer allocates a 153,600-byte JPEG-worker `DisplayFrame` copy. It allocates one 230,400-byte buffer and copies the RGB565 snapshot into its first 153,600 bytes while holding the service lock. After releasing the lock, it expands RGB565 to RGB888 backwards in place. The JPEG output scratch uses a constant 100 KiB bound, matching the upstream 320 x 240 RGB888 example. Output beyond that bound safely drops the frame so a later frame can recover. The application-owned heap-caps peak therefore falls from about 614,400 bytes to 332,800 bytes. The real codec uses about another 46,080 bytes of PSRAM outside that application peak.

Package 016 adds bounded device evidence after a clean restart. Five `A3.PNG` decodes completed in 186, 180, 202, 191, and 184 ms. Screenshots captured the first open, two Retries, and two extra pressure repetitions. Display JPEG statistics accumulated 34 attempts, 34 encoded frames, and zero failures, with no abort, panic, or reboot. With the PNG resident, PSRAM free was about 532 KiB and the largest block was usually 360-426 KiB. One pre-replacement sample was only 229,376 bytes, below the 230,400-byte RGB888 allocation. That result checks the targeted sequence, but does not close arbitrary resource pressure, camera/voice/MQTT concurrency, or soak. The retained PNG remains ARGB8888. RGB565 retention is not part of this change.

For an intentional LVGL upgrade:

1. Change `rodakos_modules/rodakos_ui/idf_component.yml`, resolve a fresh `dependencies.lock`, and check that the component manager selected the reviewed registry package.
2. Review the new decoder allocation and conversion behavior plus all 11 provenance files. Update the package hash, repository ref, and normalized source hashes together. Never copy forward old hashes.
3. Rebase or remove the transformation only after locating the new unique source boundaries. Keep the generated output outside `managed_components/` and require exactly one target substitution.
4. Run `tests/lodepng_decode`, `tests/photos_ui`, `tests/home_ui`, and `tests/display_service` in Debug and ASan/UBSan. Then run the release host checks and an ESP-IDF 6.0.2 firmware build. Record the resulting image size and hash, and repeat first-open and Retry display with JPEG capture active on an identified package. Keep the wider resource, concurrency, and soak gates open after that bounded sequence passes.

Remove the overlay only when a reviewed LVGL release preserves the same raw-row safety and geometry rejection semantics. Keep the host regressions when switching their default source to that release.

## Codec volume and I2S failure overlay

RodakOS pins `espressif/esp_codec_dev` at 1.5.7 in `rodakos_modules/rodakos_audio/idf_component.yml`. That upstream release's `esp_codec_dev_set_out_vol` discards both hardware and software `set_vol` return values and commits its cached volume before either call. The project owns checked replacements under `patches/esp_codec_dev/1.5.7/`, retaining the upstream Apache-2.0 source attribution.

The replacement preserves software-volume priority, automatic software volume with no hardware codec, volume curves, and the existing readiness checks. It returns the selected driver's exact error code, including negative codes, and commits the cached volume only on `ESP_CODEC_DEV_OK`. Failure of a selected software handler does not fall back to hardware. Unsupported paths retain the previous cache. Standalone mute and gain setters retain their upstream behavior.

The same overlay propagates `esp_codec_dev_open` data-format, data-enable, codec-format, codec-enable, and software-volume-open failures. It commits the opened flags only after these steps succeed, cleans resources already enabled by the attempt, and preserves the first failure. This does not establish transactional recovery from every hardware cleanup failure. Initial mute/gain application and the standalone close API remain separate boundaries.

The `20261007-004058` device run exposed an I2S failure path: paired TX standard-slot reconfiguration ran out of DMA memory, yet codec `set_fs` still enabled TX. ESP-IDF 6.0.2 had already freed its DMA descriptors while keeping the requested buffer size. A same-format retry could therefore skip allocation and enable a missing DMA chain. The overlay checks the paired reconfiguration result and preserves the first error in duplex setup. On a driver format failure, it atomically latches the entire physical I2S port and disables its known channels. It then rejects future format changes, enable, read, and write until a **system restart**. Closing or recreating only the codec/data interface does not clear this latch. This produces a controlled failure rather than automatic channel reconstruction or a claim that audio stays available under arbitrary memory pressure.

Port bounds use the pinned IDF 6.0.2 HAL `I2S_LL_GET(INST_NUM)`. Host fakes must not restore the removed `SOC_I2S_NUM` macro. Build scripts never edit ESP-IDF or managed component files in place.

When Stage A includes `audio`, `cmake/codec_volume_patch.cmake` runs `tools/prepare_codec_volume_patch.py` after root CMake `project()` resolves dependencies. The generator checks all of these before writing output:

- The exact 1.5.7 pin in `rodakos_modules/rodakos_audio/idf_component.yml`, plus the lock version, registry source, and component hash.
- The resolved `.component_hash` and component manifest, including the upstream repository commit.
- The LF-normalized SHA-256 of complete original `esp_codec_dev.c`, `platform/audio_codec_data_i2s.c`, and `device/es7210/es7210.c`. The generator checks all three files before writing any generated file.

Reviewed provenance and hashes live in `patches/esp_codec_dev/1.5.7/provenance.json`. The original managed files remain untouched. The generated sources live at `<build>/rodak_patches/esp_codec_dev/esp_codec_dev.c`, `platform/audio_codec_data_i2s.c`, and `device/es7210/es7210.c`, and CMake replaces exactly those three entries on the resolved codec component target. `esp_codec_dev_set_in_gain` and `esp_codec_dev_set_in_channel_gain` preserve fractional dB values and propagate driver errors. `es7210_update_reg_bit` and ES7210 format read-update-write paths abort on register read failure instead of writing zeroed control bits. Other codec sources, headers, and compile settings remain those of the resolved component. Fresh dependency resolution and existing dependency builds use the same hook. You do not run any manual pre-build patch command.

Repeated generation preserves identical output and its modification time. Patch/provenance, manifest, lock, and upstream source changes trigger CMake configuration again. The build rule recreates any missing generated file. Any unreviewed version, source, or target-layout drift stops configuration rather than compiling an unpatched fallback.

## MQTT custom-event queue overlay

The resolved `espressif/mqtt` 1.0.0 (pinned in `components/rodakos_cloud/idf_component.yml`) uses one event-loop queue for native lifecycle events and custom events. With the default one-slot queue, a queued custom event can occupy the slot needed by a disconnect notification. Its synchronous dispatch ignores a failed post, so application connection state can remain stale. Raising capacity alone does not establish a lifecycle reserve.

`cmake/mqtt_event_patch.cmake` and `tools/prepare_mqtt_event_patch.py` generate checked build copies from `patches/esp_mqtt/1.0.0/`. Managed sources stay untouched. The overlay gives custom events a separate bounded queue. The SDK event loop takes one custom event under its API lock and dispatches it immediately through the otherwise native event queue. Custom producers therefore cannot occupy the native lifecycle slot. The generator checks source/header identities and resolved component provenance before CMake substitutes the generated implementation and private header.

RodakOS shares one pending wake notification between command results and effect receipts. Result payloads retain their own queue limits and connection checks. An old wake notification carries no authority to publish an old result. Command ACKs use direct QoS 0 publishing, while effect receipts retain their existing outbox and server-side correlation rules. This overlay does not turn network delivery, allocation failures, or device hardware into guaranteed outcomes.

The independent `tests/mqtt_event_patch` target compiles native/custom dispatch and event-pump functions extracted from the generated SDK copy. Seven scenarios include the upstream failure control, split queues, nested disconnect, and allocation-failure retry, using host fakes for FreeRTOS and event-loop facilities. Nine Python checks test source drift rejection, generation, and the task storage hooks. The service-level fake remains in `tests/mqtt_volume_service`. Full SDK compilation is a firmware build check, not a host network test.

```powershell
$env:RODAKOS_IDF_PATH = 'C:/esp/v6.0.2/esp-idf'
python -m unittest discover -s tests/mqtt_event_patch -p 'test_*.py'
wsl -d Debian -- cmake -S /mnt/d/workspace/rodakos/tests/mqtt_event_patch `
  -B /home/ronger/.cache/rodakos-mqtt-event-patch -G Ninja `
  -DRODAKOS_IDF_PATH=/mnt/c/esp/v6.0.2/esp-idf
wsl -d Debian -- cmake --build /home/ronger/.cache/rodakos-mqtt-event-patch
wsl -d Debian -- ctest --test-dir /home/ronger/.cache/rodakos-mqtt-event-patch --output-on-failure
```

The release host script also runs this target with sanitizers and the Python checks. Pass the Linux-visible `RODAKOS_IDF_PATH` (or `IDF_PATH`) when running that script in WSL. It refuses an unavailable source tree instead of skipping the gate. Retain the source pin when upgrading MQTT or ESP-IDF, review event-loop semantics again, and rerun these checks plus a firmware build.

### Task stack placement

Upstream `esp_mqtt_client_start` creates the 6 KiB task stack dynamically and the task removes itself, so the idle task frees that stack later. On a WiFi route change, RodakOS replaces the client. RodakOS creates the replacement before the idle task runs. Its stack therefore goes into the largest free internal block while the retired stack is still allocated. The freed span stays split by long-lived neighbours. One such replacement left the largest internal block at 5,888 B. The voice WebSocket task needs 6,144 B, so every later wake failed with "Device memory low".

`patches/esp_mqtt/1.0.0/task_storage.c` changes the task lifecycle:

- `esp_mqtt_client_init` allocates the task stack and TCB first, directly after the client struct. Destroy frees them last, so the replacement allocates from the retired span.
- The task is static. On exit it suspends itself. Start or destroy removes it from another task, and only then reuses or frees its storage. The idle task never frees this stack.
- Start sets `run` and clears `STOPPED_BIT` before creating the task, so a stop or destroy before the task first runs is not lost. Start refuses while the old task has not stopped.
- Destroy from the MQTT task itself returns `ESP_FAIL` and frees nothing.
- The overlay rejects a stack size larger than the reserved stack.

`tests/mqtt_event_patch/task_storage_layout_test.cc` replays six replacements on the unmodified ESP-IDF 6.0.2 TLSF heap (`multi_heap.c`, `tlsf.c`) with the client allocation sizes from the firmware heap trace. The upstream order acts as the negative control: the largest block drops from 11,776 B to 6,144 B. With reserved storage the stack returns to the same address every time and the largest block stays at 11,776 B. The Python checks inspect the lifecycle hook order in the generated source. [Trusted server discovery](trusted-server-discovery.md) records the device evidence.

## WebSocket redirects

The checked `espressif/esp_websocket_client` 1.8.0 overlay (pinned in `rodakos_modules/rodakos_voice/idf_component.yml`) rejects every 3xx handshake before the SDK can replace its URI and reconnect with the original authorization header. It also checks the underlying HTTP status when the transport reports success. Disabling automatic reconnect alone does not disable the upstream redirect branch. The pinned logical-origin and numeric-route contract requires this behavior.

The generator checks the resolved package, full upstream source/header metadata, and ESP-IDF 6.0.2 transport identity. It then replaces exactly one target source with a generated build copy. Managed sources stay unchanged. The production task/abort/stop host harness includes three unpatched negative controls. Generator drift tests and sanitizers run through `tools/run_release_host_checks.sh`. See the [overlay contract and commands](../patches/esp_websocket_client/1.8.0/README.md). Real TLS handshakes and device reconnect behavior remain hardware gates.

## Screen JPEG allocation boundary

`DisplayService::EncodeJpeg`, `CameraService::CaptureJpeg`, and `ImageLibrary::LoadMemoryImage` use `ScreenJpegAllocationScope` around the pinned `espressif/esp_new_jpeg` 0.6.1 codec (pinned in `rodakos_modules/rodakos_jpeg_alloc/idf_component.yml`). Linker wrappers intercept four allocator entry points: `jpeg_calloc`, `jpeg_calloc_inner`, `jpeg_calloc_align`, and `jpeg_calloc_align_inner`. Inside the scope they require PSRAM/8BIT and return null on allocation failure. They do not fall back to internal SRAM. Compilation and preflight reject builds with heap-abort enabled. Outside the scope they forward the original arguments and allocation policy. Existing codec free functions remain authoritative, and callers keep `task_enable=false`.

This boundary covers those four codec entries only. `DisplayService` RGB888 and output scratch allocations, its compact JPEG vector, Camera buffers, decoders, and other tasks keep their existing policies. Each caller constructs the scope before the encoder or decoder owner and ends it after cleanup. Its trivial native TLS flag lives in each task's aligned TLS area. Record the final ELF per-task alignment change when comparing resource measurements.

`cmake/screen_jpeg_allocator.cmake` runs the ABI preflight and mandatory final ELF/map audit (`tools/check_screen_jpeg_allocator.py`). It pins the target, IDF version, archive, headers, component manifest, lock identity, and allocator signatures, and checks retained codec call sites, wrappers, and native TLS. Every production build runs in `scope_context=full` (requiring all three callers). Only the CI display-only RTC link probe (`ci_rtc_display_probe` at `tests/product_compose/fixtures/rtc_display_probe/product.json`, with no `camera` or `apps`) runs in `scope_context=display-encoder` (`DisplayService::EncodeJpeg` alone). The probe does not relax any production `full` audit. The audit does not change the flashable ELF or managed archive. A passing preflight alone does not pass the link gate. Dependency upgrades require a new ABI and call-site review, not just replacement hashes.

Host tests, failure mutations, and audit details live in [screen JPEG tests](../tests/screen_jpeg_allocator/README.md). Real codec output, DMA/PSRAM recovery, TLS concurrency, and task-stack headroom require separately identified hardware evidence in [media browsing](media-browsing.md).

## cJSON parse-error overlay

`espressif/cjson` 1.7.19~2 (pinned in `components/rodakos_cloud/idf_component.yml`) wrote a file-static `global_error` on every `cJSON_Parse*` call, so parses on different tasks or cores raced even on unrelated input. `cmake/cjson_patch.cmake` and `tools/prepare_cjson_patch.py` generate `<build>/rodak_patches/cjson/cJSON.c` and swap it in for the component source. The build never edits `managed_components/`. Callers get the error position through `return_parse_end`. `cJSON_GetErrorPtr()` keeps its ABI and returns `NULL`. Parse syntax, BOM, `require_null_terminated`, and AST results stay unchanged.

The generator checks `patches/cjson/1.7.19~2/provenance.json` against `dependencies.lock` (or `RODAKOS_DEPENDENCIES_LOCK` via `LOCK_FILE` on isolated builds), `components/rodakos_cloud/idf_component.yml`, the component `.component_hash`, and the LF-normalized SHA-256 of each upstream source. It also compares the tracked copy at `third_party/cjson/cJSON.c`. Any version or digest drift fails at configure time. `tests/cjson_patch` covers the generator, a concurrent success/failure parse stress test, and a negative control on the unpatched source. `tools/run_release_host_checks.sh` (scope `cjson-tsan`) requires both named TSan tests to register and pass under `setarch -R`. Update or remove it as described in [Updating or removing the overlay](#updating-or-removing-the-overlay).

## AES DMA 分配失败清理补丁

ESP-IDF 6.0.2 的 AES DMA 路径在输入需要搬入 DMA 缓冲区、输出需要对齐缓冲区时，
先申请 input bounce buffer，再申请 output bounce buffer。第二次申请失败后，原代码
清零输出并直接返回 `-1`，遗漏已经申请的 input buffer。项目补丁将该分支改为返回
相同错误并进入现有 cleanup，释放已申请的缓冲区。输出清零、外层硬件锁与时钟释放、
正常分块处理和分配能力保持原有行为；没有扩大 DMA 配额或修改 1600 字节分块上限。

来源及生成合同记录于
[`patches/aes_dma_cleanup/6.0.2/provenance.json`](../patches/aes_dma_cleanup/6.0.2/provenance.json)。
[`tools/prepare_aes_dma_cleanup_patch.py`](../tools/prepare_aes_dma_cleanup_patch.py)
先核对九个 ESP-IDF 文件的 LF 归一化 SHA-256，包括完整 AES 源文件、相关接口头、
版本头、ESP32-S3 能力头和 mbedTLS CMake 配置，再核对唯一变换位置及生成结果摘要。
生成文件位于 `<build>/rodak_patches/aes_dma_cleanup/esp_aes_dma_core.c`；生成器拒绝
写入 ESP-IDF 安装目录或 `managed_components/`。

[`cmake/aes_dma_cleanup_patch.cmake`](../cmake/aes_dma_cleanup_patch.cmake)
在依赖解析后，仅替换 `tfpsacrypto` 静态库内的一份原始 AES DMA 源文件。配置必须为
ESP32-S3，目标名称、输出名称、非导入静态库属性及唯一源文件匹配均需通过检查。
源或来源记录变化触发重新配置，缺失的生成文件由构建规则恢复；未审核的来源或目标
结构使配置失败。其余 AES 源文件、头文件和编译设置继续由原目标提供。

[`tests/aes_dma_cleanup`](../tests/aes_dma_cleanup/README.md) 编译三个完整生产翻译单元：
`esp_aes_dma_core.c`、`esp_aes.c` 和 `esp_aes_common.c`，使用真实公共 AES context/API 头。
Debug、Release 和 ASan/UBSan 各通过六项 CTest，包括原源泄漏负控、正常路径差分、
分配失败清理和生成器校验；统一 host 入口已登记该目标。原源负控必须以明确的未释放
分配断言失败，只有这个故意泄漏的子进程关闭 leak detection；修复正例和正常路径
保留 leak 检查。SDK 分配器、地址分类、缓存、RTOS 和 HAL 由 host fake 提供，
HAL 字节变换只核对数据流和边界，不属于真实 AES 算法或硬件 DMA 验证。

这项修复尚不证明固件已部署，也不解释历史实机故障的具体分支或锁 owner。目标固件
编译与链接、真实低内存恢复、DMA 峰值、并发和持续运行仍需独立证据；host 分配账本
不能换算成设备资源预算。升级 ESP-IDF 时应重新审核分配失败与调用方清理语义、来源
文件及目标归属，再更新摘要并重跑测试与固件构建。只有审核过的上游版本保留同等
清理语义后才能移除补丁，并应保留回归测试。

## Camera teardown diagnostics and DVP overlays

The checked `espressif/esp_video` / `espressif/esp_cam_sensor` 2.3.0 overlay (pinned in `rodakos_modules/rodakos_camera/idf_component.yml`) records stop and extended-DVP removal boundaries into a boot-local DRAM table. It preserves upstream lifecycle, return/error handling, and cleanup order. Both generated translation units require reviewed source, metadata, and IDF identities plus the full locked graph, excluding only the platform-generated top-level `manifest_hash`. Managed sources stay unchanged.

The recorder alone opts into native atomics for its constant internal-DRAM object. The global ESP-IDF SPIRAM atomic workaround remains enabled. A mandatory final-ELF audit checks the storage, instruction bytes, and bounded native CAS implementation. See [Camera diagnostics](camera-teardown-diagnostics.md) and the [overlay contract](../patches/camera_teardown/2.3.0/README.md). These diagnostics do not establish a teardown fix or replace hardware resource acceptance.

When Stage A includes `camera`, root `CMakeLists.txt` also applies two DVP overlays without editing `managed_components/` or ESP-IDF:
- [DVP staged deinit](../patches/dvp_deinit/2.3.0/README.md) (`cmake/dvp_deinit_patch.cmake`): unregisters video/VFS before releasing SCCB, sensor, and DVP port in `esp_video_init.c`.
- [DVP RCC refcount](../patches/dvp_rcc/2.3.0/README.md) (`cmake/dvp_rcc_patch.cmake`): replaces the unmatched `PERIPH_RCC_ACQUIRE_ATOMIC` in `esp_cam_ctlr_dvp_deinit()` with `PERIPH_RCC_RELEASE_ATOMIC`.

## Codec checks

Resolve the pinned dependencies through the normal [firmware build](firmware-download.md) first. The dedicated host target compiles the generated full `esp_codec_dev.c` and `platform/audio_codec_data_i2s.c`, plus real `audio_codec_sw_vol.c` and `esp_codec_dev_if.c`, using upstream codec headers. Host fakes provide I2S/RTOS facilities and hardware callbacks. The no-codec case exercises real software PCM gain. The I2S fixture models DMA loss and a misleadingly successful same-format retry. It checks paired/duplex failure propagation, blocked re-enable, read/write rejection, and the latch surviving interface recreation. A separate case models IDF TX DMA buffer sizing. It checks that `AudioCodecOutput` capture-shaped playback frames keep the shared TX ring size across capture and playback opens. That fix lives in RodakOS rather than the overlay, so this case also passes against upstream.

The current 20 cases pass in Debug and ASan/UBSan with leak detection. Fifteen Python checks test source drift rejection and generation. Running the same cases on the untouched upstream source produces 11 expected failures, including both I2S failure cases. Host allocation injection does not prove real DMA recovery or acoustic behavior. Firmware build, identified-device startup, Wake/MQTT coexistence, and hardware fault acceptance remain separate evidence.

```powershell
wsl -d Debian -- bash -lc '
  cmake -S /mnt/d/workspace/rodakos/tests/codec_volume \
        -B ~/.cache/rodakos-codec-volume -G Ninja -DCMAKE_BUILD_TYPE=Debug &&
  cmake --build ~/.cache/rodakos-codec-volume &&
  ctest --test-dir ~/.cache/rodakos-codec-volume --output-on-failure
'
python -m unittest discover -s tests/codec_volume -p 'test_*.py'
```

`tools/run_release_host_checks.sh` includes this target with ASan/UBSan and leak detection plus the generator rejection and idempotence tests. For diagnosis, a separate host build with `-DRODAKOS_CODEC_VOLUME_USE_UPSTREAM=ON` deliberately uses the original source and reproduces the regression. This option exists only in the host test project, not the firmware build. The application service/adapter fixture remains in `tests/app_model/`.

## Updating or removing the overlay

When a generator refuses a build, inspect its diagnostic and compare the owning component manifest, lock, resolved component metadata, and source with the reviewed provenance. Restore the pinned dependency through the component manager if the change was accidental. Do not disable the hook, edit checksum files, or copy an old generated output to bypass the failure.

For an intentional update, review the upstream code and callers, then update the owning manifest, lock, and patch provenance together. Next run both host suites, sanitizers, and a firmware build. Check that the component compile command still uses the generated source. Remove an overlay only when an upstream release demonstrably preserves the tested semantics. Keep the runtime regressions while switching their default source to that reviewed release.

Driver success remains software evidence. It does not establish I2C register state, speaker output, or a correlated MQTT effect receipt. Hardware failure/retry and acoustic checks remain open in the [roadmap](roadmap.md).
