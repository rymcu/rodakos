cmake_minimum_required(VERSION 3.16)

set(PROJECT_VER "0.1.7")

if(EXISTS "${CMAKE_BINARY_DIR}/rodakos_selected_board.cmake")
    include("${CMAKE_BINARY_DIR}/rodakos_selected_board.cmake")
endif()

if(NOT DEFINED RODAKOS_BOARD OR RODAKOS_BOARD STREQUAL "")
    set(RODAKOS_BOARD "rymcu_bigsmart" CACHE STRING "Selected RodakOS board")
endif()

if(RODAKOS_BOARD STREQUAL "rymcu_bigsmart")
    set(rodak_selected_target "esp32s3")
    set(rodak_selected_board_dir "components/rodakos_hal_boards/boards/rymcu/rymcu_bigsmart")
    set(rodak_is_headless OFF)
elseif(RODAKOS_BOARD STREQUAL "rymcu_esp32_devkitc")
    set(rodak_selected_target "esp32")
    set(rodak_selected_board_dir "components/rodakos_hal_boards/boards/rymcu/rymcu_esp32_devkitc")
    set(rodak_is_headless ON)
elseif(RODAKOS_BOARD STREQUAL "rymcu_esp32c3_devkitm_1")
    set(rodak_selected_target "esp32c3")
    set(rodak_selected_board_dir "components/rodakos_hal_boards/boards/rymcu/rymcu_esp32c3_devkitm_1")
    set(rodak_is_headless ON)
elseif(RODAKOS_BOARD STREQUAL "rymcu_esp32s3_devkitc_1")
    set(rodak_selected_target "esp32s3")
    set(rodak_selected_board_dir "components/rodakos_hal_boards/boards/rymcu/rymcu_esp32s3_devkitc_1")
    set(rodak_is_headless ON)
else()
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
        list(APPEND rodak_headless_defaults
            "${CMAKE_CURRENT_LIST_DIR}/sdkconfig.defaults.headless"
            "${CMAKE_CURRENT_LIST_DIR}/${rodak_selected_board_dir}/sdkconfig.defaults.board")
    endif()
    list(REMOVE_DUPLICATES rodak_headless_defaults)
    set(SDKCONFIG_DEFAULTS "${rodak_headless_defaults}" CACHE STRING "RodakOS SDKCONFIG_DEFAULTS" FORCE)
endif()

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
idf_build_set_property(RODAKOS_BOARD "${RODAKOS_BOARD}")
idf_build_set_property(RODAKOS_HEADLESS "${rodak_is_headless}")
project(rodakos)

idf_build_get_property(rodak_build_components BUILD_COMPONENTS)
if("espressif__esp-dsp" IN_LIST rodak_build_components)
    # esp-dsp 1.6.0 EKF headers include <math.h> and call std::sin/cos/atan; picolibc.specs
    # places picolibc/include ahead of libstdc++, bypassing C++'s <math.h> std:: wrapper.
    idf_component_get_property(rodak_esp_dsp_target espressif__esp-dsp COMPONENT_LIB)
    target_compile_options(${rodak_esp_dsp_target} PRIVATE "$<$<COMPILE_LANGUAGE:CXX>:-include;cmath>")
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
        VENDORED "${PROJECT_DIR}/tests/app_model/third_party/cjson/cJSON.c")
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
        VENDORED "${PROJECT_DIR}/tests/app_model/third_party/cjson/cJSON.c")
endif()
