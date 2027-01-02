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
option(RODAKOS_QEMU_SMOKE "Enable peripheral-less QEMU boot and AppActorLoop stack smoke self-test" OFF)
set(RODAKOS_QEMU_SMOKE_FAULT "" CACHE STRING
    "Optional QEMU smoke negative-control fault mode (low_stack, assert_fail, infinite_loop, sensor_not_started, sensor_unprobed)")


if(EXISTS "${CMAKE_BINARY_DIR}/rodakos_selected_board.cmake")
    include("${CMAKE_BINARY_DIR}/rodakos_selected_board.cmake")
endif()

set(rodak_selected_product_json "")
set(rodak_selected_product_dir "")
set(rodak_product_user_defaults "")
set(rodak_product_features "")
set(rodak_product_extra_component_dirs "")

if(DEFINED RODAKOS_PRODUCT_JSON AND NOT RODAKOS_PRODUCT_JSON STREQUAL "")
    set(rodak_selected_product_json "${RODAKOS_PRODUCT_JSON}")
elseif(DEFINED RODAKOS_PRODUCT AND NOT RODAKOS_PRODUCT STREQUAL "")
    if(DEFINED RODAKOS_PRODUCT_DIR AND NOT RODAKOS_PRODUCT_DIR STREQUAL "")
        set(rodak_selected_product_json "${RODAKOS_PRODUCT_DIR}/product.json")
    else()
        set(rodak_selected_product_json
            "${CMAKE_CURRENT_LIST_DIR}/products/${RODAKOS_PRODUCT}/product.json")
    endif()
endif()

if(NOT rodak_selected_product_json STREQUAL "")
    if(NOT EXISTS "${rodak_selected_product_json}")
        message(FATAL_ERROR "RodakOS product manifest does not exist: '${rodak_selected_product_json}'")
    endif()
    get_filename_component(rodak_selected_product_json "${rodak_selected_product_json}" ABSOLUTE)
    get_filename_component(rodak_selected_product_dir "${rodak_selected_product_json}" DIRECTORY)
    file(READ "${rodak_selected_product_json}" _rodak_pj_text)
    string(JSON RODAKOS_PRODUCT GET "${_rodak_pj_text}" "product")
    string(JSON _rodak_pj_board GET "${_rodak_pj_text}" "board")
    set(RODAKOS_BOARD "${_rodak_pj_board}" CACHE STRING "Selected RodakOS board" FORCE)

    string(JSON _pj_feat_len ERROR_VARIABLE _pj_feat_err LENGTH "${_rodak_pj_text}" "features")
    if(NOT _pj_feat_err AND _pj_feat_len GREATER 0)
        math(EXPR _pj_feat_last "${_pj_feat_len} - 1")
        foreach(_pj_idx RANGE 0 ${_pj_feat_last})
            string(JSON _pj_feat_val GET "${_rodak_pj_text}" "features" ${_pj_idx})
            list(APPEND rodak_product_features "${_pj_feat_val}")
        endforeach()
    endif()

    string(JSON _pj_user_def ERROR_VARIABLE _pj_user_def_err GET "${_rodak_pj_text}" "sdkconfig_defaults_user")
    if(NOT _pj_user_def_err AND NOT _pj_user_def STREQUAL "")
        if(IS_ABSOLUTE "${_pj_user_def}")
            set(rodak_product_user_defaults "${_pj_user_def}")
        elseif(EXISTS "${CMAKE_CURRENT_LIST_DIR}/${_pj_user_def}")
            set(rodak_product_user_defaults "${CMAKE_CURRENT_LIST_DIR}/${_pj_user_def}")
        else()
            set(rodak_product_user_defaults "${rodak_selected_product_dir}/${_pj_user_def}")
        endif()
        if(NOT EXISTS "${rodak_product_user_defaults}")
            message(FATAL_ERROR "Product sdkconfig_defaults_user not found: '${rodak_product_user_defaults}'")
        endif()
    endif()

    string(JSON _pj_extra_len ERROR_VARIABLE _pj_extra_err LENGTH "${_rodak_pj_text}" "extra_component_dirs")
    if(NOT _pj_extra_err AND _pj_extra_len GREATER 0)
        math(EXPR _pj_extra_last "${_pj_extra_len} - 1")
        foreach(_pj_eidx RANGE 0 ${_pj_extra_last})
            string(JSON _pj_edir GET "${_rodak_pj_text}" "extra_component_dirs" ${_pj_eidx})
            if(IS_ABSOLUTE "${_pj_edir}")
                list(APPEND rodak_product_extra_component_dirs "${_pj_edir}")
            elseif(IS_DIRECTORY "${CMAKE_CURRENT_LIST_DIR}/${_pj_edir}")
                list(APPEND rodak_product_extra_component_dirs "${CMAKE_CURRENT_LIST_DIR}/${_pj_edir}")
            else()
                list(APPEND rodak_product_extra_component_dirs "${rodak_selected_product_dir}/${_pj_edir}")
            endif()
        endforeach()
    endif()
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

if(DEFINED RODAKOS_DEPENDENCIES_LOCK AND NOT RODAKOS_DEPENDENCIES_LOCK STREQUAL "")
    set(DEPENDENCIES_LOCK "${RODAKOS_DEPENDENCIES_LOCK}")
endif()

if(RODAKOS_QEMU_SMOKE)
    if(rodak_selected_product_json OR NOT RODAKOS_BOARD MATCHES "^rymcu_(esp32s3_devkitc_1|esp32c3_devkitm_1)$")
        message(FATAL_ERROR "QEMU smoke requires an ESP32-S3 or ESP32-C3 headless DevKit board")
    endif()
    if(CMAKE_BINARY_DIR STREQUAL "${CMAKE_SOURCE_DIR}/build" OR
       CMAKE_BINARY_DIR STREQUAL "${CMAKE_SOURCE_DIR}/build/${RODAKOS_BOARD}")
        message(FATAL_ERROR "Keep QEMU smoke firmware separate from flashable images. Use build/qemu/${RODAKOS_BOARD}.")
    endif()
endif()

set(rodak_features_from_board_recipe OFF)
if(NOT DEFINED RODAKOS_FEATURES OR RODAKOS_FEATURES STREQUAL "")
    if(NOT rodak_selected_product_json STREQUAL "")
        set(RODAKOS_FEATURES "${rodak_product_features}")
    elseif(rodak_board_features)
        set(RODAKOS_FEATURES "${rodak_board_features}")
        set(rodak_features_from_board_recipe ON)
    elseif(rodak_is_headless)
        set(RODAKOS_FEATURES "iot_kit")
    else()
        set(RODAKOS_FEATURES "storage;usb_msc;jpeg_alloc;ui;audio;voice;camera;rtc;apps")
    endif()
endif()
string(REPLACE "," ";" RODAKOS_FEATURES "${RODAKOS_FEATURES}")
# tools/generate_product_compose.py derives the product's capabilities from the manifest
# 'features', so an explicit list may only restate them; a different set would build a graph the
# generated ComposeStandard does not describe.
if(NOT rodak_selected_product_json STREQUAL "")
    set(_rodak_override_sorted ${RODAKOS_FEATURES})
    set(_rodak_manifest_sorted ${rodak_product_features})
    list(SORT _rodak_override_sorted)
    list(SORT _rodak_manifest_sorted)
    if(NOT "${_rodak_override_sorted}" STREQUAL "${_rodak_manifest_sorted}")
        string(REPLACE ";" "," _rodak_override_text "${RODAKOS_FEATURES}")
        string(REPLACE ";" "," _rodak_manifest_text "${rodak_product_features}")
        message(FATAL_ERROR
            "RODAKOS_FEATURES '${_rodak_override_text}' conflicts with product '${RODAKOS_PRODUCT}' "
            "features '${_rodak_manifest_text}'; edit product.json instead")
    endif()
    set(RODAKOS_FEATURES "${rodak_product_features}")
