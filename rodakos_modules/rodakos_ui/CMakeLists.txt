idf_build_get_property(_rodak_ui_features RODAKOS_FEATURES_CSV)
if(_rodak_ui_features)
    string(REPLACE "," ";" _rodak_ui_features "${_rodak_ui_features}")
endif()

# Requirements are expanded before Kconfig is generated, so every layer below is selected from
# the Stage A feature list in both the early-expansion and the real component pass.
macro(_rodak_ui_feature_enabled out_var feature)
    if(NOT _rodak_ui_features OR "${feature}" IN_LIST _rodak_ui_features)
        set(${out_var} ON)
    else()
        set(${out_var} OFF)
    endif()
endmacro()
_rodak_ui_feature_enabled(_rodak_ui_appearance appearance)
_rodak_ui_feature_enabled(_rodak_ui_motion motion)
_rodak_ui_feature_enabled(_rodak_ui_jpeg jpeg_alloc)
_rodak_ui_feature_enabled(_rodak_ui_shell apps)
set(_rodak_ui_miniapp OFF)
if(_rodak_ui_features AND "miniapp" IN_LIST _rodak_ui_features)
    set(_rodak_ui_miniapp ON)
endif()

# Light layer: LVGL heap, fonts, base theme/layout widgets and the backlight adapter.
set(_rodak_ui_srcs
    "phone_ui/lvgl_psram_alloc.c"
    "phone_ui/phone_components.cc"
    "phone_ui/phone_fonts.cc"
    "phone_ui/phone_screen.cc"
    "phone_ui/phone_theme.cc"
    "phone_ui/phone_ui.cc"
    "phone_ui/rodakos_layout.cc"
    "phone_ui/rodakos_list.cc"
    "phone_ui/rodakos_theme.cc"
    "rodakos_adapters/backlight_adapter.cc"
)

set(_rodak_ui_requires
    rodakos_core
    rodakos_cloud
    lvgl
    esp_lvgl_port
    esp_lcd
    rodakos_fonts
    esp_board_manager
)
set(_rodak_ui_priv_requires "")

if(_rodak_ui_appearance)
    list(APPEND _rodak_ui_srcs
        "phone_ui/boot_animation.cc"
        "phone_ui/theme_presets.cc"
        "phone_os/appearance_service.cc"
    )
    list(APPEND _rodak_ui_requires rodak_appearance)
endif()

if(_rodak_ui_motion)
    list(APPEND _rodak_ui_srcs
        "rodakos_adapters/qmi8658_motion_sensor.cc"
        "phone_os/motion_service.cc"
    )
    # Only the QMI8658 adapter calls the I2C master driver; its header's driver include resolves
    # through esp_board_manager's own public esp_driver_i2c edge.
    list(APPEND _rodak_ui_priv_requires esp_driver_i2c)
endif()

if(_rodak_ui_shell)
    list(APPEND _rodak_ui_srcs
        "phone_os/button_binding_service.cc"
        "phone_os/deferred_navigation.cc"
        "phone_os/input_router.cc"
        "phone_os/lunar_calendar.cc"
        "phone_os/phone_app_host.cc"
        "phone_os/phone_app_registry.cc"
        "phone_os/phone_navigation.cc"
        "phone_os/phone_shell.cc"
        "phone_os/phone_system.cc"
        "phone_os/phone_widget_alloc.cc"
        "phone_os/phone_widget_registry.cc"
        "phone_os/remote_input_controller.cc"
        "phone_os/voice_overlay_model.cc"
        # Only rodakos_apps pages (Home, Settings, WoL) open the on-screen keyboard.
        "phone_ui/soft_keyboard.cc"
    )
endif()

if(_rodak_ui_jpeg)
    list(APPEND _rodak_ui_srcs
        "phone_ui/image_library.cc"
        "phone_ui/jpg/jpeg_to_image.c"
        "phone_os/display_service.cc"
    )
    list(APPEND _rodak_ui_requires
        rodakos_jpeg_alloc
        esp_new_jpeg
    )
endif()

set(_rodak_psram_targets esp32 esp32s2 esp32s3 esp32p4)
if(NOT DEFINED IDF_TARGET OR IDF_TARGET STREQUAL "" OR IDF_TARGET IN_LIST _rodak_psram_targets)
    list(APPEND _rodak_ui_requires esp_psram)
endif()

if(NOT CMAKE_BUILD_EARLY_EXPANSION AND _rodak_ui_shell)
    if(DEFINED CONFIG_RODAKOS_APP_CALENDAR AND NOT CONFIG_RODAKOS_APP_CALENDAR)
        list(REMOVE_ITEM _rodak_ui_srcs "phone_os/lunar_calendar.cc")
    endif()
endif()

idf_component_register(
    SRCS ${_rodak_ui_srcs}
    INCLUDE_DIRS "." "rodakos_adapters" "phone_os" "phone_ui"
    REQUIRES ${_rodak_ui_requires}
    PRIV_REQUIRES ${_rodak_ui_priv_requires}
)

if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    if(NOT CONFIG_LV_USE_CUSTOM_MALLOC)
        message(FATAL_ERROR "rodakos_ui requires CONFIG_LV_USE_CUSTOM_MALLOC=y for lvgl_psram_alloc.c")
    endif()
    if(_rodak_ui_miniapp)
        target_compile_definitions(${COMPONENT_LIB} PUBLIC RODAKOS_MINIAPP_ENABLED=1)
    endif()
endif()

# LVGL's custom heap backend lives in rodakos_ui; LVGL's archive links after it, so pull the
# definitions in explicitly.
target_link_libraries(${COMPONENT_LIB} INTERFACE "-u lv_mem_init")
