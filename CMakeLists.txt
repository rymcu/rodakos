cmake_minimum_required(VERSION 3.16)

set(PROJECT_VER "0.1.7")

option(
    RODAKOS_HOME_HARDWARE_TEST_POPULATION
    "Enable the isolated three-page Home hardware test population"
    OFF
)
set(RODAK_OTA_FAULT_INJECTION_PHASE "" CACHE STRING
    "Main OTA reset-injection phase for journal recovery tests")
option(RODAKOS_RELEASE_TESTS "Enable serial release diagnostics and one-shot resource failure injection" OFF)
option(RODAKOS_CAMERA_TEST_PATTERN "Enable the GC0308 diagnostic test pattern" OFF)
option(RODAKOS_CAMERA_SENSOR_DIAGNOSTICS "Enable read-only GC0308 register diagnostics" OFF)
option(RODAKOS_CAMERA_SIGNAL_DIAGNOSTICS "Enable read-only DVP signal edge diagnostics" OFF)


if(EXISTS "${CMAKE_BINARY_DIR}/rodakos_selected_board.cmake")
    include("${CMAKE_BINARY_DIR}/rodakos_selected_board.cmake")
endif()

if(NOT DEFINED RODAKOS_BOARD OR RODAKOS_BOARD STREQUAL "")
    set(RODAKOS_BOARD "rymcu_bigsmart" CACHE STRING "Selected RodakOS board")
endif()

file(GLOB rodak_board_json_files
    "${CMAKE_CURRENT_LIST_DIR}/components/rodakos_hal_boards/boards/*/*/board.json"
)
set(rodak_board_found OFF)
set(rodak_selected_target "")
set(rodak_selected_board_dir "")
set(rodak_selected_board_json "")
set(rodak_is_headless OFF)
set(rodak_board_sdkconfig_defaults "")
set(rodak_board_features "")

foreach(rodak_board_json IN LISTS rodak_board_json_files)
    file(READ "${rodak_board_json}" rodak_board_json_text)
    string(JSON candidate_board GET "${rodak_board_json_text}" "board")
    if(candidate_board STREQUAL RODAKOS_BOARD)
        string(JSON rodak_selected_target GET "${rodak_board_json_text}" "chip")
        string(JSON rodak_is_headless GET "${rodak_board_json_text}" "headless")
        get_filename_component(rodak_board_abs_dir "${rodak_board_json}" DIRECTORY)
        file(RELATIVE_PATH rodak_selected_board_dir "${CMAKE_CURRENT_LIST_DIR}" "${rodak_board_abs_dir}")
        set(rodak_selected_board_json "${rodak_board_json}")
        string(JSON defaults_count LENGTH "${rodak_board_json_text}" "sdkconfig_defaults")
        if(defaults_count GREATER 0)
            math(EXPR last_default "${defaults_count} - 1")
            foreach(default_idx RANGE 0 ${last_default})
                string(JSON default_rel GET "${rodak_board_json_text}" "sdkconfig_defaults" ${default_idx})
                list(APPEND rodak_board_sdkconfig_defaults "${CMAKE_CURRENT_LIST_DIR}/${default_rel}")
            endforeach()
        endif()
        string(JSON _features_err ERROR_VARIABLE _features_json_err LENGTH "${rodak_board_json_text}" "features")
        if(NOT _features_json_err AND _features_err GREATER 0)
            math(EXPR _last_feat "${_features_err} - 1")
            foreach(_feat_idx RANGE 0 ${_last_feat})
                string(JSON _feat_val GET "${rodak_board_json_text}" "features" ${_feat_idx})
                list(APPEND rodak_board_features "${_feat_val}")
            endforeach()
        endif()
        set(rodak_board_found ON)
        break()
    endif()
endforeach()

if(NOT rodak_board_found)
    message(FATAL_ERROR "Unsupported RODAKOS_BOARD '${RODAKOS_BOARD}'")
endif()

if(NOT DEFINED IDF_TARGET OR IDF_TARGET STREQUAL "")
    set(IDF_TARGET "${rodak_selected_target}" CACHE STRING "IDF Build Target")
endif()

if(rodak_is_headless)
    set(rodak_headless_defaults "")
    if(EXISTS "${CMAKE_CURRENT_LIST_DIR}/components/gen_bmgr_codes/board_manager.defaults")
        list(APPEND rodak_headless_defaults
            "${CMAKE_CURRENT_LIST_DIR}/components/gen_bmgr_codes/board_manager.defaults")
    endif()
    if(DEFINED RODAKOS_SELECTED_SDKCONFIG_DEFAULTS AND RODAKOS_SELECTED_SDKCONFIG_DEFAULTS)
        list(APPEND rodak_headless_defaults ${RODAKOS_SELECTED_SDKCONFIG_DEFAULTS})
    else()
        list(APPEND rodak_headless_defaults ${rodak_board_sdkconfig_defaults})
    endif()
    list(REMOVE_DUPLICATES rodak_headless_defaults)
    set(SDKCONFIG_DEFAULTS "${rodak_headless_defaults}" CACHE STRING "RodakOS SDKCONFIG_DEFAULTS" FORCE)

    # Exclude UI/media local components so headless builds do not scan or compile them.
    list(APPEND EXCLUDE_COMPONENTS
        esp_peer
        quirc
        rodak_appearance
        rodakos_fonts
    )
    list(REMOVE_DUPLICATES EXCLUDE_COMPONENTS)
