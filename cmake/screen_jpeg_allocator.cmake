# project() 已完成组件解析；最终 ELF 校验是正常构建的强制步骤。
idf_build_get_property(jpeg_audit_python PYTHON)
idf_build_get_property(jpeg_audit_elf EXECUTABLE)
idf_build_get_property(jpeg_audit_sdkconfig SDKCONFIG)
set(jpeg_audit_script "${PROJECT_DIR}/tools/check_screen_jpeg_allocator.py")
set(jpeg_audit_component "${PROJECT_DIR}/managed_components/espressif__esp_new_jpeg")
if(DEFINED RODAKOS_JPEG_PROJECT_MANIFEST AND NOT RODAKOS_JPEG_PROJECT_MANIFEST STREQUAL "")
    set(jpeg_project_manifest "${RODAKOS_JPEG_PROJECT_MANIFEST}")
elseif(EXISTS "${PROJECT_DIR}/rodakos_modules/rodakos_jpeg_alloc/idf_component.yml")
    set(jpeg_project_manifest "${PROJECT_DIR}/rodakos_modules/rodakos_jpeg_alloc/idf_component.yml")
else()
    set(jpeg_project_manifest "${PROJECT_DIR}/main/idf_component.yml")
endif()
set(jpeg_audit_inputs
    "${jpeg_audit_script}"
    "${jpeg_project_manifest}"
    "${PROJECT_DIR}/dependencies.lock"
    "${jpeg_audit_sdkconfig}"
    "${jpeg_audit_component}/lib/esp32s3/libesp_new_jpeg.a"
    "${jpeg_audit_component}/include/esp_jpeg_common.h"
    "${jpeg_audit_component}/include/esp_jpeg_enc.h"
    "${jpeg_audit_component}/idf_component.yml"
)
# Every build audits the full scope caller set. Only the CI display-only RTC link probe, at its
# canonical manifest path with exactly ui+rtc+jpeg_alloc and no camera or Apps component in the
# resolved graph, is audited for the screen encoder alone. There is no cache or env override.
set(jpeg_display_probe_manifest "${PROJECT_DIR}/tests/product_compose/fixtures/rtc_display_probe/product.json")
idf_build_get_property(jpeg_audit_product_json RODAKOS_PRODUCT_JSON)
idf_build_get_property(jpeg_audit_product RODAKOS_PRODUCT)
idf_build_get_property(jpeg_audit_features_csv RODAKOS_FEATURES_CSV)
idf_build_get_property(jpeg_audit_components BUILD_COMPONENTS)
set(jpeg_audit_context_args "")
set(jpeg_audit_is_display_probe OFF)
if(NOT jpeg_audit_product_json STREQUAL "")
    get_filename_component(jpeg_audit_selected "${jpeg_audit_product_json}" REALPATH)
    set(jpeg_audit_canonical "")
    if(EXISTS "${jpeg_display_probe_manifest}")
        get_filename_component(jpeg_audit_canonical "${jpeg_display_probe_manifest}" REALPATH)
    endif()
    if(CMAKE_HOST_WIN32)
        string(TOLOWER "${jpeg_audit_selected}" jpeg_audit_selected)
        string(TOLOWER "${jpeg_audit_canonical}" jpeg_audit_canonical)
    endif()
    if(NOT jpeg_audit_canonical STREQUAL "" AND jpeg_audit_selected STREQUAL jpeg_audit_canonical)
        set(jpeg_audit_is_display_probe ON)
    else()
        get_filename_component(jpeg_audit_parent "${jpeg_audit_selected}" DIRECTORY)
        get_filename_component(jpeg_audit_parent "${jpeg_audit_parent}" NAME)
        if(jpeg_audit_product STREQUAL "ci_rtc_display_probe" OR jpeg_audit_parent STREQUAL "rtc_display_probe")
            message(FATAL_ERROR "JPEG audit context refused: '${jpeg_audit_product_json}' imitates the "
                "CI display probe outside '${jpeg_display_probe_manifest}'")
        endif()
    endif()
