if(NOT DEFINED RODAKOS_BOARD OR RODAKOS_BOARD STREQUAL "")
    set(_rodak_sel_candidates "")
    if(DEFINED BUILD_DIR AND NOT BUILD_DIR STREQUAL "")
        list(APPEND _rodak_sel_candidates "${BUILD_DIR}/rodakos_selected_board.cmake")
    endif()
    if(DEFINED CMAKE_BINARY_DIR AND NOT CMAKE_BINARY_DIR STREQUAL "")
        list(APPEND _rodak_sel_candidates "${CMAKE_BINARY_DIR}/rodakos_selected_board.cmake")
    endif()
    list(APPEND _rodak_sel_candidates "${CMAKE_SOURCE_DIR}/build/rodakos_selected_board.cmake")
    foreach(_rodak_sel_file IN LISTS _rodak_sel_candidates)
        if(EXISTS "${_rodak_sel_file}")
            include("${_rodak_sel_file}")
            break()
        endif()
    endforeach()
endif()
if(DEFINED RODAKOS_BOARD AND NOT RODAKOS_BOARD STREQUAL "")
    set(_rodak_board "${RODAKOS_BOARD}")
else()
    set(_rodak_board "rymcu_bigsmart")
endif()
file(GLOB _rodak_board_jsons
    "${CMAKE_SOURCE_DIR}/components/rodakos_hal_boards/boards/*/*/board.json"
)
set(_rodak_board_found OFF)
set(_rodak_is_headless OFF)
set(_rodak_chip "")
set(_rodak_ota_mode "")
set(_rodak_ota_target_slot "")
set(_rodak_console "")
set(_rodak_product_key "")
set(_rodak_board_type "")
set(_rodak_device_name "")
set(_rodak_hw_version "")
foreach(_rodak_bj IN LISTS _rodak_board_jsons)
    file(READ "${_rodak_bj}" _rodak_bj_text)
    string(JSON _cand_board GET "${_rodak_bj_text}" "board")
    if(_cand_board STREQUAL _rodak_board)
        string(JSON _rodak_is_headless GET "${_rodak_bj_text}" "headless")
        string(JSON _rodak_chip GET "${_rodak_bj_text}" "chip")
        string(JSON _rodak_ota_mode GET "${_rodak_bj_text}" "ota_mode")
        string(JSON _rodak_ota_target_slot GET "${_rodak_bj_text}" "ota_target_slot")
        string(JSON _rodak_console GET "${_rodak_bj_text}" "console")
        string(JSON _rodak_product_key GET "${_rodak_bj_text}" "product_key")
        string(JSON _rodak_board_type GET "${_rodak_bj_text}" "board_type")
        string(JSON _rodak_device_name GET "${_rodak_bj_text}" "device_name")
        string(JSON _rodak_hw_version GET "${_rodak_bj_text}" "hardware_version")
        set(_rodak_board_found ON)
        break()
    endif()
endforeach()
if(NOT _rodak_board_found)
    message(FATAL_ERROR "Unsupported RODAKOS_BOARD '${_rodak_board}'")
endif()
set(_rodak_cloud_requires
    rodakos_core
    rodak_ota_state
    esp_http_client
    mqtt
    mdns
    cjson
    protocomm
    mbedtls
    app_update
    bootloader_support
    esp_app_format
    esp_driver_uart
)
if(NOT IDF_TARGET STREQUAL "esp32" AND NOT _rodak_chip STREQUAL "esp32" AND NOT _rodak_console STREQUAL "uart")
    list(APPEND _rodak_cloud_requires esp_driver_usb_serial_jtag)
endif()

idf_component_register(
    SRCS
        "phone_os/cloud_binding_coordinator.cc"
        "phone_os/device_cloud_config.cc"
        "phone_os/device_cloud_http.cc"
        "phone_os/device_cloud_json.cc"
        "phone_os/device_cloud_nvs.cc"
        "phone_os/device_cloud_transactions.cc"
        "phone_os/device_pairing_protocol.cc"
        "phone_os/inbox_model.cc"
        "phone_os/inbox_service.cc"
        "phone_os/lan_onboarding_service.cc"
        "phone_os/mqtt_command_ledger.cc"
        "phone_os/mqtt_credential_refresh_policy.cc"
        "phone_os/mqtt_dispatch_handler.cc"
        "phone_os/mqtt_light_effect.cc"
        "phone_os/mqtt_ota_appearance_handler.cc"
        "phone_os/mqtt_shadow_effects_handler.cc"
        "phone_os/mqtt_stream_handler.cc"
        "phone_os/mqtt_volume_effect.cc"
        "phone_os/ota_direct_ab.cc"
        "phone_os/ota_update_service.cc"
        "phone_os/realtime_voice_contract.cc"
        "phone_os/serial_console_transport.cc"
        "phone_os/serial_provisioning_binding.cc"
        "phone_os/serial_provisioning_protocol.cc"
        "phone_os/serial_provisioning_service.cc"
        "phone_os/server_trust.cc"
        "phone_os/server_trust_discovery.cc"
        "phone_os/server_trust_route.cc"
        "phone_os/server_trust_transport.cc"
        "phone_os/trust_setup_protocol.cc"
        "phone_os/trust_setup_transport.cc"
        "phone_os/unified_mqtt_service.cc"
        "phone_os/voice_assistant_transport.cc"
        "phone_os/wake_on_lan_packet.cc"
        "phone_os/wake_on_lan_service.cc"
    INCLUDE_DIRS "." "phone_os"
    REQUIRES ${_rodak_cloud_requires}
)
