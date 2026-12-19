# Runs rodakos_modules/rodakos_apps/CMakeLists.txt in script mode with the ESP-IDF commands it
# calls replaced, so each Stage A feature list can be checked for its sources, REQUIRES and
# compile definitions in both the early-expansion and the normal component pass. The normal pass
# also reads the six Stage B base-app leaves as Kconfig resolved them (y, off, or not resolved).
#
#   cmake -DCASE=<name> -DROOT=<repo> [-DAPPS_OFF=<A;B>] [-DAPPS_MISSING=<A>] -P rodakos_apps_cmake_test.cmake
cmake_minimum_required(VERSION 3.20)

if(NOT DEFINED CASE OR NOT DEFINED ROOT)
    message(FATAL_ERROR "CASE and ROOT are required")
endif()
set(_component "${ROOT}/rodakos_modules/rodakos_apps")
set(_component_file "${_component}/CMakeLists.txt")
set(_base_app_leaves CALENDAR CLOCK MESSAGES SMART SYSTEM_INFO WOL)
set(_app_leaves ${_base_app_leaves} ASSISTANT CAMERA FILES GYRO MUSIC PHOTOS RECORDER THEMES)
# Lists arrive comma-separated: a ';' would split the ctest command line.
string(REPLACE "," ";" APPS_OFF "${APPS_OFF}")
string(REPLACE "," ";" APPS_MISSING "${APPS_MISSING}")
string(REPLACE "," ";" MODULE_LEAVES_OFF "${MODULE_LEAVES_OFF}")
if(APPS_OFF STREQUAL "ALL")
    set(APPS_OFF ${_app_leaves})
endif()
foreach(_app IN LISTS APPS_OFF APPS_MISSING)
    if(NOT _app IN_LIST _app_leaves)
        message(FATAL_ERROR "Unknown app leaf '${_app}'")
    endif()
endforeach()
set(_leaf_srcs_CALENDAR apps/calendar/calendar_app.cc)
set(_leaf_srcs_CLOCK apps/clock/clock_app.cc)
set(_leaf_srcs_MESSAGES apps/messages/messages_app.cc)
set(_leaf_srcs_SMART apps/smart/smart_app.cc)
set(_leaf_srcs_SYSTEM_INFO apps/system_info/system_info_app.cc)
set(_leaf_srcs_WOL apps/wol/wol_app.cc apps/wol/wol_device_codec.cc apps/wol/wol_device_store.cc)
set(_leaf_srcs_ASSISTANT apps/assistant/assistant_app.cc)
set(_leaf_srcs_CAMERA apps/camera/camera_app.cc apps/camera/camera_calibration_page.cc)
set(_leaf_srcs_FILES apps/file_manager/file_manager_app.cc)
set(_leaf_srcs_GYRO apps/gyro/gyro_app.cc)
set(_leaf_srcs_MUSIC apps/music/music_app.cc)
set(_leaf_srcs_PHOTOS apps/photos/photos_app.cc)
set(_leaf_srcs_RECORDER apps/recorder/recorder_app.cc)
set(_leaf_srcs_THEMES apps/themes/themes_app.cc)
set(_module_leaf_srcs_STORAGE_WEB_FILES apps/settings/settings_web_files_page.cc)
set(_module_leaf_srcs_AUDIO_MUSIC_PLAYER apps/music/music_app.cc)
set(_module_leaf_srcs_AUDIO_RECORDER apps/recorder/recorder_app.cc)
set(_module_leaf_srcs_CAMERA_SETUP_QR apps/settings/settings_setup_qr_page.cc)
set(_module_leaf_srcs_CAMERA_CALIBRATION apps/camera/camera_calibration_page.cc)

