idf_build_get_property(_rodak_is_headless RODAKOS_HEADLESS)
idf_build_get_property(_rodak_features RODAKOS_FEATURES_CSV)
idf_build_get_property(_rodak_release_tests RODAKOS_RELEASE_TESTS)
idf_build_get_property(_rodak_qemu_smoke RODAKOS_QEMU_SMOKE)
idf_build_get_property(_rodak_qemu_smoke_fault RODAKOS_QEMU_SMOKE_FAULT)
idf_build_get_property(_rodak_product_json RODAKOS_PRODUCT_JSON)
idf_build_get_property(_rodak_product_dir RODAKOS_PRODUCT_DIR)

if(_rodak_is_headless STREQUAL "" OR _rodak_is_headless STREQUAL "NOTFOUND")
    message(FATAL_ERROR "RODAKOS_HEADLESS build property is not set")
endif()
if(NOT _rodak_features)
    message(FATAL_ERROR "RODAKOS_FEATURES_CSV build property is not set")
endif()
string(REPLACE "," ";" _rodak_features "${_rodak_features}")

set(_rodak_main_requires
    rodakos_core
    rodakos_cloud
)
foreach(_rodak_feat IN LISTS _rodak_features)
    if(_rodak_feat STREQUAL "iot_kit")
        list(APPEND _rodak_main_requires rodakos_iot_kit)
    elseif(_rodak_feat STREQUAL "storage")
        list(APPEND _rodak_main_requires rodakos_storage)
    elseif(_rodak_feat STREQUAL "usb_msc")
        list(APPEND _rodak_main_requires rodakos_usb_msc)
    elseif(_rodak_feat STREQUAL "jpeg_alloc")
        list(APPEND _rodak_main_requires rodakos_jpeg_alloc)
    elseif(_rodak_feat STREQUAL "ui")
        list(APPEND _rodak_main_requires rodakos_ui esp_lvgl_port lvgl)
    elseif(_rodak_feat STREQUAL "audio")
        list(APPEND _rodak_main_requires rodakos_audio)
    elseif(_rodak_feat STREQUAL "voice")
        list(APPEND _rodak_main_requires rodakos_voice)
    elseif(_rodak_feat STREQUAL "camera")
        list(APPEND _rodak_main_requires rodakos_camera)
    elseif(_rodak_feat STREQUAL "rtc")
        list(APPEND _rodak_main_requires rodakos_rtc)
    elseif(_rodak_feat STREQUAL "apps")
        list(APPEND _rodak_main_requires rodakos_apps)
    elseif(_rodak_feat STREQUAL "miniapp")
        list(APPEND _rodak_main_requires rodakos_miniapp)
    endif()
endforeach()

function(rodak_apply_standard_feature_defs target_lib features)
    if("storage" IN_LIST features)
        target_compile_definitions(${target_lib} PRIVATE RODAK_MAIN_HAS_STORAGE=1)
    endif()
    if("audio" IN_LIST features)
        target_compile_definitions(${target_lib} PRIVATE RODAK_MAIN_HAS_AUDIO=1)
    endif()
    if("motion" IN_LIST features)
        target_compile_definitions(${target_lib} PRIVATE RODAK_MAIN_HAS_MOTION=1)
    endif()
endfunction()

