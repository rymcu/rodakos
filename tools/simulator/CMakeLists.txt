cmake_minimum_required(VERSION 3.20)
project(rodakos_simulator LANGUAGES C CXX)

set(CMAKE_C_STANDARD 99)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
get_filename_component(root "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
include("${root}/tests/cmake/rodak_sources.cmake")
rodak_resolve_include_dirs(includes MAIN CJSON FONTS APPEARANCE)
set(lvgl_dir "${root}/managed_components/lvgl__lvgl")
if(NOT EXISTS "${lvgl_dir}/CMakeLists.txt")
    message(FATAL_ERROR "Missing managed LVGL. Run idf.py reconfigure for BigSmart first.")
endif()
set(LV_BUILD_CONF_PATH "${CMAKE_CURRENT_SOURCE_DIR}/lv_conf.h" CACHE FILEPATH "" FORCE)
set(CONFIG_LV_BUILD_DEMOS OFF CACHE BOOL "" FORCE)
set(CONFIG_LV_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(CONFIG_LV_USE_THORVG_INTERNAL OFF CACHE BOOL "" FORCE)
add_subdirectory("${lvgl_dir}" "${CMAKE_CURRENT_BINARY_DIR}/lvgl")
find_package(Python3 REQUIRED COMPONENTS Interpreter)
include("${root}/cmake/lodepng_patch.cmake")
rodak_apply_lodepng_patch(lvgl "${lvgl_dir}" "${root}" "${Python3_EXECUTABLE}")

set(modules "${root}/rodakos_modules")
set(ui "${modules}/rodakos_ui")
set(fonts "${modules}/rodakos_fonts/src")
file(GLOB_RECURSE apps CONFIGURE_DEPENDS "${modules}/rodakos_apps/apps/*.cc")
list(FILTER apps EXCLUDE REGEX "/home_hardware_test_population.cc$")
file(GLOB port CONFIGURE_DEPENDS "port/*.cc")

set(samples "#pragma once\n")
foreach(name front rear assembly)
    set(photo "${CMAKE_CURRENT_SOURCE_DIR}/samples/${name}.jpg")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${photo}")
    file(READ "${photo}" hex HEX)
    string(REGEX REPLACE "([a-f0-9][a-f0-9])" "0x\\1," bytes "${hex}")
    string(APPEND samples "static constexpr unsigned char ${name}[] = {${bytes}};\n")
endforeach()
file(CONFIGURE OUTPUT "samples.h" CONTENT "${samples}")

add_executable(rodakos_simulator
    simulator.cc
    ${port}
    ${apps}
    ${ui}/phone_os/button_binding_service.cc
    ${ui}/phone_os/deferred_navigation.cc
    ${ui}/phone_os/lunar_calendar.cc
    ${ui}/phone_os/motion_service.cc
    ${ui}/phone_os/phone_app_host.cc
    ${ui}/phone_os/phone_app_registry.cc
    ${ui}/phone_os/phone_navigation.cc
    ${ui}/phone_os/phone_shell.cc
    ${ui}/phone_os/phone_system.cc
    ${ui}/phone_os/voice_overlay_model.cc
    ${ui}/phone_ui/image_library.cc
    ${ui}/phone_ui/phone_components.cc
    ${ui}/phone_ui/phone_fonts.cc
    ${ui}/phone_ui/phone_screen.cc
    ${ui}/phone_ui/phone_theme.cc
    ${ui}/phone_ui/phone_ui.cc
    ${ui}/phone_ui/rodakos_layout.cc
    ${ui}/phone_ui/rodakos_list.cc
    ${ui}/phone_ui/rodakos_theme.cc
    ${ui}/phone_ui/soft_keyboard.cc
    ${ui}/phone_ui/theme_presets.cc
    ${fonts}/rodakos_icons_20_4.c
    ${fonts}/rodakos_icons_30_4.c
    ${fonts}/font_puhui_16_4.c
    ${fonts}/font_puhui_lunar_12_4.c
    ${root}/components/rodakos_cloud/phone_os/inbox_model.cc
    ${root}/components/rodakos_cloud/phone_os/cloud_binding_coordinator.cc
    ${modules}/rodakos_storage/phone_os/web_access_guard.cc
    ${modules}/rodakos_audio/phone_os/audio_focus_service.cc
    ${modules}/rodakos_camera/phone_os/camera_calibration.cc
    ${modules}/rodakos_voice/phone_os/voice_identity.cc
    ${modules}/rodakos_voice/phone_os/voice_status_light_model.cc
    ${modules}/rodakos_voice/phone_os/voice_status_light_service.cc
    ${modules}/rodakos_audio/phone_os/music_player_service.cc
    ${root}/components/rodakos_cloud/phone_os/wake_on_lan_packet.cc
    ${root}/components/rodakos_core/phone_os/light_service.cc
    ${root}/components/rodakos_core/phone_os/time_service.cc
    ${root}/components/rodakos_core/settings.cc
    ${root}/third_party/cjson/cJSON.c
)
target_include_directories(rodakos_simulator BEFORE PRIVATE port "${CMAKE_CURRENT_BINARY_DIR}" ${includes})
set_source_files_properties("${ui}/phone_ui/image_library.cc"
    PROPERTIES COMPILE_OPTIONS "-include;${CMAKE_CURRENT_SOURCE_DIR}/port/virtual_stdio.h")
set_source_files_properties("${root}/components/rodakos_core/phone_os/time_service.cc"
    PROPERTIES COMPILE_DEFINITIONS "gettimeofday=sim_gettimeofday")
# Only the music worker's shutdown barrier may synchronously drain the pending monitor.
set_source_files_properties("${modules}/rodakos_audio/phone_os/music_player_service.cc"
    PROPERTIES COMPILE_DEFINITIONS "vTaskDelay=sim_music_delay")
target_link_libraries(rodakos_simulator PRIVATE lvgl m)
if(EMSCRIPTEN)
    set_target_properties(rodakos_simulator PROPERTIES SUFFIX .mjs)
    target_link_options(rodakos_simulator PRIVATE
        --no-entry -sMODULARIZE=1 -sEXPORT_ES6=1 -sEXPORT_NAME=createRodakOS
        -sENVIRONMENT=web,node -sALLOW_MEMORY_GROWTH=1 -sSTACK_SIZE=1048576
        -sEXPORTED_RUNTIME_METHODS=HEAPU8,UTF8ToString)
else()
    enable_testing()
    add_test(NAME simulator COMMAND rodakos_simulator)
endif()
