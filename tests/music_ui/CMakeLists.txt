cmake_minimum_required(VERSION 3.20)
project(rodakos_music_ui_tests LANGUAGES C CXX)
enable_testing()
include("${CMAKE_CURRENT_SOURCE_DIR}/../../tests/cmake/rodak_sources.cmake")
rodak_resolve_source(_rodak_src_1_music_app "main/apps/music/music_app.cc")
rodak_resolve_source(_rodak_src_2_music_player_service "main/phone_os/music_player_service.cc")
rodak_resolve_source(_rodak_src_3_audio_service "main/phone_os/audio_service.cc")
rodak_resolve_source(_rodak_src_11_minimp3 "rodakos_modules/rodakos_audio/third_party/minimp3/minimp3.c")
rodak_resolve_source(_rodak_src_4_audio_output_service "main/phone_os/audio_output_service.cc")
rodak_resolve_source(_rodak_src_5_audio_codec_output "main/rodakos_adapters/audio_codec_output.cc")
rodak_resolve_source(_rodak_src_6_phone_app_registry "main/phone_os/phone_app_registry.cc")
rodak_resolve_source(_rodak_src_7_phone_ui "main/phone_ui/phone_ui.cc")
rodak_resolve_source(_rodak_src_8_phone_components "main/phone_ui/phone_components.cc")
rodak_resolve_source(_rodak_src_9_phone_theme "main/phone_ui/phone_theme.cc")
rodak_resolve_source(_rodak_src_10_rodakos_theme "main/phone_ui/rodakos_theme.cc")
rodak_resolve_include_dirs(_rodak_inc_FONTS FONTS)
rodak_resolve_include_dirs(_rodak_inc_MAIN MAIN)
set(CMAKE_C_STANDARD 99)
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
add_executable(rodakos_music_ui_tests
    music_ui_test.cc
    "${RODAKOS_ROOT}/tests/home_ui/test_main.cc"
    "${RODAKOS_ROOT}/tests/home_ui/fakes/test_fonts.cc"
    "${_rodak_src_1_music_app}"
    "${_rodak_src_2_music_player_service}"
    "${_rodak_src_3_audio_service}"
    "${_rodak_src_4_audio_output_service}"
    "${_rodak_src_5_audio_codec_output}"
    "${_rodak_src_6_phone_app_registry}"
    "${_rodak_src_7_phone_ui}"
    "${_rodak_src_8_phone_components}"
    "${_rodak_src_9_phone_theme}"
    "${_rodak_src_10_rodakos_theme}"
)
target_include_directories(rodakos_music_ui_tests BEFORE PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/fakes"
    "${RODAKOS_ROOT}/tests/home_ui/fakes"
    "${RODAKOS_ROOT}/tests/home_ui"
    ${_rodak_inc_MAIN}
    "${RODAKOS_ROOT}/tests/app_model/fakes"
    ${_rodak_inc_FONTS}
)
add_library(music_ui_minimp3 STATIC "${_rodak_src_11_minimp3}")
find_package(Threads REQUIRED)
target_link_libraries(rodakos_music_ui_tests PRIVATE lvgl music_ui_minimp3 Threads::Threads m)
target_compile_options(rodakos_music_ui_tests PRIVATE -Wall -Wextra -Wpedantic)
add_test(NAME rodakos_music_ui COMMAND rodakos_music_ui_tests)

set_tests_properties(rodakos_music_ui PROPERTIES TIMEOUT 60)
