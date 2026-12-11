set(_rodak_app_srcs
    "apps/assistant/assistant_app.cc"
    "apps/built_in_apps.cc"
    "apps/calendar/calendar_app.cc"
    "apps/camera/camera_app.cc"
    "apps/camera/camera_calibration_page.cc"
    "apps/clock/clock_app.cc"
    "apps/file_manager/file_manager_app.cc"
    "apps/gyro/gyro_app.cc"
    "apps/home/home_app.cc"
    "apps/home/home_arrange_controller.cc"
    "apps/home/home_collection_modal.cc"
    "apps/home/home_layout_codec.cc"
    "apps/home/home_layout_model.cc"
    "apps/home/home_layout_store.cc"
    "apps/messages/messages_app.cc"
    "apps/music/music_app.cc"
    "apps/photos/photos_app.cc"
    "apps/recorder/recorder_app.cc"
    "apps/settings/device_cloud_page_model.cc"
    "apps/settings/settings_app.cc"
    "apps/settings/settings_app_internal.cc"
    "apps/settings/settings_buttons_page.cc"
    "apps/settings/settings_datetime_page.cc"
    "apps/settings/settings_device_cloud_page.cc"
    "apps/settings/settings_factory_reset.cc"
    "apps/settings/settings_lan_onboarding_page.cc"
    "apps/settings/settings_main_page.cc"
    "apps/settings/settings_setup_qr_page.cc"
    "apps/settings/settings_system_shell_page.cc"
    "apps/settings/settings_usb_disk.cc"
    "apps/settings/settings_web_files_page.cc"
    "apps/settings/settings_wifi_page.cc"
    "apps/smart/smart_app.cc"
    "apps/system_info/system_info_app.cc"
    "apps/themes/themes_app.cc"
    "apps/wol/wol_app.cc"
    "apps/wol/wol_device_codec.cc"
    "apps/wol/wol_device_store.cc"
)
if(RODAKOS_HOME_HARDWARE_TEST_POPULATION)
    list(APPEND _rodak_app_srcs "apps/home/home_hardware_test_population.cc")
endif()

idf_component_register(
    SRCS ${_rodak_app_srcs}
    INCLUDE_DIRS "." "apps"
    REQUIRES
        rodakos_core
        rodakos_cloud
        rodakos_storage
        rodakos_usb_msc
        rodakos_ui
        rodakos_audio
        rodakos_voice
        rodakos_camera
)

if(RODAKOS_HOME_HARDWARE_TEST_POPULATION)
    target_compile_definitions(
        ${COMPONENT_LIB}
        PRIVATE RODAKOS_HOME_HARDWARE_TEST_POPULATION=1
    )
    message(WARNING
        "RodakOS Home hardware-test population is ENABLED; this is not a production build"
    )
endif()
