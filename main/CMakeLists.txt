option(
    RODAKOS_HOME_HARDWARE_TEST_POPULATION
    "Enable the isolated three-page Home hardware test population"
    OFF
)

set(RODAK_OTA_FAULT_INJECTION_PHASE "" CACHE STRING
    "Main OTA reset-injection phase for journal recovery tests")
option(RODAKOS_RELEASE_TESTS "Enable serial release diagnostics and one-shot resource failure injection" OFF)
option(RODAKOS_CAMERA_TEST_PATTERN "Enable the GC0308 diagnostic test pattern" OFF)
option(RODAKOS_CAMERA_SENSOR_DIAGNOSTICS "Enable read-only GC0308 register diagnostics" OFF)
option(RODAKOS_CAMERA_SIGNAL_DIAGNOSTICS "Enable read-only DVP signal edge diagnostics" OFF)

if(NOT DEFINED RODAKOS_BOARD OR RODAKOS_BOARD STREQUAL "")
    set(rodakos_selected_board_candidates "")
    if(DEFINED BUILD_DIR AND NOT BUILD_DIR STREQUAL "")
        list(APPEND rodakos_selected_board_candidates "${BUILD_DIR}/rodakos_selected_board.cmake")
    endif()
    if(DEFINED CMAKE_BINARY_DIR AND NOT CMAKE_BINARY_DIR STREQUAL "")
        list(APPEND rodakos_selected_board_candidates "${CMAKE_BINARY_DIR}/rodakos_selected_board.cmake")
    endif()
    list(APPEND rodakos_selected_board_candidates
        "${CMAKE_CURRENT_LIST_DIR}/../build/rodakos_selected_board.cmake")
    foreach(rodakos_selected_board_file IN LISTS rodakos_selected_board_candidates)
        if(EXISTS "${rodakos_selected_board_file}")
            include("${rodakos_selected_board_file}")
            break()
        endif()
    endforeach()
endif()

if(DEFINED RODAKOS_BOARD AND NOT RODAKOS_BOARD STREQUAL "")
    set(rodakos_board "${RODAKOS_BOARD}")
else()
    set(rodakos_board "rymcu_bigsmart")
endif()

file(GLOB rodakos_board_json_files
    "${CMAKE_CURRENT_LIST_DIR}/../components/rodakos_hal_boards/boards/*/*/board.json"
)
set(rodakos_board_found OFF)
set(rodakos_board_is_headless OFF)
set(rodakos_board_chip "")
set(rodakos_board_ota_mode "")
set(rodakos_board_ota_target_slot "")
set(rodakos_board_console "")
set(rodakos_board_product_key "")
set(rodakos_board_type "")
set(rodakos_board_device_name "")
set(rodakos_board_hw_version "")

foreach(rodakos_board_json IN LISTS rodakos_board_json_files)
    file(READ "${rodakos_board_json}" rodakos_board_json_text)
    string(JSON candidate_board GET "${rodakos_board_json_text}" "board")
    if(candidate_board STREQUAL rodakos_board)
        string(JSON rodakos_board_is_headless GET "${rodakos_board_json_text}" "headless")
        string(JSON rodakos_board_chip GET "${rodakos_board_json_text}" "chip")
        string(JSON rodakos_board_ota_mode GET "${rodakos_board_json_text}" "ota_mode")
        string(JSON rodakos_board_ota_target_slot GET "${rodakos_board_json_text}" "ota_target_slot")
        string(JSON rodakos_board_console GET "${rodakos_board_json_text}" "console")
        string(JSON rodakos_board_product_key GET "${rodakos_board_json_text}" "product_key")
        string(JSON rodakos_board_type GET "${rodakos_board_json_text}" "board_type")
        string(JSON rodakos_board_device_name GET "${rodakos_board_json_text}" "device_name")
        string(JSON rodakos_board_hw_version GET "${rodakos_board_json_text}" "hardware_version")
        set(rodakos_board_found ON)
        break()
    endif()
endforeach()

if(NOT rodakos_board_found)
    message(FATAL_ERROR "Unsupported RODAKOS_BOARD '${rodakos_board}'")
