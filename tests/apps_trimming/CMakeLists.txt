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
foreach(_case full basic display_media partial_deps camera_no_audio)
    add_test(NAME apps_trimming_cmake_${_case}
        COMMAND "${CMAKE_COMMAND}" -DCASE=${_case} -DROOT=${RODAKOS_ROOT}
                -P "${CMAKE_CURRENT_SOURCE_DIR}/rodakos_apps_cmake_test.cmake")
endforeach()
foreach(_mod_leaf STORAGE_WEB_FILES AUDIO_MUSIC_PLAYER AUDIO_RECORDER CAMERA_SETUP_QR CAMERA_CALIBRATION)
    string(TOLOWER "${_mod_leaf}" _mod_leaf_name)
    add_test(NAME apps_trimming_cmake_full_module_${_mod_leaf_name}_off
        COMMAND "${CMAKE_COMMAND}" -DCASE=full -DROOT=${RODAKOS_ROOT}
                -DMODULE_LEAVES_OFF=${_mod_leaf}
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

# Stage B base-app leaves: each one off, all six off, on the mid and the full recipe. Sources drop
# only in the configured pass; REQUIRES and the early pass stay the Stage A graph.
set(_rodak_app_leaves CALENDAR CLOCK MESSAGES SMART SYSTEM_INFO WOL
    ASSISTANT CAMERA FILES GYRO MUSIC PHOTOS RECORDER THEMES)
foreach(_case basic full)
    foreach(_app IN LISTS _rodak_app_leaves ITEMS ALL)
        string(TOLOWER "${_app}" _app_name)
        add_test(NAME apps_trimming_cmake_${_case}_${_app_name}_off
            COMMAND "${CMAKE_COMMAND}" -DCASE=${_case} -DROOT=${RODAKOS_ROOT} -DAPPS_OFF=${_app}
                    -P "${CMAKE_CURRENT_SOURCE_DIR}/rodakos_apps_cmake_test.cmake")
    endforeach()
    # A configured pass without a leaf has not resolved this Kconfig, even with the others off.
    foreach(_app IN LISTS _rodak_app_leaves)
        string(TOLOWER "${_app}" _app_name)
        add_test(NAME apps_trimming_cmake_${_case}_${_app_name}_missing
            COMMAND "${CMAKE_COMMAND}" -DCASE=${_case} -DROOT=${RODAKOS_ROOT} -DAPPS_MISSING=${_app}
                    -P "${CMAKE_CURRENT_SOURCE_DIR}/rodakos_apps_cmake_test.cmake")
        set_tests_properties(apps_trimming_cmake_${_case}_${_app_name}_missing PROPERTIES
            PASS_REGULAR_EXPRESSION "CONFIG_RODAKOS_APP_${_app} is missing from the resolved[ \n]+sdkconfig")
    endforeach()
endforeach()
# Mutation controls: each Stage B rule above must be what makes its negative fail.
foreach(_mutation
        "missing_reads_as_off|-DAPPS_MISSING=SMART|missing 'SMART' was accepted but should have failed"
        "early_reads_config|-DAPPS_OFF=CLOCK|CONFIG_RODAKOS_APP_CALENDAR is missing from the resolved[ \n]+sdkconfig"
        "wol_keeps_codec|-DAPPS_OFF=WOL|SRCS mismatch")
    string(REPLACE "|" ";" _parts "${_mutation}")
    list(GET _parts 0 _name)
    list(GET _parts 1 _arg)
    list(GET _parts 2 _expect)
    add_test(NAME apps_trimming_cmake_mutation_${_name}
        COMMAND "${CMAKE_COMMAND}" -DCASE=basic -DROOT=${RODAKOS_ROOT} ${_arg} -DMUTATE=${_name}
                -DWORK=${CMAKE_CURRENT_BINARY_DIR}
                -P "${CMAKE_CURRENT_SOURCE_DIR}/rodakos_apps_cmake_test.cmake")
    set_tests_properties(apps_trimming_cmake_mutation_${_name} PROPERTIES
        PASS_REGULAR_EXPRESSION "${_expect}")
endforeach()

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
    "#pragma once\n#include <string>\n#include <vector>\n"
    "struct PhoneAppDescriptor { std::string id; bool show_on_home = true; };\n"
    "class PhoneAppRegistry {\npublic:\n"
    "    const std::vector<PhoneAppDescriptor>& apps() const { return apps_; }\n"
    "private:\n    std::vector<PhoneAppDescriptor> apps_;\n};\n")
# The real app_features.h, built_in_apps.h and home_layout_model.h are reached through a second
# include root that holds no app headers, so an edit to any of them rebuilds these tests.
set(_real_dir "${CMAKE_CURRENT_BINARY_DIR}/registry_real")
foreach(_header app_features.h built_in_apps.h home/home_layout_model.h)
    file(WRITE "${_real_dir}/apps/${_header}" "#include \"${RODAK_APPS_DIR}/apps/${_header}\"\n")
