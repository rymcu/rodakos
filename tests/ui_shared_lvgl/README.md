# Shared LVGL UI Pilot (`home_ui` + `smart_ui`)

Builds `rodakos_home_ui_tests` and `rodakos_smart_ui_tests` in a single CMake/Ninja build
directory against one compiled `lvgl` static archive using the shared `tests/home_ui/lv_conf.h`
(C99, C++20, identical sanitizer flags). `tools/run_release_host_checks.sh` runs this pilot
instead of building `home_ui` and `smart_ui` separately.

Each executable keeps its own private include paths and linker `--wrap` options (including
`home_ui`'s `--wrap=lv_obj_create`, `--wrap=lv_image_create`, and `--wrap=lv_timer_create`
OOM injection). Configuration fails if Home loses those wrappers, or if Home-only wrappers,
definitions, or fakes reach `smart_ui`. The extra `ui_shared_lvgl_home_boot_oom` test fails
unless the BootAnimation OOM case actually ran and passed. Both `tests/home_ui` and
`tests/smart_ui` remain independently buildable.

Suites with a custom `lv_conf.h` (`photos_ui`, `lodepng_decode`) and standalone negative-control
harnesses stay outside this shared build.
