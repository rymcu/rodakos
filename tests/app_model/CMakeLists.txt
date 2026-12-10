cmake_minimum_required(VERSION 3.16)

project(rodakos_app_model_tests LANGUAGES C CXX)

enable_testing()

add_executable(rodakos_app_model_tests
    test_main.cc
    registry_test.cc
    host_test.cc
    navigation_test.cc
    home_layout_test.cc
    wol_test.cc
    voice_conversation_policy_test.cc
    voice_status_light_model_test.cc
    voice_barge_in_policy_test.cc
    voice_mic_selector_test.cc
    voice_playback_queue_test.cc
    voice_caption_overlay_test.cc
    inbox_model_test.cc
    cloud_binding_coordinator_test.cc
    voice_pcm_assembler_test.cc
    pcm_level_meter_test.cc
    voice_aec_diagnostic_capture_test.cc
    voice_wake_settings_test.cc
    voice_identity_test.cc
    voice_identity_record_test.cc
    serial_provisioning_frame_test.cc
    setup_qr_payload_test.cc
    setup_qr_provisioning_test.cc
    device_cloud_page_model_test.cc
    web_access_guard_test.cc
    mqtt_credential_refresh_policy_test.cc
    cloud_credential_freshness_test.cc
    cloud_credential_renewal_test.cc
    device_pairing_policy_test.cc
    device_pairing_protocol_test.cc
    contract_fixture_test.cc
    voice_contract_fixture_test.cc
    realtime_voice_contract_test.cc
    voice_assistant_reconnect_coordinator_test.cc
    battery_level_model_test.cc
    wifi_connection_policy_test.cc
    ota_signature_format_test.cc
    board_identity_platform_test.cc
    product_stage_runner_test.cc
    audio_output_service_test.cc
    audio_codec_input_test.cc
    mqtt_volume_effect_test.cc
    ../appearance/package_test.cc
    ../appearance/policy_test.cc
    ../appearance/json_allocator_test.cc
    ../../main/phone_os/phone_app_registry.cc
    ../../main/phone_os/phone_app_host.cc
    ../../main/phone_os/phone_navigation.cc
    ../../main/apps/home/home_layout_model.cc
    ../../main/apps/home/home_layout_codec.cc
    ../../main/apps/home/home_layout_store.cc
    ../../main/apps/wol/wol_device_codec.cc
    ../../main/phone_os/wake_on_lan_packet.cc
    ../../main/phone_os/voice_conversation_policy.cc
    ../../main/phone_os/voice_status_light_model.cc
    ../../main/phone_os/voice_barge_in_policy.cc
    ../../main/phone_os/voice_mic_selector.cc
    ../../main/phone_os/voice_playback_queue.cc
    ../../main/phone_os/voice_caption_timeline.cc
    ../../main/phone_os/voice_overlay_model.cc
    ../../main/phone_os/inbox_model.cc
    ../../main/phone_os/cloud_binding_coordinator.cc
    ../../main/phone_os/voice_pcm_assembler.cc
    ../../main/phone_os/voice_aec_diagnostic_capture.cc
    ../../main/phone_os/voice_wake_settings.cc
    ../../main/phone_os/voice_identity.cc
    ../../main/phone_os/voice_identity_record.cc
    ../../main/phone_os/voice_assistant_reconnect_coordinator.cc
    ../../main/phone_os/voice_assistant_transport.cc
    ../../main/phone_os/serial_provisioning_protocol.cc
    ../../main/phone_os/setup_qr_payload.cc
    ../../main/phone_os/setup_qr_provisioning.cc
    ../../main/apps/settings/device_cloud_page_model.cc
    ../../main/phone_os/web_access_guard.cc
    ../../main/phone_os/mqtt_credential_refresh_policy.cc
    ../../main/phone_os/device_pairing_protocol.cc
    ../../main/phone_os/realtime_voice_contract.cc
    ../../main/phone_os/realtime_voice_reconnect_policy.cc
    ../../main/phone_os/realtime_voice_transport_harness.cc
    ../../main/phone_os/battery_level_model.cc
    ../../main/phone_os/product_stage_runner.cc
    ../../main/phone_os/audio_output_service.cc
    ../../main/phone_os/audio_service.cc
    ../../main/phone_os/mqtt_volume_effect.cc
    ../../main/rodakos_adapters/audio_codec_output.cc
    ../../main/rodakos_adapters/audio_codec_input.cc
    ../../main/rodakos_adapters/wifi_connection_policy.cc
    ../../components/rodak_ota_state/rodak_ota_signature_format.cc
    ../../components/rodak_appearance/rodak_appearance.cc
    ../../components/rodak_appearance/rodak_appearance_policy.cc
    ../../components/rodak_appearance/rodak_appearance_json.c
)