endif()
# 'appearance' and 'motion' split out of 'ui' after the BigSmart board.json recipe was written.
# Only that exact default recipe keeps the former full 'ui' meaning; every other board, product
# and explicit RODAKOS_FEATURES list is taken exactly as written.
if(rodak_features_from_board_recipe AND RODAKOS_BOARD STREQUAL "rymcu_bigsmart"
        AND RODAKOS_FEATURES STREQUAL "storage;usb_msc;jpeg_alloc;ui;audio;voice;camera;rtc;apps")
    set(RODAKOS_FEATURES "storage;usb_msc;jpeg_alloc;ui;appearance;motion;audio;voice;camera;rtc;apps")
endif()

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
        list(APPEND rodak_feature_module_dirs "rodakos_fonts" "rodakos_ui")
    elseif(_rodak_feat STREQUAL "appearance")
        list(APPEND rodak_feature_module_dirs "rodak_appearance")
    elseif(_rodak_feat STREQUAL "motion")
        # Compiled inside rodakos_ui; selects its QMI8658 sources and I2C edge.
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
    elseif(_rodak_feat STREQUAL "miniapp")
        list(APPEND rodak_feature_module_dirs "rodakos_miniapp")
    else()
        message(FATAL_ERROR "Unknown RodakOS Stage A feature '${_rodak_feat}'")
    endif()
endforeach()
foreach(_rodak_ui_child IN ITEMS appearance motion apps)
    if(_rodak_ui_child IN_LIST RODAKOS_FEATURES AND NOT "ui" IN_LIST RODAKOS_FEATURES)
        message(FATAL_ERROR "RodakOS Stage A feature '${_rodak_ui_child}' requires 'ui'")
    endif()
endforeach()
if("rtc" IN_LIST RODAKOS_FEATURES)
    if("ui" IN_LIST RODAKOS_FEATURES AND NOT "jpeg_alloc" IN_LIST RODAKOS_FEATURES)
        message(FATAL_ERROR
            "RodakOS Stage A features 'ui' and 'rtc' select the display peer, which requires 'jpeg_alloc'")
    endif()
    if(NOT "camera" IN_LIST RODAKOS_FEATURES AND NOT "ui" IN_LIST RODAKOS_FEATURES)
        message(FATAL_ERROR
            "RodakOS Stage A feature 'rtc' has no transport: add 'camera' for the camera peer "
            "or 'ui' and 'jpeg_alloc' for the display peer")
    endif()
endif()
# Each module REQUIRES these modules unconditionally (tools/generate_product_compose.py
# FEATURE_PREREQUISITES). They come after the rtc rules so an rtc recipe keeps its own diagnostic.
foreach(_rodak_prereq_rule IN ITEMS "usb_msc:storage" "voice:audio" "camera:jpeg_alloc" "miniapp:ui,apps")
    string(REGEX MATCH "^([a-z_]+):(.+)$" _rodak_prereq_match "${_rodak_prereq_rule}")
    set(_rodak_prereq_owner "${CMAKE_MATCH_1}")
    string(REPLACE "," ";" _rodak_prereq_needed "${CMAKE_MATCH_2}")
    if(_rodak_prereq_owner IN_LIST RODAKOS_FEATURES)
        set(_rodak_prereq_missing "")
        foreach(_rodak_prereq IN LISTS _rodak_prereq_needed)
            if(NOT _rodak_prereq IN_LIST RODAKOS_FEATURES)
                list(APPEND _rodak_prereq_missing "'${_rodak_prereq}'")
            endif()
        endforeach()
        if(_rodak_prereq_missing)
            list(JOIN _rodak_prereq_missing " and " _rodak_prereq_text)
            message(FATAL_ERROR
                "RodakOS Stage A feature '${_rodak_prereq_owner}' requires ${_rodak_prereq_text}")
        endif()
    endif()
endforeach()
# Chip limits follow the selected board's chip, never a cached or exported IDF_TARGET, which may
# belong to the previous board. The hardware comes first, from ESP-IDF 6.0.2 soc_caps.h
# (SOC_USB_OTG_SUPPORTED, SOC_SPIRAM_SUPPORTED): usb_msc needs USB OTG, and the media modules
# allocate MALLOC_CAP_SPIRAM buffers (audio_codec_output.cc playback frames) with no internal-RAM
# fallback. Whether a board fits PSRAM is a resolved sdkconfig fact, so a PSRAM-capable chip without
# it still configures, as the no-PSRAM CI probes do. The PSRAM list matches rodakos_ui's. Then each
# module's idf_component.yml resolves its managed components only for esp32s3 (rtc through esp_peer's
# esp_libsrtp), and screen_jpeg_allocation.cc rejects any other target with #error.
set(_rodak_usb_otg_targets esp32s2 esp32s3 esp32p4 esp32h4)
set(_rodak_psram_targets esp32 esp32s2 esp32s3 esp32p4)
set(_rodak_esp32s3_only_features usb_msc jpeg_alloc audio voice camera rtc)
foreach(_rodak_chip_feat IN LISTS _rodak_esp32s3_only_features)
    if(NOT _rodak_chip_feat IN_LIST RODAKOS_FEATURES)
        continue()
    endif()
    if(_rodak_chip_feat STREQUAL "usb_msc")
        if(NOT rodak_selected_target IN_LIST _rodak_usb_otg_targets)
            message(FATAL_ERROR
                "RodakOS Stage A feature 'usb_msc' requires a chip with USB OTG; "
                "'${rodak_selected_target}' has none")
        endif()
    elseif(NOT rodak_selected_target IN_LIST _rodak_psram_targets)
        message(FATAL_ERROR
            "RodakOS Stage A feature '${_rodak_chip_feat}' requires a chip that supports PSRAM; "
            "'${rodak_selected_target}' has none")
    endif()
    if(NOT rodak_selected_target STREQUAL "esp32s3")
        message(FATAL_ERROR
            "RodakOS Stage A feature '${_rodak_chip_feat}' is restricted to esp32s3, the only target "
            "its managed components and ABI resolve for; board '${RODAKOS_BOARD}' chip "
            "'${rodak_selected_target}' is not supported")
    endif()
endforeach()
if("appearance" IN_LIST RODAKOS_FEATURES AND NOT rodak_selected_target IN_LIST _rodak_psram_targets)
    message(FATAL_ERROR
        "RodakOS Stage A feature 'appearance' requires a chip that supports PSRAM; "
        "'${rodak_selected_target}' has none")
endif()
if("miniapp" IN_LIST RODAKOS_FEATURES AND NOT rodak_selected_target IN_LIST _rodak_psram_targets)
    message(FATAL_ERROR
        "RodakOS Stage A feature 'miniapp' requires a chip that supports PSRAM; "
        "'${rodak_selected_target}' has none")
endif()
# A build directory or shell left on another board keeps its IDF_TARGET, and project() would build
# this board's recipe for that chip. Checked after every recipe and chip rule so they keep priority.
if(DEFINED IDF_TARGET AND NOT IDF_TARGET STREQUAL ""
        AND NOT IDF_TARGET STREQUAL rodak_selected_target)
    message(FATAL_ERROR
        "IDF_TARGET '${IDF_TARGET}' from the CMake cache does not match board '${RODAKOS_BOARD}' "
        "chip '${rodak_selected_target}'; clear the build directory and sdkconfig, or select the "
        "board's chip")
endif()
if(DEFINED ENV{IDF_TARGET} AND NOT "$ENV{IDF_TARGET}" STREQUAL ""
        AND NOT "$ENV{IDF_TARGET}" STREQUAL rodak_selected_target)
    message(FATAL_ERROR
        "IDF_TARGET '$ENV{IDF_TARGET}' from the environment does not match board '${RODAKOS_BOARD}' "
        "chip '${rodak_selected_target}'; unset it or select the board's chip")
endif()
if(NOT DEFINED IDF_TARGET OR IDF_TARGET STREQUAL "")
    set(IDF_TARGET "${rodak_selected_target}" CACHE STRING "IDF Build Target")
endif()
if(RODAKOS_RELEASE_TESTS)
    list(APPEND rodak_feature_module_dirs "rodakos_release_diag")
endif()
list(REMOVE_DUPLICATES rodak_feature_module_dirs)

