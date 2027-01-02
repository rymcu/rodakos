cmake_minimum_required(VERSION 3.16)

project(rodakos_app_model_tests LANGUAGES C CXX)

enable_testing()

include("${CMAKE_CURRENT_SOURCE_DIR}/../cmake/rodak_sources.cmake")
rodak_resolve_source(_rodak_src_1_phone_app_registry "main/phone_os/phone_app_registry.cc")
rodak_resolve_source(_rodak_src_59_phone_widget_registry "rodakos_modules/rodakos_ui/phone_os/phone_widget_registry.cc")
rodak_resolve_source(_rodak_src_2_phone_app_host "main/phone_os/phone_app_host.cc")
rodak_resolve_source(_rodak_src_3_phone_navigation "main/phone_os/phone_navigation.cc")
rodak_resolve_source(_rodak_src_4_home_layout_model "main/apps/home/home_layout_model.cc")
rodak_resolve_source(_rodak_src_5_home_layout_codec "main/apps/home/home_layout_codec.cc")
rodak_resolve_source(_rodak_src_6_home_layout_store "main/apps/home/home_layout_store.cc")
rodak_resolve_source(_rodak_src_7_wol_device_codec "main/apps/wol/wol_device_codec.cc")
rodak_resolve_source(_rodak_src_8_wake_on_lan_packet "main/phone_os/wake_on_lan_packet.cc")
rodak_resolve_source(_rodak_src_9_voice_conversation_policy "main/phone_os/voice_conversation_policy.cc")
rodak_resolve_source(_rodak_src_10_voice_status_light_model "main/phone_os/voice_status_light_model.cc")
rodak_resolve_source(_rodak_src_11_voice_barge_in_policy "main/phone_os/voice_barge_in_policy.cc")
rodak_resolve_source(_rodak_src_12_voice_mic_selector "main/phone_os/voice_mic_selector.cc")
rodak_resolve_source(_rodak_src_13_voice_playback_queue "main/phone_os/voice_playback_queue.cc")
rodak_resolve_source(_rodak_src_14_voice_caption_timeline "main/phone_os/voice_caption_timeline.cc")
rodak_resolve_source(_rodak_src_15_voice_overlay_model "main/phone_os/voice_overlay_model.cc")
rodak_resolve_source(_rodak_src_16_inbox_model "main/phone_os/inbox_model.cc")
rodak_resolve_source(_rodak_src_17_cloud_binding_coordinator "main/phone_os/cloud_binding_coordinator.cc")
rodak_resolve_source(_rodak_src_18_voice_pcm_assembler "main/phone_os/voice_pcm_assembler.cc")
rodak_resolve_source(_rodak_src_19_voice_aec_diagnostic_capture "main/phone_os/voice_aec_diagnostic_capture.cc")
rodak_resolve_source(_rodak_src_20_voice_wake_settings "main/phone_os/voice_wake_settings.cc")
rodak_resolve_source(_rodak_src_21_voice_identity "main/phone_os/voice_identity.cc")
rodak_resolve_source(_rodak_src_22_voice_identity_record "main/phone_os/voice_identity_record.cc")
rodak_resolve_source(_rodak_src_23_voice_assistant_reconnect_coordinator "main/phone_os/voice_assistant_reconnect_coordinator.cc")
rodak_resolve_source(_rodak_src_24_voice_assistant_transport "main/phone_os/voice_assistant_transport.cc")
rodak_resolve_source(_rodak_src_25_serial_provisioning_protocol "main/phone_os/serial_provisioning_protocol.cc")
rodak_resolve_source(_rodak_src_26_setup_qr_payload "main/phone_os/setup_qr_payload.cc")
rodak_resolve_source(_rodak_src_27_setup_qr_provisioning "main/phone_os/setup_qr_provisioning.cc")
rodak_resolve_source(_rodak_src_28_device_cloud_page_model "main/apps/settings/device_cloud_page_model.cc")
rodak_resolve_source(_rodak_src_29_web_access_guard "main/phone_os/web_access_guard.cc")
rodak_resolve_source(_rodak_src_30_mqtt_credential_refresh_policy "main/phone_os/mqtt_credential_refresh_policy.cc")
rodak_resolve_source(_rodak_src_31_device_pairing_protocol "main/phone_os/device_pairing_protocol.cc")
rodak_resolve_source(_rodak_src_32_realtime_voice_contract "main/phone_os/realtime_voice_contract.cc")
rodak_resolve_source(_rodak_src_33_realtime_voice_reconnect_policy "main/phone_os/realtime_voice_reconnect_policy.cc")
rodak_resolve_source(_rodak_src_34_realtime_voice_transport_harness "main/phone_os/realtime_voice_transport_harness.cc")
rodak_resolve_source(_rodak_src_35_battery_level_model "main/phone_os/battery_level_model.cc")
rodak_resolve_source(_rodak_src_36_product_stage_runner "main/phone_os/product_stage_runner.cc")
rodak_resolve_source(_rodak_src_57_crash_record "main/phone_os/crash_record.cc")
rodak_resolve_source(_rodak_src_37_audio_output_service "main/phone_os/audio_output_service.cc")
rodak_resolve_source(_rodak_src_38_audio_service "main/phone_os/audio_service.cc")
rodak_resolve_source(_rodak_src_58_minimp3 "rodakos_modules/rodakos_audio/third_party/minimp3/minimp3.c")
rodak_resolve_source(_rodak_src_39_mqtt_volume_effect "main/phone_os/mqtt_volume_effect.cc")
rodak_resolve_source(_rodak_src_40_audio_codec_output "main/rodakos_adapters/audio_codec_output.cc")
rodak_resolve_source(_rodak_src_41_audio_codec_input "main/rodakos_adapters/audio_codec_input.cc")
rodak_resolve_source(_rodak_src_42_wifi_connection_policy "main/rodakos_adapters/wifi_connection_policy.cc")
rodak_resolve_source(_rodak_src_43_rodak_appearance "components/rodak_appearance/rodak_appearance.cc")
rodak_resolve_source(_rodak_src_44_rodak_appearance_policy "components/rodak_appearance/rodak_appearance_policy.cc")
rodak_resolve_source(_rodak_src_45_rodak_appearance_json "components/rodak_appearance/rodak_appearance_json.c")
rodak_resolve_source(_rodak_src_46_server_trust "main/phone_os/server_trust.cc")
rodak_resolve_source(_rodak_src_47_server_trust_route "main/phone_os/server_trust_route.cc")
rodak_resolve_source(_rodak_src_48_server_trust_transport "main/phone_os/server_trust_transport.cc")
rodak_resolve_source(_rodak_src_49_server_trust_discovery "main/phone_os/server_trust_discovery.cc")
rodak_resolve_source(_rodak_src_50_device_cloud_config "main/phone_os/device_cloud_config.cc")
rodak_resolve_source(_rodak_src_51_device_cloud_http "main/phone_os/device_cloud_http.cc")
rodak_resolve_source(_rodak_src_52_device_cloud_json "main/phone_os/device_cloud_json.cc")
rodak_resolve_source(_rodak_src_53_device_cloud_nvs "main/phone_os/device_cloud_nvs.cc")
rodak_resolve_source(_rodak_src_54_device_cloud_transactions "main/phone_os/device_cloud_transactions.cc")
rodak_resolve_source(_rodak_src_55_serial_provisioning_binding "main/phone_os/serial_provisioning_binding.cc")
rodak_resolve_source(_rodak_src_56_realtime_voice_only "main/phone_os/realtime_voice_only.cc")
rodak_resolve_include_dirs(_rodak_inc_APPEARANCE APPEARANCE)
rodak_resolve_include_dirs(_rodak_inc_MAIN MAIN)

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
    crash_record_test.cc
    audio_output_service_test.cc
    audio_codec_input_test.cc
    mqtt_volume_effect_test.cc
    ../appearance/package_test.cc
    ../appearance/policy_test.cc
    ../appearance/json_allocator_test.cc
    "${_rodak_src_1_phone_app_registry}"
    "${_rodak_src_59_phone_widget_registry}"
    "${_rodak_src_2_phone_app_host}"
    "${_rodak_src_3_phone_navigation}"
    "${_rodak_src_4_home_layout_model}"
    "${_rodak_src_5_home_layout_codec}"
    "${_rodak_src_6_home_layout_store}"
    "${_rodak_src_7_wol_device_codec}"
    "${_rodak_src_8_wake_on_lan_packet}"
    "${_rodak_src_9_voice_conversation_policy}"
    "${_rodak_src_10_voice_status_light_model}"
    "${_rodak_src_11_voice_barge_in_policy}"
    "${_rodak_src_12_voice_mic_selector}"
    "${_rodak_src_13_voice_playback_queue}"
    "${_rodak_src_14_voice_caption_timeline}"
    "${_rodak_src_15_voice_overlay_model}"
    "${_rodak_src_16_inbox_model}"
    "${_rodak_src_17_cloud_binding_coordinator}"
    "${_rodak_src_18_voice_pcm_assembler}"
    "${_rodak_src_19_voice_aec_diagnostic_capture}"
    "${_rodak_src_20_voice_wake_settings}"
    "${_rodak_src_21_voice_identity}"
    "${_rodak_src_22_voice_identity_record}"
    "${_rodak_src_23_voice_assistant_reconnect_coordinator}"
    "${_rodak_src_24_voice_assistant_transport}"
    "${_rodak_src_25_serial_provisioning_protocol}"
    "${_rodak_src_26_setup_qr_payload}"
    "${_rodak_src_27_setup_qr_provisioning}"
    "${_rodak_src_28_device_cloud_page_model}"
    "${_rodak_src_29_web_access_guard}"
    "${_rodak_src_30_mqtt_credential_refresh_policy}"
    "${_rodak_src_31_device_pairing_protocol}"
    "${_rodak_src_32_realtime_voice_contract}"
    "${_rodak_src_56_realtime_voice_only}"
    "${_rodak_src_33_realtime_voice_reconnect_policy}"
    "${_rodak_src_34_realtime_voice_transport_harness}"
    "${_rodak_src_35_battery_level_model}"
    "${_rodak_src_36_product_stage_runner}"
    "${_rodak_src_57_crash_record}"
    "${_rodak_src_37_audio_output_service}"
    "${_rodak_src_38_audio_service}"
    "${_rodak_src_39_mqtt_volume_effect}"
    "${_rodak_src_40_audio_codec_output}"
    "${_rodak_src_41_audio_codec_input}"
    "${_rodak_src_42_wifi_connection_policy}"
    ../../components/rodak_ota_state/rodak_ota_signature_format.cc
    "${_rodak_src_43_rodak_appearance}"
    "${_rodak_src_44_rodak_appearance_policy}"
    "${_rodak_src_45_rodak_appearance_json}"
)