endif()

if(rodakos_board_is_headless)
    set(HEADLESS_SOURCES
        "main.cc"
        "headless_runtime.cc"
        "settings.cc"
        "factory_reset.cc"
        "iot_kit/temp_humidity_codec.cc"
        "iot_kit/temp_humidity_i2c_sensor.cc"
        "iot_kit/sensor_hub_service.cc"
        "iot_kit/headless_status_led.cc"
        "rodakos_adapters/board_device_adapter.cc"
        "rodakos_adapters/wifi_connection_policy.cc"
        "rodakos_adapters/wifi_adapter.cc"
        "rodakos_adapters/wifi_config.cc"
        "phone_os/task-retirement.cc"
        "phone_os/light_service.cc"
        "phone_os/time_service.cc"
        "phone_os/battery_level_model.cc"
        "phone_os/battery_monitor.cc"
        "phone_os/device_cloud_config.cc"
        "phone_os/device_cloud_http.cc"
        "phone_os/device_cloud_json.cc"
        "phone_os/device_cloud_nvs.cc"
        "phone_os/device_cloud_transactions.cc"
        "phone_os/device_pairing_protocol.cc"
        "phone_os/realtime_voice_contract.cc"
        "phone_os/server_trust.cc"
        "phone_os/server_trust_route.cc"
        "phone_os/server_trust_transport.cc"
        "phone_os/server_trust_discovery.cc"
        "phone_os/trust_setup_protocol.cc"
        "phone_os/trust_setup_transport.cc"
        "phone_os/lan_onboarding_service.cc"
        "phone_os/serial_console_transport.cc"
        "phone_os/serial_provisioning_protocol.cc"
        "phone_os/serial_provisioning_binding.cc"
        "phone_os/serial_provisioning_service.cc"
        "phone_os/internal_work_slot.cc"
        "phone_os/ota_direct_ab.cc"
        "phone_os/ota_update_service.cc"
        "phone_os/mqtt_command_ledger.cc"
        "phone_os/mqtt_credential_refresh_policy.cc"
        "phone_os/mqtt_light_effect.cc"
        "phone_os/mqtt_volume_effect.cc"
        "phone_os/mqtt_dispatch_handler.cc"
        "phone_os/mqtt_ota_appearance_handler.cc"
        "phone_os/mqtt_shadow_effects_handler.cc"
        "phone_os/mqtt_stream_handler.cc"
        "phone_os/unified_mqtt_service.cc"
        "phone_os/product_stage_runner.cc"
    )
    set(HEADLESS_REQUIRES
        nvs_flash
        esp_wifi
        esp_adc
        esp_http_client
        mqtt
        esp_netif
        lwip
        esp_board_manager
        esp_driver_i2c
        esp_driver_uart
        esp_driver_gpio
        app_update
        bootloader_support
        esp_app_format
        esp_timer
        heap
        mbedtls
        protocomm
        rodak_ota_state
        led_strip
        spi_flash
        mdns
        cjson
        button
    )
    if(NOT IDF_TARGET STREQUAL "esp32" AND NOT rodakos_board_chip STREQUAL "esp32" AND NOT rodakos_board_console STREQUAL "uart")
        list(APPEND HEADLESS_REQUIRES esp_driver_usb_serial_jtag)
    endif()

    idf_component_register(
        SRCS ${HEADLESS_SOURCES}
        INCLUDE_DIRS "." "iot_kit" "rodakos_adapters" "phone_os"
        REQUIRES ${HEADLESS_REQUIRES}
    )

    set(rodakos_ota_direct_ab 0)
    if(rodakos_board_ota_mode STREQUAL "direct_ab")
        set(rodakos_ota_direct_ab 1)
    endif()

    target_compile_definitions(${COMPONENT_LIB} PRIVATE
        RODAKOS_HEADLESS=1
        RODAKOS_OTA_DIRECT_AB=${rodakos_ota_direct_ab}
        RODAKOS_BOARD_NAME="${rodakos_board}"
        RODAKOS_PRODUCT_KEY="${rodakos_board_product_key}"
        RODAKOS_BOARD_TYPE="${rodakos_board_type}"
        RODAKOS_DEVICE_DISPLAY_NAME="${rodakos_board_device_name}"
        RODAKOS_HARDWARE_VERSION="${rodakos_board_hw_version}"
        RODAKOS_OTA_TARGET_SLOT="${rodakos_board_ota_target_slot}"
    )
    if(rodakos_board_console STREQUAL "uart")
        target_compile_definitions(${COMPONENT_LIB} PRIVATE RODAKOS_CONSOLE_UART=1)
    elseif(rodakos_board_console STREQUAL "dual_uart_usb_jtag")
        target_compile_definitions(${COMPONENT_LIB} PRIVATE RODAKOS_CONSOLE_DUAL_UART_USB_JTAG=1)
    endif()
    return()