if(_rodak_product_json AND NOT _rodak_product_json STREQUAL "NOTFOUND")
    list(APPEND _rodak_main_requires
        esp_board_manager
        cjson
        esp_driver_gpio
        esp_timer
    )
    if(EXISTS "${_rodak_product_json}")
        file(READ "${_rodak_product_json}" _rodak_early_pj_content)
        string(JSON _pj_req_type ERROR_VARIABLE _pj_req_type_err TYPE "${_rodak_early_pj_content}" "requires")
        if(NOT _pj_req_type_err)
            if(NOT _pj_req_type STREQUAL "ARRAY")
                message(FATAL_ERROR "Product '${_rodak_product_json}' field 'requires' must be a JSON array")
            endif()
            string(JSON _pj_req_len LENGTH "${_rodak_early_pj_content}" "requires")
            if(_pj_req_len GREATER 0)
                math(EXPR _pj_req_last "${_pj_req_len} - 1")
                foreach(_ridx RANGE 0 ${_pj_req_last})
                    string(JSON _req_item_type TYPE "${_rodak_early_pj_content}" "requires" ${_ridx})
                    if(NOT _req_item_type STREQUAL "STRING")
                        message(FATAL_ERROR
                            "Product '${_rodak_product_json}' 'requires[${_ridx}]' must be a string")
                    endif()
                    string(JSON _req_comp GET "${_rodak_early_pj_content}" "requires" ${_ridx})
                    if(NOT _req_comp MATCHES "^[A-Za-z0-9_][A-Za-z0-9_-]*$")
                        message(FATAL_ERROR
                            "Product '${_rodak_product_json}' invalid component '${_req_comp}' in 'requires'")
                    endif()
                    list(APPEND _rodak_main_requires "${_req_comp}")
                endforeach()
            endif()
        endif()
    endif()
    if(_rodak_release_tests OR RODAKOS_RELEASE_TESTS)
        list(APPEND _rodak_main_requires rodakos_release_diag)
    endif()
    list(REMOVE_DUPLICATES _rodak_main_requires)

    if(CMAKE_BUILD_EARLY_EXPANSION)
        idf_component_register(
            REQUIRES ${_rodak_main_requires}
        )
        return()
    endif()

    idf_build_get_property(_rodak_python PYTHON)
    if(NOT _rodak_python OR _rodak_python STREQUAL "NOTFOUND")
        set(_rodak_python "python3")
    endif()
    set(_rodak_gen_dir "${CMAKE_BINARY_DIR}/rodakos_generated")
    execute_process(
        COMMAND "${_rodak_python}"
                "${CMAKE_CURRENT_LIST_DIR}/../tools/generate_product_compose.py"
                --product-json "${_rodak_product_json}"
                --output-dir "${_rodak_gen_dir}"
        RESULT_VARIABLE _rodak_gen_rc
    )
    if(NOT _rodak_gen_rc EQUAL 0)
        message(FATAL_ERROR
            "generate_product_compose.py failed for '${_rodak_product_json}' (exit=${_rodak_gen_rc})")
    endif()
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
        "${_rodak_product_json}"
        "${CMAKE_CURRENT_LIST_DIR}/../tools/generate_product_compose.py"
    )

    file(READ "${_rodak_product_json}" _rodak_pj_content)
    set(_rodak_product_srcs "")
    string(JSON _pj_src_len ERROR_VARIABLE _pj_src_err LENGTH "${_rodak_pj_content}" "sources")
    if(NOT _pj_src_err AND _pj_src_len GREATER 0)
        math(EXPR _pj_src_last "${_pj_src_len} - 1")
        foreach(_sidx RANGE 0 ${_pj_src_last})
            string(JSON _srel GET "${_rodak_pj_content}" "sources" ${_sidx})
            if(IS_ABSOLUTE "${_srel}")
                list(APPEND _rodak_product_srcs "${_srel}")
            else()
                list(APPEND _rodak_product_srcs "${_rodak_product_dir}/${_srel}")
            endif()
        endforeach()
    else()
        list(APPEND _rodak_product_srcs "${_rodak_product_dir}/main/app_main.cc")
    endif()

    set(_rodak_product_include_dirs
        "."
        "${_rodak_product_dir}"
        "${_rodak_gen_dir}"
    )
    if(IS_DIRECTORY "${CMAKE_CURRENT_LIST_DIR}/../components/gen_bmgr_codes")
        list(APPEND _rodak_product_include_dirs
            "${CMAKE_CURRENT_LIST_DIR}/../components/gen_bmgr_codes")
    endif()

    idf_component_register(
        SRCS
            ${_rodak_product_srcs}
            "standard_product_runtime.cc"
            "${_rodak_gen_dir}/rodakos_compose_generated.cc"
        INCLUDE_DIRS ${_rodak_product_include_dirs}
        REQUIRES ${_rodak_main_requires}
    )
    rodak_apply_standard_feature_defs(${COMPONENT_LIB} "${_rodak_features}")
    return()
endif()

if(_rodak_is_headless)
    set(_rodak_headless_srcs
        "main.cc"
        "headless_runtime.cc"
        "standard_product_runtime.cc"
    )
    if(_rodak_qemu_smoke AND NOT _rodak_qemu_smoke STREQUAL "NOTFOUND")
        list(APPEND _rodak_headless_srcs "qemu_smoke_workload.cc")
        list(APPEND _rodak_main_requires esp_board_manager cjson esp_timer esp_event)
        list(REMOVE_DUPLICATES _rodak_main_requires)
    endif()
    idf_component_register(
        SRCS ${_rodak_headless_srcs}
        INCLUDE_DIRS "."
        REQUIRES ${_rodak_main_requires}
    )
    rodak_apply_standard_feature_defs(${COMPONENT_LIB} "${_rodak_features}")
    if(_rodak_qemu_smoke AND NOT _rodak_qemu_smoke STREQUAL "NOTFOUND")
        set(_rodak_fault_val "")
        if(_rodak_qemu_smoke_fault AND NOT _rodak_qemu_smoke_fault STREQUAL "NOTFOUND")
            set(_rodak_fault_val "${_rodak_qemu_smoke_fault}")
        endif()
        target_compile_definitions(${COMPONENT_LIB} PRIVATE
            RODAKOS_QEMU_SMOKE_ACTIVE=1
            "RODAKOS_QEMU_SMOKE_FAULT_MODE=\"${_rodak_fault_val}\""
        )
    endif()
    return()
endif()

list(APPEND _rodak_main_requires
    esp_board_manager
    cjson
    esp_driver_gpio
    esp_timer
)
if(_rodak_release_tests OR RODAKOS_RELEASE_TESTS)
    list(APPEND _rodak_main_requires rodakos_release_diag)
endif()
list(REMOVE_DUPLICATES _rodak_main_requires)

idf_component_register(
    SRCS
        "main.cc"
    INCLUDE_DIRS "."
    REQUIRES ${_rodak_main_requires}
)
