idf_build_get_property(_rodak_ui_features RODAKOS_FEATURES_CSV)
if(_rodak_ui_features)
    string(REPLACE "," ";" _rodak_ui_features "${_rodak_ui_features}")
endif()

set(_rodak_ui_srcs
    "phone_ui/boot_animation.cc"
    "phone_ui/lvgl_psram_alloc.c"
    "phone_ui/phone_components.cc"
    "phone_ui/phone_fonts.cc"
    "phone_ui/phone_screen.cc"
    "phone_ui/phone_theme.cc"
    "phone_ui/phone_ui.cc"
    "phone_ui/rodakos_layout.cc"
    "phone_ui/rodakos_list.cc"
    "phone_ui/rodakos_theme.cc"
    "phone_ui/soft_keyboard.cc"
    "phone_ui/theme_presets.cc"
    "rodakos_adapters/backlight_adapter.cc"
    "rodakos_adapters/qmi8658_motion_sensor.cc"
    "phone_os/appearance_service.cc"
    "phone_os/button_binding_service.cc"
    "phone_os/deferred_navigation.cc"
    "phone_os/input_router.cc"
    "phone_os/lunar_calendar.cc"
    "phone_os/motion_service.cc"
    "phone_os/phone_app_host.cc"
    "phone_os/phone_app_registry.cc"
    "phone_os/phone_navigation.cc"
    "phone_os/phone_shell.cc"
    "phone_os/phone_system.cc"
    "phone_os/remote_input_controller.cc"
    "phone_os/voice_overlay_model.cc"
)

set(_rodak_ui_requires
    rodakos_core
    rodakos_cloud
    lvgl
    esp_lvgl_port
    esp_lcd
    rodak_appearance
    rodakos_fonts
    esp_board_manager
    esp_driver_i2c
)

if(NOT _rodak_ui_features OR "jpeg_alloc" IN_LIST _rodak_ui_features)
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

idf_component_register(
    SRCS ${_rodak_ui_srcs}
    INCLUDE_DIRS "." "rodakos_adapters" "phone_os" "phone_ui"
    REQUIRES ${_rodak_ui_requires}
)

if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    if(NOT CONFIG_LV_USE_CUSTOM_MALLOC)
        message(FATAL_ERROR "rodakos_ui requires CONFIG_LV_USE_CUSTOM_MALLOC=y for lvgl_psram_alloc.c")
    endif()
endif()

# LVGL's custom heap backend lives in rodakos_ui; LVGL's archive links after it, so pull the
# definitions in explicitly.
target_link_libraries(${COMPONENT_LIB} INTERFACE "-u lv_mem_init")