endif()

set(SOURCES
    "main.cc"
    "settings.cc"
    "usb_msc_mode.cc"
    "factory_reset.cc"
    "rodakos_adapters/audio_codec_input.cc"
    "rodakos_adapters/audio_codec_output.cc"
    "rodakos_adapters/board_device_adapter.cc"
    "rodakos_adapters/backlight_adapter.cc"
    "rodakos_adapters/camera_device.cc"
    "rodakos_adapters/qmi8658_motion_sensor.cc"
    "rodakos_adapters/wifi_connection_policy.cc"
    "rodakos_adapters/wifi_adapter.cc"
    "rodakos_adapters/wifi_config.cc"
    "rodakos_adapters/file_service.cc"
    "rodakos_adapters/file_directory.cc"
    "rodakos_adapters/file_path_lease.cc"
    "rodakos_adapters/file_writer.cc"
    "phone_os/phone_app_registry.cc"
    "phone_os/phone_app_host.cc"
    "phone_os/phone_navigation.cc"
    "phone_os/deferred_navigation.cc"
    "phone_os/task-retirement.cc"
    "phone_os/phone_system.cc"
    "phone_os/phone_shell.cc"
    "phone_os/input_router.cc"
    "phone_os/audio_focus_service.cc"
    "phone_os/audio_output_service.cc"
    "phone_os/audio_service.cc"
    "phone_os/music_player_service.cc"
    "phone_os/recording_service.cc"
    "phone_os/light_service.cc"
    "phone_os/motion_service.cc"
    "phone_os/button_binding_service.cc"
    "phone_os/camera_service.cc"
    "phone_os/camera_signal_diagnostics.cc"
    "phone_os/camera-teardown-diagnostics.cc"
    "phone_os/webrtc_camera_service.cc"
    "phone_os/display_service.cc"
    "phone_os/screen_jpeg_allocation.cc"
    "phone_os/webrtc_display_service.cc"
    "phone_os/time_service.cc"
    "phone_os/lunar_calendar.cc"
    "phone_os/voice_audio_frontend.cc"
    "phone_os/voice_diagnostic_audio_buffer.cc"
    "phone_os/voice_wake_evaluator.cc"
    "phone_os/voice_wake_frontend.cc"
    "phone_os/voice_wake_echo_diagnostic.cc"
    "phone_os/voice_serial_diagnostics.cc"
    "phone_os/voice_identity.cc"
    "phone_os/voice_identity_record.cc"
    "phone_os/voice_aec_diagnostic_console.cc"
    "phone_os/voice_aec_diagnostic_capture.cc"
    "phone_os/voice_pcm_assembler.cc"
    "phone_os/voice_assistant_reconnect_coordinator.cc"
    "phone_os/voice_assistant_service.cc"
    "phone_os/mqtt_volume_effect.cc"
    "phone_os/mqtt_command_ledger.cc"
    "phone_os/remote_input_controller.cc"
    "phone_os/mqtt_light_effect.cc"
    "phone_os/voice_conversation_policy.cc"
    "phone_os/voice_status_light_model.cc"
    "phone_os/voice_caption_timeline.cc"
    "phone_os/voice_overlay_model.cc"
    "phone_os/voice_status_light_service.cc"
    "phone_os/voice_barge_in_policy.cc"
    "phone_os/voice_mic_selector.cc"
    "phone_os/voice_playback_queue.cc"
    "phone_os/voice_assistant_transport.cc"
    "phone_os/voice_recorder_service.cc"
    "phone_os/voice_wake_settings.cc"
    "phone_os/voice_wake_service.cc"
    "phone_os/wake_on_lan_packet.cc"
    "phone_os/wake_on_lan_service.cc"
    "phone_os/cloud_binding_coordinator.cc"
    "phone_os/device_cloud_config.cc"
    "phone_os/device_cloud_http.cc"
    "phone_os/device_cloud_json.cc"
    "phone_os/device_cloud_nvs.cc"
    "phone_os/device_cloud_transactions.cc"
    "phone_os/server_trust.cc"
    "phone_os/server_trust_route.cc"
    "phone_os/server_trust_transport.cc"
    "phone_os/server_trust_discovery.cc"
    "phone_os/trust_setup_protocol.cc"
    "phone_os/trust_setup_transport.cc"
    "phone_os/lan_onboarding_service.cc"
    "phone_os/device_pairing_protocol.cc"
    "phone_os/battery_level_model.cc"
    "phone_os/battery_monitor.cc"
    "phone_os/serial_console_transport.cc"
    "phone_os/serial_provisioning_protocol.cc"
    "phone_os/setup_qr_payload.cc"
    "phone_os/setup_qr_decoder.cc"
    "phone_os/camera_calibration.cc"
    "phone_os/camera_calibration_service.cc"
    "phone_os/setup_qr_provisioning.cc"
    "phone_os/setup_qr_provisioning_store.cc"
    "phone_os/setup_qr_scan_service.cc"
    "phone_os/serial_provisioning_binding.cc"
    "phone_os/serial_provisioning_service.cc"
    "phone_os/mqtt_credential_refresh_policy.cc"
    "phone_os/internal_work_slot.cc"
    "phone_os/ota_direct_ab.cc"
    "phone_os/ota_update_service.cc"
    "phone_os/appearance_service.cc"
    "phone_os/inbox_model.cc"
    "phone_os/inbox_service.cc"
    "phone_os/unified_mqtt_service.cc"
    "phone_os/mqtt_dispatch_handler.cc"
    "phone_os/mqtt_ota_appearance_handler.cc"
    "phone_os/mqtt_shadow_effects_handler.cc"
    "phone_os/mqtt_stream_handler.cc"
    "phone_os/product_stage_runner.cc"
    "phone_os/realtime_voice_transport.cc"
    "phone_os/realtime_voice_frame_assembler.cc"
    "phone_os/realtime_voice_contract.cc"
    "phone_os/realtime_voice_reconnect_policy.cc"
    "phone_os/web_file_system_service.cc"
    "phone_os/web_access_guard.cc"
    "phone_ui/phone_ui.cc"
    "phone_ui/lvgl_psram_alloc.c"
    "phone_ui/boot_animation.cc"
    "phone_ui/phone_fonts.cc"
    "phone_ui/phone_theme.cc"
    "phone_ui/phone_screen.cc"
    "phone_ui/phone_components.cc"
    "phone_ui/rodakos_layout.cc"
    "phone_ui/rodakos_list.cc"
    "phone_ui/rodakos_theme.cc"
    "phone_ui/theme_presets.cc"
    "phone_ui/soft_keyboard.cc"
    "phone_ui/image_library.cc"
    "phone_ui/jpg/jpeg_to_image.c"
    "apps/built_in_apps.cc"
    "apps/home/home_layout_model.cc"
    "apps/home/home_layout_codec.cc"
    "apps/home/home_layout_store.cc"
    "apps/home/home_collection_modal.cc"
    "apps/home/home_arrange_controller.cc"
    "apps/home/home_app.cc"
    "apps/settings/settings_app.cc"
    "apps/settings/settings_app_internal.cc"
    "apps/settings/settings_buttons_page.cc"
    "apps/settings/settings_datetime_page.cc"
    "apps/settings/settings_device_cloud_page.cc"
    "apps/settings/settings_lan_onboarding_page.cc"
    "apps/settings/settings_setup_qr_page.cc"
    "apps/settings/device_cloud_page_model.cc"
    "apps/settings/settings_main_page.cc"
    "apps/settings/settings_system_shell_page.cc"
    "apps/settings/settings_usb_disk.cc"
    "apps/settings/settings_factory_reset.cc"
    "apps/settings/settings_web_files_page.cc"
    "apps/settings/settings_wifi_page.cc"
    "apps/photos/photos_app.cc"
    "apps/camera/camera_app.cc"
    "apps/camera/camera_calibration_page.cc"
    "apps/clock/clock_app.cc"
    "apps/calendar/calendar_app.cc"
    "apps/file_manager/file_manager_app.cc"
    "apps/gyro/gyro_app.cc"
    "apps/music/music_app.cc"
    "apps/recorder/recorder_app.cc"
    "apps/assistant/assistant_app.cc"
    "apps/system_info/system_info_app.cc"
    "apps/smart/smart_app.cc"
    "apps/wol/wol_device_codec.cc"
    "apps/wol/wol_device_store.cc"
    "apps/wol/wol_app.cc"
    "apps/messages/messages_app.cc"
    "apps/themes/themes_app.cc"
)