set(rodak_feature_sdkconfig_defaults "")
foreach(_rodak_mod IN LISTS rodak_feature_module_dirs)
    set(_rodak_mod_path "${CMAKE_CURRENT_LIST_DIR}/rodakos_modules/${_rodak_mod}")
    if(IS_DIRECTORY "${_rodak_mod_path}")
        list(APPEND EXTRA_COMPONENT_DIRS "${_rodak_mod_path}")
        if(EXISTS "${_rodak_mod_path}/sdkconfig.defaults")
            list(APPEND rodak_feature_sdkconfig_defaults "${_rodak_mod_path}/sdkconfig.defaults")
        endif()
    endif()
endforeach()
foreach(_rodak_ext_dir IN LISTS rodak_product_extra_component_dirs)
    list(APPEND EXTRA_COMPONENT_DIRS "${_rodak_ext_dir}")
endforeach()
if(DEFINED EXTRA_COMPONENT_DIRS)
    list(REMOVE_DUPLICATES EXTRA_COMPONENT_DIRS)
endif()

if(NOT rodak_selected_product_json STREQUAL "")
    # 4-layer compile-time precedence (Blueprint Section 4.4):
    # 1. base.defaults (+ board_manager.defaults) -> 2. feature.defaults -> 3. board.defaults -> 4. product/sdkconfig.defaults.user
    set(rodak_layered_defaults "")
    if(EXISTS "${CMAKE_CURRENT_LIST_DIR}/components/gen_bmgr_codes/board_manager.defaults")
        list(APPEND rodak_layered_defaults
            "${CMAKE_CURRENT_LIST_DIR}/components/gen_bmgr_codes/board_manager.defaults")
    endif()
    list(LENGTH rodak_board_sdkconfig_defaults _board_def_count)
    if(_board_def_count GREATER 0)
        list(GET rodak_board_sdkconfig_defaults 0 _base_default)
        list(APPEND rodak_layered_defaults "${_base_default}")
    endif()
    list(APPEND rodak_layered_defaults ${rodak_feature_sdkconfig_defaults})
    if(_board_def_count GREATER 1)
        math(EXPR _board_def_last "${_board_def_count} - 1")
        foreach(_bidx RANGE 1 ${_board_def_last})
            list(GET rodak_board_sdkconfig_defaults ${_bidx} _board_layer_default)
            list(APPEND rodak_layered_defaults "${_board_layer_default}")
        endforeach()
    endif()
    if(NOT rodak_product_user_defaults STREQUAL "")
        list(APPEND rodak_layered_defaults "${rodak_product_user_defaults}")
    endif()
    list(REMOVE_DUPLICATES rodak_layered_defaults)
    set(SDKCONFIG_DEFAULTS "${rodak_layered_defaults}" CACHE STRING "RodakOS SDKCONFIG_DEFAULTS" FORCE)
else()
    set(rodak_board_layered_defaults "")
    if(EXISTS "${CMAKE_CURRENT_LIST_DIR}/components/gen_bmgr_codes/board_manager.defaults")
        list(APPEND rodak_board_layered_defaults
            "${CMAKE_CURRENT_LIST_DIR}/components/gen_bmgr_codes/board_manager.defaults")
    endif()
    if(DEFINED RODAKOS_SELECTED_SDKCONFIG_DEFAULTS AND RODAKOS_SELECTED_SDKCONFIG_DEFAULTS)
        list(APPEND rodak_board_layered_defaults ${RODAKOS_SELECTED_SDKCONFIG_DEFAULTS})
    else()
        list(APPEND rodak_board_layered_defaults ${rodak_board_sdkconfig_defaults})
    endif()
    list(REMOVE_DUPLICATES rodak_board_layered_defaults)
    set(SDKCONFIG_DEFAULTS "${rodak_board_layered_defaults}" CACHE STRING "RodakOS SDKCONFIG_DEFAULTS" FORCE)
endif()

if(rodak_is_headless OR NOT rodak_selected_product_json STREQUAL "")
    # Exclude disabled UI/media local components so trimmed builds never scan or compile them.
    if(NOT "rtc" IN_LIST RODAKOS_FEATURES)
        list(APPEND EXCLUDE_COMPONENTS esp_peer)
    endif()
    if(NOT "camera" IN_LIST RODAKOS_FEATURES)
        list(APPEND EXCLUDE_COMPONENTS quirc)
    endif()
    if(NOT "ui" IN_LIST RODAKOS_FEATURES)
        list(APPEND EXCLUDE_COMPONENTS rodakos_fonts)
    endif()
    if(NOT "appearance" IN_LIST RODAKOS_FEATURES)
        list(APPEND EXCLUDE_COMPONENTS rodak_appearance)
    endif()
    if(DEFINED EXCLUDE_COMPONENTS)
        list(REMOVE_DUPLICATES EXCLUDE_COMPONENTS)
    endif()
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
idf_build_set_property(RODAKOS_QEMU_SMOKE "${RODAKOS_QEMU_SMOKE}")
idf_build_set_property(RODAKOS_QEMU_SMOKE_FAULT "${RODAKOS_QEMU_SMOKE_FAULT}")
if(NOT rodak_selected_product_json STREQUAL "")
    idf_build_set_property(RODAKOS_PRODUCT "${RODAKOS_PRODUCT}")
    idf_build_set_property(RODAKOS_PRODUCT_JSON "${rodak_selected_product_json}")
    idf_build_set_property(RODAKOS_PRODUCT_DIR "${rodak_selected_product_dir}")
endif()
if(DEFINED RODAKOS_DEPENDENCIES_LOCK AND NOT RODAKOS_DEPENDENCIES_LOCK STREQUAL "")
    idf_build_set_property(DEPENDENCIES_LOCK "${RODAKOS_DEPENDENCIES_LOCK}")
endif()
project(rodakos)

idf_build_get_property(rodak_build_components BUILD_COMPONENTS)

# Components within a rule are '|'-separated: a ';' would split the rule into separate list
# items and leave every component after the first unchecked. A rule's components are allowed
# while any of its '|'-separated features is enabled: rodakos_audio is also a dependency of voice
# and camera, and rodakos_storage of usb_msc.
set(_rodak_forbidden_when_disabled
    "iot_kit:rodakos_iot_kit"
    "ui:lvgl__lvgl|espressif__esp_lvgl_port|rodakos_ui|rodakos_fonts"
    "appearance:rodak_appearance"
    "jpeg_alloc:espressif__esp_new_jpeg|rodakos_jpeg_alloc"
    "voice:espressif__esp-sr|rodakos_voice"
    "camera:espressif__esp_video|rodakos_camera|quirc"
    "rtc:esp_peer|espressif__esp_libsrtp|rodakos_rtc"
    "usb_msc:espressif__esp_tinyusb|espressif__tinyusb|rodakos_usb_msc"
    "apps:rodakos_apps"
    "miniapp:rodakos_miniapp"
    "audio|voice:rodakos_audio"
    "storage|usb_msc:rodakos_storage"
)
foreach(_rule IN LISTS _rodak_forbidden_when_disabled)
    if(_rule MATCHES "^\\||\\|\\||\\|:")
        message(FATAL_ERROR "Malformed Stage A forbidden-component rule '${_rule}'")
    endif()
    if(NOT _rule MATCHES "^([a-z_|]+):([^:;]+)$")
        message(FATAL_ERROR "Malformed Stage A forbidden-component rule '${_rule}'")
    endif()
    set(_rule_feat "${CMAKE_MATCH_1}")
    string(REPLACE "|" ";" _rule_parts "${CMAKE_MATCH_2}")
    string(REPLACE "|" ";" _rule_feats "${_rule_feat}")
    set(_rule_enabled OFF)
    foreach(_rule_one_feat IN LISTS _rule_feats)
        if(_rule_one_feat IN_LIST RODAKOS_FEATURES)
            set(_rule_enabled ON)
        endif()
    endforeach()
    if(NOT _rule_enabled)
        foreach(_forbidden_comp IN LISTS _rule_parts)
            if(_forbidden_comp IN_LIST rodak_build_components)
                message(FATAL_ERROR
                    "Stage A violation on board '${RODAKOS_BOARD}': disabled feature '${_rule_feat}' "
                    "still pulled component '${_forbidden_comp}' into BUILD_COMPONENTS")
            endif()
        endforeach()
    endif()