endforeach()
foreach(_ui_header phone_widget_types.h phone_widget_registry.h)
    file(WRITE "${_real_dir}/phone_os/${_ui_header}"
        "#include \"${RODAKOS_ROOT}/rodakos_modules/rodakos_ui/phone_os/${_ui_header}\"\n")
endforeach()

set(_full_ids "home,settings,photos,camera,clock,calendar,files,gyro,system,music,recorder,assistant,smart,wol,themes,messages")
set(_basic_ids "home,settings,clock,calendar,system,smart,wol,messages")
# name|STORAGE USB_MSC JPEG_ALLOC AUDIO VOICE CAMERA APPEARANCE MOTION|expected ids|use host default
# |base apps: "host" (no sdkconfig.h), "strict:<on leaves>" (a generated sdkconfig.h that defines
# those leaves as 1 and leaves the others out, as Kconfig does) or "host_zero:<off leaves>"
# (a standalone host build passing -DCONFIG_X=0)
set(_all_leaves "CALENDAR,CLOCK,MESSAGES,SMART,SYSTEM_INFO,WOL,ASSISTANT,CAMERA,FILES,GYRO,MUSIC,PHOTOS,RECORDER,THEMES")
set(_registry_cases
    "host_default||${_full_ids}|ON|host"
    "full|1 1 1 1 1 1 1 1|${_full_ids}|OFF|host"
    "basic|0 0 0 0 0 0 0 0|${_basic_ids}|OFF|host"
    "appearance_motion|0 0 0 0 0 0 1 1|home,settings,clock,calendar,gyro,system,smart,wol,themes,messages|OFF|host"
    "storage_jpeg|1 0 1 0 0 0 0 0|home,settings,photos,clock,calendar,files,system,smart,wol,messages|OFF|host"
    "storage_only|1 1 0 0 0 0 0 0|${_basic_ids}|OFF|host"
    "audio_only|0 0 0 1 0 0 0 0|${_basic_ids}|OFF|host"
    "audio_storage|1 0 0 1 0 0 0 0|home,settings,clock,calendar,system,music,recorder,smart,wol,messages|OFF|host"
    "voice_no_audio|0 0 0 0 1 0 0 0|${_basic_ids}|OFF|host"
    "voice_audio|0 0 0 1 1 0 0 0|home,settings,clock,calendar,system,assistant,smart,wol,messages|OFF|host"
    "camera_no_storage|0 0 1 1 0 1 0 0|${_basic_ids}|OFF|host"
    "camera_no_jpeg|1 0 0 1 0 1 0 0|home,settings,clock,calendar,system,music,recorder,smart,wol,messages|OFF|host"
    "camera_no_audio|1 0 1 0 0 1 0 0|home,settings,photos,camera,clock,calendar,files,system,smart,wol,messages|OFF|host"
    "camera_graph|1 0 1 1 0 1 0 0|home,settings,photos,camera,clock,calendar,files,system,music,recorder,smart,wol,messages|OFF|host"
    # Stage B: the Kconfig defaults reproduce the exact 16 and mid 8, in order.
    "full_kconfig_default|1 1 1 1 1 1 1 1|${_full_ids}|OFF|strict:${_all_leaves}"
    "basic_kconfig_default|0 0 0 0 0 0 0 0|${_basic_ids}|OFF|strict:${_all_leaves}"
    # Each base app resolved off alone (#undef), on the mid recipe.
    "basic_calendar_off|0 0 0 0 0 0 0 0|home,settings,clock,system,smart,wol,messages|OFF|strict:CLOCK,MESSAGES,SMART,SYSTEM_INFO,WOL"
    "basic_clock_off|0 0 0 0 0 0 0 0|home,settings,calendar,system,smart,wol,messages|OFF|strict:CALENDAR,MESSAGES,SMART,SYSTEM_INFO,WOL"
    "basic_messages_off|0 0 0 0 0 0 0 0|home,settings,clock,calendar,system,smart,wol|OFF|strict:CALENDAR,CLOCK,SMART,SYSTEM_INFO,WOL"
    "basic_smart_off|0 0 0 0 0 0 0 0|home,settings,clock,calendar,system,wol,messages|OFF|strict:CALENDAR,CLOCK,MESSAGES,SYSTEM_INFO,WOL"
    "basic_system_info_off|0 0 0 0 0 0 0 0|home,settings,clock,calendar,smart,wol,messages|OFF|strict:CALENDAR,CLOCK,MESSAGES,SMART,WOL"
    "basic_wol_off|0 0 0 0 0 0 0 0|home,settings,clock,calendar,system,smart,messages|OFF|strict:CALENDAR,CLOCK,MESSAGES,SMART,SYSTEM_INFO"
    # Feature-derived apps resolved off on the full recipe.
    "full_base_off|1 1 1 1 1 1 1 1|home,settings,photos,camera,files,gyro,music,recorder,assistant,themes|OFF|strict:ASSISTANT,CAMERA,FILES,GYRO,MUSIC,PHOTOS,RECORDER,THEMES"
    "full_camera_themes_off|1 1 1 1 1 1 1 1|home,settings,photos,clock,calendar,files,gyro,system,music,recorder,assistant,smart,wol,messages|OFF|strict:CALENDAR,CLOCK,MESSAGES,SMART,SYSTEM_INFO,WOL,ASSISTANT,FILES,GYRO,MUSIC,PHOTOS,RECORDER"
    # All fourteen off: both recipes keep only Home and Settings.
    "basic_all_off|0 0 0 0 0 0 0 0|home,settings|OFF|strict:"
    "full_all_off|1 1 1 1 1 1 1 1|home,settings|OFF|strict:"
    # A standalone host build turns an app off only with an explicit -DCONFIG_X=0.
    "basic_host_zero|0 0 0 0 0 0 0 0|home,settings,calendar,system,wol,messages|OFF|host_zero:CLOCK,SMART"
    "full_host_zero|1 1 1 1 1 1 1 1|home,settings,clock,calendar,gyro,system,recorder,smart,wol,themes,messages|OFF|host_zero:PHOTOS,CAMERA,FILES,MUSIC,ASSISTANT"
)
set(_macro_names STORAGE USB_MSC JPEG_ALLOC AUDIO VOICE CAMERA APPEARANCE MOTION)
rodak_resolve_source(_rodak_home_layout_model "main/apps/home/home_layout_model.cc")
rodak_resolve_source(_rodak_phone_widget_registry "rodakos_modules/rodakos_ui/phone_os/phone_widget_registry.cc")
# Writes a sdkconfig.h that defines the listed base-app leaves as Kconfig does and omits the rest.
function(rodak_write_strict_sdkconfig dir on_leaves)
    set(_text "#pragma once\n")
    string(APPEND _text "#define CONFIG_RODAKOS_AUDIO_MUSIC_PLAYER 1\n")
    string(APPEND _text "#define CONFIG_RODAKOS_AUDIO_RECORDER 1\n")
    string(APPEND _text "#define CONFIG_RODAKOS_STORAGE_WEB_FILES 1\n")
    string(APPEND _text "#define CONFIG_RODAKOS_CAMERA_SETUP_QR 1\n")
    string(APPEND _text "#define CONFIG_RODAKOS_CAMERA_CALIBRATION 1\n")
    string(APPEND _text "#define CONFIG_RODAKOS_VOICE_LOCAL_WAKE 1\n")
    string(APPEND _text "#define CONFIG_RODAKOS_CLOUD_LAN_ONBOARDING 1\n")
    string(APPEND _text "#define CONFIG_RODAKOS_CLOUD_SERIAL_PROVISIONING 1\n")
    string(REPLACE "," ";" on_leaves "${on_leaves}")
    foreach(_leaf IN LISTS on_leaves)
        string(APPEND _text "#define CONFIG_RODAKOS_APP_${_leaf} 1\n")
    endforeach()
    file(WRITE "${dir}/sdkconfig.h" "${_text}")
