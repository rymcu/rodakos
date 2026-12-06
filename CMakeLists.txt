cmake_minimum_required(VERSION 3.16)

set(PROJECT_VER "0.1.7")

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(rodakos)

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