# Mutation controls run a copy of the component file with one Stage B rule broken, so each
# negative above is shown to depend on the rule it names.
if(DEFINED MUTATE)
    file(READ "${_component_file}" _text)
    if(MUTATE STREQUAL "missing_reads_as_off")
        set(_before "if(NOT DEFINED \${_rodak_apps_symbol})")
        set(_after "if(FALSE)")
    elseif(MUTATE STREQUAL "early_reads_config")
        set(_before "if(NOT CMAKE_BUILD_EARLY_EXPANSION)\n    foreach(_rodak_apps_leaf")
        set(_after "if(TRUE)\n    foreach(_rodak_apps_leaf")
    elseif(MUTATE STREQUAL "wol_keeps_codec")
        set(_before "\"WOL:apps/wol/wol_app.cc|apps/wol/wol_device_codec.cc|apps/wol/wol_device_store.cc\"")
        set(_after "\"WOL:apps/wol/wol_app.cc\"")
    else()
        message(FATAL_ERROR "Unknown MUTATE '${MUTATE}'")
    endif()
    string(FIND "${_text}" "${_before}" _at)
    if(_at EQUAL -1)
        message(FATAL_ERROR "mutation boundary drifted: ${MUTATE}")
    endif()
    string(REPLACE "${_before}" "${_after}" _text "${_text}")
    set(_component_file "${CMAKE_CURRENT_BINARY_DIR}/rodakos_apps_${MUTATE}.cmake")
    if(DEFINED WORK)
        set(_component_file "${WORK}/rodakos_apps_${MUTATE}_${CASE}.cmake")
    endif()
    file(WRITE "${_component_file}" "${_text}")
endif()

set(_base_srcs
    apps/built_in_apps.cc apps/calendar/calendar_app.cc apps/clock/clock_app.cc
    apps/home/home_app.cc apps/home/home_arrange_controller.cc apps/home/home_collection_modal.cc
    apps/home/home_layout_codec.cc apps/home/home_layout_model.cc apps/home/home_layout_store.cc
    apps/messages/messages_app.cc apps/settings/device_cloud_page_model.cc
    apps/settings/settings_app.cc apps/settings/settings_app_internal.cc
    apps/settings/settings_buttons_page.cc apps/settings/settings_datetime_page.cc
    apps/settings/settings_device_cloud_page.cc apps/settings/settings_factory_reset.cc
    apps/settings/settings_lan_onboarding_page.cc apps/settings/settings_main_page.cc
    apps/settings/settings_system_shell_page.cc apps/settings/settings_wifi_page.cc
    apps/smart/smart_app.cc apps/system_info/system_info_app.cc apps/wol/wol_app.cc
    apps/wol/wol_device_codec.cc apps/wol/wol_device_store.cc)
# The exact list the component registered before Stage A trimming existed.
set(_full_srcs ${_base_srcs}
    apps/assistant/assistant_app.cc apps/camera/camera_app.cc
    apps/camera/camera_calibration_page.cc apps/file_manager/file_manager_app.cc
    apps/gyro/gyro_app.cc apps/music/music_app.cc apps/photos/photos_app.cc
    apps/recorder/recorder_app.cc apps/settings/settings_setup_qr_page.cc
    apps/settings/settings_usb_disk.cc apps/settings/settings_web_files_page.cc
    apps/themes/themes_app.cc)
set(_all_macros STORAGE USB_MSC JPEG_ALLOC AUDIO VOICE CAMERA APPEARANCE MOTION)

set(_expect_fail "")
if(CASE STREQUAL "full")
    set(_features "storage,usb_msc,jpeg_alloc,ui,appearance,motion,audio,voice,camera,rtc,apps")
    set(_expect_srcs ${_full_srcs})
    set(_expect_requires rodakos_core rodakos_cloud rodakos_ui rodakos_storage rodakos_usb_msc
        rodakos_audio rodakos_voice rodakos_camera rodak_appearance)
    set(_expect_on ${_all_macros})
elseif(CASE STREQUAL "basic")
    set(_features "ui,apps")
    set(_expect_srcs ${_base_srcs})
    set(_expect_requires rodakos_core rodakos_cloud rodakos_ui)
    set(_expect_on "")
elseif(CASE STREQUAL "display_media")
    # Screen with storage, JPEG and audio, but no voice, camera, USB disk or IMU.
    set(_features "storage,jpeg_alloc,ui,appearance,audio,apps")
    set(_expect_srcs ${_base_srcs}
        apps/settings/settings_web_files_page.cc apps/file_manager/file_manager_app.cc
        apps/photos/photos_app.cc apps/music/music_app.cc apps/recorder/recorder_app.cc
        apps/themes/themes_app.cc)
    set(_expect_requires rodakos_core rodakos_cloud rodakos_ui rodakos_storage rodakos_audio
        rodak_appearance)
    set(_expect_on STORAGE JPEG_ALLOC AUDIO APPEARANCE)