endfunction()
foreach(_case IN LISTS _registry_cases)
    string(REPLACE "|" ";" _parts "${_case}")
    list(GET _parts 0 _name)
    list(GET _parts 1 _values)
    list(GET _parts 2 _ids)
    list(GET _parts 3 _host_default)
    list(GET _parts 4 _base_mode)
    set(_target apps_registry_${_name})
    add_executable(${_target} built_in_apps_registry_test.cc
        "${RODAK_APPS_DIR}/apps/built_in_apps.cc" "${_rodak_home_layout_model}"
        "${_rodak_phone_widget_registry}")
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
    if(_base_mode MATCHES "^strict:(.*)$")
        set(_sdk_dir "${CMAKE_CURRENT_BINARY_DIR}/sdkconfig_${_name}")
        rodak_write_strict_sdkconfig("${_sdk_dir}" "${CMAKE_MATCH_1}")
        target_include_directories(${_target} BEFORE PRIVATE "${_sdk_dir}")
        target_compile_definitions(${_target} PRIVATE RODAKOS_APP_STRICT_SDKCONFIG=1)
    elseif(_base_mode MATCHES "^host_zero:(.*)$")
        string(REPLACE "," ";" _zero "${CMAKE_MATCH_1}")
        foreach(_leaf IN LISTS _zero)
            target_compile_definitions(${_target} PRIVATE CONFIG_RODAKOS_APP_${_leaf}=0)
        endforeach()
    endif()
    target_compile_options(${_target} PRIVATE -Wall -Wextra -Wpedantic -Werror)
    add_test(NAME ${_target} COMMAND ${_target})
endforeach()

