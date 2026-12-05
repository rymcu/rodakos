# Shared LVGL UI Build (14 suites)

Builds 14 UI test suites in a single CMake/Ninja build directory against one compiled `lvgl`
static archive. The archive uses the shared `tests/home_ui/lv_conf.h` (`LV_BUILD_CONF_PATH`), C99,
C++20 and identical sanitizer flags. `tools/run_release_host_checks.sh` runs this build instead of
building the suites separately.

## Suites

| Group | Suites | Test targets |
| --- | --- | --- |
| Home and Smart | `home_ui`, `smart_ui` | `rodakos_home_ui_tests`, `rodakos_smart_ui_tests` |
| Shared, no wrappers | `calendar_ui`, `gyro_ui`, `music_ui`, `navigation_ui`, `system_info_ui`, `themes_ui`, `wol_ui` | `rodakos_<suite>_tests` |
| Wrapped | `camera_ui`, `file_manager_ui`, `recorder_ui`, `assistant_ui`, `remote_input` | `rodakos_camera_ui_tests`, `rodakos_file_manager_ui_tests`, `rodakos_recorder_ui_tests`, `assistant_ui_tests`, `rodakos_remote_input_tests` |

Every suite stays independently buildable from its own `tests/<suite>` directory.

## Isolation checks

Each executable keeps its own private include paths, fakes and linker `--wrap` options. The
configure step in `CMakeLists.txt` fails if:

- Home loses `--wrap=lv_obj_create`, `--wrap=lv_image_create` or `--wrap=lv_timer_create`, or the
  `RODAKOS_TEST_LVGL_WRAPPERS=1` definition.
- Home-private wrappers, definitions (`RODAKOS_TEST_LVGL_WRAPPERS`, `RODAKOS_RELEASE_TESTS`) or the
  `screen_jpeg_allocator` fakes reach `smart_ui`, a shared suite or a wrapped suite.
- A shared or wrapped suite no longer resolves `tests/<suite>/fakes` as its first include path.
- A wrapped suite's `--wrap` set differs from the expected set below (a missing wrapper fails on
  `__real_*`; a leaked one has no `__wrap_*`).
- The `C_STANDARD` of `lvgl` or of any UI test executable target is not 99.

Expected wrappers for the wrapped suites:

| Suite | Wrapped symbols |
| --- | --- |
| `camera_ui` | `lv_async_call`, `lv_image_set_src`, `lv_label_set_text`, `lv_obj_invalidate`, `lv_timer_create` |
| `file_manager_ui` | `lv_async_call` |
| `recorder_ui` | `open`, `close`, `fdopen`, `fopen`, `fwrite`, `fread`, `ferror`, `fseek`, `fflush`, `fclose`, `remove`, `time`, `lv_timer_create` |
| `assistant_ui` | `lv_async_call` |
| `remote_input` | `pthread_mutex_unlock` on Linux only; none on other platforms |

## Fault-case checks

CTest also registers checks that re-run a suite and require specific cases to pass, so a link that
silently bypasses a wrapper cannot pass on the exit code alone:

- `ui_shared_lvgl_home_boot_oom` fails unless the Home BootAnimation OOM case ran and passed.
- `ui_shared_lvgl_<suite>_wrapped_faults` runs for each wrapped suite that has expected cases
  (`camera_ui`, `file_manager_ui`, `recorder_ui`, `assistant_ui`). It requires a `[PASS]` line for
  each wrapper-dependent case and a zero exit code.
- `remote_input` is platform-dependent. Its wrapper and its required case, "real LVGL cancellation
  between dequeue up and final admission cannot click", exist only when `CMAKE_SYSTEM_NAME` is
  `Linux`. On other platforms no `ui_shared_lvgl_remote_input_wrapped_faults` test is registered.

## Outside the shared build

`photos_ui` and `lodepng_decode` each use their own `lv_conf.h` and build their own `lvgl`
archive (with the lodepng patch applied) in separate build directories. `run_release_host_checks.sh`
runs them as separate suites. Standalone negative-control harnesses also stay outside this build.
