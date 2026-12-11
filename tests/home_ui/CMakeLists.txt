cmake_minimum_required(VERSION 3.20)

project(rodakos_home_ui_tests LANGUAGES C CXX)

enable_testing()
include("${CMAKE_CURRENT_SOURCE_DIR}/../../tests/cmake/rodak_sources.cmake")
rodak_resolve_source(_rodak_src_1_rodakos_icons_20_4 "components/rodakos_fonts/src/rodakos_icons_20_4.c")
rodak_resolve_source(_rodak_src_2_rodakos_icons_30_4 "components/rodakos_fonts/src/rodakos_icons_30_4.c")
rodak_resolve_source(_rodak_src_3_home_app "main/apps/home/home_app.cc")
rodak_resolve_source(_rodak_src_4_home_collection_modal "main/apps/home/home_collection_modal.cc")
rodak_resolve_source(_rodak_src_5_home_arrange_controller "main/apps/home/home_arrange_controller.cc")
rodak_resolve_source(_rodak_src_6_home_layout_model "main/apps/home/home_layout_model.cc")
rodak_resolve_source(_rodak_src_7_home_layout_codec "main/apps/home/home_layout_codec.cc")
rodak_resolve_source(_rodak_src_8_home_layout_store "main/apps/home/home_layout_store.cc")
rodak_resolve_source(_rodak_src_9_phone_app_registry "main/phone_os/phone_app_registry.cc")
rodak_resolve_source(_rodak_src_10_phone_components "main/phone_ui/phone_components.cc")
rodak_resolve_source(_rodak_src_11_boot_animation "main/phone_ui/boot_animation.cc")
rodak_resolve_source(_rodak_src_12_phone_theme "main/phone_ui/phone_theme.cc")
rodak_resolve_source(_rodak_src_13_phone_ui "main/phone_ui/phone_ui.cc")
rodak_resolve_source(_rodak_src_14_rodakos_layout "main/phone_ui/rodakos_layout.cc")
rodak_resolve_source(_rodak_src_15_rodakos_theme "main/phone_ui/rodakos_theme.cc")
rodak_resolve_source(_rodak_src_16_soft_keyboard "main/phone_ui/soft_keyboard.cc")
rodak_resolve_source(_rodak_src_17_display_service "main/phone_os/display_service.cc")
rodak_resolve_source(_rodak_src_18_screen_jpeg_allocation "main/phone_os/screen_jpeg_allocation.cc")
rodak_resolve_source(_rodak_src_19_rodak_appearance "components/rodak_appearance/rodak_appearance.cc")
rodak_resolve_source(_rodak_src_20_rodak_appearance_json "components/rodak_appearance/rodak_appearance_json.c")
rodak_resolve_include_dirs(_rodak_inc_APPEARANCE APPEARANCE)
rodak_resolve_include_dirs(_rodak_inc_FONTS FONTS)
rodak_resolve_include_dirs(_rodak_inc_MAIN MAIN)

set(CMAKE_C_STANDARD 99)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

get_filename_component(RODAKOS_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
set(LVGL_ROOT "${RODAKOS_ROOT}/managed_components/lvgl__lvgl")

if(NOT TARGET lvgl)
    set(LV_BUILD_CONF_PATH "${CMAKE_CURRENT_SOURCE_DIR}/lv_conf.h" CACHE FILEPATH "" FORCE)
    set(CONFIG_LV_BUILD_DEMOS OFF CACHE BOOL "" FORCE)
    set(CONFIG_LV_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
    set(CONFIG_LV_USE_THORVG_INTERNAL OFF CACHE BOOL "" FORCE)
    add_subdirectory("${LVGL_ROOT}" "${CMAKE_CURRENT_BINARY_DIR}/lvgl")
endif()
if(NOT TARGET rodakos_task_retirement_host)
    set(RODAK_TASK_RETIREMENT_BUILD_TESTS OFF)
    add_subdirectory("${RODAKOS_ROOT}/tests/task_retirement" "${CMAKE_CURRENT_BINARY_DIR}/task-retirement")
endif()

add_executable(rodakos_home_ui_tests
    test_main.cc
    home_ui_test.cc
    boot_animation_test.cc
    lvgl_creation_failures.cc
    remote_text_input_test.cc
    display_capture_test.cc
    icon_font_test.cc
    jpeg_allocator_host.cc
    fakes/test_fonts.cc
    "${_rodak_src_1_rodakos_icons_20_4}"
    "${_rodak_src_2_rodakos_icons_30_4}"
    "${_rodak_src_3_home_app}"
    "${_rodak_src_4_home_collection_modal}"
    "${_rodak_src_5_home_arrange_controller}"
    "${_rodak_src_6_home_layout_model}"
    "${_rodak_src_7_home_layout_codec}"
    "${_rodak_src_8_home_layout_store}"
    "${_rodak_src_9_phone_app_registry}"
    "${_rodak_src_10_phone_components}"
    "${_rodak_src_11_boot_animation}"
    "${_rodak_src_12_phone_theme}"
    "${_rodak_src_13_phone_ui}"
    "${_rodak_src_14_rodakos_layout}"
    "${_rodak_src_15_rodakos_theme}"
    "${_rodak_src_16_soft_keyboard}"
    "${_rodak_src_17_display_service}"
    "${_rodak_src_18_screen_jpeg_allocation}"
    "${RODAKOS_ROOT}/tests/screen_jpeg_allocator/original_allocators.cc"
    "${_rodak_src_19_rodak_appearance}"
    "${_rodak_src_20_rodak_appearance_json}"
    "${RODAKOS_ROOT}/third_party/cjson/cJSON.c"
)

target_include_directories(rodakos_home_ui_tests BEFORE PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/fakes"
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${RODAKOS_ROOT}/tests/screen_jpeg_allocator"
    "${RODAKOS_ROOT}/tests/screen_jpeg_allocator/fakes"
    ${_rodak_inc_MAIN}
    "${RODAKOS_ROOT}/third_party/cjson"
    ${_rodak_inc_FONTS}
    ${_rodak_inc_APPEARANCE}
)

target_link_libraries(rodakos_home_ui_tests PRIVATE lvgl rodakos_task_retirement_host)
foreach(symbol jpeg_calloc jpeg_calloc_inner jpeg_calloc_align jpeg_calloc_align_inner)
    target_link_options(rodakos_home_ui_tests PRIVATE "-Wl,--wrap=${symbol}")
endforeach()
target_compile_definitions(rodakos_home_ui_tests PRIVATE RODAKOS_RELEASE_TESTS=1)

if(UNIX)
    find_package(Threads REQUIRED)
    target_link_libraries(rodakos_home_ui_tests PRIVATE m Threads::Threads)
endif()

if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_definitions(rodakos_home_ui_tests PRIVATE RODAKOS_TEST_LVGL_WRAPPERS=1)
    target_link_options(rodakos_home_ui_tests PRIVATE
        "-Wl,--wrap=lv_obj_create"
        "-Wl,--wrap=lv_image_create"
        "-Wl,--wrap=lv_timer_create"
    )
endif()

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(rodakos_home_ui_tests PRIVATE
        -Wall
        -Wextra
        -Wpedantic
    )
endif()

add_test(NAME rodakos_home_ui COMMAND rodakos_home_ui_tests)