# ---- 3. app_features.h refuses a partial, out-of-range or firmware-missing macro set ----
# Firmware mode (ESP_PLATFORM) always has a generated sdkconfig.h; these cases use one with every
# base-app leaf on, as the Kconfig defaults resolve.
set(_fw_sdk_dir "${CMAKE_CURRENT_BINARY_DIR}/sdkconfig_firmware_default")
rodak_write_strict_sdkconfig("${_fw_sdk_dir}" "${_all_leaves}")
function(add_features_compile_fail name expect)
    set(_src "${CMAKE_CURRENT_BINARY_DIR}/features_${name}.cc")
    file(WRITE "${_src}" "#include \"apps/app_features.h\"\nint main() { return RODAKOS_APP_THEMES; }\n")
    add_library(features_${name} OBJECT "${_src}")
    target_include_directories(features_${name} PRIVATE "${_real_dir}" "${_fw_sdk_dir}")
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
    target_include_directories(features_firmware_${_bit} PRIVATE "${_real_dir}" "${_fw_sdk_dir}")
    target_compile_definitions(features_firmware_${_bit} PRIVATE ESP_PLATFORM=1)
    foreach(_macro IN LISTS _macro_names)
        target_compile_definitions(features_firmware_${_bit} PRIVATE RODAKOS_APP_HAS_${_macro}=${_bit})
    endforeach()
    add_test(NAME apps_features_firmware_${_bit} COMMAND features_firmware_${_bit})
endforeach()

# ---- 3b. Stage B base-app leaves: #undef is off in firmware, absent is on in a standalone host ----
# Each program returns 0 only when every base-app macro equals its expected bit.
function(add_base_apps_probe name expect)
    set(_src "${CMAKE_CURRENT_BINARY_DIR}/base_apps_${name}.cc")
    string(REPLACE "," ";" _expect "${expect}")
    list(GET _expect 0 _calendar)
    list(GET _expect 1 _clock)
    list(GET _expect 2 _messages)
    list(GET _expect 3 _smart)
    list(GET _expect 4 _system_info)
    list(GET _expect 5 _wol)
    file(WRITE "${_src}" "#include \"apps/app_features.h\"\n"
        "static_assert(RODAKOS_APP_CALENDAR == ${_calendar} && RODAKOS_APP_CLOCK == ${_clock} &&\n"
        "              RODAKOS_APP_MESSAGES == ${_messages} && RODAKOS_APP_SMART == ${_smart} &&\n"
        "              RODAKOS_APP_SYSTEM_INFO == ${_system_info} && RODAKOS_APP_WOL == ${_wol});\n"
        "static_assert(RODAKOS_SETTINGS_SYSTEM_INFO == RODAKOS_APP_SYSTEM_INFO);\n"
        "int main() { return 0; }\n")
    add_executable(base_apps_${name} "${_src}")
    target_include_directories(base_apps_${name} PRIVATE "${_real_dir}" ${ARGN})
    target_compile_definitions(base_apps_${name} PRIVATE ${_base_apps_defs_${name}})
    foreach(_macro IN LISTS _macro_names)
        target_compile_definitions(base_apps_${name} PRIVATE RODAKOS_APP_HAS_${_macro}=0)
    endforeach()
    add_test(NAME apps_base_apps_${name} COMMAND base_apps_${name})
endfunction()
# Firmware: the Kconfig defaults define every leaf; a disabled leaf is absent from sdkconfig.h.
set(_base_apps_defs_firmware_default ESP_PLATFORM=1)
add_base_apps_probe(firmware_default "1,1,1,1,1,1" "${_fw_sdk_dir}")
set(_sdk_undef_dir "${CMAKE_CURRENT_BINARY_DIR}/sdkconfig_firmware_undef")
rodak_write_strict_sdkconfig("${_sdk_undef_dir}" "CALENDAR,MESSAGES,WOL")
set(_base_apps_defs_firmware_undef ESP_PLATFORM=1)
add_base_apps_probe(firmware_undef "1,0,1,0,0,1" "${_sdk_undef_dir}")
set(_sdk_none_dir "${CMAKE_CURRENT_BINARY_DIR}/sdkconfig_firmware_none")
rodak_write_strict_sdkconfig("${_sdk_none_dir}" "")
set(_base_apps_defs_firmware_none ESP_PLATFORM=1)
add_base_apps_probe(firmware_none "0,0,0,0,0,0" "${_sdk_none_dir}")
# The same #undef sdkconfig.h read without strict mode would keep every app: early vs real reads differ.
set(_base_apps_defs_host_ignores_sdkconfig "")
add_base_apps_probe(host_ignores_sdkconfig "1,1,1,1,1,1" "${_sdk_none_dir}")
set(_base_apps_defs_host_default "")
add_base_apps_probe(host_default "1,1,1,1,1,1")
set(_base_apps_defs_host_zero CONFIG_RODAKOS_APP_SYSTEM_INFO=0 CONFIG_RODAKOS_APP_WOL=0)
add_base_apps_probe(host_zero "1,1,1,1,0,0")
# A leaf must be spelled 0 or 1, and the derived macros cannot be forced around Kconfig.
function(add_base_apps_compile_fail name expect)
    set(_src "${CMAKE_CURRENT_BINARY_DIR}/base_apps_fail_${name}.cc")
    file(WRITE "${_src}" "#include \"apps/app_features.h\"\nint main() { return RODAKOS_APP_SMART; }\n")
    add_library(base_apps_fail_${name} OBJECT "${_src}")
    target_include_directories(base_apps_fail_${name} PRIVATE "${_real_dir}" "${_fw_sdk_dir}")
    target_compile_definitions(base_apps_fail_${name} PRIVATE ${ARGN})
    foreach(_macro IN LISTS _macro_names)
        target_compile_definitions(base_apps_fail_${name} PRIVATE RODAKOS_APP_HAS_${_macro}=0)
    endforeach()
    set_target_properties(base_apps_fail_${name} PROPERTIES EXCLUDE_FROM_ALL ON EXCLUDE_FROM_DEFAULT_BUILD ON)
    add_test(NAME apps_base_apps_rejects_${name}
        COMMAND "${CMAKE_COMMAND}" --build "${CMAKE_BINARY_DIR}" --target base_apps_fail_${name})
    set_tests_properties(apps_base_apps_rejects_${name} PROPERTIES PASS_REGULAR_EXPRESSION "${expect}")
