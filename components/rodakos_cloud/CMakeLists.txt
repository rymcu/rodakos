idf_build_get_property(_rodak_board_json RODAKOS_BOARD_JSON)
if(NOT _rodak_board_json OR NOT EXISTS "${_rodak_board_json}")
    message(FATAL_ERROR "RODAKOS_BOARD_JSON build property is missing or invalid: '${_rodak_board_json}'")
endif()
file(READ "${_rodak_board_json}" _rodak_bj_text)
string(JSON _rodak_chip GET "${_rodak_bj_text}" "chip")
string(JSON _rodak_console GET "${_rodak_bj_text}" "console")

idf_build_get_property(_rodak_cloud_features RODAKOS_FEATURES_CSV)
if(NOT _rodak_cloud_features)
    message(FATAL_ERROR "rodakos_cloud needs the RODAKOS_FEATURES_CSV build property")
endif()
string(REPLACE "," ";" _rodak_cloud_features "${_rodak_cloud_features}")
idf_build_get_property(_rodak_cloud_headless RODAKOS_HEADLESS)
idf_build_get_property(_rodak_cloud_product_json RODAKOS_PRODUCT_JSON)
# Mirrors main/CMakeLists.txt: only the non-product, non-headless main.cc wires Inbox, WOL and voice.
set(_rodak_cloud_full_wiring OFF)
if(NOT (_rodak_cloud_product_json AND NOT _rodak_cloud_product_json STREQUAL "NOTFOUND")
        AND NOT _rodak_cloud_headless)
    set(_rodak_cloud_full_wiring ON)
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

# The MQTT parser, routing, ledger, authority, stream lease scope and the volume and light effect
# protocol stay built in every recipe; device outputs reach them through injected bindings.
set(_rodak_cloud_srcs
    "phone_os/cloud_binding_coordinator.cc"
    "phone_os/device_cloud_config.cc"
    "phone_os/device_cloud_http.cc"
    "phone_os/device_cloud_json.cc"
    "phone_os/device_cloud_nvs.cc"
    "phone_os/device_cloud_transactions.cc"
    "phone_os/device_pairing_protocol.cc"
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
    "phone_os/user_app.cc"
    "phone_os/user_app_runtime.cc"
)
# Leaf services whose only consumers are rodakos_apps, rodakos_voice or the full BigSmart main.cc.
# Their headers stay public; realtime_voice_contract.cc uses only the transport header's types.
if(_rodak_cloud_full_wiring OR "apps" IN_LIST _rodak_cloud_features)
    list(APPEND _rodak_cloud_srcs
        "phone_os/inbox_model.cc"
        "phone_os/inbox_service.cc"
        "phone_os/wake_on_lan_packet.cc"
        "phone_os/wake_on_lan_service.cc"
    )
endif()
# realtime_voice_only.cc holds the session gate, inbound session/frame parsers and outbound builders
# that only rodakos_voice calls, while IsBoundedRealtimeVoiceControlJson and descriptor helpers stay
# in realtime_voice_contract.cc.
set(_rodak_cloud_has_voice OFF)
if(_rodak_cloud_full_wiring OR "voice" IN_LIST _rodak_cloud_features)
    set(_rodak_cloud_has_voice ON)
    list(APPEND _rodak_cloud_srcs
        "phone_os/realtime_voice_only.cc"
        "phone_os/voice_assistant_transport.cc"
    )
endif()
set(_rodak_cloud_has_appearance OFF)
if(_rodak_cloud_full_wiring OR "appearance" IN_LIST _rodak_cloud_features)
    set(_rodak_cloud_has_appearance ON)
endif()
# Native camera/display peer control. Only the full main.cc binds stream peers; 'rtc' keeps it for
# any recipe that ships the peers. Without it the stream commands still run their scope, ledger
# and replay checks and answer *_stream_unavailable, and a peer injection fails to link. The same
# predicate selects the direct call into the unit, so the handler layout is one for every recipe.
set(_rodak_cloud_stream_peers OFF)
if(_rodak_cloud_full_wiring OR "rtc" IN_LIST _rodak_cloud_features)
    set(_rodak_cloud_stream_peers ON)
    list(APPEND _rodak_cloud_srcs "phone_os/mqtt_stream_peer_commands.cc")
endif()

# Stage B channel trimming. Early expansion registers every unit, so REQUIRES never depends on
# CONFIG; a configured pass missing either symbol means this component's Kconfig was not resolved,
# which must not read as "disabled". The LAN units below have no other caller. Serial keeps
# serial_provisioning_service.cc, because its transaction marker and recovery are shared with
# setup QR, and drops only the console transport that the serial task alone uses.
if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    foreach(_rodak_cloud_channel LAN_ONBOARDING SERIAL_PROVISIONING)
        if(NOT DEFINED CONFIG_RODAKOS_CLOUD_${_rodak_cloud_channel})
            message(FATAL_ERROR
                "rodakos_cloud: CONFIG_RODAKOS_CLOUD_${_rodak_cloud_channel} is missing from the "
                "resolved sdkconfig")
        endif()
    endforeach()
    if(NOT CONFIG_RODAKOS_CLOUD_LAN_ONBOARDING)
        list(REMOVE_ITEM _rodak_cloud_srcs
            "phone_os/lan_onboarding_service.cc"
            "phone_os/trust_setup_protocol.cc"
            "phone_os/trust_setup_transport.cc")
    endif()
    if(NOT CONFIG_RODAKOS_CLOUD_SERIAL_PROVISIONING)
        list(REMOVE_ITEM _rodak_cloud_srcs "phone_os/serial_console_transport.cc")
    endif()
    if(DEFINED CONFIG_RODAKOS_APP_MESSAGES AND NOT CONFIG_RODAKOS_APP_MESSAGES)
        list(REMOVE_ITEM _rodak_cloud_srcs
            "phone_os/inbox_model.cc"
            "phone_os/inbox_service.cc")
    endif()
    if(DEFINED CONFIG_RODAKOS_APP_WOL AND NOT CONFIG_RODAKOS_APP_WOL)
        list(REMOVE_ITEM _rodak_cloud_srcs
            "phone_os/wake_on_lan_packet.cc"
            "phone_os/wake_on_lan_service.cc")
    endif()
endif()

idf_component_register(
    SRCS ${_rodak_cloud_srcs}
    INCLUDE_DIRS "." "phone_os"
    REQUIRES ${_rodak_cloud_requires}
)

set(_rodak_cloud_defs "")
if(_rodak_cloud_stream_peers)
    list(APPEND _rodak_cloud_defs RODAKOS_CLOUD_STREAM_PEERS=1)
endif()
if(_rodak_cloud_has_voice)
    list(APPEND _rodak_cloud_defs RODAKOS_CLOUD_HAS_VOICE=1)
endif()
if(_rodak_cloud_has_appearance)
    list(APPEND _rodak_cloud_defs RODAKOS_CLOUD_HAS_APPEARANCE=1)
endif()
if(_rodak_cloud_defs)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE ${_rodak_cloud_defs})
endif()