endforeach()

# Post-project consistency. Everything below reads what project() resolved: BUILD_COMPONENTS
# and the sdkconfig.cmake it generated. Neither intended features nor Kconfig defaults count, and
# missing resolved input fails rather than skipping a check. Records keep the '|' / ':' form of
# the table above so a ';' can never split one into unchecked list items.
idf_build_get_property(rodak_sdkconfig_cmake SDKCONFIG_CMAKE)
if(NOT rodak_sdkconfig_cmake OR NOT EXISTS "${rodak_sdkconfig_cmake}")
    message(FATAL_ERROR
        "Post-project gate needs the resolved SDKCONFIG_CMAKE, got '${rodak_sdkconfig_cmake}'")
endif()
function(rodak_load_resolved_sdkconfig path out_names)
    # The function-local unset() keeps a CONFIGS_LIST left in the caller from being read when
    # the file does not set one.
    unset(CONFIGS_LIST)
    include("${path}")
    if(NOT DEFINED CONFIGS_LIST OR CONFIGS_LIST STREQUAL "")
        message(FATAL_ERROR "Resolved sdkconfig '${path}' declares no CONFIGS_LIST")
    endif()
    set(_names "")
    foreach(_sdk_sym IN ITEMS
            CONFIG_MBEDTLS_CERTIFICATE_BUNDLE_CROSS_SIGNED_VERIFY
            CONFIG_SPIRAM_MALLOC_RESERVE_INTERNAL
            CONFIG_LV_USE_TJPGD)
        set(rodak_sdk_${_sdk_sym} "" PARENT_SCOPE)
    endforeach()
    foreach(_name IN LISTS CONFIGS_LIST)
        if(_name MATCHES "^CONFIG_(RODAKOS_[A-Z0-9_]+|ESP_BOARD_PERIPH_ADC_SUPPORT)$")
            list(APPEND _names "${_name}")
            set(rodak_resolved_${_name} "${${_name}}" PARENT_SCOPE)
        elseif(_name STREQUAL "CONFIG_MBEDTLS_CERTIFICATE_BUNDLE_CROSS_SIGNED_VERIFY"
                OR _name STREQUAL "CONFIG_SPIRAM_MALLOC_RESERVE_INTERNAL"
                OR _name STREQUAL "CONFIG_LV_USE_TJPGD")
            set(rodak_sdk_${_name} "${${_name}}" PARENT_SCOPE)
        endif()
    endforeach()
    set(${out_names} "${_names}" PARENT_SCOPE)
endfunction()
rodak_load_resolved_sdkconfig("${rodak_sdkconfig_cmake}" rodak_resolved_configs)

# Board Manager writes gen_board_metadata.yaml with PyYAML's SafeDumper. The build's PYTHON reads
# it back with a structured safe loader rather than a CMake subset of YAML: PyYAML when it is
# importable, as idf.py bmgr needs it, otherwise ruamel.yaml, which idf-component-manager depends
# on. The backend is chosen by import alone, and a parse error is never retried with the other.
# Both refuse a key repeated in a mapping, which YAML would read as its last value and a dumped
# dict never holds, and a merge key, which can override a field the same way. The reader prints
# the identity fields and the two battery peripherals as JSON, so no value is split as a CMake list.
set(_rodak_bmgr_reader [=[
import hashlib
import json
import os
from pathlib import Path
import sys

try:
    import yaml
except ImportError:
    yaml = None
    try:
        from ruamel.yaml import YAML
    except ImportError:
        sys.stderr.write('neither PyYAML nor ruamel.yaml is importable')
        sys.exit(1)


def load_pyyaml(text):
    class Loader(yaml.SafeLoader):
        def construct_mapping(self, node, deep=False):
            seen = set()
            for key_node, _ in node.value:
                if key_node.tag == 'tag:yaml.org,2002:merge':
                    raise ValueError('merge key at %s' % key_node.start_mark)
                key = self.construct_object(key_node, deep=True)
                if key in seen:
                    raise ValueError('repeats %r, which YAML would read as its last value, at %s'
                                     % (key, key_node.start_mark))
                seen.add(key)
            return super().construct_mapping(node, deep)

    return yaml.load(text, Loader=Loader)


def load_ruamel(text):
    parser = YAML(typ='safe')
    parser.allow_duplicate_keys = False
    pending = [parser.compose(text)]
    visited = set()
    while pending:
        node = pending.pop()
        if node is None or id(node) in visited:
            continue
        visited.add(id(node))
        if isinstance(node.value, list):
            for item in node.value:
                if isinstance(item, tuple):
                    if item[0].tag == 'tag:yaml.org,2002:merge':
                        raise ValueError('merge key at %s' % item[0].start_mark)
                    pending.extend(item)
                else:
                    pending.append(item)
    try:
        return parser.load(text)
    except Exception as error:
        if type(error).__name__ == 'DuplicateKeyError':
            raise ValueError('repeats a key, which YAML would read as its last value: %s' % error)
        raise


def verify_and_hash_amend_dir(raw_path, load_fn):
    amend_path = Path(raw_path)
    if amend_path.is_symlink():
        raise ValueError("amend_dir '%s' must not be a symbolic link" % raw_path)
    if not amend_path.is_dir():
        raise ValueError("amend_dir '%s' does not exist" % raw_path)
    for walk_root, dirnames, filenames in os.walk(amend_path, followlinks=False):
        root_p = Path(walk_root)
        for entry in list(dirnames) + list(filenames):
            candidate = root_p / entry
            if candidate.is_symlink():
                raise ValueError("amend_dir '%s' contains symbolic link '%s'" % (raw_path, entry))
    amend_root = amend_path.resolve(strict=True)
    manifest_file = amend_root / 'board_amend.yaml'
    if not manifest_file.is_file():
        raise ValueError("amend_dir '%s' is missing board_amend.yaml" % raw_path)
    manifest = load_fn(manifest_file.read_text(encoding='utf-8'))
    if not isinstance(manifest, dict):
        raise ValueError('board_amend.yaml is not a mapping')
    apply_items = manifest.get('apply')
    if not isinstance(apply_items, list) or not apply_items:
        raise ValueError("board_amend.yaml must declare a non-empty 'apply' list")
    for idx, item in enumerate(apply_items):
        if not isinstance(item, str) or not item.strip():
            raise ValueError('board_amend.yaml apply[%d] must be a non-empty string' % idx)
        item_path = Path(item)
        if item.startswith('~') or os.path.isabs(item) or item_path.is_absolute() or '..' in item_path.parts:
            raise ValueError("board_amend.yaml apply[%d] '%s' escapes amend_dir" % (idx, item))
        resolved_item = (amend_root / item_path).resolve(strict=False)
        try:
            resolved_item.relative_to(amend_root)
        except ValueError:
            raise ValueError("board_amend.yaml apply[%d] '%s' escapes amend_dir" % (idx, item))
        if resolved_item == amend_root or not resolved_item.is_file():
            raise ValueError("board_amend.yaml apply[%d] '%s' is not a file inside amend_dir" % (idx, item))
        if resolved_item.suffix.lower() in ('.yaml', '.yml'):
            frag = load_fn(resolved_item.read_text(encoding='utf-8'))
            if frag is not None and not isinstance(frag, dict):
                raise ValueError("amend YAML fragment '%s' is not a mapping" % item)
    files = sorted((p for p in amend_root.rglob('*') if p.is_file()), key=lambda p: str(p).casefold())
    listing = ''.join(
        '%s:%s%s' % (
            p.relative_to(amend_root).as_posix(),
            hashlib.sha256(p.read_bytes()).hexdigest(),
            os.linesep,
        )
        for p in files
    )
    return hashlib.sha256(listing.encode('utf-8')).hexdigest()


try:
    load_fn = load_pyyaml if yaml is not None else load_ruamel
    with open(sys.argv[1], encoding='utf-8') as stream:
        text = stream.read()
    data = load_fn(text)
    if not isinstance(data, dict):
        raise ValueError('the document is not a mapping')
    fields = {key: data[key] for key in ('version', 'board', 'chip') if key in data}
    peripherals = data.get('peripherals') or {}
    if not isinstance(peripherals, dict):
        raise ValueError("'peripherals' is not a mapping")
    fields['peripherals'] = {}
    for name in ('adc_battery_voltage', 'adc_battery_charge'):
        if name in peripherals:
            entry = peripherals[name]
            if isinstance(entry, dict):
                entry = {key: entry[key] for key in ('type', 'role') if key in entry}
            fields['peripherals'][name] = entry
    if len(sys.argv) > 2 and sys.argv[2]:
        fields['amend_hash'] = verify_and_hash_amend_dir(sys.argv[2], load_fn)
    sys.stdout.write(json.dumps(fields, default=repr, allow_nan=False))
except Exception as error:
    sys.stderr.write('%s: %s' % ('PyYAML' if yaml is not None else 'ruamel.yaml', error))
    sys.exit(1)
]=])
# Sets out_var to "<JSON type>=<value>" for the reader's field at the given path, or to "".
function(rodak_metadata_field json out_var)
    string(JSON _type ERROR_VARIABLE _type_err TYPE "${json}" ${ARGN})
    if(_type_err)
        set(${out_var} "" PARENT_SCOPE)
        return()
    endif()
    string(JSON _value GET "${json}" ${ARGN})
    set(${out_var} "${_type}=${_value}" PARENT_SCOPE)
