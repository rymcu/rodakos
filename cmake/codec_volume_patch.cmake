# project() has resolved managed components before this hook is included.
idf_component_get_property(codec_component_dir espressif__esp_codec_dev COMPONENT_DIR)
idf_component_get_property(codec_component_lib espressif__esp_codec_dev COMPONENT_LIB)
idf_build_get_property(codec_patch_python PYTHON)

set(codec_patch_script "${CMAKE_CURRENT_LIST_DIR}/../tools/prepare_codec_volume_patch.py")
set(codec_patch_dir "${CMAKE_CURRENT_LIST_DIR}/../patches/esp_codec_dev/1.5.7")
set(codec_original_source "${codec_component_dir}/esp_codec_dev.c")
set(codec_generated_source "${CMAKE_BINARY_DIR}/rodak_patches/esp_codec_dev/esp_codec_dev.c")
set(codec_original_i2s_source "${codec_component_dir}/platform/audio_codec_data_i2s.c")
set(codec_generated_i2s_source "${CMAKE_BINARY_DIR}/rodak_patches/esp_codec_dev/platform/audio_codec_data_i2s.c")
set(codec_original_es7210_source "${codec_component_dir}/device/es7210/es7210.c")
set(codec_generated_es7210_source "${CMAKE_BINARY_DIR}/rodak_patches/esp_codec_dev/device/es7210/es7210.c")
set(codec_original_i2c_ctrl_source "${codec_component_dir}/platform/audio_codec_ctrl_i2c.c")
set(codec_generated_i2c_ctrl_source "${CMAKE_BINARY_DIR}/rodak_patches/esp_codec_dev/platform/audio_codec_ctrl_i2c.c")
if(DEFINED RODAKOS_CODEC_PROJECT_MANIFEST AND NOT RODAKOS_CODEC_PROJECT_MANIFEST STREQUAL "")
    set(codec_project_manifest "${RODAKOS_CODEC_PROJECT_MANIFEST}")
elseif(EXISTS "${PROJECT_DIR}/rodakos_modules/rodakos_audio/idf_component.yml")
    set(codec_project_manifest "${PROJECT_DIR}/rodakos_modules/rodakos_audio/idf_component.yml")
else()
    set(codec_project_manifest "${PROJECT_DIR}/main/idf_component.yml")
endif()
set(codec_patch_inputs
    "${codec_patch_script}"
    "${codec_patch_dir}/provenance.json"
    "${codec_patch_dir}/set_out_vol.c"
    "${codec_patch_dir}/set_in_gain.c"
    "${codec_patch_dir}/open.c"
    "${codec_patch_dir}/set_fs.c"
    "${codec_patch_dir}/i2s_format_fault.c"
    "${PROJECT_DIR}/dependencies.lock"
    "${codec_project_manifest}"
    "${codec_component_dir}/idf_component.yml"
    "${codec_component_dir}/.component_hash"
    "${codec_original_source}"
    "${codec_original_i2s_source}"
    "${codec_original_es7210_source}"
    "${codec_original_i2c_ctrl_source}"
)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${codec_patch_inputs})

set(codec_patch_command
    "${codec_patch_python}" "${codec_patch_script}"
    --component-dir "${codec_component_dir}"
    --lock-file "${PROJECT_DIR}/dependencies.lock"
    --project-manifest "${codec_project_manifest}"
    --output "${codec_generated_source}"
)
execute_process(
    COMMAND ${codec_patch_command}
    RESULT_VARIABLE codec_patch_result
    OUTPUT_VARIABLE codec_patch_output
    ERROR_VARIABLE codec_patch_error
)
if(NOT codec_patch_result EQUAL 0)
    message(FATAL_ERROR "${codec_patch_output}${codec_patch_error}")
endif()
string(STRIP "${codec_patch_output}" codec_patch_output)
message(STATUS "${codec_patch_output}")

# Recreate the generated source if build outputs are removed without reconfiguring.
add_custom_command(
    OUTPUT "${codec_generated_source}" "${codec_generated_i2s_source}" "${codec_generated_es7210_source}" "${codec_generated_i2c_ctrl_source}"
    COMMAND ${codec_patch_command}
    DEPENDS ${codec_patch_inputs}
    VERBATIM
)
add_custom_target(rodak_codec_volume_overlay
    DEPENDS "${codec_generated_source}" "${codec_generated_i2s_source}" "${codec_generated_es7210_source}" "${codec_generated_i2c_ctrl_source}"
)
add_dependencies(${codec_component_lib} rodak_codec_volume_overlay)

get_target_property(codec_sources ${codec_component_lib} SOURCES)
set(codec_replaced_sources "")
set(codec_replacement_count 0)
foreach(codec_source IN LISTS codec_sources)
    get_filename_component(codec_source_absolute "${codec_source}" ABSOLUTE
        BASE_DIR "${codec_component_dir}")
    if(codec_source_absolute STREQUAL codec_original_source)
        list(APPEND codec_replaced_sources "${codec_generated_source}")
        math(EXPR codec_replacement_count "${codec_replacement_count} + 1")
    elseif(codec_source_absolute STREQUAL codec_original_i2s_source)
        list(APPEND codec_replaced_sources "${codec_generated_i2s_source}")
        math(EXPR codec_replacement_count "${codec_replacement_count} + 1")
    elseif(codec_source_absolute STREQUAL codec_original_es7210_source)
        list(APPEND codec_replaced_sources "${codec_generated_es7210_source}")
        math(EXPR codec_replacement_count "${codec_replacement_count} + 1")
    elseif(codec_source_absolute STREQUAL codec_original_i2c_ctrl_source)
        list(APPEND codec_replaced_sources "${codec_generated_i2c_ctrl_source}")
        math(EXPR codec_replacement_count "${codec_replacement_count} + 1")
    else()
        list(APPEND codec_replaced_sources "${codec_source}")
    endif()
endforeach()
if(NOT codec_replacement_count EQUAL 4)
    message(FATAL_ERROR "Expected esp_codec_dev.c, platform/audio_codec_data_i2s.c, platform/audio_codec_ctrl_i2c.c and device/es7210/es7210.c in the resolved codec target")
endif()
set_property(TARGET ${codec_component_lib} PROPERTY SOURCES "${codec_replaced_sources}")
target_link_libraries(${codec_component_lib} PRIVATE idf::esp_timer)
# The copied C sources still use their upstream component's private, local headers.
target_include_directories(${codec_component_lib} PRIVATE
    "${codec_component_dir}"
    "${codec_component_dir}/device/es7210"
)