if(RODAKOS_HOME_HARDWARE_TEST_POPULATION)
    list(APPEND SOURCES "apps/home/home_hardware_test_population.cc")
endif()

set(VOICE_OBSERVER_LDFRAGMENTS)
if(RODAKOS_RELEASE_TESTS)
    list(APPEND SOURCES "phone_os/release_test_wiring.cc"
        "phone_os/voice_lifecycle_diagnostic.cc" "phone_os/voice_tick_observer.cc"
        "phone_os/voice_feed_progress_observer.cc" "phone_os/voice_prepare_priority_observer.cc"
        "phone_os/voice_prepare_priority_diagnostic.cc" "phone_os/lvgl_alloc_failure.cc")
    list(APPEND VOICE_OBSERVER_LDFRAGMENTS "voice_feed_progress.lf")
endif()

idf_component_register(
    SRCS ${SOURCES}
    INCLUDE_DIRS "." "rodakos_adapters" "phone_os" "phone_ui" "apps"
    LDFRAGMENTS ${VOICE_OBSERVER_LDFRAGMENTS}
    REQUIRES
        lvgl
        esp_lvgl_port
        nvs_flash
        esp_wifi
        esp_adc
        esp_http_server
        esp_http_client
        mqtt
        esp_netif
        lwip
        esp_board_manager
        esp_driver_i2c
        esp_driver_pcnt
        esp_driver_uart
        esp_driver_usb_serial_jtag
        espressif__esp_websocket_client
        esp_peer
        espressif__esp_codec_dev
        espressif__esp-sr
        78__esp-opus
        78__esp-opus-encoder
        chmorgan__esp-libhelix-mp3
        app_update
        bootloader_support
        esp_app_format
        esp_timer
        heap
        esp_psram
        mbedtls
        protocomm
        rodak_ota_state
        rodak_appearance
        led_strip
        spi_flash
        fatfs
        sdmmc
        esp_tinyusb
        esp_new_jpeg
        rodakos_fonts
        quirc
)

