cmake_minimum_required(VERSION 3.20)
project(rodakos_messages_ui_tests LANGUAGES C CXX)
enable_testing()
set(CMAKE_C_STANDARD 99)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
get_filename_component(RODAKOS_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
if(NOT TARGET lvgl)
    set(LV_BUILD_CONF_PATH "${RODAKOS_ROOT}/tests/home_ui/lv_conf.h" CACHE FILEPATH "" FORCE)
    set(CONFIG_LV_BUILD_DEMOS OFF CACHE BOOL "" FORCE)
    set(CONFIG_LV_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
    set(CONFIG_LV_USE_THORVG_INTERNAL OFF CACHE BOOL "" FORCE)
    add_subdirectory("${RODAKOS_ROOT}/managed_components/lvgl__lvgl" "${CMAKE_CURRENT_BINARY_DIR}/lvgl")
endif()

include("${CMAKE_CURRENT_SOURCE_DIR}/../cmake/rodak_sources.cmake")
rodak_resolve_source(_rodak_src_1_messages_app "main/apps/messages/messages_app.cc")
rodak_resolve_source(_rodak_src_2_inbox_model "main/phone_os/inbox_model.cc")
rodak_resolve_source(_rodak_src_3_phone_shell "main/phone_os/phone_shell.cc")
rodak_resolve_source(_rodak_src_4_voice_overlay_model "main/phone_os/voice_overlay_model.cc")
rodak_resolve_source(_rodak_src_5_voice_caption_timeline "main/phone_os/voice_caption_timeline.cc")
rodak_resolve_source(_rodak_src_6_phone_app_registry "main/phone_os/phone_app_registry.cc")
rodak_resolve_source(_rodak_src_7_phone_ui "main/phone_ui/phone_ui.cc")
rodak_resolve_source(_rodak_src_8_phone_components "main/phone_ui/phone_components.cc")
rodak_resolve_source(_rodak_src_9_phone_fonts "main/phone_ui/phone_fonts.cc")
rodak_resolve_source(_rodak_src_10_phone_theme "main/phone_ui/phone_theme.cc")
rodak_resolve_source(_rodak_src_11_rodakos_theme "main/phone_ui/rodakos_theme.cc")
rodak_resolve_source(_rodak_src_12_font_puhui_16_4 "components/rodakos_fonts/src/font_puhui_16_4.c")
rodak_resolve_source(_rodak_src_13_rodakos_icons_20_4 "components/rodakos_fonts/src/rodakos_icons_20_4.c")
rodak_resolve_source(_rodak_src_14_rodakos_icons_30_4 "components/rodakos_fonts/src/rodakos_icons_30_4.c")
rodak_resolve_source(_rodak_src_15_font_edix_36_4 "components/rodakos_fonts/src/font_edix_36_4.c")
rodak_resolve_include_dirs(_rodak_inc_FONTS FONTS)
rodak_resolve_include_dirs(_rodak_inc_MAIN MAIN)
set(TEST_CJSON_DIR "${RODAK_THIRD_PARTY_CJSON_DIR}")

add_executable(rodakos_messages_ui_tests
    messages_ui_test.cc
    "${RODAKOS_ROOT}/tests/home_ui/test_main.cc"
    "${_rodak_src_1_messages_app}"
    "${_rodak_src_2_inbox_model}"
    "${_rodak_src_3_phone_shell}"
    "${_rodak_src_4_voice_overlay_model}"
    "${_rodak_src_5_voice_caption_timeline}"
    "${_rodak_src_6_phone_app_registry}"
    "${_rodak_src_7_phone_ui}"
    "${_rodak_src_8_phone_components}"
    "${_rodak_src_9_phone_fonts}"
    "${_rodak_src_10_phone_theme}"
    "${_rodak_src_11_rodakos_theme}"
    "${_rodak_src_12_font_puhui_16_4}"
    "${_rodak_src_13_rodakos_icons_20_4}"
    "${_rodak_src_14_rodakos_icons_30_4}"
    "${_rodak_src_15_font_edix_36_4}"
    "${TEST_CJSON_DIR}/cJSON.c"
)

target_include_directories(rodakos_messages_ui_tests BEFORE PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/fakes"
    "${RODAKOS_ROOT}/tests/wol_ui/fakes"
    "${RODAKOS_ROOT}/tests/themes_ui/fakes"
    "${RODAKOS_ROOT}/tests/home_ui/fakes"
    "${RODAKOS_ROOT}/tests/home_ui"
    ${_rodak_inc_MAIN}
    ${_rodak_inc_FONTS}
    "${TEST_CJSON_DIR}"
)

target_compile_definitions(rodakos_messages_ui_tests PRIVATE LV_LVGL_H_INCLUDE_SIMPLE)
find_package(Threads REQUIRED)
target_link_libraries(rodakos_messages_ui_tests PRIVATE lvgl Threads::Threads m)
target_compile_options(rodakos_messages_ui_tests PRIVATE
    $<$<COMPILE_LANGUAGE:CXX>:-Wall -Wextra -Wpedantic>)
set_source_files_properties(messages_ui_test.cc PROPERTIES COMPILE_OPTIONS -fno-access-control)
add_test(NAME rodakos_messages_ui COMMAND rodakos_messages_ui_tests)
set_tests_properties(rodakos_messages_ui PROPERTIES TIMEOUT 60)