endfunction()
add_base_apps_compile_fail(host_product "CONFIG_RODAKOS_APP_SMART must be 0 or 1" CONFIG_RODAKOS_APP_SMART=1*0)
add_base_apps_compile_fail(host_word "CONFIG_RODAKOS_APP_CLOCK must be 0 or 1" CONFIG_RODAKOS_APP_CLOCK=on)
add_base_apps_compile_fail(derived_override "set the Kconfig leaf instead" RODAKOS_APP_SMART=0)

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
    set(_defs LV_LVGL_H_INCLUDE_SIMPLE ${_expect} RODAK_TRIM_EXPECT_SYSTEM_INFO=1)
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

# ---- 5. Settings with System Info trimmed: the about row keeps the version and opens nothing ----
# basic_no_system_info also drops Themes (no appearance); full_no_system_info keeps Themes on, so
# the shared scroll helper is exercised both with and without its other caller. The last variant
# also trims Clock and links the test-only Home population, whose filler must then open Settings.
set(_settings_no_sysinfo_configs
    "basic_no_system_info|0 0 0 0 0 0 0 0|RODAK_TRIM_EXPECT_BASIC|OFF"
    "storage_voice_no_system_info|1 0 0 0 1 0 0 0|RODAK_TRIM_EXPECT_STORAGE_VOICE|OFF"
    "basic_no_system_info_clock_population|0 0 0 0 0 0 0 0|RODAK_TRIM_EXPECT_BASIC|ON")
foreach(_config IN LISTS _settings_no_sysinfo_configs)
    string(REPLACE "|" ";" _parts "${_config}")
    list(GET _parts 0 _name)
    list(GET _parts 1 _values)
    list(GET _parts 2 _expect)
    list(GET _parts 3 _population)
    string(REPLACE " " ";" _values "${_values}")
    set(_defs LV_LVGL_H_INCLUDE_SIMPLE ${_expect} RODAK_TRIM_EXPECT_SYSTEM_INFO=0
        CONFIG_RODAKOS_APP_SYSTEM_INFO=0)
    foreach(_i RANGE 7)
        list(GET _macro_names ${_i} _macro)
        list(GET _values ${_i} _value)
        list(APPEND _defs RODAKOS_APP_HAS_${_macro}=${_value})
    endforeach()
    set(_extra_srcs "")
    if(_population)
        list(APPEND _defs RODAKOS_HOME_HARDWARE_TEST_POPULATION=1 CONFIG_RODAKOS_APP_CLOCK=0)
        list(APPEND _extra_srcs "${RODAK_APPS_DIR}/apps/home/home_hardware_test_population.cc")
    endif()
    add_executable(apps_trimmed_settings_${_name}
        trimmed_settings_ui_test.cc
        "${RODAKOS_ROOT}/tests/assistant_ui/fake_cloud.cc"
        "${RODAKOS_ROOT}/tests/home_ui/test_main.cc"
        ${_rodak_settings_srcs} ${_rodak_ui_srcs} ${_extra_srcs})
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
    add_test(NAME apps_trimmed_settings_${_name} COMMAND apps_trimmed_settings_${_name})
    set_tests_properties(apps_trimmed_settings_${_name} PROPERTIES TIMEOUT 60)
