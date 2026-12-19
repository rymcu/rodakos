# Stage B font leaves from rodakos_ui's Kconfig. The early-expansion pass runs before Kconfig has
# produced any value, so it registers every font and REQUIRES never depends on CONFIG. A configured
# pass without one of the leaf symbols has not resolved rodakos_ui's Kconfig; that must not read as
# "disabled".
if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    foreach(_rodak_font_leaf CJK LUNAR BOOT_LOGO ICON LARGE_ICON)
        if(NOT DEFINED CONFIG_RODAKOS_UI_${_rodak_font_leaf}_FONT)
            message(FATAL_ERROR
                "rodakos_fonts: CONFIG_RODAKOS_UI_${_rodak_font_leaf}_FONT is missing from the "
                "resolved sdkconfig")
        endif()
    endforeach()
endif()

set(_rodak_fonts_srcs "")
if(CMAKE_BUILD_EARLY_EXPANSION OR CONFIG_RODAKOS_UI_CJK_FONT)
    list(APPEND _rodak_fonts_srcs "src/font_puhui_16_4.c")
endif()
if(CMAKE_BUILD_EARLY_EXPANSION OR CONFIG_RODAKOS_UI_LUNAR_FONT)
    list(APPEND _rodak_fonts_srcs "src/font_puhui_lunar_12_4.c")
endif()
if(CMAKE_BUILD_EARLY_EXPANSION OR CONFIG_RODAKOS_UI_ICON_FONT)
    list(APPEND _rodak_fonts_srcs "src/rodakos_icons_20_4.c")
endif()
if(CMAKE_BUILD_EARLY_EXPANSION OR CONFIG_RODAKOS_UI_LARGE_ICON_FONT)
    list(APPEND _rodak_fonts_srcs "src/rodakos_icons_30_4.c")
endif()
if(CMAKE_BUILD_EARLY_EXPANSION OR CONFIG_RODAKOS_UI_BOOT_LOGO_FONT)
    list(APPEND _rodak_fonts_srcs "src/font_edix_36_4.c")
endif()

idf_component_register(
    SRCS ${_rodak_fonts_srcs}
    INCLUDE_DIRS "include"
    REQUIRES lvgl
)

if(_rodak_fonts_srcs)
    target_compile_definitions(${COMPONENT_LIB} PUBLIC LV_LVGL_H_INCLUDE_SIMPLE)
else()
    target_compile_definitions(${COMPONENT_LIB} INTERFACE LV_LVGL_H_INCLUDE_SIMPLE)
endif()