endif()
if(jpeg_audit_is_display_probe)
    string(REPLACE "," ";" jpeg_audit_features "${jpeg_audit_features_csv}")
    list(SORT jpeg_audit_features)
    if(NOT jpeg_audit_product STREQUAL "ci_rtc_display_probe" OR
            NOT jpeg_audit_features STREQUAL "jpeg_alloc;rtc;ui")
        message(FATAL_ERROR "JPEG audit context refused: CI display probe '${jpeg_audit_product}' "
            "recipe '${jpeg_audit_features_csv}' is not exactly ui+rtc+jpeg_alloc")
    endif()
    foreach(jpeg_audit_forbidden IN ITEMS rodakos_camera rodakos_apps espressif__esp_video
            espressif__esp_cam_sensor espressif__esp_sccb_intf espressif__usb_host_uvc
            espressif__esp32-camera quirc)
        if(jpeg_audit_forbidden IN_LIST jpeg_audit_components)
            message(FATAL_ERROR "JPEG audit context refused: CI display probe resolved "
                "'${jpeg_audit_forbidden}' into BUILD_COMPONENTS")
        endif()
    endforeach()
    list(APPEND jpeg_audit_inputs "${jpeg_display_probe_manifest}")
    set(jpeg_audit_context_args
        --scope-context display-encoder --scope-product-json "${jpeg_display_probe_manifest}")
endif()
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${jpeg_audit_inputs})
string(REGEX REPLACE "objdump(\\.exe)?$" "" jpeg_audit_prefix "${CMAKE_OBJDUMP}")
if(jpeg_audit_prefix STREQUAL CMAKE_OBJDUMP)
    message(FATAL_ERROR "Cannot derive JPEG audit tool prefix from CMAKE_OBJDUMP")
endif()
set(jpeg_audit_command
    "${jpeg_audit_python}" "${jpeg_audit_script}"
    --repo "${PROJECT_DIR}" --tool-prefix "${jpeg_audit_prefix}"
    --target "${IDF_TARGET}"
    --idf-version "${IDF_VERSION_MAJOR}.${IDF_VERSION_MINOR}.${IDF_VERSION_PATCH}"
    --sdkconfig "${jpeg_audit_sdkconfig}"
    --project-manifest "${jpeg_project_manifest}"
    ${jpeg_audit_context_args}
)
execute_process(COMMAND ${jpeg_audit_command} --output "${CMAKE_BINARY_DIR}/screen-jpeg-preflight.json"
    RESULT_VARIABLE jpeg_audit_result OUTPUT_VARIABLE jpeg_audit_output ERROR_VARIABLE jpeg_audit_error)
if(NOT jpeg_audit_result EQUAL 0)
    message(FATAL_ERROR "JPEG allocator ABI refused: ${jpeg_audit_output}${jpeg_audit_error}")
endif()
set(RODAKOS_JPEG_BASELINE_ELF "" CACHE FILEPATH "Optional prior ELF for per-task TLS delta evidence")
set(jpeg_audit_baseline_args "")
if(RODAKOS_JPEG_BASELINE_ELF)
    list(APPEND jpeg_audit_baseline_args --baseline-elf "${RODAKOS_JPEG_BASELINE_ELF}")
    list(APPEND jpeg_audit_inputs "${RODAKOS_JPEG_BASELINE_ELF}")
endif()
set_property(TARGET ${jpeg_audit_elf} APPEND PROPERTY LINK_DEPENDS ${jpeg_audit_inputs})
add_custom_command(TARGET ${jpeg_audit_elf} POST_BUILD
    COMMAND ${jpeg_audit_command}
        --elf "$<TARGET_FILE:${jpeg_audit_elf}>"
        --map "${CMAKE_BINARY_DIR}/${PROJECT_NAME}.map"
        ${jpeg_audit_baseline_args}
        --output "${CMAKE_BINARY_DIR}/screen-jpeg-linked.json"
    COMMENT "Verify scoped JPEG allocation calls, archive ABI and native TLS"
    VERBATIM
)
