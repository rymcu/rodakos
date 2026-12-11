idf_build_get_property(_rodak_board_json RODAKOS_BOARD_JSON)
if(NOT _rodak_board_json OR _rodak_board_json STREQUAL "NOTFOUND")
    set(_rodak_board_json
        "${CMAKE_CURRENT_LIST_DIR}/../rodakos_hal_boards/boards/rymcu/rymcu_bigsmart/board.json")
endif()
if(NOT EXISTS "${_rodak_board_json}")
    message(FATAL_ERROR "Missing RODAKOS_BOARD_JSON '${_rodak_board_json}'")
endif()
file(READ "${_rodak_board_json}" _rodak_bj_text)
string(JSON _rodak_chip GET "${_rodak_bj_text}" "chip")
string(JSON _rodak_console GET "${_rodak_bj_text}" "console")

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
