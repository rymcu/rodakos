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
    idf_component_register(
        SRCS
            "main.cc"
            "headless_runtime.cc"
        INCLUDE_DIRS "."
        REQUIRES
            rodakos_core
            rodakos_cloud
            rodakos_iot_kit
    )
    return()
endif()

set(SOURCES
    "main.cc"
    "rodakos_adapters/camera_device.cc"
    "phone_os/camera_service.cc"
    "phone_os/camera_signal_diagnostics.cc"
    "phone_os/camera-teardown-diagnostics.cc"
    "phone_os/webrtc_camera_service.cc"
    "phone_os/webrtc_display_service.cc"
    "phone_os/setup_qr_payload.cc"
    "phone_os/setup_qr_decoder.cc"
    "phone_os/camera_calibration.cc"
    "phone_os/camera_calibration_service.cc"
    "phone_os/setup_qr_provisioning.cc"
    "phone_os/setup_qr_provisioning_store.cc"
    "phone_os/setup_qr_scan_service.cc"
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
    INCLUDE_DIRS "." "rodakos_adapters" "phone_os" "apps"
    LDFRAGMENTS ${VOICE_OBSERVER_LDFRAGMENTS}
    REQUIRES
        rodakos_core
        rodakos_cloud
        rodakos_storage
        rodakos_ui
        rodakos_audio
        rodakos_voice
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
        rodakos_usb_msc
        rodakos_jpeg_alloc
        rodakos_fonts
        quirc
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

# Generated by tools/camera_calibration_chart.py; served at /calibration-chart.
target_add_binary_data(${COMPONENT_LIB} "phone_os/camera_chart_page.html" TEXT)
