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
# Every build audits the full scope caller set. Only the CI display-only RTC link probe is audited
# for the screen encoder alone, and only when every resolved fact names that one fixture: the
# manifest and the product directory main/ resolves `sources` from sit at the canonical path both
# lexically and physically with no link on the way, manifest and selected board are the reviewed
# board, the recipe is exactly ui+rtc+jpeg_alloc, and the resolved graph holds the real UI, RTC and
# JPEG allocator components without Camera, Apps or another Stage A module. Anything that claims
# the probe identity but misses one fact fails configure instead of being audited as full or
# display. There is no cache or env override.
set(jpeg_display_probe_manifest "${PROJECT_DIR}/tests/product_compose/fixtures/rtc_display_probe/product.json")
get_filename_component(jpeg_display_probe_dir "${jpeg_display_probe_manifest}" DIRECTORY)
set(jpeg_display_probe_product "ci_rtc_display_probe")
set(jpeg_display_probe_board "rymcu_esp32s3_devkitc_1")
set(jpeg_display_probe_links
    tests tests/product_compose tests/product_compose/fixtures
    tests/product_compose/fixtures/rtc_display_probe
    tests/product_compose/fixtures/rtc_display_probe/product.json
    tests/product_compose/fixtures/rtc_display_probe/main
    tests/product_compose/fixtures/rtc_display_probe/main/app_main.cc)
set(jpeg_display_probe_components
    main=main rodakos_core=components/rodakos_core rodakos_ui=rodakos_modules/rodakos_ui
    rodakos_fonts=rodakos_modules/rodakos_fonts rodakos_rtc=rodakos_modules/rodakos_rtc
    esp_peer=rodakos_modules/esp_peer rodakos_jpeg_alloc=rodakos_modules/rodakos_jpeg_alloc
    espressif__esp_new_jpeg=managed_components/espressif__esp_new_jpeg
    lvgl__lvgl=managed_components/lvgl__lvgl)
set(jpeg_display_probe_forbidden
    rodakos_camera rodakos_apps rodak_appearance rodakos_audio rodakos_voice rodakos_storage
    rodakos_usb_msc rodakos_iot_kit quirc esp_video esp_cam_sensor esp_sccb_intf usb_host_uvc
    esp32-camera)
idf_build_get_property(jpeg_audit_product_json RODAKOS_PRODUCT_JSON)
idf_build_get_property(jpeg_audit_product_dir RODAKOS_PRODUCT_DIR)
idf_build_get_property(jpeg_audit_product RODAKOS_PRODUCT)
idf_build_get_property(jpeg_audit_features_csv RODAKOS_FEATURES_CSV)
idf_build_get_property(jpeg_audit_board RODAKOS_BOARD)
idf_build_get_property(jpeg_audit_components BUILD_COMPONENTS)
idf_build_get_property(jpeg_audit_component_aliases BUILD_COMPONENT_ALIASES)

function(jpeg_audit_refuse)
    string(CONCAT reason ${ARGV})
    message(FATAL_ERROR "JPEG audit context refused: ${reason}")
endfunction()
function(jpeg_audit_lexical_key out path)
    file(TO_CMAKE_PATH "${path}" key)
    if(CMAKE_HOST_WIN32)
        string(TOLOWER "${key}" key)
    endif()
    set(${out} "${key}" PARENT_SCOPE)
endfunction()
function(jpeg_audit_real_key out path)
    get_filename_component(real "${path}" REALPATH)
    jpeg_audit_lexical_key(key "${real}")
    set(${out} "${key}" PARENT_SCOPE)
endfunction()

jpeg_audit_lexical_key(jpeg_probe_json_lexical "${jpeg_display_probe_manifest}")
jpeg_audit_lexical_key(jpeg_probe_dir_lexical "${jpeg_display_probe_dir}")
jpeg_audit_real_key(jpeg_probe_json_real "${jpeg_display_probe_manifest}")
jpeg_audit_real_key(jpeg_probe_dir_real "${jpeg_display_probe_dir}")
get_filename_component(jpeg_audit_project_real "${PROJECT_DIR}" REALPATH)
jpeg_audit_lexical_key(jpeg_probe_json_expected
    "${jpeg_audit_project_real}/tests/product_compose/fixtures/rtc_display_probe/product.json")
jpeg_audit_lexical_key(jpeg_probe_dir_expected
    "${jpeg_audit_project_real}/tests/product_compose/fixtures/rtc_display_probe")

# Any one of these facts claims the probe identity; a claim must then satisfy all of them.
set(jpeg_audit_claims_probe OFF)
if(jpeg_audit_product STREQUAL jpeg_display_probe_product)
    set(jpeg_audit_claims_probe ON)