target_include_directories(rodakos_app_model_tests BEFORE PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/fakes"
    "${CMAKE_CURRENT_SOURCE_DIR}"
    ${_rodak_inc_MAIN}
    "${CMAKE_CURRENT_SOURCE_DIR}/../../components/rodak_ota_state/include"
    ${_rodak_inc_APPEARANCE}
)

target_compile_features(rodakos_app_model_tests PRIVATE cxx_std_17)
target_compile_definitions(rodakos_app_model_tests PRIVATE
    RODAKOS_WIDGET_MODEL_TEST=1
    RODAK_AIOT_CONTRACT_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../../contracts/rodak-aiot/v1"
    RODAK_VOICE_CONTRACT_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../../contracts/rodak-realtime-voice/v1")

set(TEST_CJSON_DIR "${RODAK_THIRD_PARTY_CJSON_DIR}")
target_sources(rodakos_app_model_tests PRIVATE "${TEST_CJSON_DIR}/cJSON.c")
target_include_directories(rodakos_app_model_tests PRIVATE "${TEST_CJSON_DIR}")
add_library(app_model_minimp3 STATIC "${_rodak_src_58_minimp3}")
target_link_libraries(rodakos_app_model_tests PRIVATE app_model_minimp3)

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
        "${_rodak_src_46_server_trust}"
        "${_rodak_src_47_server_trust_route}"
        "${_rodak_src_48_server_trust_transport}"
        "${_rodak_src_49_server_trust_discovery}"
        "${_rodak_src_50_device_cloud_config}"
        "${_rodak_src_51_device_cloud_http}"
        "${_rodak_src_52_device_cloud_json}"
        "${_rodak_src_53_device_cloud_nvs}"
        "${_rodak_src_54_device_cloud_transactions}"
        "${_rodak_src_31_device_pairing_protocol}"
        "${_rodak_src_32_realtime_voice_contract}"
        "${_rodak_src_25_serial_provisioning_protocol}"
        "${_rodak_src_55_serial_provisioning_binding}"
    )
    target_include_directories(device_cloud_board_identity_tests BEFORE PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/../server_trust/fakes"
        "${CMAKE_CURRENT_SOURCE_DIR}/../server_trust"
        "${CMAKE_CURRENT_SOURCE_DIR}"
        "${TEST_CJSON_DIR}"
        ${_rodak_inc_MAIN}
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

# Compile the device hooks separately so the codec tests retain their SDK-free build.
set(crash_shims "${CMAKE_CURRENT_BINARY_DIR}/crash_shims")
foreach(header IN ITEMS sdkconfig.h esp_attr.h esp_cpu.h esp_heap_caps.h esp_log.h
        esp_memory_utils.h esp_private/cache_utils.h esp_private/panic_internal.h
        esp_brownout.h esp_rom_sys.h soc/reset_reasons.h esp_system.h esp_timer.h freertos/FreeRTOS.h freertos/task.h)
    file(WRITE "${crash_shims}/${header}" "#pragma once\n")
endforeach()
add_executable(crash_hook_tests test_main.cc crash_hook_test.cc)
target_include_directories(crash_hook_tests BEFORE PRIVATE "${crash_shims}" ${_rodak_inc_MAIN})
target_compile_features(crash_hook_tests PRIVATE cxx_std_17)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(crash_hook_tests PRIVATE
        -Wall
        -Wextra
        -Wpedantic
    )
endif()
add_test(NAME crash_hooks COMMAND crash_hook_tests)

# Paired strict C++17 -pedantic-errors positive and negative compile probes for MakeForModelTest.
set(_widget_model_probe_src "${CMAKE_CURRENT_BINARY_DIR}/widget_model_test_probe.cc")
file(WRITE "${_widget_model_probe_src}" [=[
#include "phone_os/phone_widget_registry.h"
#include "phone_os/phone_widget_types.h"

int main() {
    const auto desc = rodakos::PhoneWidgetDescriptor::MakeForModelTest(
        "clock.digital", "clock", "Clock", "C",
        static_cast<uint8_t>(rodakos::PhoneWidgetSpan::k2x1),
        rodakos::PhoneWidgetSpan::k2x1, 1, rodakos::kWidgetFlagNone, 1000);
    rodakos::PhoneWidgetRegistry registry;
    return registry.Register(desc) ? 0 : 1;
}
]=])

add_executable(widget_model_test_probe_positive
    "${_widget_model_probe_src}"
    "${_rodak_src_59_phone_widget_registry}"
)
target_include_directories(widget_model_test_probe_positive PRIVATE ${_rodak_inc_MAIN})
target_compile_features(widget_model_test_probe_positive PRIVATE cxx_std_17)
target_compile_definitions(widget_model_test_probe_positive PRIVATE RODAKOS_WIDGET_MODEL_TEST=1)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(widget_model_test_probe_positive PRIVATE
        -std=c++17 -Wall -Wextra -Wpedantic -pedantic-errors -Werror
    )
endif()
add_test(NAME widget_model_test_probe_positive COMMAND widget_model_test_probe_positive)

add_library(widget_model_test_probe_negative OBJECT "${_widget_model_probe_src}")
target_include_directories(widget_model_test_probe_negative PRIVATE ${_rodak_inc_MAIN})
target_compile_features(widget_model_test_probe_negative PRIVATE cxx_std_17)
set_target_properties(widget_model_test_probe_negative PROPERTIES
    EXCLUDE_FROM_ALL ON
    EXCLUDE_FROM_DEFAULT_BUILD ON
)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(widget_model_test_probe_negative PRIVATE
        -std=c++17 -Wall -Wextra -Wpedantic -pedantic-errors -Werror
    )
endif()

set(_expect_probe_fail_script "${CMAKE_CURRENT_BINARY_DIR}/expect_widget_probe_fail.cmake")
file(WRITE "${_expect_probe_fail_script}" [=[
execute_process(
    COMMAND "${CMAKE_CMD}" --build "${BUILD_DIR}" --target "${TARGET_NAME}"
    RESULT_VARIABLE _rc
    OUTPUT_VARIABLE _out
    ERROR_VARIABLE _err
)
if(_rc EQUAL 0)
    message(FATAL_ERROR "Negative compile probe '${TARGET_NAME}' unexpectedly succeeded")
endif()
set(_combined "${_out}\n${_err}")
if(NOT _combined MATCHES "MakeForModelTest")
    message(FATAL_ERROR "Negative compile probe '${TARGET_NAME}' failed without MakeForModelTest diagnostic:\n${_combined}")
endif()
]=])
add_test(NAME widget_model_test_probe_negative
    COMMAND "${CMAKE_COMMAND}"
        "-DCMAKE_CMD=${CMAKE_COMMAND}"
        "-DBUILD_DIR=${CMAKE_BINARY_DIR}"
        "-DTARGET_NAME=widget_model_test_probe_negative"
        -P "${_expect_probe_fail_script}"
)