endif()

if(DEFINED RODAKOS_DEPENDENCIES_LOCK AND NOT RODAKOS_DEPENDENCIES_LOCK STREQUAL "")
    set(DEPENDENCIES_LOCK "${RODAKOS_DEPENDENCIES_LOCK}")
endif()

if(NOT DEFINED RODAKOS_FEATURES OR RODAKOS_FEATURES STREQUAL "")
    if(rodak_board_features)
        set(RODAKOS_FEATURES "${rodak_board_features}")
    elseif(rodak_is_headless)
        set(RODAKOS_FEATURES "iot_kit")
    else()
        set(RODAKOS_FEATURES "storage;usb_msc;jpeg_alloc;ui;audio;voice;camera;rtc;apps")
    endif()
endif()
string(REPLACE "," ";" RODAKOS_FEATURES "${RODAKOS_FEATURES}")

set(rodak_feature_module_dirs "")
foreach(_rodak_feat IN LISTS RODAKOS_FEATURES)
    if(_rodak_feat STREQUAL "iot_kit")
        list(APPEND rodak_feature_module_dirs "rodakos_iot_kit")
    elseif(_rodak_feat STREQUAL "storage")
        list(APPEND rodak_feature_module_dirs "rodakos_storage")
    elseif(_rodak_feat STREQUAL "usb_msc")
        list(APPEND rodak_feature_module_dirs "rodakos_usb_msc")
    elseif(_rodak_feat STREQUAL "jpeg_alloc")
        list(APPEND rodak_feature_module_dirs "rodakos_jpeg_alloc")
    elseif(_rodak_feat STREQUAL "ui")
        list(APPEND rodak_feature_module_dirs "rodak_appearance" "rodakos_fonts" "rodakos_ui")
    elseif(_rodak_feat STREQUAL "audio")
        list(APPEND rodak_feature_module_dirs "rodakos_audio")
    elseif(_rodak_feat STREQUAL "voice")
        list(APPEND rodak_feature_module_dirs "rodakos_voice")
    elseif(_rodak_feat STREQUAL "camera")
        list(APPEND rodak_feature_module_dirs "quirc" "rodakos_camera")
    elseif(_rodak_feat STREQUAL "rtc")
        list(APPEND rodak_feature_module_dirs "esp_peer" "rodakos_rtc")
    elseif(_rodak_feat STREQUAL "apps")
        list(APPEND rodak_feature_module_dirs "rodakos_apps")
    else()
        message(FATAL_ERROR "Unknown RodakOS Stage A feature '${_rodak_feat}'")
    endif()
endforeach()
if(RODAKOS_RELEASE_TESTS)
    list(APPEND rodak_feature_module_dirs "rodakos_release_diag")
endif()
list(REMOVE_DUPLICATES rodak_feature_module_dirs)
foreach(_rodak_mod IN LISTS rodak_feature_module_dirs)
    set(_rodak_mod_path "${CMAKE_CURRENT_LIST_DIR}/rodakos_modules/${_rodak_mod}")
    if(IS_DIRECTORY "${_rodak_mod_path}")
        list(APPEND EXTRA_COMPONENT_DIRS "${_rodak_mod_path}")
    endif()
endforeach()
if(DEFINED EXTRA_COMPONENT_DIRS)
    list(REMOVE_DUPLICATES EXTRA_COMPONENT_DIRS)
endif()

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
# project() re-exports every build property as a same-named variable, so the property must not
# be called RODAKOS_FEATURES or the scalar CSV would overwrite the list used by the Stage A gate.
string(REPLACE ";" "," rodak_features_csv "${RODAKOS_FEATURES}")
idf_build_set_property(RODAKOS_FEATURES_CSV "${rodak_features_csv}")
idf_build_set_property(RODAKOS_BOARD "${RODAKOS_BOARD}")
idf_build_set_property(RODAKOS_HEADLESS "${rodak_is_headless}")
idf_build_set_property(RODAKOS_BOARD_JSON "${rodak_selected_board_json}")
idf_build_set_property(RODAKOS_RELEASE_TESTS "${RODAKOS_RELEASE_TESTS}")
if(DEFINED RODAKOS_DEPENDENCIES_LOCK AND NOT RODAKOS_DEPENDENCIES_LOCK STREQUAL "")
    idf_build_set_property(DEPENDENCIES_LOCK "${RODAKOS_DEPENDENCIES_LOCK}")
endif()
project(rodakos)

idf_build_get_property(rodak_build_components BUILD_COMPONENTS)

