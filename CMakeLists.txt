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

if(NOT DEFINED IDF_TARGET OR IDF_TARGET STREQUAL "")
    set(IDF_TARGET "${rodak_selected_target}" CACHE STRING "IDF Build Target")
endif()

if(DEFINED RODAKOS_DEPENDENCIES_LOCK AND NOT RODAKOS_DEPENDENCIES_LOCK STREQUAL "")
    set(DEPENDENCIES_LOCK "${RODAKOS_DEPENDENCIES_LOCK}")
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
elseif(rodak_is_headless)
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
    "ui:lvgl__lvgl|espressif__esp_lvgl_port|rodakos_ui|rodak_appearance|rodakos_fonts"
    "appearance:rodak_appearance"
    "jpeg_alloc:espressif__esp_new_jpeg|rodakos_jpeg_alloc"
    "voice:espressif__esp-sr|rodakos_voice"
    "camera:espressif__esp_video|rodakos_camera|quirc"
    "rtc:esp_peer|espressif__esp_libsrtp|rodakos_rtc"
    "usb_msc:espressif__esp_tinyusb|espressif__tinyusb|rodakos_usb_msc"
    "apps:rodakos_apps"
    "audio|voice|camera:rodakos_audio"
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
    foreach(_name IN LISTS CONFIGS_LIST)
        if(_name MATCHES "^CONFIG_(RODAKOS_[A-Z0-9_]+|ESP_BOARD_PERIPH_ADC_SUPPORT)$")
            list(APPEND _names "${_name}")
            set(rodak_resolved_${_name} "${${_name}}" PARENT_SCOPE)
        endif()
    endforeach()
    set(${out_names} "${_names}" PARENT_SCOPE)
endfunction()
rodak_load_resolved_sdkconfig("${rodak_sdkconfig_cmake}" rodak_resolved_configs)

