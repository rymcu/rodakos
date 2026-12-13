cmake_minimum_required(VERSION 3.16)
project(rodakos_mqtt_dispatch_tests LANGUAGES C CXX)
enable_testing()
find_package(Threads REQUIRED)
find_library(MBEDCRYPTO_LIBRARY mbedcrypto REQUIRED)
set(APP_MODEL "${CMAKE_CURRENT_SOURCE_DIR}/../app_model")
set(MQTT "${CMAKE_CURRENT_SOURCE_DIR}/../mqtt_volume_service")
set(LIGHT "${CMAKE_CURRENT_SOURCE_DIR}/../light_service")
include("${CMAKE_CURRENT_SOURCE_DIR}/../cmake/rodak_sources.cmake")
rodak_resolve_source(_rodak_src_1_unified_mqtt_service "phone_os/unified_mqtt_service.cc")
rodak_resolve_source(_rodak_src_2_mqtt_dispatch_handler "phone_os/mqtt_dispatch_handler.cc")
rodak_resolve_source(_rodak_src_3_mqtt_ota_appearance_handler "phone_os/mqtt_ota_appearance_handler.cc")
rodak_resolve_source(_rodak_src_4_mqtt_shadow_effects_handler "phone_os/mqtt_shadow_effects_handler.cc")
rodak_resolve_source(_rodak_src_5_mqtt_stream_handler "phone_os/mqtt_stream_handler.cc")
rodak_resolve_source(_rodak_src_6_server_trust_route "phone_os/server_trust_route.cc")
rodak_resolve_source(_rodak_src_7_mqtt_command_ledger "phone_os/mqtt_command_ledger.cc")
rodak_resolve_source(_rodak_src_8_mqtt_volume_effect "phone_os/mqtt_volume_effect.cc")
rodak_resolve_source(_rodak_src_9_mqtt_light_effect "phone_os/mqtt_light_effect.cc")
rodak_resolve_source(_rodak_src_10_light_service "phone_os/light_service.cc")
rodak_resolve_source(_rodak_src_11_board_device_adapter "rodakos_adapters/board_device_adapter.cc")
rodak_resolve_source(_rodak_src_12_mqtt_credential_refresh_policy "phone_os/mqtt_credential_refresh_policy.cc")
rodak_resolve_source(_rodak_src_13_audio_output_service "phone_os/audio_output_service.cc")
rodak_resolve_source(_rodak_src_14_realtime_voice_contract "phone_os/realtime_voice_contract.cc")
rodak_resolve_source(_rodak_src_15_voice_identity "phone_os/voice_identity.cc")
rodak_resolve_source(_rodak_src_16_audio_codec_output "rodakos_adapters/audio_codec_output.cc")
rodak_resolve_source(_rodak_src_17_mqtt_stream_peer_commands "phone_os/mqtt_stream_peer_commands.cc")
rodak_resolve_include_dirs(_rodak_inc_MAIN MAIN)
rodak_resolve_include_dirs(_rodak_inc_OTA_STATE OTA_STATE)

# The complete production service and dispatch units run on the shared MQTT host SDK fakes.
add_executable(rodakos_mqtt_dispatch_tests
    mqtt_dispatch_test.cc
    "${APP_MODEL}/test_main.cc"
    "${MQTT}/host_runtime.cc"
    "${MQTT}/diagnostics_support.cc"
    "${LIGHT}/host_driver.cc"
    "${RODAK_THIRD_PARTY_CJSON_SOURCE}"
    "${_rodak_src_1_unified_mqtt_service}"
    "${_rodak_src_2_mqtt_dispatch_handler}"
    "${_rodak_src_3_mqtt_ota_appearance_handler}"
    "${_rodak_src_4_mqtt_shadow_effects_handler}"
    "${_rodak_src_5_mqtt_stream_handler}"
    "${_rodak_src_6_server_trust_route}"
    "${_rodak_src_7_mqtt_command_ledger}"
    "${_rodak_src_8_mqtt_volume_effect}"
    "${_rodak_src_9_mqtt_light_effect}"
    "${_rodak_src_10_light_service}"
    "${_rodak_src_11_board_device_adapter}"
    "${_rodak_src_12_mqtt_credential_refresh_policy}"
    "${_rodak_src_13_audio_output_service}"
    "${_rodak_src_14_realtime_voice_contract}"
    "${_rodak_src_15_voice_identity}"
    "${_rodak_src_16_audio_codec_output}"
    "${_rodak_src_17_mqtt_stream_peer_commands}")
target_include_directories(rodakos_mqtt_dispatch_tests BEFORE PRIVATE
    "${MQTT}/fakes" "${MQTT}" "${LIGHT}/fakes" "${LIGHT}"
    "${APP_MODEL}/fakes" "${APP_MODEL}" "${RODAK_THIRD_PARTY_CJSON_DIR}"
    ${_rodak_inc_MAIN} ${_rodak_inc_OTA_STATE})
target_compile_features(rodakos_mqtt_dispatch_tests PRIVATE cxx_std_20)
target_compile_definitions(rodakos_mqtt_dispatch_tests PRIVATE RODAKOS_CLOUD_STREAM_PEERS=1)
target_link_libraries(rodakos_mqtt_dispatch_tests PRIVATE Threads::Threads ${MBEDCRYPTO_LIBRARY})
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(rodakos_mqtt_dispatch_tests PRIVATE -Wall -Wextra -Wpedantic)
endif()
add_test(NAME rodakos_mqtt_dispatch COMMAND rodakos_mqtt_dispatch_tests)
set_tests_properties(rodakos_mqtt_dispatch PROPERTIES TIMEOUT 60)