endif()
foreach(jpeg_audit_selected_kind IN ITEMS json dir)
    if(jpeg_audit_selected_kind STREQUAL "json")
        set(jpeg_audit_selected "${jpeg_audit_product_json}")
    else()
        set(jpeg_audit_selected "${jpeg_audit_product_dir}")
    endif()
    if(jpeg_audit_selected STREQUAL "")
        continue()
    endif()
    jpeg_audit_lexical_key(jpeg_audit_lexical "${jpeg_audit_selected}")
    jpeg_audit_real_key(jpeg_audit_real "${jpeg_audit_selected}")
    foreach(jpeg_audit_key IN ITEMS "${jpeg_audit_lexical}" "${jpeg_audit_real}")
        get_filename_component(jpeg_audit_leaf "${jpeg_audit_key}" NAME)
        get_filename_component(jpeg_audit_parent "${jpeg_audit_key}" DIRECTORY)
        get_filename_component(jpeg_audit_parent "${jpeg_audit_parent}" NAME)
        if(jpeg_audit_key STREQUAL jpeg_probe_json_lexical OR jpeg_audit_key STREQUAL jpeg_probe_json_real OR
                jpeg_audit_key STREQUAL jpeg_probe_json_expected OR
                jpeg_audit_key STREQUAL jpeg_probe_dir_lexical OR jpeg_audit_key STREQUAL jpeg_probe_dir_real OR
                jpeg_audit_key STREQUAL jpeg_probe_dir_expected OR
                jpeg_audit_leaf STREQUAL "rtc_display_probe" OR jpeg_audit_parent STREQUAL "rtc_display_probe")
            set(jpeg_audit_claims_probe ON)
        endif()
    endforeach()
endforeach()

