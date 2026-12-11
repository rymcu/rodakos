cmake_minimum_required(VERSION 3.20)

project(rodakos_site_screenshots LANGUAGES C CXX)
include("${CMAKE_CURRENT_SOURCE_DIR}/../../tests/cmake/rodak_sources.cmake")
rodak_resolve_source(_rodak_src_1_home_app "main/apps/home/home_app.cc")
rodak_resolve_source(_rodak_src_2_home_layout_model "main/apps/home/home_layout_model.cc")
rodak_resolve_source(_rodak_src_3_home_layout_codec "main/apps/home/home_layout_codec.cc")
rodak_resolve_source(_rodak_src_4_home_layout_store "main/apps/home/home_layout_store.cc")
rodak_resolve_source(_rodak_src_5_phone_app_registry "main/phone_os/phone_app_registry.cc")
rodak_resolve_source(_rodak_src_6_phone_components "main/phone_ui/phone_components.cc")
rodak_resolve_source(_rodak_src_7_phone_theme "main/phone_ui/phone_theme.cc")
rodak_resolve_source(_rodak_src_8_phone_ui "main/phone_ui/phone_ui.cc")
rodak_resolve_source(_rodak_src_9_rodakos_layout "main/phone_ui/rodakos_layout.cc")
rodak_resolve_source(_rodak_src_10_rodakos_theme "main/phone_ui/rodakos_theme.cc")
rodak_resolve_source(_rodak_src_11_soft_keyboard "main/phone_ui/soft_keyboard.cc")
rodak_resolve_source(_rodak_src_12_rodakos_icons_20_4 "components/rodakos_fonts/src/rodakos_icons_20_4.c")
rodak_resolve_source(_rodak_src_13_rodakos_icons_30_4 "components/rodakos_fonts/src/rodakos_icons_30_4.c")
rodak_resolve_source(_rodak_src_14_font_puhui_16_4 "components/rodakos_fonts/src/font_puhui_16_4.c")
rodak_resolve_source(_rodak_src_15_font_edix_36_4 "components/rodakos_fonts/src/font_edix_36_4.c")
rodak_resolve_include_dirs(_rodak_inc_FONTS FONTS)
rodak_resolve_include_dirs(_rodak_inc_MAIN MAIN)

set(CMAKE_C_STANDARD 99)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

get_filename_component(RODAKOS_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
set(LVGL_ROOT "${RODAKOS_ROOT}/managed_components/lvgl__lvgl")
set(HOME_UI_TESTS "${RODAKOS_ROOT}/tests/home_ui")
set(ICON_PREVIEW "${RODAKOS_ROOT}/tools/icon_preview")

set(LV_BUILD_CONF_PATH "${ICON_PREVIEW}/lv_conf.h" CACHE FILEPATH "" FORCE)
set(CONFIG_LV_BUILD_DEMOS OFF CACHE BOOL "" FORCE)
set(CONFIG_LV_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(CONFIG_LV_USE_THORVG_INTERNAL OFF CACHE BOOL "" FORCE)
add_subdirectory("${LVGL_ROOT}" "${CMAKE_CURRENT_BINARY_DIR}/lvgl")

add_executable(rodakos_site_screenshots
    render_site_screens.cc
    "${_rodak_src_1_home_app}"
    "${_rodak_src_2_home_layout_model}"
    "${_rodak_src_3_home_layout_codec}"
    "${_rodak_src_4_home_layout_store}"
    "${_rodak_src_5_phone_app_registry}"
    "${_rodak_src_6_phone_components}"
    "${_rodak_src_7_phone_theme}"
    "${_rodak_src_8_phone_ui}"
    "${_rodak_src_9_rodakos_layout}"
    "${_rodak_src_10_rodakos_theme}"
    "${_rodak_src_11_soft_keyboard}"
    "${_rodak_src_12_rodakos_icons_20_4}"
    "${_rodak_src_13_rodakos_icons_30_4}"
    "${_rodak_src_14_font_puhui_16_4}"
    "${_rodak_src_15_font_edix_36_4}"
    "${RODAKOS_ROOT}/third_party/cjson/cJSON.c"
)

target_include_directories(rodakos_site_screenshots BEFORE PRIVATE
    "${ICON_PREVIEW}/fakes"
    "${HOME_UI_TESTS}/fakes"
    ${_rodak_inc_MAIN}
    "${RODAKOS_ROOT}/third_party/cjson"
    ${_rodak_inc_FONTS}
)

target_link_libraries(rodakos_site_screenshots PRIVATE lvgl)
if(UNIX)
    target_link_libraries(rodakos_site_screenshots PRIVATE m)
endif()
