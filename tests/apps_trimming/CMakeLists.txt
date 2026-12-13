cmake_minimum_required(VERSION 3.20)
project(rodakos_apps_trimming_tests LANGUAGES C CXX)
enable_testing()
include("${CMAKE_CURRENT_SOURCE_DIR}/../../tests/cmake/rodak_sources.cmake")
get_filename_component(RODAKOS_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
set(RODAK_APPS_DIR "${RODAKOS_ROOT}/rodakos_modules/rodakos_apps")
set(CMAKE_C_STANDARD 99)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
find_package(Threads REQUIRED)

# ---- 1. Component CMake: sources, REQUIRES and macros per Stage A feature list ----
foreach(_case full basic display_media partial_deps)
    add_test(NAME apps_trimming_cmake_${_case}
        COMMAND "${CMAKE_COMMAND}" -DCASE=${_case} -DROOT=${RODAKOS_ROOT}
                -P "${CMAKE_CURRENT_SOURCE_DIR}/rodakos_apps_cmake_test.cmake")
endforeach()
foreach(_case no_ui no_features)
    add_test(NAME apps_trimming_cmake_${_case}
        COMMAND "${CMAKE_COMMAND}" -DCASE=${_case} -DROOT=${RODAKOS_ROOT}
                -P "${CMAKE_CURRENT_SOURCE_DIR}/rodakos_apps_cmake_test.cmake")
endforeach()
set_tests_properties(apps_trimming_cmake_no_ui PROPERTIES
    PASS_REGULAR_EXPRESSION "requires the 'ui' Stage A feature")
set_tests_properties(apps_trimming_cmake_no_features PROPERTIES
    PASS_REGULAR_EXPRESSION "needs the RODAKOS_FEATURES_CSV build property")

# ---- 2. built_in_apps.cc registration per macro set ----
# Each app header is replaced by a one-line declaration so only the production #if gates and call
# order are compiled; Home layout reconciliation uses the production model.
set(_stub_dir "${CMAKE_CURRENT_BINARY_DIR}/registry_stubs")
foreach(_pair
        "home/home_app.h:RegisterHomeApp" "settings/settings_app.h:RegisterSettingsApp"
        "photos/photos_app.h:RegisterPhotosApp" "camera/camera_app.h:RegisterCameraApp"
        "clock/clock_app.h:RegisterClockApp" "calendar/calendar_app.h:RegisterCalendarApp"
        "file_manager/file_manager_app.h:RegisterFileManagerApp" "gyro/gyro_app.h:RegisterGyroApp"
        "messages/messages_app.h:RegisterMessagesApp" "music/music_app.h:RegisterMusicApp"
        "recorder/recorder_app.h:RegisterRecorderApp" "assistant/assistant_app.h:RegisterAssistantApp"
        "system_info/system_info_app.h:RegisterSystemInfoApp" "smart/smart_app.h:RegisterSmartApp"
        "themes/themes_app.h:RegisterThemesApp" "wol/wol_app.h:RegisterWolApp")
    string(REPLACE ":" ";" _pair "${_pair}")
    list(GET _pair 0 _header)
    list(GET _pair 1 _fn)
    file(WRITE "${_stub_dir}/apps/${_header}"
        "#pragma once\nclass PhoneAppRegistry;\nvoid ${_fn}(PhoneAppRegistry& registry);\n")
endforeach()
file(WRITE "${_stub_dir}/phone_os/phone_app_registry.h"
    "#pragma once\nclass PhoneAppRegistry {};\n")
# The real app_features.h, built_in_apps.h and home_layout_model.h are reached through a second
# include root that holds no app headers, so an edit to any of them rebuilds these tests.
set(_real_dir "${CMAKE_CURRENT_BINARY_DIR}/registry_real")
foreach(_header app_features.h built_in_apps.h home/home_layout_model.h)
    file(WRITE "${_real_dir}/apps/${_header}" "#include \"${RODAK_APPS_DIR}/apps/${_header}\"\n")
endforeach()

set(_full_ids "home,settings,photos,camera,clock,calendar,files,gyro,system,music,recorder,assistant,smart,wol,themes,messages")
set(_basic_ids "home,settings,clock,calendar,system,smart,wol,messages")
# name|STORAGE USB_MSC JPEG_ALLOC AUDIO VOICE CAMERA APPEARANCE MOTION|expected ids|use host default
set(_registry_cases
    "host_default||${_full_ids}|ON"
    "full|1 1 1 1 1 1 1 1|${_full_ids}|OFF"
    "basic|0 0 0 0 0 0 0 0|${_basic_ids}|OFF"
    "appearance_motion|0 0 0 0 0 0 1 1|home,settings,clock,calendar,gyro,system,smart,wol,themes,messages|OFF"
    "storage_jpeg|1 0 1 0 0 0 0 0|home,settings,photos,clock,calendar,files,system,smart,wol,messages|OFF"
    "storage_only|1 1 0 0 0 0 0 0|${_basic_ids}|OFF"
    "audio_only|0 0 0 1 0 0 0 0|${_basic_ids}|OFF"
    "audio_storage|1 0 0 1 0 0 0 0|home,settings,clock,calendar,system,music,recorder,smart,wol,messages|OFF"
    "voice_no_audio|0 0 0 0 1 0 0 0|${_basic_ids}|OFF"
    "voice_audio|0 0 0 1 1 0 0 0|home,settings,clock,calendar,system,assistant,smart,wol,messages|OFF"
    "camera_no_storage|0 0 1 1 0 1 0 0|${_basic_ids}|OFF"
    "camera_no_jpeg|1 0 0 1 0 1 0 0|home,settings,clock,calendar,system,music,recorder,smart,wol,messages|OFF"
    "camera_graph|1 0 1 1 0 1 0 0|home,settings,photos,camera,clock,calendar,files,system,music,recorder,smart,wol,messages|OFF"
)
set(_macro_names STORAGE USB_MSC JPEG_ALLOC AUDIO VOICE CAMERA APPEARANCE MOTION)
rodak_resolve_source(_rodak_home_layout_model "main/apps/home/home_layout_model.cc")
foreach(_case IN LISTS _registry_cases)
    string(REPLACE "|" ";" _parts "${_case}")
    list(GET _parts 0 _name)
    list(GET _parts 1 _values)
    list(GET _parts 2 _ids)
    list(GET _parts 3 _host_default)
    set(_target apps_registry_${_name})
    add_executable(${_target} built_in_apps_registry_test.cc
        "${RODAK_APPS_DIR}/apps/built_in_apps.cc" "${_rodak_home_layout_model}")
    target_include_directories(${_target} BEFORE PRIVATE "${_stub_dir}" "${_real_dir}")
    target_compile_definitions(${_target} PRIVATE "RODAK_EXPECTED_IDS=\"${_ids}\"")
    if(NOT _host_default)
        string(REPLACE " " ";" _values "${_values}")
        foreach(_i RANGE 7)
            list(GET _macro_names ${_i} _macro)
            list(GET _values ${_i} _value)
            target_compile_definitions(${_target} PRIVATE RODAKOS_APP_HAS_${_macro}=${_value})
        endforeach()
    endif()
    target_compile_options(${_target} PRIVATE -Wall -Wextra -Wpedantic -Werror)
    add_test(NAME ${_target} COMMAND ${_target})
endforeach()

# ---- 3. app_features.h refuses a partial, out-of-range or firmware-missing macro set ----
function(add_features_compile_fail name expect)
    set(_src "${CMAKE_CURRENT_BINARY_DIR}/features_${name}.cc")
    file(WRITE "${_src}" "#include \"apps/app_features.h\"\nint main() { return RODAKOS_APP_THEMES; }\n")
    add_library(features_${name} OBJECT "${_src}")
    target_include_directories(features_${name} PRIVATE "${_real_dir}")
    target_compile_definitions(features_${name} PRIVATE ${ARGN})
    set_target_properties(features_${name} PROPERTIES EXCLUDE_FROM_ALL ON EXCLUDE_FROM_DEFAULT_BUILD ON)
    add_test(NAME apps_features_rejects_${name}
        COMMAND "${CMAKE_COMMAND}" --build "${CMAKE_BINARY_DIR}" --target features_${name})
    set_tests_properties(apps_features_rejects_${name} PROPERTIES
        WILL_FAIL OFF PASS_REGULAR_EXPRESSION "${expect}")
endfunction()
add_features_compile_fail(partial "a partial set is a misconfigured trim"
    RODAKOS_APP_HAS_STORAGE=1 RODAKOS_APP_HAS_AUDIO=1)
add_features_compile_fail(firmware_missing "feature macros are missing" ESP_PLATFORM=1)
add_features_compile_fail(out_of_range "must be 0 or 1"
    RODAKOS_APP_HAS_STORAGE=2 RODAKOS_APP_HAS_USB_MSC=0 RODAKOS_APP_HAS_JPEG_ALLOC=0
    RODAKOS_APP_HAS_AUDIO=0 RODAKOS_APP_HAS_VOICE=0 RODAKOS_APP_HAS_CAMERA=0
    RODAKOS_APP_HAS_APPEARANCE=0 RODAKOS_APP_HAS_MOTION=0)
# A numeric #if reads an undefined identifier as 0; the check must still refuse it, on the host
# and with ESP_PLATFORM, and whichever macro carries it.
set(_bit_defs RODAKOS_APP_HAS_USB_MSC=0 RODAKOS_APP_HAS_JPEG_ALLOC=0 RODAKOS_APP_HAS_AUDIO=0
    RODAKOS_APP_HAS_VOICE=0 RODAKOS_APP_HAS_CAMERA=0 RODAKOS_APP_HAS_APPEARANCE=0)
add_features_compile_fail(identifier "must be 0 or 1"
    RODAKOS_APP_HAS_STORAGE=invalid_token ${_bit_defs} RODAKOS_APP_HAS_MOTION=0)
add_features_compile_fail(identifier_firmware "must be 0 or 1" ESP_PLATFORM=1
    RODAKOS_APP_HAS_STORAGE=invalid_token ${_bit_defs} RODAKOS_APP_HAS_MOTION=0)
add_features_compile_fail(identifier_last "must be 0 or 1" ESP_PLATFORM=1
    RODAKOS_APP_HAS_STORAGE=1 ${_bit_defs} RODAKOS_APP_HAS_MOTION=true)
add_features_compile_fail(expression "must be 0 or 1"
    RODAKOS_APP_HAS_STORAGE=1-1 ${_bit_defs} RODAKOS_APP_HAS_MOTION=0)
# A spelling that starts with a valid bit but folds to another value under #if: 1*0 reads as a
# disabled feature, so only the whole expanded spelling may decide.
add_features_compile_fail(product "RODAKOS_APP_HAS_STORAGE must be 0 or 1"
    RODAKOS_APP_HAS_STORAGE=1*0 ${_bit_defs} RODAKOS_APP_HAS_MOTION=0)
add_features_compile_fail(product_firmware "RODAKOS_APP_HAS_STORAGE must be 0 or 1" ESP_PLATFORM=1
    RODAKOS_APP_HAS_STORAGE=1*0 ${_bit_defs} RODAKOS_APP_HAS_MOTION=0)
add_features_compile_fail(sum "RODAKOS_APP_HAS_STORAGE must be 0 or 1"
    RODAKOS_APP_HAS_STORAGE=0+0 ${_bit_defs} RODAKOS_APP_HAS_MOTION=0)
add_features_compile_fail(parenthesized "RODAKOS_APP_HAS_MOTION must be 0 or 1" ESP_PLATFORM=1
    RODAKOS_APP_HAS_STORAGE=0 ${_bit_defs} "RODAKOS_APP_HAS_MOTION=(1)")
add_features_compile_fail(suffixed "RODAKOS_APP_HAS_MOTION must be 0 or 1"
    RODAKOS_APP_HAS_STORAGE=0 ${_bit_defs} RODAKOS_APP_HAS_MOTION=1u)
add_features_compile_fail(empty "RODAKOS_APP_HAS_STORAGE must be 0 or 1" ESP_PLATFORM=1
    RODAKOS_APP_HAS_STORAGE= ${_bit_defs} RODAKOS_APP_HAS_MOTION=0)
# The accepted spellings compile in firmware mode too.
foreach(_bit 0 1)
    set(_src "${CMAKE_CURRENT_BINARY_DIR}/features_firmware_${_bit}.cc")
    file(WRITE "${_src}" "#include \"apps/app_features.h\"\n"
        "int main() { return RODAKOS_APP_THEMES == ${_bit} && RODAKOS_APP_CAMERA == ${_bit} ? 0 : 1; }\n")
    add_executable(features_firmware_${_bit} "${_src}")
    target_include_directories(features_firmware_${_bit} PRIVATE "${_real_dir}")
    target_compile_definitions(features_firmware_${_bit} PRIVATE ESP_PLATFORM=1)
    foreach(_macro IN LISTS _macro_names)
        target_compile_definitions(features_firmware_${_bit} PRIVATE RODAKOS_APP_HAS_${_macro}=${_bit})
    endforeach()
    add_test(NAME apps_features_firmware_${_bit} COMMAND features_firmware_${_bit})
endforeach()

# ---- 4. Production Settings and System Info with trimmed features on real LVGL ----
if(NOT TARGET lvgl)
    set(LV_BUILD_CONF_PATH "${RODAKOS_ROOT}/tests/home_ui/lv_conf.h" CACHE FILEPATH "" FORCE)
    set(CONFIG_LV_BUILD_DEMOS OFF CACHE BOOL "" FORCE)
    set(CONFIG_LV_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
    set(CONFIG_LV_USE_THORVG_INTERNAL OFF CACHE BOOL "" FORCE)
    add_subdirectory("${RODAKOS_ROOT}/managed_components/lvgl__lvgl" "${CMAKE_CURRENT_BINARY_DIR}/lvgl")
endif()
rodak_resolve_include_dirs(_rodak_inc_FONTS FONTS)
rodak_resolve_include_dirs(_rodak_inc_MAIN MAIN)
rodak_resolve_sources(_rodak_ui_srcs
    "main/phone_os/phone_app_registry.cc" "main/phone_ui/phone_ui.cc"
    "main/phone_ui/phone_components.cc" "main/phone_ui/phone_theme.cc"
    "main/phone_ui/rodakos_list.cc" "main/phone_ui/rodakos_theme.cc" "main/phone_ui/phone_fonts.cc"
    "components/rodakos_fonts/src/font_puhui_16_4.c"
    "components/rodakos_fonts/src/rodakos_icons_20_4.c"
    "components/rodakos_fonts/src/rodakos_icons_30_4.c"
    "components/rodakos_fonts/src/font_edix_36_4.c")
rodak_resolve_sources(_rodak_settings_srcs
    "main/apps/settings/settings_app.cc" "main/apps/settings/settings_app_internal.cc"
    "main/apps/settings/settings_main_page.cc" "main/apps/settings/settings_device_cloud_page.cc"
    "main/apps/settings/device_cloud_page_model.cc" "main/phone_ui/soft_keyboard.cc"
    "main/phone_os/cloud_binding_coordinator.cc")
rodak_resolve_source(_rodak_system_info_src "main/apps/system_info/system_info_app.cc")

# name|definitions|expect macro
set(_ui_configs
    "basic|0 0 0 0 0 0 0 0|RODAK_TRIM_EXPECT_BASIC"
    "storage_voice|1 0 0 0 1 0 0 0|RODAK_TRIM_EXPECT_STORAGE_VOICE")
foreach(_config IN LISTS _ui_configs)
    string(REPLACE "|" ";" _parts "${_config}")
    list(GET _parts 0 _name)
    list(GET _parts 1 _values)
    list(GET _parts 2 _expect)
    string(REPLACE " " ";" _values "${_values}")
    set(_defs LV_LVGL_H_INCLUDE_SIMPLE ${_expect})
    foreach(_i RANGE 7)
        list(GET _macro_names ${_i} _macro)
        list(GET _values ${_i} _value)
        list(APPEND _defs RODAKOS_APP_HAS_${_macro}=${_value})
    endforeach()

    add_executable(apps_trimmed_settings_${_name}
        trimmed_settings_ui_test.cc
        "${RODAKOS_ROOT}/tests/assistant_ui/fake_cloud.cc"
        "${RODAKOS_ROOT}/tests/home_ui/test_main.cc"
        ${_rodak_settings_srcs} ${_rodak_ui_srcs})
    target_include_directories(apps_trimmed_settings_${_name} BEFORE PRIVATE
        "${RODAKOS_ROOT}/tests/assistant_ui"
        "${RODAKOS_ROOT}/tests/assistant_ui/fakes" "${RODAKOS_ROOT}/tests/themes_ui/fakes"
        "${RODAKOS_ROOT}/tests/home_ui/fakes" "${RODAKOS_ROOT}/tests/home_ui"
        ${_rodak_inc_MAIN} ${_rodak_inc_FONTS})
    target_compile_definitions(apps_trimmed_settings_${_name} PRIVATE ${_defs})
    target_link_libraries(apps_trimmed_settings_${_name} PRIVATE lvgl Threads::Threads m)
    target_link_options(apps_trimmed_settings_${_name} PRIVATE -Wl,--wrap=lv_async_call)
    target_compile_options(apps_trimmed_settings_${_name} PRIVATE
        $<$<COMPILE_LANGUAGE:CXX>:-Wall -Wextra -Wpedantic>)
    set_source_files_properties(trimmed_settings_ui_test.cc PROPERTIES COMPILE_OPTIONS -fno-access-control)
    add_test(NAME apps_trimmed_settings_${_name} COMMAND apps_trimmed_settings_${_name})
    set_tests_properties(apps_trimmed_settings_${_name} PROPERTIES TIMEOUT 60)

    add_executable(apps_trimmed_system_info_${_name}
        trimmed_system_info_ui_test.cc
        "${RODAKOS_ROOT}/tests/home_ui/test_main.cc"
        "${_rodak_system_info_src}" ${_rodak_ui_srcs})
    target_include_directories(apps_trimmed_system_info_${_name} BEFORE PRIVATE
        "${RODAKOS_ROOT}/tests/system_info_ui/fakes" "${RODAKOS_ROOT}/tests/themes_ui/fakes"
        "${RODAKOS_ROOT}/tests/home_ui/fakes" "${RODAKOS_ROOT}/tests/home_ui"
        ${_rodak_inc_MAIN} ${_rodak_inc_FONTS})
    target_compile_definitions(apps_trimmed_system_info_${_name} PRIVATE ${_defs})
    target_link_libraries(apps_trimmed_system_info_${_name} PRIVATE lvgl Threads::Threads m)
    target_compile_options(apps_trimmed_system_info_${_name} PRIVATE
        $<$<COMPILE_LANGUAGE:CXX>:-Wall -Wextra -Wpedantic>)
    add_test(NAME apps_trimmed_system_info_${_name} COMMAND apps_trimmed_system_info_${_name})
    set_tests_properties(apps_trimmed_system_info_${_name} PROPERTIES TIMEOUT 60)

    # The same System Info program, size-optimised with unused sections dropped: a removed
    # feature must not leave its worker, slot or gate in the linked image.
    add_executable(apps_linked_system_info_${_name}
        trimmed_system_info_ui_test.cc
        "${RODAKOS_ROOT}/tests/home_ui/test_main.cc"
        "${_rodak_system_info_src}" ${_rodak_ui_srcs})
    target_include_directories(apps_linked_system_info_${_name} BEFORE PRIVATE
        "${RODAKOS_ROOT}/tests/system_info_ui/fakes" "${RODAKOS_ROOT}/tests/themes_ui/fakes"
        "${RODAKOS_ROOT}/tests/home_ui/fakes" "${RODAKOS_ROOT}/tests/home_ui"
        ${_rodak_inc_MAIN} ${_rodak_inc_FONTS})
    target_compile_definitions(apps_linked_system_info_${_name} PRIVATE ${_defs})
    target_link_libraries(apps_linked_system_info_${_name} PRIVATE lvgl Threads::Threads m)
    target_compile_options(apps_linked_system_info_${_name} PRIVATE
        -Os -ffunction-sections -fdata-sections)
    target_link_options(apps_linked_system_info_${_name} PRIVATE -Wl,--gc-sections)
endforeach()

# Probe symbols, demangled. Storage off must link none of them; storage on must link all, so the
# check cannot pass on a pattern that matches nothing.
set(_linked_check "${CMAKE_CURRENT_BINARY_DIR}/linked_symbols_check.cmake")
file(WRITE "${_linked_check}" [=[
execute_process(COMMAND "${NM}" -C "${EXE}" OUTPUT_VARIABLE _symbols RESULT_VARIABLE _rc)
if(NOT _rc EQUAL 0)
    message(FATAL_ERROR "nm failed on ${EXE}")
endif()
foreach(_symbol g_storage_probe g_sd_probe_gate ProbeTask SystemInfoApp::RequestStorageProbe
        SystemInfoApp::OnStorageProbed)
    string(FIND "${_symbols}" "${_symbol}" _at)
    if(EXPECT STREQUAL "absent" AND NOT _at EQUAL -1)
        message(FATAL_ERROR "${EXE} still links ${_symbol}")
    elseif(EXPECT STREQUAL "present" AND _at EQUAL -1)
        message(FATAL_ERROR "${EXE} lost ${_symbol}")
    endif()
endforeach()
message(STATUS "${EXE}: storage probe symbols ${EXPECT}")
]=])
foreach(_pair "basic:absent" "storage_voice:present")
    string(REPLACE ":" ";" _pair "${_pair}")
    list(GET _pair 0 _name)
    list(GET _pair 1 _expect)
    add_test(NAME apps_linked_system_info_${_name}
        COMMAND "${CMAKE_COMMAND}" -DNM=${CMAKE_NM} -DEXPECT=${_expect}
                -DEXE=$<TARGET_FILE:apps_linked_system_info_${_name}> -P "${_linked_check}")
endforeach()