endfunction()
set(rodak_gate_subject "board '${RODAKOS_BOARD}'")
if(NOT rodak_selected_product_json STREQUAL "")
    set(rodak_gate_subject "product '${RODAKOS_PRODUCT}' on board '${RODAKOS_BOARD}'")
endif()

# Every enabled Stage A feature must have resolved its own modules, besides the mandatory core.
set(_rodak_required_when_enabled
    ":rodakos_core|rodakos_cloud|rodak_ota_state|rodakos_hal_boards|esp_board_manager|main"
    "iot_kit:rodakos_iot_kit"
    "storage:rodakos_storage"
    "usb_msc:rodakos_usb_msc"
    "jpeg_alloc:rodakos_jpeg_alloc"
    "ui:rodakos_ui|rodakos_fonts|lvgl__lvgl|espressif__esp_lvgl_port"
    "appearance:rodak_appearance"
    "motion:rodakos_ui"
    "audio:rodakos_audio"
    "voice:rodakos_voice"
    "camera:rodakos_camera|quirc"
    "rtc:rodakos_rtc|esp_peer"
    "apps:rodakos_apps"
    "miniapp:rodakos_miniapp"
)
set(_rodak_required_features "")
foreach(_rule IN LISTS _rodak_required_when_enabled)
    if(NOT _rule MATCHES "^([a-z_]*):([^:;]+)$")
        message(FATAL_ERROR "Malformed Stage A required-component rule '${_rule}'")
    endif()
    set(_rule_feat "${CMAKE_MATCH_1}")
    string(REPLACE "|" ";" _required_parts "${CMAKE_MATCH_2}")
    list(APPEND _rodak_required_features "${_rule_feat}")
    if(_rule_feat STREQUAL "" OR _rule_feat IN_LIST RODAKOS_FEATURES)
        foreach(_required_comp IN LISTS _required_parts)
            if(NOT _required_comp IN_LIST rodak_build_components)
                message(FATAL_ERROR
                    "Post-project violation on ${rodak_gate_subject}: feature '${_rule_feat}' "
                    "did not resolve required component '${_required_comp}' into BUILD_COMPONENTS")
            endif()
        endforeach()
    endif()
endforeach()
foreach(_rodak_feat IN LISTS RODAKOS_FEATURES)
    if(NOT _rodak_feat IN_LIST _rodak_required_features)
        message(FATAL_ERROR "Stage A feature '${_rodak_feat}' has no required-component rule")
    endif()
endforeach()

# Stage B symbols exist only when their owning component was resolved, so a symbol of an absent
# component (CJK without rodakos_ui) is stale, and a present component must have resolved the
# listed symbols. CONFIG_RODAKOS_BATTERY_ADC is absent whenever Board Manager ADC is off.
set(_rodak_kconfig_owners
    "CONFIG_RODAKOS_IOT_:rodakos_iot_kit:CONFIG_RODAKOS_IOT_DRIVER_AHT20|CONFIG_RODAKOS_IOT_DRIVER_SHT3X|CONFIG_RODAKOS_IOT_DRIVER_RELAY|CONFIG_RODAKOS_IOT_DRIVER_SSD1306|CONFIG_RODAKOS_IOT_ACTUATOR_HUB|CONFIG_RODAKOS_IOT_STATUS_LED"
    "CONFIG_RODAKOS_STORAGE_:rodakos_storage:CONFIG_RODAKOS_STORAGE_OTA_SD_RECOVERY|CONFIG_RODAKOS_STORAGE_WEB_FILES"
    "CONFIG_RODAKOS_UI_:rodakos_ui:CONFIG_RODAKOS_UI_CJK_FONT|CONFIG_RODAKOS_UI_LUNAR_FONT|CONFIG_RODAKOS_UI_BOOT_LOGO_FONT|CONFIG_RODAKOS_UI_ICON_FONT|CONFIG_RODAKOS_UI_LARGE_ICON_FONT"
    "CONFIG_RODAKOS_AUDIO_:rodakos_audio:CONFIG_RODAKOS_AUDIO_MUSIC_PLAYER|CONFIG_RODAKOS_AUDIO_RECORDER"
    "CONFIG_RODAKOS_CAMERA_:rodakos_camera:CONFIG_RODAKOS_CAMERA_SETUP_QR|CONFIG_RODAKOS_CAMERA_CALIBRATION"
    "CONFIG_RODAKOS_BATTERY_:rodakos_core:"
    "CONFIG_RODAKOS_CLOUD_:rodakos_cloud:CONFIG_RODAKOS_CLOUD_LAN_ONBOARDING|CONFIG_RODAKOS_CLOUD_SERIAL_PROVISIONING"
    "CONFIG_RODAKOS_WAKE_:rodakos_voice:CONFIG_RODAKOS_WAKE_AEC|CONFIG_RODAKOS_WAKE_AGC|CONFIG_RODAKOS_WAKE_CHIME"
    "CONFIG_RODAKOS_VOICE_:rodakos_voice:CONFIG_RODAKOS_VOICE_LOCAL_WAKE|CONFIG_RODAKOS_VOICE_DIAGNOSTICS|CONFIG_RODAKOS_VOICE_DUAL_MIC_DUCK"
    "CONFIG_RODAKOS_APP_:rodakos_apps:CONFIG_RODAKOS_APP_ASSISTANT|CONFIG_RODAKOS_APP_CALENDAR|CONFIG_RODAKOS_APP_CAMERA|CONFIG_RODAKOS_APP_CLOCK|CONFIG_RODAKOS_APP_FILES|CONFIG_RODAKOS_APP_GYRO|CONFIG_RODAKOS_APP_MESSAGES|CONFIG_RODAKOS_APP_MUSIC|CONFIG_RODAKOS_APP_PHOTOS|CONFIG_RODAKOS_APP_RECORDER|CONFIG_RODAKOS_APP_SMART|CONFIG_RODAKOS_APP_SYSTEM_INFO|CONFIG_RODAKOS_APP_THEMES|CONFIG_RODAKOS_APP_WOL"
    "CONFIG_ESP_BOARD_PERIPH_ADC_SUPPORT:esp_board_manager:CONFIG_ESP_BOARD_PERIPH_ADC_SUPPORT"
)
set(_rodak_owned_configs "")
foreach(_rule IN LISTS _rodak_kconfig_owners)
    if(NOT _rule MATCHES "^(CONFIG_[A-Z0-9_]+):([a-z0-9_]+):([^:;]*)$")
        message(FATAL_ERROR "Malformed Stage B Kconfig owner rule '${_rule}'")
    endif()
    set(_owner_prefix "${CMAKE_MATCH_1}")
    set(_owner_comp "${CMAKE_MATCH_2}")
    string(REPLACE "|" ";" _owner_symbols "${CMAKE_MATCH_3}")
    foreach(_symbol IN LISTS rodak_resolved_configs)
        string(FIND "${_symbol}" "${_owner_prefix}" _owner_at)
        if(_owner_at EQUAL 0)
            list(APPEND _rodak_owned_configs "${_symbol}")
        endif()
    endforeach()
    if(_owner_comp IN_LIST rodak_build_components)
        foreach(_symbol IN LISTS _owner_symbols)
            if(NOT _symbol IN_LIST rodak_resolved_configs)
                message(FATAL_ERROR
                    "Post-project violation on ${rodak_gate_subject}: component '${_owner_comp}' "
                    "is built but '${_symbol}' is not in the resolved sdkconfig")
            endif()
        endforeach()
    else()
        foreach(_symbol IN LISTS rodak_resolved_configs)
            string(FIND "${_symbol}" "${_owner_prefix}" _owner_at)
            if(_owner_at EQUAL 0)
                message(FATAL_ERROR
                    "Post-project violation on ${rodak_gate_subject}: '${_symbol}' is resolved "
                    "but its component '${_owner_comp}' is not in BUILD_COMPONENTS")
            endif()
        endforeach()
    endif()