# LVGL's custom heap backend lives in main; LVGL's archive links after it, so pull the
# definitions in explicitly.
target_link_libraries(${COMPONENT_LIB} INTERFACE "-u lv_mem_init")

target_link_options(${COMPONENT_LIB} INTERFACE
    "-Wl,--wrap=jpeg_calloc"
    "-Wl,--wrap=jpeg_calloc_inner"
    "-Wl,--wrap=jpeg_calloc_align"
    "-Wl,--wrap=jpeg_calloc_align_inner"
)



if(RODAKOS_RELEASE_TESTS)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE RODAKOS_RELEASE_TESTS=1)
    # lvgl_alloc_failure.cc fails selected LVGL-task allocations for release tests.
    target_link_options(${COMPONENT_LIB} INTERFACE
        "-Wl,--wrap=heap_caps_malloc_default"
        "-Wl,--wrap=heap_caps_realloc_default")
    message(WARNING "RodakOS serial release diagnostics are ENABLED; this is not a production build")
endif()

if(RODAKOS_CAMERA_TEST_PATTERN)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE RODAKOS_CAMERA_TEST_PATTERN=1)
    message(WARNING "RodakOS Camera test pattern is ENABLED; this is not a production build")
endif()

if(RODAKOS_CAMERA_SENSOR_DIAGNOSTICS)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE RODAKOS_CAMERA_SENSOR_DIAGNOSTICS=1)
    message(WARNING "RodakOS Camera sensor diagnostics are ENABLED; this is not a production build")