set(jpeg_audit_context_args "")
if(jpeg_audit_claims_probe)
    if(jpeg_audit_product_json STREQUAL "" OR jpeg_audit_product_dir STREQUAL "")
        jpeg_audit_refuse("'${jpeg_audit_product}' claims the CI display probe without its manifest "
            "and product directory")
    endif()
    jpeg_audit_lexical_key(jpeg_audit_json_lexical "${jpeg_audit_product_json}")
    jpeg_audit_lexical_key(jpeg_audit_dir_lexical "${jpeg_audit_product_dir}")
    if(NOT jpeg_audit_json_lexical STREQUAL jpeg_probe_json_lexical OR
            NOT jpeg_audit_dir_lexical STREQUAL jpeg_probe_dir_lexical)
        jpeg_audit_refuse("'${jpeg_audit_product_json}' (directory '${jpeg_audit_product_dir}') imitates "
            "the CI display probe outside '${jpeg_display_probe_manifest}'")
    endif()
    foreach(jpeg_audit_link IN LISTS jpeg_display_probe_links)
        if(IS_SYMLINK "${PROJECT_DIR}/${jpeg_audit_link}" OR NOT EXISTS "${PROJECT_DIR}/${jpeg_audit_link}")
            jpeg_audit_refuse("CI display probe path '${jpeg_audit_link}' is a link or missing")
        endif()
    endforeach()
    jpeg_audit_real_key(jpeg_audit_json_real "${jpeg_audit_product_json}")
    jpeg_audit_real_key(jpeg_audit_dir_real "${jpeg_audit_product_dir}")
    if(NOT jpeg_audit_json_real STREQUAL jpeg_probe_json_expected OR
            NOT jpeg_probe_json_real STREQUAL jpeg_probe_json_expected OR
            NOT jpeg_audit_dir_real STREQUAL jpeg_probe_dir_expected OR
            NOT jpeg_probe_dir_real STREQUAL jpeg_probe_dir_expected)
        jpeg_audit_refuse("CI display probe manifest or directory is redirected away from "
            "'${jpeg_display_probe_manifest}'")
    endif()
    file(READ "${jpeg_display_probe_manifest}" jpeg_audit_manifest)
    string(JSON jpeg_audit_manifest_product ERROR_VARIABLE jpeg_audit_json_error
        GET "${jpeg_audit_manifest}" product)
    string(JSON jpeg_audit_manifest_board ERROR_VARIABLE jpeg_audit_json_error
        GET "${jpeg_audit_manifest}" board)
    string(JSON jpeg_audit_manifest_feature_count ERROR_VARIABLE jpeg_audit_json_error
        LENGTH "${jpeg_audit_manifest}" features)
    set(jpeg_audit_manifest_features "")
    if(jpeg_audit_manifest_feature_count MATCHES "^[1-9][0-9]*$")
        math(EXPR jpeg_audit_last "${jpeg_audit_manifest_feature_count} - 1")
        foreach(jpeg_audit_index RANGE 0 ${jpeg_audit_last})
            string(JSON jpeg_audit_item GET "${jpeg_audit_manifest}" features ${jpeg_audit_index})
            list(APPEND jpeg_audit_manifest_features "${jpeg_audit_item}")
        endforeach()
    endif()
    list(SORT jpeg_audit_manifest_features)
    string(JSON jpeg_audit_manifest_source_count ERROR_VARIABLE jpeg_audit_json_error
        LENGTH "${jpeg_audit_manifest}" sources)
    set(jpeg_audit_manifest_source "")
    if(jpeg_audit_manifest_source_count STREQUAL "1")
        string(JSON jpeg_audit_manifest_source GET "${jpeg_audit_manifest}" sources 0)
    endif()
    if(NOT jpeg_audit_product STREQUAL jpeg_display_probe_product OR
            NOT jpeg_audit_manifest_product STREQUAL jpeg_display_probe_product)
        jpeg_audit_refuse("CI display probe product '${jpeg_audit_product}' (manifest "
            "'${jpeg_audit_manifest_product}') is not '${jpeg_display_probe_product}'")
    endif()
    if(NOT jpeg_audit_board STREQUAL jpeg_display_probe_board OR
            NOT jpeg_audit_manifest_board STREQUAL jpeg_display_probe_board)
        jpeg_audit_refuse("CI display probe resolved board '${jpeg_audit_board}' (manifest "
            "'${jpeg_audit_manifest_board}') is not '${jpeg_display_probe_board}'")
    endif()
    if(NOT jpeg_audit_manifest_source STREQUAL "main/app_main.cc")
        jpeg_audit_refuse("CI display probe sources drift from main/app_main.cc")
    endif()
    string(REPLACE "," ";" jpeg_audit_features "${jpeg_audit_features_csv}")
    list(LENGTH jpeg_audit_features jpeg_audit_feature_count)
    list(SORT jpeg_audit_features)
    if(NOT jpeg_audit_feature_count EQUAL 3 OR NOT jpeg_audit_features STREQUAL "jpeg_alloc;rtc;ui" OR
            NOT jpeg_audit_manifest_features STREQUAL "jpeg_alloc;rtc;ui")
        jpeg_audit_refuse("CI display probe '${jpeg_audit_product}' recipe '${jpeg_audit_features_csv}' "
            "is not exactly ui+rtc+jpeg_alloc")
    endif()
    if(jpeg_audit_components STREQUAL "")
        jpeg_audit_refuse("CI display probe has an empty resolved BUILD_COMPONENTS graph")
    endif()
    foreach(jpeg_audit_pair IN LISTS jpeg_display_probe_components)
        string(REPLACE "=" ";" jpeg_audit_pair "${jpeg_audit_pair}")
        list(GET jpeg_audit_pair 0 jpeg_audit_name)
        list(GET jpeg_audit_pair 1 jpeg_audit_relative)
        if(NOT jpeg_audit_name IN_LIST jpeg_audit_components)
            jpeg_audit_refuse("CI display probe resolved graph lacks '${jpeg_audit_name}'")
        endif()
        idf_component_get_property(jpeg_audit_component_dir "${jpeg_audit_name}" COMPONENT_DIR)
        jpeg_audit_real_key(jpeg_audit_actual "${jpeg_audit_component_dir}")
        jpeg_audit_lexical_key(jpeg_audit_expected "${jpeg_audit_project_real}/${jpeg_audit_relative}")
        if(jpeg_audit_component_dir STREQUAL "" OR NOT jpeg_audit_actual STREQUAL jpeg_audit_expected)
            jpeg_audit_refuse("CI display probe component '${jpeg_audit_name}' resolves to "
                "'${jpeg_audit_component_dir}', not '${jpeg_audit_relative}'")
        endif()
    endforeach()
    foreach(jpeg_audit_forbidden IN LISTS jpeg_display_probe_forbidden)
        foreach(jpeg_audit_spelling IN ITEMS "${jpeg_audit_forbidden}" "espressif__${jpeg_audit_forbidden}"
                "idf::${jpeg_audit_forbidden}" "idf::espressif__${jpeg_audit_forbidden}"
                "espressif::${jpeg_audit_forbidden}")
            if(jpeg_audit_spelling IN_LIST jpeg_audit_components OR
                    jpeg_audit_spelling IN_LIST jpeg_audit_component_aliases)
                jpeg_audit_refuse("CI display probe resolved '${jpeg_audit_spelling}' into BUILD_COMPONENTS")
            endif()
        endforeach()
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
