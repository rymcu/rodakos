# Shared LVGL UI Pilot (`home_ui` + `smart_ui`)

Builds `rodakos_home_ui_tests` and `rodakos_smart_ui_tests` in a single CMake/Ninja build
directory against one compiled `lvgl` static archive using the shared `tests/home_ui/lv_conf.h`
(C99, C++20, identical sanitizer flags).

Each executable keeps its own private include paths and linker `--wrap` options (including
`home_ui`'s `--wrap=lv_obj_create`, `--wrap=lv_image_create`, and `--wrap=lv_timer_create`
OOM injection). Both `tests/home_ui` and `tests/smart_ui` remain independently buildable.

Suites with a custom `lv_conf.h` (`photos_ui`, `lodepng_decode`) and standalone negative-control
harnesses stay outside this shared build.