endif()

if(RODAKOS_CAMERA_SIGNAL_DIAGNOSTICS)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE RODAKOS_CAMERA_SIGNAL_DIAGNOSTICS=1)
    message(WARNING "RodakOS Camera DVP signal diagnostics are ENABLED; this is not a production build")
endif()

if(RODAKOS_HOME_HARDWARE_TEST_POPULATION)
    target_compile_definitions(
        ${COMPONENT_LIB}
        PRIVATE RODAKOS_HOME_HARDWARE_TEST_POPULATION=1
    )
    message(WARNING
        "RodakOS Home hardware-test population is ENABLED; this is not a production build"
    )
endif()

# ESP-SR normally flashes models into a dedicated partition. RodakOS has an
# immutable Recovery layout, so generate the selected MultiNet bundle and embed
# it in ota_0 instead of changing the partition table.
idf_component_get_property(ESP_SR_COMPONENT_DIR espressif__esp-sr COMPONENT_DIR)
idf_component_get_property(ESP_DSP_COMPONENT_LIB espressif__esp-dsp COMPONENT_LIB)
idf_build_get_property(RODAKOS_BUILD_DIR BUILD_DIR)
set(RODAKOS_SR_MODELS_BIN "${RODAKOS_BUILD_DIR}/srmodels/srmodels.bin")
file(GLOB_RECURSE RODAKOS_SR_MODEL_INPUTS CONFIGURE_DEPENDS
    "${ESP_SR_COMPONENT_DIR}/model/*"
)

# ESP-DSP 1.6.0 relies on transitive math declarations that GCC 15 no longer
# places in std::. Keep the managed component untouched and inject <cmath>.
target_compile_options(${ESP_DSP_COMPONENT_LIB} PRIVATE
    $<$<COMPILE_LANGUAGE:CXX>:-include>
    $<$<COMPILE_LANGUAGE:CXX>:cmath>
)

# ESP-SR 2.2.x is built against newlib and its prebuilt FST library references
# the legacy byte-table symbol. IDF 6 uses picolibc, where the same table base
# is exposed as `_ctype_b + 127` but the `_ctype_` symbol is no longer emitted.
if(IDF_VERSION_MAJOR GREATER_EQUAL 6)
    idf_build_set_property(
        LINK_OPTIONS
        "-Wl,--defsym=_ctype_=_ctype_b+127"
        APPEND
    )
endif()

add_custom_command(
    OUTPUT "${RODAKOS_SR_MODELS_BIN}"
    COMMAND "${PYTHON}" "${ESP_SR_COMPONENT_DIR}/model/movemodel.py"
            -d1 "${SDKCONFIG}"
            -d2 "${ESP_SR_COMPONENT_DIR}"
            -d3 "${RODAKOS_BUILD_DIR}"
    DEPENDS "${SDKCONFIG}" ${RODAKOS_SR_MODEL_INPUTS}
    COMMENT "Pack embedded RodakOS voice models"
    VERBATIM
)

target_add_binary_data(${COMPONENT_LIB} "phone_os/web_files_page.html" TEXT)
# Generated by tools/camera_calibration_chart.py; served at /calibration-chart.
target_add_binary_data(${COMPONENT_LIB} "phone_os/camera_chart_page.html" TEXT)

target_add_binary_data(
    ${COMPONENT_LIB}
    "${RODAKOS_SR_MODELS_BIN}"
    BINARY
    RENAME_TO rodakos_voice_models
    DEPENDS "${SDKCONFIG}" ${RODAKOS_SR_MODEL_INPUTS}
)