elseif(CASE STREQUAL "partial_deps")
    # Each optional page also needs its second module: no app may compile on half its graph.
    set(_features "usb_msc,ui,voice,camera,motion,apps")
    set(_expect_srcs ${_base_srcs} apps/settings/settings_setup_qr_page.cc apps/gyro/gyro_app.cc)
    set(_expect_requires rodakos_core rodakos_cloud rodakos_ui rodakos_voice rodakos_camera)
    set(_expect_on USB_MSC VOICE CAMERA MOTION)
elseif(CASE STREQUAL "camera_no_audio")
    set(_features "storage,jpeg_alloc,ui,camera,apps")
    set(_expect_srcs ${_base_srcs}
        apps/camera/camera_app.cc apps/camera/camera_calibration_page.cc
        apps/file_manager/file_manager_app.cc apps/photos/photos_app.cc
        apps/settings/settings_setup_qr_page.cc apps/settings/settings_web_files_page.cc)
    set(_expect_requires rodakos_core rodakos_cloud rodakos_ui rodakos_storage rodakos_camera)
    set(_expect_on STORAGE JPEG_ALLOC CAMERA)
elseif(CASE STREQUAL "no_ui")
    set(_features "storage,apps")
    set(_expect_fail "requires the 'ui' Stage A feature")
elseif(CASE STREQUAL "no_features")
    set(_features "")
    set(_expect_fail "needs the RODAKOS_FEATURES_CSV build property")
else()
    message(FATAL_ERROR "Unknown CASE '${CASE}'")
endif()

function(idf_build_get_property out_var property)
    if(NOT property STREQUAL "RODAKOS_FEATURES_CSV")
        message(FATAL_ERROR "Unexpected build property '${property}'")
    endif()
    set(${out_var} "${_features}" PARENT_SCOPE)
endfunction()

# Mirrors IDF: the early-expansion pass records requirements and returns from the component file.
macro(idf_component_register)
    cmake_parse_arguments(_reg "" "" "SRCS;INCLUDE_DIRS;REQUIRES" ${ARGN})
    set(_got_srcs ${_reg_SRCS})
    set(_got_requires ${_reg_REQUIRES})
    set(_got_registered TRUE)
    set(COMPONENT_LIB "__idf_rodakos_apps")
    if(CMAKE_BUILD_EARLY_EXPANSION)
        return()
    endif()
endmacro()

function(target_compile_definitions target scope)
    if(NOT target STREQUAL "__idf_rodakos_apps" OR NOT scope STREQUAL "PRIVATE")
        message(FATAL_ERROR "Unexpected target_compile_definitions(${target} ${scope})")
    endif()
    set_property(GLOBAL APPEND PROPERTY RODAK_TEST_DEFINITIONS ${ARGN})
endfunction()

function(assert_same_set label actual expected)
    set(_a ${actual})
    set(_e ${expected})
    list(SORT _a)
    list(SORT _e)
    list(LENGTH _a _alen)
    list(REMOVE_DUPLICATES _a)
    list(LENGTH _a _ulen)
    if(NOT _alen EQUAL _ulen)
        message(FATAL_ERROR "${label}: duplicate entries in '${actual}'")
    endif()
    if(NOT "${_a}" STREQUAL "${_e}")
        message(FATAL_ERROR "${label} mismatch\n  actual:   ${_a}\n  expected: ${_e}")
    endif()
endfunction()