# The hashes generate_board_config.ps1 Get-AmendDirectoryHash can give a product's amend_dir:
# every file under it, sorted by full path, as "<relative '/' name>:<lowercase file SHA-256>"
# lines each ended by Environment.NewLine, then SHA-256 of that UTF-8 text. The newline and
# Sort-Object's culture-aware order depend on the host running the script. PowerShell 7 with ICU
# ranks '_' < '-' < '.' < separator before digits and letters; Windows PowerShell 5.1 (NLS)
# ignores '-' and ranks '.' < separator < '_'; .NET invariant globalization compares upper-cased
# ordinals with '\' (Windows) or '/' as separator. All are case-insensitive. Each order is paired
# with the NewLine of the hosts that sort that way: CRLF on Windows, LF elsewhere, either for ICU.
# Every candidate is computed from the directory's current bytes, so another directory cannot
# match any of them.
function(rodak_amend_directory_hashes repo_root raw_dir out_var)
    if(IS_ABSOLUTE "${raw_dir}")
        set(_dir "${raw_dir}")
    else()
        set(_dir "${repo_root}/${raw_dir}")
    endif()
    if(NOT IS_DIRECTORY "${_dir}" OR NOT EXISTS "${_dir}/board_amend.yaml"
            OR IS_DIRECTORY "${_dir}/board_amend.yaml")
        message(FATAL_ERROR
            "Product amend_dir '${raw_dir}' is not a Board Manager amendment directory with "
            "board_amend.yaml ('${_dir}')")
    endif()
    file(GLOB_RECURSE _files LIST_DIRECTORIES false RELATIVE "${_dir}" "${_dir}/*")
    set(_orders icu nls inv_win inv_posix)
    foreach(_order IN LISTS _orders)
        set(_${_order}_keys "")
        set(_${_order}_entries "")
    endforeach()
    foreach(_rel IN LISTS _files)
        # A leading '.' is hidden from Get-ChildItem on Linux but not on Windows.
        if(NOT _rel MATCHES "^[A-Za-z0-9_-][A-Za-z0-9_.-]*(/[A-Za-z0-9_-][A-Za-z0-9_.-]*)*$")
            message(FATAL_ERROR
                "Product amend_dir '${raw_dir}' holds '${_rel}'; only [A-Za-z0-9_.-] names not "
                "starting with '.' have a known generate_board_config.ps1 hash")
        endif()
        file(SHA256 "${_dir}/${_rel}" _file_hash)
        # Stand-ins keep each collation's order under CMake's byte-wise list(SORT).
        string(TOLOWER "${_rel}" _icu_key)
        string(REPLACE "_" "(" _icu_key "${_icu_key}")
        string(REPLACE "-" ")" _icu_key "${_icu_key}")
        string(REPLACE "." "*" _icu_key "${_icu_key}")
        string(REPLACE "/" "+" _icu_key "${_icu_key}")
        string(TOLOWER "${_rel}" _nls_key)
        string(REPLACE "-" "" _nls_key "${_nls_key}")
        string(REPLACE "." "(" _nls_key "${_nls_key}")
        string(REPLACE "/" ")" _nls_key "${_nls_key}")
        string(REPLACE "_" "*" _nls_key "${_nls_key}")
        string(TOUPPER "${_rel}" _inv_posix_key)
        # '^' sorts between 'Z' and '_' as '\' does.
        string(REPLACE "/" "^" _inv_win_key "${_inv_posix_key}")
        foreach(_order IN LISTS _orders)
            list(APPEND _${_order}_keys "${_${_order}_key}")
            list(APPEND _${_order}_entries "${_${_order}_key} ${_rel}:${_file_hash}")
        endforeach()
    endforeach()
    set(_hashes "")
    foreach(_order IN LISTS _orders)
        # Equal keys leave the order to tie-breaks this model does not reproduce.
        set(_keys ${_${_order}_keys})
        list(LENGTH _keys _key_count)
        list(REMOVE_DUPLICATES _keys)
        list(LENGTH _keys _unique_count)
        if(NOT _key_count EQUAL _unique_count)
            continue()
        endif()
        set(_entries ${_${_order}_entries})
        list(SORT _entries)
        set(_newlines "\r\n")
        if(_order STREQUAL "icu")
            set(_newlines "\r\n" "\n")
        elseif(_order STREQUAL "inv_posix")
            set(_newlines "\n")
        endif()
        foreach(_newline IN LISTS _newlines)
            set(_text "")
            foreach(_entry IN LISTS _entries)
                string(REGEX REPLACE "^[^ ]* " "" _line "${_entry}")
                string(APPEND _text "${_line}${_newline}")
            endforeach()
            string(SHA256 _hash "${_text}")
            list(APPEND _hashes "${_hash}")
        endforeach()
    endforeach()
    list(REMOVE_DUPLICATES _hashes)
    if(NOT _hashes)
        message(FATAL_ERROR
            "Product amend_dir '${raw_dir}' has file names whose generate_board_config.ps1 hash "
            "order is ambiguous")
    endif()
    set(${out_var} "${_hashes}" PARENT_SCOPE)
endfunction()

