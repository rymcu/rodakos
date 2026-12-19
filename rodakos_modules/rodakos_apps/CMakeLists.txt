# Requirements are expanded before Kconfig exists, so apps, pages and REQUIRES are all selected
# from the Stage A feature list in both the early-expansion and the real component pass.
idf_build_get_property(_rodak_apps_features RODAKOS_FEATURES_CSV)
if(NOT _rodak_apps_features)
    message(FATAL_ERROR "rodakos_apps needs the RODAKOS_FEATURES_CSV build property")
endif()
string(REPLACE "," ";" _rodak_apps_features "${_rodak_apps_features}")
if(NOT "ui" IN_LIST _rodak_apps_features)
    message(FATAL_ERROR "rodakos_apps requires the 'ui' Stage A feature")
endif()

set(_rodak_apps_feature_macros
    "storage:RODAKOS_APP_HAS_STORAGE"
    "usb_msc:RODAKOS_APP_HAS_USB_MSC"
    "jpeg_alloc:RODAKOS_APP_HAS_JPEG_ALLOC"
    "audio:RODAKOS_APP_HAS_AUDIO"
    "voice:RODAKOS_APP_HAS_VOICE"
    "camera:RODAKOS_APP_HAS_CAMERA"
    "appearance:RODAKOS_APP_HAS_APPEARANCE"
    "motion:RODAKOS_APP_HAS_MOTION"
)
# apps/app_features.h rejects a partial set, so every macro is always defined as 0 or 1.
set(_rodak_apps_definitions "")
foreach(_rodak_apps_pair IN LISTS _rodak_apps_feature_macros)
    string(REPLACE ":" ";" _rodak_apps_pair "${_rodak_apps_pair}")
    list(GET _rodak_apps_pair 0 _rodak_apps_feat)
    list(GET _rodak_apps_pair 1 _rodak_apps_macro)
    if(_rodak_apps_feat IN_LIST _rodak_apps_features)
        set(_rodak_apps_has_${_rodak_apps_feat} ON)
        list(APPEND _rodak_apps_definitions "${_rodak_apps_macro}=1")
    else()
        set(_rodak_apps_has_${_rodak_apps_feat} OFF)
        list(APPEND _rodak_apps_definitions "${_rodak_apps_macro}=0")
    endif()
endforeach()

# Home and the Settings core pages are always built. The fourteen optional apps are Stage B
# leaves of Kconfig.projbuild and are trimmed from SRCS only after Kconfig has resolved them.
set(_rodak_app_srcs
    "apps/built_in_apps.cc"
    "apps/calendar/calendar_app.cc"
    "apps/clock/clock_app.cc"
    "apps/home/home_app.cc"
    "apps/home/home_arrange_controller.cc"
    "apps/home/home_collection_modal.cc"
    "apps/home/home_layout_codec.cc"
    "apps/home/home_layout_model.cc"
    "apps/home/home_layout_store.cc"
    "apps/messages/messages_app.cc"
    "apps/settings/device_cloud_page_model.cc"
    "apps/settings/settings_app.cc"
    "apps/settings/settings_app_internal.cc"
    "apps/settings/settings_buttons_page.cc"
    "apps/settings/settings_datetime_page.cc"
    "apps/settings/settings_device_cloud_page.cc"
    "apps/settings/settings_factory_reset.cc"
    "apps/settings/settings_lan_onboarding_page.cc"
    "apps/settings/settings_main_page.cc"
    "apps/settings/settings_system_shell_page.cc"
    "apps/settings/settings_wifi_page.cc"
    "apps/smart/smart_app.cc"
    "apps/system_info/system_info_app.cc"
    "apps/wol/wol_app.cc"
    "apps/wol/wol_device_codec.cc"
    "apps/wol/wol_device_store.cc"
)

set(_rodak_apps_requires
    rodakos_core
    rodakos_cloud
    rodakos_ui
)

if(_rodak_apps_has_storage)
    list(APPEND _rodak_apps_requires rodakos_storage)
    list(APPEND _rodak_app_srcs "apps/settings/settings_web_files_page.cc")
    if(_rodak_apps_has_jpeg_alloc)
        list(APPEND _rodak_app_srcs
            "apps/file_manager/file_manager_app.cc"
            "apps/photos/photos_app.cc"
        )
    endif()
endif()
# Only the USB disk page uses rodakos_usb_msc, and it exports the SD card through storage.
if(_rodak_apps_has_usb_msc AND _rodak_apps_has_storage)
    list(APPEND _rodak_apps_requires rodakos_usb_msc)
    list(APPEND _rodak_app_srcs "apps/settings/settings_usb_disk.cc")
endif()
if(_rodak_apps_has_audio)
    list(APPEND _rodak_apps_requires rodakos_audio)
    if(_rodak_apps_has_storage)
        list(APPEND _rodak_app_srcs
            "apps/music/music_app.cc"
            "apps/recorder/recorder_app.cc"
        )
    endif()
endif()
if(_rodak_apps_has_voice)
    list(APPEND _rodak_apps_requires rodakos_voice)
    if(_rodak_apps_has_audio)
        list(APPEND _rodak_app_srcs "apps/assistant/assistant_app.cc")
    endif()