endforeach()
# Trimmed System Info must leave no launch helper for the absent app in the linked Settings image.
set(_settings_link_check "${CMAKE_CURRENT_BINARY_DIR}/settings_system_info_link_check.cmake")
file(WRITE "${_settings_link_check}" [=[
execute_process(COMMAND "${NM}" -C "${EXE}" OUTPUT_VARIABLE _symbols RESULT_VARIABLE _rc)
if(NOT _rc EQUAL 0)
    message(FATAL_ERROR "nm failed on ${EXE}")
endif()
string(FIND "${_symbols}" "OpenSystemInfo(void*)" _at)
if(EXPECT STREQUAL "absent" AND NOT _at EQUAL -1)
    message(FATAL_ERROR "${EXE} still links OpenSystemInfo")
elseif(EXPECT STREQUAL "present" AND _at EQUAL -1)
    message(FATAL_ERROR "${EXE} lost OpenSystemInfo")
endif()
message(STATUS "${EXE}: OpenSystemInfo ${EXPECT}")
]=])
foreach(_pair "basic:present" "basic_no_system_info:absent" "storage_voice_no_system_info:absent")
    string(REPLACE ":" ";" _pair "${_pair}")
    list(GET _pair 0 _name)
    list(GET _pair 1 _expect)
    add_test(NAME apps_settings_system_info_link_${_name}
        COMMAND "${CMAKE_COMMAND}" -DNM=${CMAKE_NM} -DEXPECT=${_expect}
                -DEXE=$<TARGET_FILE:apps_trimmed_settings_${_name}> -P "${_settings_link_check}")
endforeach()

