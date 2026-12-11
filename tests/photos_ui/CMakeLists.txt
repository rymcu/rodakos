cmake_minimum_required(VERSION 3.20)
project(rodakos_photos_ui_tests LANGUAGES C CXX)
enable_testing()
include("${CMAKE_CURRENT_SOURCE_DIR}/../../tests/cmake/rodak_sources.cmake")
rodak_resolve_source(_rodak_src_1_photos_app "main/apps/photos/photos_app.cc")
rodak_resolve_source(_rodak_src_2_image_library "main/phone_ui/image_library.cc")
rodak_resolve_source(_rodak_src_3_phone_app_registry "main/phone_os/phone_app_registry.cc")
rodak_resolve_source(_rodak_src_4_phone_ui "main/phone_ui/phone_ui.cc")
rodak_resolve_source(_rodak_src_5_phone_components "main/phone_ui/phone_components.cc")
rodak_resolve_source(_rodak_src_6_phone_theme "main/phone_ui/phone_theme.cc")
rodak_resolve_source(_rodak_src_7_rodakos_layout "main/phone_ui/rodakos_layout.cc")
rodak_resolve_source(_rodak_src_8_rodakos_theme "main/phone_ui/rodakos_theme.cc")
rodak_resolve_include_dirs(_rodak_inc_FONTS FONTS)
rodak_resolve_include_dirs(_rodak_inc_MAIN MAIN)
set(CMAKE_CXX_STANDARD 20)
get_filename_component(RODAKOS_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
set(LV_BUILD_CONF_PATH "${CMAKE_CURRENT_SOURCE_DIR}/lv_conf.h" CACHE FILEPATH "" FORCE)
set(CONFIG_LV_BUILD_DEMOS OFF CACHE BOOL "" FORCE)
set(CONFIG_LV_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(CONFIG_LV_USE_THORVG_INTERNAL OFF CACHE BOOL "" FORCE)
add_subdirectory("${RODAKOS_ROOT}/managed_components/lvgl__lvgl" "${CMAKE_CURRENT_BINARY_DIR}/lvgl")
find_package(Python3 REQUIRED COMPONENTS Interpreter)
include("${RODAKOS_ROOT}/cmake/lodepng_patch.cmake")
rodak_apply_lodepng_patch(lvgl "${RODAKOS_ROOT}/managed_components/lvgl__lvgl" "${RODAKOS_ROOT}" "${Python3_EXECUTABLE}")
add_executable(photos_ui_tests
    photos_ui_test.cc image_library_test.cc host_images.cc
    "${RODAKOS_ROOT}/tests/home_ui/test_main.cc"
    "${RODAKOS_ROOT}/tests/home_ui/fakes/test_fonts.cc"
    "${_rodak_src_1_photos_app}"
    "${_rodak_src_2_image_library}"
    "${_rodak_src_3_phone_app_registry}"
    "${_rodak_src_4_phone_ui}"
    "${_rodak_src_5_phone_components}"
    "${_rodak_src_6_phone_theme}"
    "${_rodak_src_7_rodakos_layout}"
    "${_rodak_src_8_rodakos_theme}")
target_include_directories(photos_ui_tests BEFORE PRIVATE
    fakes "${RODAKOS_ROOT}/tests/home_ui/fakes" "${RODAKOS_ROOT}/tests/home_ui"
    ${_rodak_inc_MAIN} ${_rodak_inc_FONTS})
find_package(Threads REQUIRED)
target_link_libraries(photos_ui_tests PRIVATE lvgl Threads::Threads m)
target_compile_definitions(photos_ui_tests PRIVATE RODAKOS_RELEASE_TESTS=1)
target_compile_options(photos_ui_tests PRIVATE -Wall -Wextra -Wpedantic)
set_source_files_properties(photos_ui_test.cc PROPERTIES COMPILE_OPTIONS -fno-access-control)
target_link_options(photos_ui_tests PRIVATE -Wl,--wrap=lv_timer_create -Wl,--wrap=lv_async_call -Wl,--wrap=fread -Wl,--wrap=fclose -Wl,--wrap=fseek)
add_test(NAME photos_ui COMMAND photos_ui_tests)
set_tests_properties(photos_ui PROPERTIES TIMEOUT 60)