target_include_directories(rodakos_app_model_tests BEFORE PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/fakes"
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../main"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../components/rodak_ota_state/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../components/rodak_appearance/include"
)

target_compile_features(rodakos_app_model_tests PRIVATE cxx_std_17)
target_compile_definitions(rodakos_app_model_tests PRIVATE
    RODAK_AIOT_CONTRACT_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../../contracts/rodak-aiot/v1"
    RODAK_VOICE_CONTRACT_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../../contracts/rodak-realtime-voice/v1")

include("${CMAKE_CURRENT_SOURCE_DIR}/../cmake/rodak_sources.cmake")
set(TEST_CJSON_DIR "${RODAK_THIRD_PARTY_CJSON_DIR}")
target_sources(rodakos_app_model_tests PRIVATE "${TEST_CJSON_DIR}/cJSON.c")
target_include_directories(rodakos_app_model_tests PRIVATE "${TEST_CJSON_DIR}")

if(UNIX)
    find_package(Threads REQUIRED)
    target_link_libraries(rodakos_app_model_tests PRIVATE m Threads::Threads)

    find_library(MBEDCRYPTO_LIBRARY mbedcrypto REQUIRED)
    find_library(MBEDX509_LIBRARY mbedx509 REQUIRED)
    add_executable(device_cloud_board_identity_tests
        test_main.cc
        device_cloud_board_identity_test.cc
        ../server_trust/host_runtime.cc
        "${TEST_CJSON_DIR}/cJSON.c"
        ../../main/phone_os/server_trust.cc
        ../../main/phone_os/server_trust_route.cc
        ../../main/phone_os/server_trust_transport.cc
        ../../main/phone_os/server_trust_discovery.cc
        ../../main/phone_os/device_cloud_config.cc
        ../../main/phone_os/device_cloud_http.cc
        ../../main/phone_os/device_cloud_json.cc
        ../../main/phone_os/device_cloud_nvs.cc
        ../../main/phone_os/device_cloud_transactions.cc
        ../../main/phone_os/device_pairing_protocol.cc
        ../../main/phone_os/realtime_voice_contract.cc
        ../../main/phone_os/serial_provisioning_protocol.cc
        ../../main/phone_os/serial_provisioning_binding.cc
    )
    target_include_directories(device_cloud_board_identity_tests BEFORE PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/../server_trust/fakes"
        "${CMAKE_CURRENT_SOURCE_DIR}/../server_trust"
        "${CMAKE_CURRENT_SOURCE_DIR}"
        "${TEST_CJSON_DIR}"
        "${CMAKE_CURRENT_SOURCE_DIR}/../../main"
    )
    target_compile_definitions(device_cloud_board_identity_tests PRIVATE
        TEST_CA_PATH="${CMAKE_CURRENT_SOURCE_DIR}/../server_trust/test-ca.pem"
    )
    target_compile_features(device_cloud_board_identity_tests PRIVATE cxx_std_20)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(device_cloud_board_identity_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    target_link_libraries(device_cloud_board_identity_tests PRIVATE
        "${MBEDX509_LIBRARY}" "${MBEDCRYPTO_LIBRARY}" Threads::Threads
    )
    add_test(NAME device_cloud_board_identity COMMAND device_cloud_board_identity_tests)
endif()

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(rodakos_app_model_tests PRIVATE
        -Wall
        -Wextra
        -Wpedantic
    )
endif()

add_test(NAME rodakos_app_model COMMAND rodakos_app_model_tests)