endforeach()
foreach(_symbol IN LISTS rodak_resolved_configs)
    if(NOT _symbol IN_LIST _rodak_owned_configs)
        message(FATAL_ERROR "Resolved '${_symbol}' has no Stage B Kconfig owner rule")
    endif()
endforeach()
# With Board Manager ADC on, the battery leaf is visible and must have been resolved either way.
if("${rodak_resolved_CONFIG_ESP_BOARD_PERIPH_ADC_SUPPORT}" STREQUAL "y"
        AND NOT "CONFIG_RODAKOS_BATTERY_ADC" IN_LIST rodak_resolved_configs)
    message(FATAL_ERROR
        "Post-project violation on ${rodak_gate_subject}: Board Manager ADC is on but "
        "CONFIG_RODAKOS_BATTERY_ADC is not in the resolved sdkconfig")
endif()
if("${rodak_resolved_CONFIG_RODAKOS_BATTERY_ADC}" STREQUAL "y"
        AND NOT "${rodak_resolved_CONFIG_ESP_BOARD_PERIPH_ADC_SUPPORT}" STREQUAL "y")
    message(FATAL_ERROR
        "Post-project violation on ${rodak_gate_subject}: CONFIG_RODAKOS_BATTERY_ADC is resolved "
        "on without CONFIG_ESP_BOARD_PERIPH_ADC_SUPPORT")
endif()
# ESP-IDF releases before 6.0.3 leak heap on every TLS handshake (and reject bundle-anchored chains
# once system time is set) when cross-signed certificate bundle verification is enabled.
if(DEFINED IDF_VERSION_MAJOR AND DEFINED IDF_VERSION_MINOR AND DEFINED IDF_VERSION_PATCH)
    set(_rodak_idf_version "${IDF_VERSION_MAJOR}.${IDF_VERSION_MINOR}.${IDF_VERSION_PATCH}")
    if("${rodak_sdk_CONFIG_MBEDTLS_CERTIFICATE_BUNDLE_CROSS_SIGNED_VERIFY}" STREQUAL "y"
            AND _rodak_idf_version VERSION_LESS "6.0.3")
        message(FATAL_ERROR
            "Post-project violation on ${rodak_gate_subject}: "
            "CONFIG_MBEDTLS_CERTIFICATE_BUNDLE_CROSS_SIGNED_VERIFY=y requires ESP-IDF v6.0.3 or "
            "later (current v${_rodak_idf_version}); earlier releases leak heap on every TLS handshake")
    endif()
endif()

# The capabilities the firmware will claim. Products declare them, with the same defaults as
# tools/generate_product_compose.py; the other recipes claim what their fixed spec claims.
set(rodak_capability_keys
    status_led temp_humidity_sensor board_buttons compact_display battery relay_actuator
    sd_storage audio_output motion_sensor)
set(rodak_claimed_capabilities "")
file(READ "${rodak_selected_board_json}" _rodak_gate_board_text)
string(JSON rodak_claim_profile ERROR_VARIABLE _rodak_profile_err GET "${_rodak_gate_board_text}" "profile")
if(_rodak_profile_err)
    set(rodak_claim_profile "headless-aiot")
endif()
if(NOT rodak_selected_product_json STREQUAL "")
    foreach(_cap IN LISTS rodak_capability_keys)
        set(_cap_on OFF)
        if(_cap STREQUAL "board_buttons")
            set(_cap_on ON)
        elseif((_cap STREQUAL "status_led" OR _cap STREQUAL "temp_humidity_sensor")
                AND "iot_kit" IN_LIST RODAKOS_FEATURES)
            set(_cap_on ON)
        endif()
        string(JSON _cap_type ERROR_VARIABLE _cap_err TYPE "${_rodak_pj_text}" "capabilities" "${_cap}")
        if(NOT _cap_err)
            if(NOT _cap_type STREQUAL "BOOLEAN")
                message(FATAL_ERROR
                    "Product '${RODAKOS_PRODUCT}' capability '${_cap}' must be a JSON boolean, got ${_cap_type}")
            endif()
            string(JSON _cap_on GET "${_rodak_pj_text}" "capabilities" "${_cap}")
        endif()
        if(_cap_on)
            list(APPEND rodak_claimed_capabilities "${_cap}")
        endif()
    endforeach()
    string(JSON _rodak_pj_profile ERROR_VARIABLE _rodak_pj_profile_err GET "${_rodak_pj_text}" "profile")
    if(NOT _rodak_pj_profile_err AND NOT _rodak_pj_profile STREQUAL "")
        set(rodak_claim_profile "${_rodak_pj_profile}")
    endif()
elseif(rodak_is_headless)
    # main/headless_runtime.cc kDefaultHeadlessSpec.
    set(rodak_claimed_capabilities status_led temp_humidity_sensor board_buttons)
    set(rodak_claim_profile "headless-aiot")
else()
    # main/main.cc reads the injected BatteryMonitor for the status bar and the cloud.
    set(rodak_claimed_capabilities battery)
endif()

# capability:components:Stage B symbols:any|all. A claimed capability needs every component and
# the symbols resolved to y (all of them, or at least one). An unclaimed capability checks nothing,
# so a product may deliberately resolve a leaf off.
set(_rodak_capability_requirements
    "status_led:rodakos_iot_kit:CONFIG_RODAKOS_IOT_STATUS_LED:all"
    "temp_humidity_sensor:rodakos_iot_kit:CONFIG_RODAKOS_IOT_DRIVER_AHT20|CONFIG_RODAKOS_IOT_DRIVER_SHT3X:any"
    "board_buttons:rodakos_core::all"
    "compact_display:rodakos_ui|rodakos_fonts|lvgl__lvgl::all"
    "battery:rodakos_core:CONFIG_RODAKOS_BATTERY_ADC:all"
    "relay_actuator:rodakos_iot_kit:CONFIG_RODAKOS_IOT_ACTUATOR_HUB|CONFIG_RODAKOS_IOT_DRIVER_RELAY:all"
    "sd_storage:rodakos_storage::all"
    "audio_output:rodakos_audio::all"
    "motion_sensor:rodakos_ui::all"
)
set(_rodak_capability_rule_keys "")
foreach(_rule IN LISTS _rodak_capability_requirements)
    if(NOT _rule MATCHES "^([a-z_]+):([^:;]+):([^:;]*):(any|all)$")
        message(FATAL_ERROR "Malformed product capability rule '${_rule}'")
    endif()
    set(_cap "${CMAKE_MATCH_1}")
    string(REPLACE "|" ";" _cap_comps "${CMAKE_MATCH_2}")
    string(REPLACE "|" ";" _cap_symbols "${CMAKE_MATCH_3}")
    set(_cap_mode "${CMAKE_MATCH_4}")
    if(_cap IN_LIST _rodak_capability_rule_keys)
        message(FATAL_ERROR "Duplicate product capability rule for '${_cap}'")
    endif()
    list(APPEND _rodak_capability_rule_keys "${_cap}")
    if(NOT _cap IN_LIST rodak_claimed_capabilities)
        continue()
    endif()
    foreach(_cap_comp IN LISTS _cap_comps)
        if(NOT _cap_comp IN_LIST rodak_build_components)
            message(FATAL_ERROR
                "Post-project violation on ${rodak_gate_subject}: capability '${_cap}' "
                "requires component '${_cap_comp}' in BUILD_COMPONENTS")
        endif()
    endforeach()
    set(_cap_enabled "")
    foreach(_symbol IN LISTS _cap_symbols)
        if(_symbol IN_LIST rodak_resolved_configs AND "${rodak_resolved_${_symbol}}" STREQUAL "y")
            list(APPEND _cap_enabled "${_symbol}")
        elseif(_cap_mode STREQUAL "all")
            message(FATAL_ERROR
                "Post-project violation on ${rodak_gate_subject}: capability '${_cap}' "
                "requires resolved ${_symbol}=y")
        endif()
    endforeach()
    if(_cap_mode STREQUAL "any" AND NOT _cap_enabled)
        string(REPLACE ";" " or " _cap_symbol_text "${_cap_symbols}")
        message(FATAL_ERROR
            "Post-project violation on ${rodak_gate_subject}: capability '${_cap}' "
            "requires at least one resolved ${_cap_symbol_text}=y")
    endif()