# ---- 6. IO10 default binding with Smart trimmed, on the production ButtonBindingService ----
# The service is compiled unmodified against generated SDK fakes; only DefaultAction, the binding
# resolution and the queued action are driven. No task, queue or timer runs.
set(_button_fakes "${CMAKE_CURRENT_BINARY_DIR}/button_fakes")
file(WRITE "${_button_fakes}/freertos/FreeRTOS.h" [=[
#pragma once
#include <cstdint>
using BaseType_t = int;
using UBaseType_t = unsigned;
using TickType_t = uint32_t;
using TaskHandle_t = void*;
constexpr BaseType_t pdPASS = 1;
constexpr BaseType_t pdFAIL = 0;
constexpr BaseType_t pdFALSE = 0;
constexpr TickType_t portMAX_DELAY = 0xffffffffU;
#define pdMS_TO_TICKS(ms) (static_cast<TickType_t>(ms))
]=])
file(WRITE "${_button_fakes}/freertos/queue.h" [=[
#pragma once
#include "freertos/FreeRTOS.h"
#include <cstring>
#include <deque>
#include <memory>
#include <vector>
// One host queue: the worker never runs, so the test drains what the service queued itself.
struct ButtonHostQueue {
    UBaseType_t item_size = 0;
    std::deque<std::vector<unsigned char>> items;
};
using QueueHandle_t = ButtonHostQueue*;
// The service keeps its event queue for the life of the program, as on the device. The fake owns
// that storage, so process exit frees it and LeakSanitizer sees no false leak.
inline std::unique_ptr<ButtonHostQueue>& ButtonHostQueueOwner() {
    static std::unique_ptr<ButtonHostQueue> owner;
    return owner;
}
inline QueueHandle_t xQueueCreate(UBaseType_t, UBaseType_t item_size) {
    if (ButtonHostQueueOwner() != nullptr) return nullptr;
    ButtonHostQueueOwner() = std::make_unique<ButtonHostQueue>(ButtonHostQueue{item_size, {}});
    return ButtonHostQueueOwner().get();
}
inline BaseType_t xQueueSend(QueueHandle_t queue, const void* item, TickType_t) {
    const auto* bytes = static_cast<const unsigned char*>(item);
    queue->items.emplace_back(bytes, bytes + queue->item_size);
    return pdPASS;
}
inline BaseType_t xQueueReceive(QueueHandle_t queue, void* item, TickType_t) {
    if (queue->items.empty()) return pdFAIL;
    std::memcpy(item, queue->items.front().data(), queue->item_size);
    queue->items.pop_front();
    return pdPASS;
}
inline void vQueueDelete(QueueHandle_t queue) {
    if (queue == ButtonHostQueueOwner().get()) ButtonHostQueueOwner().reset();
}
]=])
file(WRITE "${_button_fakes}/freertos/task.h" [=[
#pragma once
#include "freertos/FreeRTOS.h"
using TaskFunction_t = void (*)(void*);
// The permanent worker is recorded, not started.
inline BaseType_t xTaskCreateWithCaps(TaskFunction_t, const char*, uint32_t, void*, UBaseType_t,
                                      TaskHandle_t* task, uint32_t) {
    static int worker;
    *task = &worker;
    return pdPASS;
}
inline void vTaskDeleteWithCaps(TaskHandle_t) {}
]=])
file(WRITE "${_button_fakes}/freertos/timers.h" [=[
#pragma once
#include "freertos/FreeRTOS.h"
using TimerHandle_t = void*;
using TimerCallbackFunction_t = void (*)(TimerHandle_t);
inline TimerHandle_t xTimerCreate(const char*, TickType_t, BaseType_t, void*, TimerCallbackFunction_t) {
    return nullptr;
}
inline void* pvTimerGetTimerID(TimerHandle_t) { return nullptr; }
inline BaseType_t xTimerStop(TimerHandle_t, TickType_t) { return pdPASS; }
inline BaseType_t xTimerChangePeriod(TimerHandle_t, TickType_t, TickType_t) { return pdFAIL; }
]=])
file(WRITE "${_button_fakes}/esp_err.h" "#pragma once\nusing esp_err_t = int;\nconstexpr esp_err_t ESP_OK = 0;\n")
file(WRITE "${_button_fakes}/phone_os/rodakos_platform.h" [=[
#pragma once
#include <cstdint>
namespace rodakos {
inline uint32_t RodakTaskStackCaps() { return 0; }
}
]=])
# Records what the production service would ask navigation to do.
file(WRITE "${_button_fakes}/phone_os/phone_navigation.h" [=[
#pragma once
#include <string>
#include <string_view>
#include <vector>
class PhoneNavigation {
public:
    bool Launch(std::string_view id) { launches.emplace_back(id); return launch_result; }
    bool ReturnHome() { return true; }
    bool Lock() { ++locks; return true; }
    bool ToggleControlCenter() { ++toggles; return true; }
    std::vector<std::string> launches;
    bool launch_result = true;
    int locks = 0;
    int toggles = 0;
};
]=])
file(WRITE "${_button_fakes}/phone_ui/phone_ui.h" [=[
#pragma once
#include <string>
#include <vector>
class PhoneUi {
public:
    void ShowToastUnlocked(const char* message, int = 1800) { toasts.emplace_back(message); }
    std::vector<std::string> toasts;
};
]=])
file(WRITE "${_button_fakes}/esp_lvgl_port.h" [=[
#pragma once
#include <cstdint>
#include <vector>
using lv_async_cb_t = void (*)(void*);
enum lv_result_t { LV_RESULT_INVALID = 0, LV_RESULT_OK };
namespace button_test {
struct Pending { lv_async_cb_t callback; void* data; };
inline std::vector<Pending> pending;
inline int lock_depth = 0;
inline int lock_calls = 0;
}
inline bool lvgl_port_lock(uint32_t) { ++button_test::lock_calls; ++button_test::lock_depth; return true; }
inline void lvgl_port_unlock() { --button_test::lock_depth; }
inline lv_result_t lv_async_call(lv_async_cb_t callback, void* data) {
    button_test::pending.push_back({callback, data});
    return LV_RESULT_OK;
}
]=])
rodak_resolve_source(_rodak_button_binding_src "rodakos_modules/rodakos_ui/phone_os/button_binding_service.cc")
# The driver: the default is checked through DefaultAction, the resolved binding and a real double
# click queued by HandleButtonEvent and executed by the worker's ProcessQueuedEvent path.
set(_button_test_src "${CMAKE_CURRENT_BINARY_DIR}/button_binding_default_test.cc")
file(WRITE "${_button_test_src}" [=[
#include "phone_os/button_binding_service.h"
#include "phone_os/phone_navigation.h"
#include "phone_ui/phone_ui.h"
#include "settings.h"

#include <esp_lvgl_port.h>

#include <cstdio>
#include <string>

#ifndef RODAK_EXPECT_DOUBLE_APP
#error "RODAK_EXPECT_DOUBLE_APP names the app the IO10 double click opens by default"
#endif

namespace rodakos {
std::vector<BoardButtonDevice> DiscoverBoardButtons() {
    static int handle;
    return {BoardButtonDevice{.id = "io10_key_button", .device_name = "io10", .physical_index = 1,
                              .native_handle = &handle}};
}
bool RegisterBoardButtonCallbacks(const std::vector<BoardButtonDevice>&, BoardButtonEventCallback, void*) {
    return true;
}
}  // namespace rodakos

namespace {
int g_failures = 0;
void Check(bool ok, const char* what) {
    if (ok) return;
    ++g_failures;
    std::fprintf(stderr, "[FAIL] %s\n", what);
}

// Runs what the worker would run for one queued event, then the LVGL-side action.
void DrainOne(rodakos::ButtonBindingService& service) {
    rodakos::ButtonBindingService::QueuedButtonEvent event;
    if (xQueueReceive(service.event_queue_, &event, 0) == pdPASS) service.ProcessQueuedEvent(event);
    auto pending = std::move(button_test::pending);
    button_test::pending.clear();
    for (const auto& call : pending) {
        Check(button_test::lock_depth == 0, "the action ran under the LVGL port lock");
        call.callback(call.data);
    }
}

void DoubleClick(rodakos::ButtonBindingService& service) {
    service.HandleButtonEvent("io10_key_button", rodakos::ButtonEvent::kDoubleClick);
    DrainOne(service);
}
}  // namespace

int main() {
    using rodakos::ButtonActionType;
    using rodakos::ButtonEvent;
    const std::string expected = RODAK_EXPECT_DOUBLE_APP;
    rodakos_home_ui_test::ResetSettings();
    PhoneNavigation navigation;
    PhoneUi ui;
    rodakos::ButtonBindingService service;
    Check(service.Init(navigation, ui), "Init failed");

    const auto fallback = service.DefaultAction("io10_key_button", ButtonEvent::kDoubleClick);
    if (expected.empty()) {
        Check(fallback.type == ButtonActionType::kNone && fallback.app_id.empty(),
              "Smart is trimmed but the IO10 double click still defaults to a launch");
    } else {
        Check(fallback.type == ButtonActionType::kLaunchApp && fallback.app_id == expected,
              "the IO10 double click lost its Smart default");
    }
    // The other defaults do not depend on Smart.
    Check(service.DefaultAction("io10_key_button", ButtonEvent::kSingleClick).type ==
              ButtonActionType::kToggleControlCenter, "IO10 single click changed");
    Check(service.DefaultAction("io10_key_button", ButtonEvent::kLongPressStart).type ==
              ButtonActionType::kLock, "IO10 long press changed");
    Check(service.DefaultAction("boot_button", ButtonEvent::kSingleClick).type == ButtonActionType::kHome,
          "boot button single click changed");

    const auto binding = service.GetBinding("io10_key_button", ButtonEvent::kDoubleClick);
    Check(!binding.custom && binding.action.type == fallback.type && binding.action.app_id == fallback.app_id,
          "the resolved default binding differs from DefaultAction");

    // A real double click: a trimmed default does nothing at all, with no launch and no toast.
    DoubleClick(service);
    if (expected.empty()) {
        Check(navigation.launches.empty(), "a trimmed default still launched an app");
        Check(ui.toasts.empty(), "a trimmed default still showed a toast");
    } else {
        Check(navigation.launches.size() == 1 && navigation.launches.back() == expected,
              "the default double click did not open Smart");
    }

    // A binding the user saved is kept as saved, even for an app this build lacks, and a launch the
    // registry refuses still reports its failure.
    navigation.launches.clear();
    ui.toasts.clear();
    navigation.launch_result = false;
    Check(service.SetBinding("io10_key_button", ButtonEvent::kDoubleClick,
                             {.type = ButtonActionType::kLaunchApp, .app_id = "smart"}),
          "saving a custom binding failed");
    const auto custom = service.GetBinding("io10_key_button", ButtonEvent::kDoubleClick);
    Check(custom.custom && custom.action.type == ButtonActionType::kLaunchApp && custom.action.app_id == "smart",
          "the custom binding was not kept");
    DoubleClick(service);
    Check(navigation.launches.size() == 1 && navigation.launches.back() == "smart",
          "the custom binding did not run");
    Check(ui.toasts.size() == 1 && ui.toasts.back() == "Button action failed",
          "a refused launch no longer reports its failure");

    // Resetting the binding returns to this build's default.
    navigation.launches.clear();
    ui.toasts.clear();
    navigation.launch_result = true;
    Check(service.ResetBinding("io10_key_button", ButtonEvent::kDoubleClick), "reset failed");
    const auto reset = service.GetBinding("io10_key_button", ButtonEvent::kDoubleClick);
    Check(!reset.custom && reset.action.type == fallback.type && reset.action.app_id == fallback.app_id,
          "reset did not restore the build default");
    DoubleClick(service);
    Check(navigation.launches.size() == (expected.empty() ? 0U : 1U), "reset default ran the wrong action");

    std::printf("IO10 double-click default '%s': %d failures\n", expected.c_str(), g_failures);
    return g_failures == 0 ? 0 : 1;
}
]=])
# name|definitions|expected default double-click app ("" = no action)
set(_button_configs
    "host_default||smart"
    "host_smart_off|CONFIG_RODAKOS_APP_SMART=0|"
    "strict_smart_on|RODAKOS_APP_STRICT_SDKCONFIG=1 SDK_SMART|smart"
    "strict_smart_undef|RODAKOS_APP_STRICT_SDKCONFIG=1|")
