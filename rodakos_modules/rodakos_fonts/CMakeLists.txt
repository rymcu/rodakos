set(_rodak_fonts_srcs
    "src/font_puhui_lunar_12_4.c"
    "src/rodakos_icons_20_4.c"
    "src/rodakos_icons_30_4.c"
    "src/font_edix_36_4.c"
)
if(CMAKE_BUILD_EARLY_EXPANSION OR CONFIG_RODAKOS_UI_CJK_FONT)
    list(PREPEND _rodak_fonts_srcs "src/font_puhui_16_4.c")
endif()

idf_component_register(
    SRCS ${_rodak_fonts_srcs}
    INCLUDE_DIRS "include"
    PRIV_REQUIRES lvgl
)

target_compile_definitions(${COMPONENT_LIB} PUBLIC LV_LVGL_H_INCLUDE_SIMPLE)