function(run_pass early out_srcs out_requires)
    set(CMAKE_BUILD_EARLY_EXPANSION ${early})
    set(_got_registered FALSE)
    set(CMAKE_CURRENT_LIST_DIR "${_component}")
    # Kconfig has produced nothing yet during early expansion; afterwards every leaf it resolved
    # is set, a disabled bool to "" as sdkconfig.cmake writes it.
    if(NOT early)
        foreach(_app IN LISTS _app_leaves)
            if(_app IN_LIST APPS_MISSING)
                continue()
            elseif(_app IN_LIST APPS_OFF)
                set(CONFIG_RODAKOS_APP_${_app} "")
            else()
                set(CONFIG_RODAKOS_APP_${_app} "y")
            endif()
        endforeach()
        foreach(_mod_leaf IN ITEMS STORAGE_WEB_FILES AUDIO_MUSIC_PLAYER AUDIO_RECORDER
                CAMERA_SETUP_QR CAMERA_CALIBRATION)
            if(_mod_leaf IN_LIST MODULE_LEAVES_OFF)
                set(CONFIG_RODAKOS_${_mod_leaf} "")
            else()
                set(CONFIG_RODAKOS_${_mod_leaf} "y")
            endif()
        endforeach()
    endif()
    include("${_component_file}")
    if(NOT _got_registered)
        message(FATAL_ERROR "component did not call idf_component_register")
    endif()
    set(${out_srcs} ${_got_srcs} PARENT_SCOPE)
    set(${out_requires} ${_got_requires} PARENT_SCOPE)
endfunction()

if(_expect_fail)
    # The FATAL_ERROR from the component is the expected result; ctest matches its text.
    run_pass(1 _srcs _requires)
    message(FATAL_ERROR "case '${CASE}' was accepted but should have failed")
endif()

run_pass(1 _early_srcs _early_requires)
get_property(_early_defs GLOBAL PROPERTY RODAK_TEST_DEFINITIONS)
if(_early_defs)
    message(FATAL_ERROR "early expansion must stop at idf_component_register")
endif()
# A configured pass that lacks a leaf fails here, before any source list is compared.
run_pass(0 _srcs _requires)
get_property(_defs GLOBAL PROPERTY RODAK_TEST_DEFINITIONS)
if(APPS_MISSING)
    message(FATAL_ERROR "missing '${APPS_MISSING}' was accepted but should have failed")
endif()

# Early expansion keeps every base app; the configured pass drops exactly the leaves resolved off.
foreach(_app IN LISTS _base_app_leaves)
    foreach(_src IN LISTS _leaf_srcs_${_app})
        if(NOT _src IN_LIST _early_srcs)
            message(FATAL_ERROR "early expansion dropped ${_src}")
        endif()
    endforeach()
endforeach()
set(_expect_early_srcs ${_expect_srcs})
foreach(_app IN LISTS APPS_OFF)
    list(REMOVE_ITEM _expect_srcs ${_leaf_srcs_${_app}})
endforeach()
foreach(_mod_leaf IN LISTS MODULE_LEAVES_OFF)
    list(REMOVE_ITEM _expect_srcs ${_module_leaf_srcs_${_mod_leaf}})
endforeach()

assert_same_set("SRCS" "${_srcs}" "${_expect_srcs}")
assert_same_set("REQUIRES" "${_requires}" "${_expect_requires}")
assert_same_set("early REQUIRES" "${_early_requires}" "${_requires}")
assert_same_set("early SRCS" "${_early_srcs}" "${_expect_early_srcs}")
foreach(_always apps/built_in_apps.cc apps/home/home_app.cc apps/settings/settings_app.cc
        apps/settings/settings_main_page.cc)
    if(NOT _always IN_LIST _srcs)
        message(FATAL_ERROR "Home and Settings must always be built; ${_always} is missing")
    endif()
endforeach()
foreach(_src IN LISTS _srcs)
    if(NOT EXISTS "${_component}/${_src}")
        message(FATAL_ERROR "listed source does not exist: ${_src}")
    endif()
endforeach()

set(_expect_defs "")
foreach(_macro IN LISTS _all_macros)
    if(_macro IN_LIST _expect_on)
        list(APPEND _expect_defs "RODAKOS_APP_HAS_${_macro}=1")
    else()
        list(APPEND _expect_defs "RODAKOS_APP_HAS_${_macro}=0")
    endif()
endforeach()
assert_same_set("definitions" "${_defs}" "${_expect_defs}")
message(STATUS "rodakos_apps CMake case '${CASE}' (apps off: '${APPS_OFF}') OK")