endif()
if(_rodak_apps_has_camera)
    list(APPEND _rodak_apps_requires rodakos_camera)
    list(APPEND _rodak_app_srcs "apps/settings/settings_setup_qr_page.cc")
    if(_rodak_apps_has_storage AND _rodak_apps_has_jpeg_alloc)
        list(APPEND _rodak_app_srcs
            "apps/camera/camera_app.cc"
            "apps/camera/camera_calibration_page.cc"
        )
    endif()
endif()
if(_rodak_apps_has_appearance)
    list(APPEND _rodak_apps_requires rodak_appearance)
    list(APPEND _rodak_app_srcs "apps/themes/themes_app.cc")
endif()
if(_rodak_apps_has_motion)
    list(APPEND _rodak_app_srcs "apps/gyro/gyro_app.cc")
endif()

# Stage B app leaves. The early-expansion pass runs before Kconfig has produced any value, so
# it keeps every source and REQUIRES never depends on CONFIG. A configured pass without one of the
# leaf symbols has not resolved this component's Kconfig; that must not read as "disabled".
set(_rodak_apps_base_leaves
    "CALENDAR:apps/calendar/calendar_app.cc"
    "CLOCK:apps/clock/clock_app.cc"
    "MESSAGES:apps/messages/messages_app.cc"
    "SMART:apps/smart/smart_app.cc"
    "SYSTEM_INFO:apps/system_info/system_info_app.cc"
    "WOL:apps/wol/wol_app.cc|apps/wol/wol_device_codec.cc|apps/wol/wol_device_store.cc"
    "ASSISTANT:apps/assistant/assistant_app.cc"
    "CAMERA:apps/camera/camera_app.cc|apps/camera/camera_calibration_page.cc"
    "FILES:apps/file_manager/file_manager_app.cc"
    "GYRO:apps/gyro/gyro_app.cc"
    "MUSIC:apps/music/music_app.cc"
    "PHOTOS:apps/photos/photos_app.cc"
    "RECORDER:apps/recorder/recorder_app.cc"
    "THEMES:apps/themes/themes_app.cc"
)
if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    foreach(_rodak_apps_leaf IN LISTS _rodak_apps_base_leaves)
        if(NOT _rodak_apps_leaf MATCHES "^([A-Z_]+):([^:;]+)$")
            message(FATAL_ERROR "Malformed rodakos_apps base-app leaf '${_rodak_apps_leaf}'")
        endif()
        set(_rodak_apps_symbol "CONFIG_RODAKOS_APP_${CMAKE_MATCH_1}")
        string(REPLACE "|" ";" _rodak_apps_leaf_srcs "${CMAKE_MATCH_2}")
        if(NOT DEFINED ${_rodak_apps_symbol})
            message(FATAL_ERROR
                "rodakos_apps: ${_rodak_apps_symbol} is missing from the resolved sdkconfig")
        endif()
        if(NOT ${_rodak_apps_symbol})
            list(REMOVE_ITEM _rodak_app_srcs ${_rodak_apps_leaf_srcs})
        endif()
    endforeach()
    if(_rodak_apps_has_storage AND DEFINED CONFIG_RODAKOS_STORAGE_WEB_FILES
            AND NOT CONFIG_RODAKOS_STORAGE_WEB_FILES)
        list(REMOVE_ITEM _rodak_app_srcs "apps/settings/settings_web_files_page.cc")
    endif()
    if(_rodak_apps_has_audio AND DEFINED CONFIG_RODAKOS_AUDIO_MUSIC_PLAYER
            AND NOT CONFIG_RODAKOS_AUDIO_MUSIC_PLAYER)
        list(REMOVE_ITEM _rodak_app_srcs "apps/music/music_app.cc")
    endif()
    if(_rodak_apps_has_audio AND DEFINED CONFIG_RODAKOS_AUDIO_RECORDER
            AND NOT CONFIG_RODAKOS_AUDIO_RECORDER)
        list(REMOVE_ITEM _rodak_app_srcs "apps/recorder/recorder_app.cc")
    endif()
    if(_rodak_apps_has_camera AND DEFINED CONFIG_RODAKOS_CAMERA_SETUP_QR
            AND NOT CONFIG_RODAKOS_CAMERA_SETUP_QR)
        list(REMOVE_ITEM _rodak_app_srcs "apps/settings/settings_setup_qr_page.cc")
    endif()
    if(_rodak_apps_has_camera AND DEFINED CONFIG_RODAKOS_CAMERA_CALIBRATION
            AND NOT CONFIG_RODAKOS_CAMERA_CALIBRATION)
        list(REMOVE_ITEM _rodak_app_srcs "apps/camera/camera_calibration_page.cc")
    endif()
endif()

if(RODAKOS_HOME_HARDWARE_TEST_POPULATION)
    list(APPEND _rodak_app_srcs "apps/home/home_hardware_test_population.cc")
endif()

idf_component_register(
    SRCS ${_rodak_app_srcs}
    INCLUDE_DIRS "." "apps"
    REQUIRES ${_rodak_apps_requires}
)

target_compile_definitions(${COMPONENT_LIB} PRIVATE ${_rodak_apps_definitions})

if(RODAKOS_HOME_HARDWARE_TEST_POPULATION)
    target_compile_definitions(
        ${COMPONENT_LIB}
        PRIVATE RODAKOS_HOME_HARDWARE_TEST_POPULATION=1
    )
    message(WARNING
        "RodakOS Home hardware-test population is ENABLED; this is not a production build"
    )
endif()