endforeach()
foreach(_cap IN LISTS rodak_capability_keys)
    if(NOT _cap IN_LIST _rodak_capability_rule_keys)
        message(FATAL_ERROR "Product capability '${_cap}' has no post-project rule")
    endif()
endforeach()
if("motion_sensor" IN_LIST rodak_claimed_capabilities AND NOT "motion" IN_LIST RODAKOS_FEATURES)
    message(FATAL_ERROR
        "Post-project violation on ${rodak_gate_subject}: capability 'motion_sensor' requires "
        "Stage A feature 'motion'")
endif()
# Injected or as the shadow handler's fallback, BatteryMonitor reads the oneshot ADC peripheral named
# adc_battery_voltage (and adc_battery_charge when declared), so generic ADC support proves
# nothing. The metadata Board Manager generated for the resolved gen_bmgr_codes, after
# amendments, must describe this board and declare that peripheral.
if("battery" IN_LIST rodak_claimed_capabilities)
    if(NOT "gen_bmgr_codes" IN_LIST rodak_build_components)
        message(FATAL_ERROR
            "Post-project violation on ${rodak_gate_subject}: capability 'battery' needs the "
            "generated Board Manager component 'gen_bmgr_codes' in BUILD_COMPONENTS")
    endif()
    idf_component_get_property(_rodak_bmgr_dir gen_bmgr_codes COMPONENT_DIR)
    set(_rodak_bmgr_metadata "${_rodak_bmgr_dir}/gen_board_metadata.yaml")
    if(NOT EXISTS "${_rodak_bmgr_metadata}")
        message(FATAL_ERROR
            "Post-project violation on ${rodak_gate_subject}: capability 'battery' needs the "
            "generated Board Manager metadata, '${_rodak_bmgr_metadata}' does not exist")
    endif()
    # generate_board_config.ps1 records the amendment it generated with in .rodakos_amend_hash and
    # pins the same value as RODAKOS_AMEND_HASH, 'none' without one. When a product declares an
    # amend_dir, every file its board_amend.yaml plan applies must stay confined inside amend_dir
    # (no symlinks or parent/absolute escapes) and both records must match the directory hash.
    set(_rodak_expected_amend "")
    set(_rodak_resolved_amend_dir "")
    set(_rodak_pj_amend "")
    if(NOT rodak_selected_product_json STREQUAL "")
        string(JSON _rodak_pj_amend_type ERROR_VARIABLE _rodak_pj_amend_err TYPE "${_rodak_pj_text}" "amend_dir")
        if(NOT _rodak_pj_amend_err)
            if(NOT _rodak_pj_amend_type STREQUAL "STRING")
                message(FATAL_ERROR
                    "Post-project violation on ${rodak_gate_subject}: capability 'battery' requires "
                    "a valid string amend_dir when declared, got ${_rodak_pj_amend_type}")
            endif()
            string(JSON _rodak_pj_amend GET "${_rodak_pj_text}" "amend_dir")
            string(STRIP "${_rodak_pj_amend}" _rodak_pj_amend_stripped)
            if(_rodak_pj_amend_stripped STREQUAL "")
                message(FATAL_ERROR
                    "Post-project violation on ${rodak_gate_subject}: capability 'battery' requires "
                    "a non-empty string amend_dir when declared")
            endif()
            if(IS_ABSOLUTE "${_rodak_pj_amend}")
                set(_rodak_resolved_amend_dir "${_rodak_pj_amend}")
            elseif(EXISTS "${PROJECT_DIR}/${_rodak_pj_amend}")
                set(_rodak_resolved_amend_dir "${PROJECT_DIR}/${_rodak_pj_amend}")
            else()
                set(_rodak_resolved_amend_dir "${rodak_selected_product_dir}/${_rodak_pj_amend}")
            endif()
            if(NOT EXISTS "${_rodak_resolved_amend_dir}/board_amend.yaml")
                message(FATAL_ERROR
                    "Post-project violation on ${rodak_gate_subject}: capability 'battery' amend_dir "
                    "'${_rodak_pj_amend}' is missing board_amend.yaml")
            endif()
        else()
            if(NOT "${RODAKOS_AMEND_HASH}" STREQUAL "none")
                message(FATAL_ERROR
                    "Post-project violation on ${rodak_gate_subject}: product declares no amend_dir, "
                    "but RODAKOS_AMEND_HASH is '${RODAKOS_AMEND_HASH}', not 'none'")
            endif()
            set(_rodak_expected_amend "none")
        endif()
    elseif(DEFINED RODAKOS_AMEND_HASH AND NOT RODAKOS_AMEND_HASH STREQUAL "")
        set(_rodak_expected_amend "${RODAKOS_AMEND_HASH}")
    endif()
    if(NOT _rodak_expected_amend STREQUAL "")
        set(_rodak_bmgr_stamp "")
        if(EXISTS "${_rodak_bmgr_dir}/.rodakos_amend_hash")
            file(READ "${_rodak_bmgr_dir}/.rodakos_amend_hash" _rodak_bmgr_stamp)
            string(STRIP "${_rodak_bmgr_stamp}" _rodak_bmgr_stamp)
        endif()
        if(NOT _rodak_bmgr_stamp STREQUAL _rodak_expected_amend)
            message(FATAL_ERROR
                "Post-project violation on ${rodak_gate_subject}: Board Manager metadata was "
                "generated with amendment '${_rodak_bmgr_stamp}', expected '${_rodak_expected_amend}'")
        endif()
    endif()
    idf_build_get_property(_rodak_bmgr_python PYTHON)
    if(NOT _rodak_bmgr_python)
        message(FATAL_ERROR
            "Post-project violation on ${rodak_gate_subject}: capability 'battery' needs the build "
            "PYTHON to read the Board Manager metadata")
    endif()
    execute_process(
        COMMAND "${_rodak_bmgr_python}" -I -c "${_rodak_bmgr_reader}" "${_rodak_bmgr_metadata}"
                "${_rodak_resolved_amend_dir}"
        RESULT_VARIABLE _rodak_bmgr_result
        OUTPUT_VARIABLE _rodak_bmgr_json
        ERROR_VARIABLE _rodak_bmgr_error)
    if(NOT _rodak_bmgr_result EQUAL 0)
        string(STRIP "${_rodak_bmgr_error}" _rodak_bmgr_error)
        message(FATAL_ERROR
            "Post-project violation on ${rodak_gate_subject}: Board Manager metadata "
            "'${_rodak_bmgr_metadata}' was rejected by '${_rodak_bmgr_python}' "
            "(${_rodak_bmgr_result}): ${_rodak_bmgr_error}")
    endif()
    if(NOT _rodak_resolved_amend_dir STREQUAL "")
        string(JSON _rodak_expected_amend GET "${_rodak_bmgr_json}" "amend_hash")
        if(NOT "${RODAKOS_AMEND_HASH}" STREQUAL "${_rodak_expected_amend}")
            message(FATAL_ERROR
                "Post-project violation on ${rodak_gate_subject}: RODAKOS_AMEND_HASH is "
                "'${RODAKOS_AMEND_HASH}', expected '${_rodak_expected_amend}' for amend_dir "
                "'${_rodak_pj_amend}'")
        endif()
        set(_rodak_bmgr_stamp "")
        if(EXISTS "${_rodak_bmgr_dir}/.rodakos_amend_hash")
            file(READ "${_rodak_bmgr_dir}/.rodakos_amend_hash" _rodak_bmgr_stamp)
            string(STRIP "${_rodak_bmgr_stamp}" _rodak_bmgr_stamp)
        endif()
        if(NOT _rodak_bmgr_stamp STREQUAL _rodak_expected_amend)
            message(FATAL_ERROR
                "Post-project violation on ${rodak_gate_subject}: Board Manager metadata was "
                "generated with amendment '${_rodak_bmgr_stamp}', expected '${_rodak_expected_amend}'")
        endif()
    endif()
    foreach(_rodak_identity IN ITEMS version board chip)
        if(_rodak_identity STREQUAL "version")
            set(_rodak_identity_want "NUMBER=1")
            set(_rodak_identity_text "version=1")
        elseif(_rodak_identity STREQUAL "board")
            set(_rodak_identity_want "STRING=${RODAKOS_BOARD}")
            set(_rodak_identity_text "board=${RODAKOS_BOARD}")
        else()
            set(_rodak_identity_want "STRING=${rodak_selected_target}")
            set(_rodak_identity_text "chip=${rodak_selected_target}")
        endif()
        rodak_metadata_field("${_rodak_bmgr_json}" _rodak_identity_got "${_rodak_identity}")
        if(NOT _rodak_identity_got STREQUAL _rodak_identity_want)
            message(FATAL_ERROR
                "Post-project violation on ${rodak_gate_subject}: Board Manager metadata "
                "'${_rodak_bmgr_metadata}' does not declare '${_rodak_identity_text}'")
        endif()
    endforeach()
    foreach(_periph IN ITEMS adc_battery_voltage adc_battery_charge)
        rodak_metadata_field("${_rodak_bmgr_json}" _rodak_periph_got peripherals "${_periph}")
        if(_periph STREQUAL "adc_battery_charge" AND _rodak_periph_got STREQUAL "")
            continue()
        endif()
        if(_rodak_periph_got STREQUAL "")
            message(FATAL_ERROR
                "Post-project violation on ${rodak_gate_subject}: capability 'battery' needs "
                "Board Manager peripheral '${_periph}' as a oneshot ADC, metadata lacks 'periph=${_periph}'")
        endif()
        foreach(_rodak_periph_field IN ITEMS "type=adc" "role=oneshot")
            string(REPLACE "=" ";" _rodak_periph_pair "${_rodak_periph_field}")
            list(GET _rodak_periph_pair 0 _rodak_periph_key)
            list(GET _rodak_periph_pair 1 _rodak_periph_value)
            rodak_metadata_field("${_rodak_bmgr_json}" _rodak_periph_got peripherals "${_periph}"
                "${_rodak_periph_key}")
            if(NOT _rodak_periph_got STREQUAL "STRING=${_rodak_periph_value}")
                message(FATAL_ERROR
                    "Post-project violation on ${rodak_gate_subject}: capability 'battery' needs "
                    "Board Manager peripheral '${_periph}' as a oneshot ADC, metadata lacks "
                    "'${_periph}.${_rodak_periph_field}'")
            endif()
        endforeach()
    endforeach()
    # Every battery check above has passed. Only a declarative product's Standard runtime builds
    # its BatteryMonitor; BigSmart's main.cc injects its own, and an unclaimed recipe keeps no
    # monitor object, guard or ADC read even when Board Manager ADC and the leaf resolve on.
    if(NOT rodak_selected_product_json STREQUAL "")
        idf_component_get_property(_rodak_main_lib main COMPONENT_LIB)
        target_compile_definitions(${_rodak_main_lib} PRIVATE RODAK_STANDARD_BATTERY_PROVIDER=1)
    endif()