set(_rodak_forbidden_when_disabled
    "ui:lvgl__lvgl;espressif__esp_lvgl_port;rodakos_ui;rodak_appearance;rodakos_fonts"
    "voice:espressif__esp-sr;rodakos_voice"
    "camera:espressif__esp_video;rodakos_camera;quirc"
    "rtc:esp_peer;espressif__esp_libsrtp;rodakos_rtc"
    "usb_msc:espressif__esp_tinyusb;espressif__tinyusb;rodakos_usb_msc"
)
foreach(_rule IN LISTS _rodak_forbidden_when_disabled)
    string(REPLACE ":" ";" _rule_parts "${_rule}")
    list(GET _rule_parts 0 _rule_feat)
    list(REMOVE_AT _rule_parts 0)
    if(NOT _rule_feat IN_LIST RODAKOS_FEATURES)
        foreach(_forbidden_comp IN LISTS _rule_parts)
            if(_forbidden_comp IN_LIST rodak_build_components)
                message(FATAL_ERROR
                    "Stage A violation on board '${RODAKOS_BOARD}': disabled feature '${_rule_feat}' "
                    "still pulled component '${_forbidden_comp}' into BUILD_COMPONENTS")
            endif()
        endforeach()
    endif()
endforeach()
if("espressif__esp-dsp" IN_LIST rodak_build_components)
    # esp-dsp 1.6.0 EKF headers include <math.h> and call std::sin/cos/atan; picolibc.specs
    # places picolibc/include ahead of libstdc++, bypassing C++'s <math.h> std:: wrapper.
    idf_component_get_property(rodak_esp_dsp_target espressif__esp-dsp COMPONENT_LIB)
    target_compile_options(${rodak_esp_dsp_target} PRIVATE "$<$<COMPILE_LANGUAGE:CXX>:-include;cmath>")
endif()

set(rodak_cjson_lock_args "")
if(DEFINED RODAKOS_DEPENDENCIES_LOCK AND NOT RODAKOS_DEPENDENCIES_LOCK STREQUAL "")
    set(rodak_cjson_lock_args LOCK_FILE "${RODAKOS_DEPENDENCIES_LOCK}")
endif()

if(NOT rodak_is_headless)
    include(cmake/codec_volume_patch.cmake)
    include(cmake/mqtt_event_patch.cmake)
    include(cmake/websocket_redirect_patch.cmake)
    include(cmake/lodepng_patch.cmake)
    include(cmake/cjson_patch.cmake)
    include(cmake/screen_jpeg_allocator.cmake)
    include(cmake/camera_teardown_patch.cmake)
    include(cmake/camera_teardown_diagnostics.cmake)
    include(cmake/dvp_deinit_patch.cmake)
    include(cmake/dvp_rcc_patch.cmake)
    include(cmake/aes_dma_cleanup_patch.cmake)
    idf_component_get_property(rodak_lvgl_dir lvgl__lvgl COMPONENT_DIR)
    idf_component_get_property(rodak_lvgl_target lvgl__lvgl COMPONENT_LIB)
    idf_build_get_property(rodak_patch_python PYTHON)
    rodak_apply_lodepng_patch(${rodak_lvgl_target} "${rodak_lvgl_dir}" "${PROJECT_DIR}" "${rodak_patch_python}")
    idf_component_get_property(rodak_cjson_dir espressif__cjson COMPONENT_DIR)
    idf_component_get_property(rodak_cjson_target espressif__cjson COMPONENT_LIB)
    # rodak_appearance compiles the tracked copy directly, so it must carry the same overlay.
    rodak_apply_cjson_patch(${rodak_cjson_target} "${rodak_cjson_dir}" "${PROJECT_DIR}" "${rodak_patch_python}"
        VENDORED "${PROJECT_DIR}/third_party/cjson/cJSON.c" ${rodak_cjson_lock_args})
    # LVGL's default assert handler is `while(1);`, which freezes the UI task forever. The header
    # makes a remaining LVGL assert trap, so it ends in a panic and a reboot with a backtrace.
    target_compile_definitions(${rodak_lvgl_target} PRIVATE
        "LV_ASSERT_HANDLER_INCLUDE=\"${PROJECT_DIR}/cmake/lvgl_assert/rodak_lvgl_assert.h\"")
else()
    idf_build_get_property(rodak_build_components BUILD_COMPONENTS)
    idf_build_get_property(rodak_patch_python PYTHON)
    include(cmake/mqtt_event_patch.cmake)
    if("espressif__esp_websocket_client" IN_LIST rodak_build_components)
        include(cmake/websocket_redirect_patch.cmake)
    endif()
    include(cmake/cjson_patch.cmake)
    idf_component_get_property(rodak_cjson_dir espressif__cjson COMPONENT_DIR)
    idf_component_get_property(rodak_cjson_target espressif__cjson COMPONENT_LIB)
    rodak_apply_cjson_patch(${rodak_cjson_target} "${rodak_cjson_dir}" "${PROJECT_DIR}" "${rodak_patch_python}"
        VENDORED "${PROJECT_DIR}/third_party/cjson/cJSON.c" ${rodak_cjson_lock_args})
endif()
