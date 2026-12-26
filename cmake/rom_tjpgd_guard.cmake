# Enforces ROM TJpgDec vs LVGL TJpgDec symbol/header isolation whenever
# CONFIG_LV_USE_TJPGD=y is resolved on targets that ship ROM jd_prepare/jd_decomp
# (esp32, esp32s3, esp32c3). Zero runtime or firmware binary impact.
function(rodak_register_rom_tjpgd_guard rodak_root python)
    if(NOT IDF_TARGET MATCHES "^(esp32|esp32s3|esp32c3)$")
        return()
    endif()

    idf_build_get_property(_tjpgd_elf EXECUTABLE)
    idf_build_get_property(_tjpgd_idf_path IDF_PATH)
    idf_build_get_property(_tjpgd_components BUILD_COMPONENTS)
    set(_tjpgd_script "${rodak_root}/tools/check_rom_tjpgd_isolation.py")
    if(NOT EXISTS "${_tjpgd_script}")
        message(FATAL_ERROR "ROM TJpgDec isolation guard script is missing: '${_tjpgd_script}'")
    endif()

    set(_tjpgd_idf_components_real "")
    if(_tjpgd_idf_path)
        get_filename_component(_tjpgd_idf_components_real "${_tjpgd_idf_path}/components" REALPATH)
    endif()

    set(_tjpgd_scan_args "")
    idf_build_get_property(_tjpgd_product_dir RODAKOS_PRODUCT_DIR)
    if(_tjpgd_product_dir)
        list(APPEND _tjpgd_scan_args --scan-dir "${_tjpgd_product_dir}")
    endif()

    set(_tjpgd_dep_args "")
    if(CMAKE_GENERATOR MATCHES "Ninja")
        list(APPEND _tjpgd_dep_args --ninja "${CMAKE_MAKE_PROGRAM}")
    endif()
    set(_tjpgd_exclude_args "")
    foreach(_rel IN ITEMS
            "components/esp_board_manager"
            "components/cmake_utilities"
            "components/gen_bmgr_codes")
        if(EXISTS "${rodak_root}/${_rel}")
            list(APPEND _tjpgd_exclude_args --exclude-dir "${rodak_root}/${_rel}")
        endif()
    endforeach()
    if(_tjpgd_idf_components_real)
        list(APPEND _tjpgd_exclude_args --exclude-dir "${_tjpgd_idf_components_real}")
    endif()

    foreach(_comp IN LISTS _tjpgd_components)
        idf_component_get_property(_comp_dir "${_comp}" COMPONENT_DIR)
        if(NOT _comp_dir OR NOT EXISTS "${_comp_dir}")
            continue()
        endif()
        get_filename_component(_comp_real "${_comp_dir}" REALPATH)
        if(_comp STREQUAL "lvgl__lvgl")
            list(APPEND _tjpgd_exclude_args --exclude-dir "${_comp_real}")
            continue()
        endif()
        if(_tjpgd_idf_components_real)
            string(FIND "${_comp_real}/" "${_tjpgd_idf_components_real}/" _in_idf)
            if(_in_idf EQUAL 0)
                continue()
            endif()
        endif()
        list(APPEND _tjpgd_scan_args --scan-dir "${_comp_real}")
    endforeach()

    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_tjpgd_script}")
    execute_process(
        COMMAND "${python}" "${_tjpgd_script}"
            --mode preflight
            --target "${IDF_TARGET}"
            ${_tjpgd_scan_args}
            ${_tjpgd_exclude_args}
            --output "${CMAKE_BINARY_DIR}/rom-tjpgd-preflight.json"
        RESULT_VARIABLE _tjpgd_preflight_rc
        OUTPUT_VARIABLE _tjpgd_preflight_out
        ERROR_VARIABLE _tjpgd_preflight_err
    )
    if(NOT _tjpgd_preflight_rc EQUAL 0)
        message(FATAL_ERROR
            "ROM TJpgDec isolation preflight failed: ${_tjpgd_preflight_out}${_tjpgd_preflight_err}")
    endif()

    string(REGEX REPLACE "objdump(\\.exe)?$" "" _tjpgd_tool_prefix "${CMAKE_OBJDUMP}")
    if(_tjpgd_tool_prefix STREQUAL CMAKE_OBJDUMP)
        message(FATAL_ERROR "Cannot derive ROM TJpgDec audit tool prefix from CMAKE_OBJDUMP")
    endif()

    set_property(TARGET ${_tjpgd_elf} APPEND PROPERTY LINK_DEPENDS
        "${_tjpgd_script}" "${rodak_root}/tools/ld_cref.py")
    add_custom_command(TARGET ${_tjpgd_elf} POST_BUILD
        COMMAND "${python}" "${_tjpgd_script}"
            --mode linked
            --target "${IDF_TARGET}"
            --tool-prefix "${_tjpgd_tool_prefix}"
            --elf "$<TARGET_FILE:${_tjpgd_elf}>"
            --map "${CMAKE_BINARY_DIR}/${PROJECT_NAME}.map"
            ${_tjpgd_dep_args}
            --compile-commands "${CMAKE_BINARY_DIR}/compile_commands.json"
            ${_tjpgd_scan_args}
            ${_tjpgd_exclude_args}
            --output "${CMAKE_BINARY_DIR}/rom-tjpgd-linked.json"
        COMMENT "Verify ROM TJpgDec symbol and header isolation against LVGL tjpgd"
        VERBATIM
    )
endfunction()
