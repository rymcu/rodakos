cmake_minimum_required(VERSION 3.20)
project(rodakos_assistant_ui_tests LANGUAGES C CXX)
enable_testing()
include("${CMAKE_CURRENT_SOURCE_DIR}/../../tests/cmake/rodak_sources.cmake")
rodak_resolve_source(_rodak_src_1_assistant_app "main/apps/assistant/assistant_app.cc")
rodak_resolve_source(_rodak_src_2_settings_app "main/apps/settings/settings_app.cc")
rodak_resolve_source(_rodak_src_3_settings_app_internal "main/apps/settings/settings_app_internal.cc")
rodak_resolve_source(_rodak_src_4_settings_main_page "main/apps/settings/settings_main_page.cc")
rodak_resolve_source(_rodak_src_5_settings_usb_disk "main/apps/settings/settings_usb_disk.cc")
rodak_resolve_source(_rodak_src_6_rodakos_list "main/phone_ui/rodakos_list.cc")
rodak_resolve_source(_rodak_src_7_settings_device_cloud_page "main/apps/settings/settings_device_cloud_page.cc")
rodak_resolve_source(_rodak_src_8_device_cloud_page_model "main/apps/settings/device_cloud_page_model.cc")
rodak_resolve_source(_rodak_src_9_soft_keyboard "main/phone_ui/soft_keyboard.cc")
rodak_resolve_source(_rodak_src_10_cloud_binding_coordinator "main/phone_os/cloud_binding_coordinator.cc")
rodak_resolve_source(_rodak_src_11_phone_app_registry "main/phone_os/phone_app_registry.cc")
rodak_resolve_source(_rodak_src_12_phone_ui "main/phone_ui/phone_ui.cc")
rodak_resolve_source(_rodak_src_13_phone_components "main/phone_ui/phone_components.cc")
rodak_resolve_source(_rodak_src_14_phone_theme "main/phone_ui/phone_theme.cc")
rodak_resolve_source(_rodak_src_15_rodakos_theme "main/phone_ui/rodakos_theme.cc")
rodak_resolve_source(_rodak_src_16_phone_fonts "main/phone_ui/phone_fonts.cc")
rodak_resolve_source(_rodak_src_17_font_puhui_16_4 "components/rodakos_fonts/src/font_puhui_16_4.c")
rodak_resolve_source(_rodak_src_18_rodakos_icons_20_4 "components/rodakos_fonts/src/rodakos_icons_20_4.c")
rodak_resolve_source(_rodak_src_19_rodakos_icons_30_4 "components/rodakos_fonts/src/rodakos_icons_30_4.c")
rodak_resolve_source(_rodak_src_20_font_edix_36_4 "components/rodakos_fonts/src/font_edix_36_4.c")
rodak_resolve_include_dirs(_rodak_inc_FONTS FONTS)
rodak_resolve_include_dirs(_rodak_inc_MAIN MAIN)
set(CMAKE_C_STANDARD 99)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 20)
get_filename_component(RODAKOS_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
if(NOT TARGET lvgl)
    set(LV_BUILD_CONF_PATH "${RODAKOS_ROOT}/tests/home_ui/lv_conf.h" CACHE FILEPATH "" FORCE)
    set(CONFIG_LV_BUILD_DEMOS OFF CACHE BOOL "" FORCE)
    set(CONFIG_LV_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
    set(CONFIG_LV_USE_THORVG_INTERNAL OFF CACHE BOOL "" FORCE)
    add_subdirectory("${RODAKOS_ROOT}/managed_components/lvgl__lvgl" "${CMAKE_CURRENT_BINARY_DIR}/lvgl")
endif()
add_executable(assistant_ui_tests
    assistant_ui_test.cc
    settings_cloud_ui_test.cc
    settings_other_pages.cc
    fake_cloud.cc
    "${RODAKOS_ROOT}/tests/home_ui/test_main.cc"
    "${_rodak_src_1_assistant_app}"
    "${_rodak_src_2_settings_app}"
    "${_rodak_src_3_settings_app_internal}"
    "${_rodak_src_4_settings_main_page}"
    "${_rodak_src_5_settings_usb_disk}"
    "${_rodak_src_6_rodakos_list}"
    "${_rodak_src_7_settings_device_cloud_page}"
    "${_rodak_src_8_device_cloud_page_model}"
    "${_rodak_src_9_soft_keyboard}"
    "${_rodak_src_10_cloud_binding_coordinator}"
    "${_rodak_src_11_phone_app_registry}"
    "${_rodak_src_12_phone_ui}"
    "${_rodak_src_13_phone_components}"
    "${_rodak_src_14_phone_theme}"
    "${_rodak_src_15_rodakos_theme}"
    # Production fonts (Montserrat -> Ionicons -> PuHui) so screenshots show real Chinese and icons.
    "${_rodak_src_16_phone_fonts}"
    "${_rodak_src_17_font_puhui_16_4}"
    "${_rodak_src_18_rodakos_icons_20_4}"
    "${_rodak_src_19_rodakos_icons_30_4}"
    "${_rodak_src_20_font_edix_36_4}")
target_include_directories(assistant_ui_tests BEFORE PRIVATE
    fakes "${RODAKOS_ROOT}/tests/themes_ui/fakes" "${RODAKOS_ROOT}/tests/home_ui/fakes" "${RODAKOS_ROOT}/tests/home_ui"
    ${_rodak_inc_MAIN} ${_rodak_inc_FONTS})
find_package(Threads REQUIRED)
target_link_libraries(assistant_ui_tests PRIVATE lvgl Threads::Threads m)
target_link_options(assistant_ui_tests PRIVATE -Wl,--wrap=lv_async_call)
target_compile_definitions(assistant_ui_tests PRIVATE LV_LVGL_H_INCLUDE_SIMPLE)
target_compile_options(assistant_ui_tests PRIVATE -Wall -Wextra -Wpedantic)
set_source_files_properties(settings_cloud_ui_test.cc assistant_ui_test.cc PROPERTIES COMPILE_OPTIONS -fno-access-control)
add_test(NAME assistant_ui COMMAND assistant_ui_tests)
set_tests_properties(assistant_ui PROPERTIES TIMEOUT 60)