endif()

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

idf_build_get_property(rodak_patch_python PYTHON)
if(rodak_sdk_CONFIG_SPIRAM_MALLOC_RESERVE_INTERNAL GREATER 0)
    idf_build_get_property(_dma_elf EXECUTABLE)
    set(_dma_guard "${PROJECT_DIR}/tools/check_dma_reserve.py")
    set_property(TARGET ${_dma_elf} APPEND PROPERTY LINK_DEPENDS
        "${_dma_guard}" "${PROJECT_DIR}/tools/ld_cref.py")
    add_custom_command(TARGET ${_dma_elf} POST_BUILD
        COMMAND "${rodak_patch_python}" "${_dma_guard}" "${CMAKE_BINARY_DIR}/${PROJECT_NAME}.map"
        COMMENT "Check for duplicate internal DMA pool reservations"
        VERBATIM
    )
endif()
if("audio" IN_LIST RODAKOS_FEATURES)
    include(cmake/codec_volume_patch.cmake)
endif()
include(cmake/mqtt_event_patch.cmake)
if("voice" IN_LIST RODAKOS_FEATURES OR "espressif__esp_websocket_client" IN_LIST rodak_build_components)
    include(cmake/websocket_redirect_patch.cmake)
endif()
if("ui" IN_LIST RODAKOS_FEATURES)
    include(cmake/lodepng_patch.cmake)
endif()
include(cmake/cjson_patch.cmake)
if("jpeg_alloc" IN_LIST RODAKOS_FEATURES)
    include(cmake/screen_jpeg_allocator.cmake)
endif()
if("camera" IN_LIST RODAKOS_FEATURES)
    include(cmake/camera_teardown_patch.cmake)
    include(cmake/camera_teardown_diagnostics.cmake)
    include(cmake/dvp_deinit_patch.cmake)
    include(cmake/dvp_rcc_patch.cmake)
endif()
if(NOT rodak_is_headless AND IDF_TARGET STREQUAL "esp32s3")
    include(cmake/aes_dma_cleanup_patch.cmake)
endif()
if("ui" IN_LIST RODAKOS_FEATURES)
    idf_component_get_property(rodak_lvgl_dir lvgl__lvgl COMPONENT_DIR)
    idf_component_get_property(rodak_lvgl_target lvgl__lvgl COMPONENT_LIB)
    rodak_apply_lodepng_patch(${rodak_lvgl_target} "${rodak_lvgl_dir}" "${PROJECT_DIR}" "${rodak_patch_python}")
endif()
idf_component_get_property(rodak_cjson_dir espressif__cjson COMPONENT_DIR)
idf_component_get_property(rodak_cjson_target espressif__cjson COMPONENT_LIB)
# rodak_appearance compiles the tracked copy directly, so it must carry the same overlay.
rodak_apply_cjson_patch(${rodak_cjson_target} "${rodak_cjson_dir}" "${PROJECT_DIR}" "${rodak_patch_python}"
    VENDORED "${PROJECT_DIR}/third_party/cjson/cJSON.c" ${rodak_cjson_lock_args})
if("ui" IN_LIST RODAKOS_FEATURES)
    # LVGL's default assert handler is `while(1);`, which freezes the UI task forever. The header
    # makes a remaining LVGL assert trap, so it ends in a panic and a reboot with a backtrace.
    target_compile_definitions(${rodak_lvgl_target} PRIVATE
        "LV_ASSERT_HANDLER_INCLUDE=\"${PROJECT_DIR}/cmake/lvgl_assert/rodak_lvgl_assert.h\"")
    if("${rodak_sdk_CONFIG_LV_USE_TJPGD}" STREQUAL "y")
        include(cmake/rom_tjpgd_guard.cmake)
        rodak_register_rom_tjpgd_guard("${PROJECT_DIR}" "${rodak_patch_python}")
    endif()
endif()