# Reads gen_board_metadata.yaml in the exact block form BoardMetadataGenerator writes and returns
# version=, board=, chip=, periph=<name>, <name>.type= and <name>.role= records. Anything YAML
# could read differently fails: a repeated key at any level (YAML keeps the last), tabs, comments,
# anchors, quoted or explicit keys, multi-line or flow scalars, and other indentation.
function(rodak_read_board_metadata path out_var)
    # file(READ) already turns CRLF, as Windows writes the file, into LF; a lone CR is a YAML
    # line break this reader would not see.
    file(READ "${path}" _text)
    string(ASCII 13 _cr)
    string(FIND "${_text}" "${_cr}" _cr_at)
    string(REGEX MATCH "[^\n -~]" _bad_char "${_text}")
    string(FIND "${_text}" "\\" _backslash_at)
    if(NOT _cr_at EQUAL -1 OR NOT _bad_char STREQUAL "" OR NOT _backslash_at EQUAL -1)
        message(FATAL_ERROR
            "Board Manager metadata '${path}' holds a character outside printable ASCII lines, or a '\\'")
    endif()
    # ';' would split a line, and '[' ']' or a trailing '\\' would join lines, in a CMake list.
    string(REPLACE ";" "<semicolon>" _text "${_text}")
    string(REPLACE "[" "<" _text "${_text}")
    string(REPLACE "]" ">" _text "${_text}")
    string(REPLACE "\n" ";" _lines "${_text}")
    set(_fields "")
    set(_seen "")
    set(_stack_keys "")
    set(_stack_indents "")
    set(_stack_kinds "")
    set(_line_no 0)
    foreach(_line IN LISTS _lines)
        math(EXPR _line_no "${_line_no} + 1")
        if(_line MATCHES "^ *$")
            continue()
        endif()
        if(_line MATCHES "^( *)- (.*)$")
            set(_is_item ON)
            set(_value "${CMAKE_MATCH_2}")
        elseif(_line MATCHES "^( *)([A-Za-z0-9_./-]+):( (.*))?$")
            set(_is_item OFF)
            set(_key "${CMAKE_MATCH_2}")
            set(_value "${CMAKE_MATCH_4}")
        else()
            message(FATAL_ERROR "Board Manager metadata '${path}' line ${_line_no} is not in generated form: '${_line}'")
        endif()
        string(LENGTH "${CMAKE_MATCH_1}" _indent)
        math(EXPR _odd "${_indent} % 2")
        # Pop to the parent: a key's parent is indented 2 less, an indentless item's equally.
        list(LENGTH _stack_indents _depth)
        while(_depth GREATER 0)
            math(EXPR _top "${_depth} - 1")
            list(GET _stack_indents ${_top} _top_indent)
            if(_top_indent LESS _indent OR (_is_item AND _top_indent EQUAL _indent))
                break()
            endif()
            list(REMOVE_AT _stack_keys ${_top})
            list(REMOVE_AT _stack_indents ${_top})
            list(REMOVE_AT _stack_kinds ${_top})
            math(EXPR _depth "${_depth} - 1")
        endwhile()
        set(_parent_ok OFF)
        if(_depth EQUAL 0)
            if(_indent EQUAL 0 AND NOT _is_item)
                set(_parent_ok ON)
            endif()
        else()
            math(EXPR _top "${_depth} - 1")
            list(GET _stack_indents ${_top} _top_indent)
            list(GET _stack_kinds ${_top} _top_kind)
            set(_want_kind "map")
            set(_want_indent "${_indent}")
            if(_is_item)
                set(_want_kind "seq")
            else()
                math(EXPR _want_indent "${_indent} - 2")
            endif()
            if(_odd EQUAL 0 AND _top_indent EQUAL _want_indent
                    AND (_top_kind STREQUAL "open" OR _top_kind STREQUAL _want_kind))
                set(_parent_ok ON)
                list(REMOVE_AT _stack_kinds ${_top})
                list(INSERT _stack_kinds ${_top} "${_want_kind}")
            endif()
        endif()
        if(NOT _parent_ok)
            message(FATAL_ERROR "Board Manager metadata '${path}' line ${_line_no} is not in generated form: '${_line}'")
        endif()
        # Only single-line scalars: plain, single-quoted, or a closed flow list of plain words.
        set(_identity OFF)
        if(NOT _is_item AND _depth EQUAL 0 AND _key MATCHES "^(version|board|chip)$")
            set(_identity ON)
        endif()
        # A bracket argument keeps the literal '${}' of override_path values such as ${BOARD_PATH}.
        if(NOT _value STREQUAL "" AND NOT _identity
                AND NOT _value MATCHES [=[^(-?[0-9][0-9.]*|[A-Za-z0-9_$][A-Za-z0-9_${}./+-]*|'[^']*'|<[A-Za-z0-9_., -]*>)$]=])
            message(FATAL_ERROR "Board Manager metadata '${path}' line ${_line_no} is not in generated form: '${_line}'")
        endif()
        if(_is_item)
            if(_value STREQUAL "")
                message(FATAL_ERROR "Board Manager metadata '${path}' line ${_line_no} is not in generated form: '${_line}'")
            endif()
            continue()
        endif()
        if(_depth EQUAL 0 AND NOT _key MATCHES "^(version|board|chip|devices|peripherals)$")
            message(FATAL_ERROR "Board Manager metadata '${path}' line ${_line_no} has unknown top-level key '${_key}'")
        endif()
        string(JOIN ":" _path ${_stack_keys} "${_key}")
        if(_path IN_LIST _seen)
            message(FATAL_ERROR
                "Board Manager metadata '${path}' line ${_line_no} repeats '${_path}', which YAML "
                "would read as its last value")
        endif()
        list(APPEND _seen "${_path}")
        if(_value STREQUAL "")
            list(APPEND _stack_keys "${_key}")
            list(APPEND _stack_indents "${_indent}")
            list(APPEND _stack_kinds "open")
        endif()
        if(_identity)
            if(NOT _value STREQUAL "")
                list(APPEND _fields "${_key}=${_value}")
            endif()
        elseif(_path MATCHES "^peripherals:([^:]+)$")
            list(APPEND _fields "periph=${CMAKE_MATCH_1}")
        elseif(_path MATCHES "^peripherals:([^:]+):(type|role)$" AND NOT _value STREQUAL "")
            list(APPEND _fields "${CMAKE_MATCH_1}.${CMAKE_MATCH_2}=${_value}")
        endif()
    endforeach()
    set(${out_var} "${_fields}" PARENT_SCOPE)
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
    "CONFIG_RODAKOS_IOT_:rodakos_iot_kit:CONFIG_RODAKOS_IOT_DRIVER_AHT20|CONFIG_RODAKOS_IOT_DRIVER_SHT3X|CONFIG_RODAKOS_IOT_DRIVER_RELAY"
    "CONFIG_RODAKOS_UI_:rodakos_ui:CONFIG_RODAKOS_UI_CJK_FONT"
    "CONFIG_RODAKOS_BATTERY_:rodakos_core:"
    "CONFIG_RODAKOS_WAKE_:rodakos_voice:"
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

# The capabilities the firmware will claim. Products declare them, with the same defaults as
# tools/generate_product_compose.py; the other recipes claim what their fixed spec claims.
set(rodak_capability_keys
    status_led temp_humidity_sensor board_buttons compact_display battery relay_actuator)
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
    "status_led:rodakos_iot_kit::all"
    "temp_humidity_sensor:rodakos_iot_kit:CONFIG_RODAKOS_IOT_DRIVER_AHT20|CONFIG_RODAKOS_IOT_DRIVER_SHT3X:any"
    "board_buttons:rodakos_core::all"
    "compact_display:rodakos_ui|rodakos_fonts|lvgl__lvgl::all"
    "battery:rodakos_core:CONFIG_RODAKOS_BATTERY_ADC:all"
    "relay_actuator:rodakos_iot_kit:CONFIG_RODAKOS_IOT_DRIVER_RELAY:all"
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
# The Standard runtime injects no battery provider, and the shadow handler never falls back to
# BatteryMonitor on a headless-aiot node, so the claim would never reach the wire.
if("battery" IN_LIST rodak_claimed_capabilities AND NOT rodak_selected_product_json STREQUAL ""
        AND rodak_claim_profile STREQUAL "headless-aiot")
    message(FATAL_ERROR
        "Post-project violation on ${rodak_gate_subject}: capability 'battery' has no provider "
        "on profile 'headless-aiot'")
endif()
# Without an injected provider, BatteryMonitor reads the oneshot ADC peripheral named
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
    # generate_board_config.ps1 generates with the product's amend_dir unless -Amend replaces it,
    # then writes the hash of the directory it used to .rodakos_amend_hash and RODAKOS_AMEND_HASH.
    # Those two only agree with each other, so the expected hash is recomputed here from the
    # manifest's amend_dir and its current bytes, the way the script's Get-AmendDirectoryHash does.
    set(_rodak_expected_amend "")
    if(NOT rodak_selected_product_json STREQUAL "")
        string(JSON _rodak_pj_amend_type ERROR_VARIABLE _rodak_pj_amend_err TYPE "${_rodak_pj_text}" "amend_dir")
        set(_rodak_pj_amend "")
        if(NOT _rodak_pj_amend_err AND NOT _rodak_pj_amend_type STREQUAL "NULL")
            if(NOT _rodak_pj_amend_type STREQUAL "STRING")
                message(FATAL_ERROR
                    "Product '${RODAKOS_PRODUCT}' amend_dir must be a JSON string, got ${_rodak_pj_amend_type}")
            endif()
            string(JSON _rodak_pj_amend GET "${_rodak_pj_text}" "amend_dir")
        endif()
        # The script treats a blank amend_dir as none and uses any other value verbatim.
        string(STRIP "${_rodak_pj_amend}" _rodak_pj_amend_stripped)
        if(NOT _rodak_pj_amend STREQUAL _rodak_pj_amend_stripped AND NOT _rodak_pj_amend_stripped STREQUAL "")
            message(FATAL_ERROR
                "Product '${RODAKOS_PRODUCT}' amend_dir '${_rodak_pj_amend}' has surrounding whitespace")
        endif()
        if(_rodak_pj_amend_stripped STREQUAL "")
            set(_rodak_expected_amend "none")
        elseif(NOT DEFINED RODAKOS_AMEND_HASH OR RODAKOS_AMEND_HASH STREQUAL ""
                OR RODAKOS_AMEND_HASH STREQUAL "none")
            message(FATAL_ERROR
                "Post-project violation on ${rodak_gate_subject}: capability 'battery' cannot tell "
                "whether amendment '${_rodak_pj_amend}' generated the Board Manager metadata "
                "(RODAKOS_AMEND_HASH='${RODAKOS_AMEND_HASH}')")
        else()
            rodak_amend_directory_hashes("${CMAKE_CURRENT_LIST_DIR}" "${_rodak_pj_amend}"
                _rodak_amend_candidates)
            if(NOT RODAKOS_AMEND_HASH IN_LIST _rodak_amend_candidates)
                string(REPLACE ";" "' or '" _rodak_amend_candidate_text "${_rodak_amend_candidates}")
                message(FATAL_ERROR
                    "Post-project violation on ${rodak_gate_subject}: product amend_dir "
                    "'${_rodak_pj_amend}' hashes to '${_rodak_amend_candidate_text}', but the Board "
                    "Manager metadata was generated with RODAKOS_AMEND_HASH '${RODAKOS_AMEND_HASH}'")
            endif()
            set(_rodak_expected_amend "${RODAKOS_AMEND_HASH}")
        endif()
    endif()
    if(DEFINED RODAKOS_AMEND_HASH AND NOT RODAKOS_AMEND_HASH STREQUAL "")
        if(NOT _rodak_expected_amend STREQUAL "" AND NOT _rodak_expected_amend STREQUAL RODAKOS_AMEND_HASH)
            message(FATAL_ERROR
                "Post-project violation on ${rodak_gate_subject}: product declares no amend_dir but "
                "RODAKOS_AMEND_HASH is '${RODAKOS_AMEND_HASH}'")
        endif()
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
    rodak_read_board_metadata("${_rodak_bmgr_metadata}" _rodak_bmgr_fields)
    foreach(_expected IN ITEMS "version=1" "board=${RODAKOS_BOARD}" "chip=${rodak_selected_target}")
        if(NOT _expected IN_LIST _rodak_bmgr_fields)
            message(FATAL_ERROR
                "Post-project violation on ${rodak_gate_subject}: Board Manager metadata "
                "'${_rodak_bmgr_metadata}' does not declare '${_expected}'")
        endif()
    endforeach()
    foreach(_periph IN ITEMS adc_battery_voltage adc_battery_charge)
        if(_periph STREQUAL "adc_battery_charge" AND NOT "periph=${_periph}" IN_LIST _rodak_bmgr_fields)
            continue()
        endif()
        foreach(_expected IN ITEMS "periph=${_periph}" "${_periph}.type=adc" "${_periph}.role=oneshot")
            if(NOT _expected IN_LIST _rodak_bmgr_fields)
                message(FATAL_ERROR
                    "Post-project violation on ${rodak_gate_subject}: capability 'battery' needs "
                    "Board Manager peripheral '${_periph}' as a oneshot ADC, metadata lacks '${_expected}'")
            endif()
        endforeach()
    endforeach()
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
endif()