foreach(_config IN LISTS _button_configs)
    string(REPLACE "|" ";" _parts "${_config}")
    list(GET _parts 0 _name)
    list(GET _parts 1 _defs)
    list(GET _parts 2 _expect_app)
    string(REPLACE " " ";" _defs "${_defs}")
    set(_sdk_dir "${CMAKE_CURRENT_BINARY_DIR}/button_sdkconfig_${_name}")
    if("SDK_SMART" IN_LIST _defs)
        list(REMOVE_ITEM _defs SDK_SMART)
        rodak_write_strict_sdkconfig("${_sdk_dir}" "SMART")
    else()
        rodak_write_strict_sdkconfig("${_sdk_dir}" "")
    endif()
    add_executable(apps_button_default_${_name}
        "${_button_test_src}"
        "${_rodak_button_binding_src}")
    target_include_directories(apps_button_default_${_name} BEFORE PRIVATE
        "${_button_fakes}" "${_sdk_dir}" "${RODAKOS_ROOT}/tests/home_ui/fakes" "${RODAKOS_ROOT}/tests/home_ui"
        ${_rodak_inc_MAIN})
    target_compile_definitions(apps_button_default_${_name} PRIVATE ${_defs}
        "RODAK_EXPECT_DOUBLE_APP=\"${_expect_app}\"")
    target_compile_options(apps_button_default_${_name} PRIVATE -Wall -Wextra -Wpedantic -Werror
        -fno-access-control)
    add_test(NAME apps_button_default_${_name} COMMAND apps_button_default_${_name})
endforeach()
