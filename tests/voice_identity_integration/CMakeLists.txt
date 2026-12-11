cmake_minimum_required(VERSION 3.20)
project(rodakos_voice_identity_integration LANGUAGES C CXX)
enable_testing()
include("${CMAKE_CURRENT_SOURCE_DIR}/../../tests/cmake/rodak_sources.cmake")
rodak_resolve_source(_rodak_src_1_unified_mqtt_service "phone_os/unified_mqtt_service.cc")
rodak_resolve_source(_rodak_src_2_mqtt_dispatch_handler "phone_os/mqtt_dispatch_handler.cc")
rodak_resolve_source(_rodak_src_3_mqtt_ota_appearance_handler "phone_os/mqtt_ota_appearance_handler.cc")
rodak_resolve_source(_rodak_src_4_mqtt_shadow_effects_handler "phone_os/mqtt_shadow_effects_handler.cc")
rodak_resolve_source(_rodak_src_5_mqtt_stream_handler "phone_os/mqtt_stream_handler.cc")
rodak_resolve_source(_rodak_src_6_server_trust_route "phone_os/server_trust_route.cc")
rodak_resolve_source(_rodak_src_7_voice_wake_service "phone_os/voice_wake_service.cc")
rodak_resolve_source(_rodak_src_8_voice_wake_settings "phone_os/voice_wake_settings.cc")
rodak_resolve_source(_rodak_src_9_voice_identity "phone_os/voice_identity.cc")
rodak_resolve_source(_rodak_src_10_voice_identity_record "phone_os/voice_identity_record.cc")
rodak_resolve_source(_rodak_src_11_time_service "phone_os/time_service.cc")
rodak_resolve_source(_rodak_src_12_mqtt_command_ledger "phone_os/mqtt_command_ledger.cc")
rodak_resolve_source(_rodak_src_13_mqtt_volume_effect "phone_os/mqtt_volume_effect.cc")
rodak_resolve_source(_rodak_src_14_mqtt_light_effect "phone_os/mqtt_light_effect.cc")
rodak_resolve_source(_rodak_src_15_light_service "phone_os/light_service.cc")
rodak_resolve_source(_rodak_src_16_mqtt_credential_refresh_policy "phone_os/mqtt_credential_refresh_policy.cc")
rodak_resolve_source(_rodak_src_17_audio_output_service "phone_os/audio_output_service.cc")
rodak_resolve_source(_rodak_src_18_realtime_voice_contract "phone_os/realtime_voice_contract.cc")
rodak_resolve_source(_rodak_src_19_board_device_adapter "rodakos_adapters/board_device_adapter.cc")
rodak_resolve_source(_rodak_src_20_audio_codec_output "rodakos_adapters/audio_codec_output.cc")
rodak_resolve_include_dirs(_rodak_inc_MAIN MAIN)
find_package(Threads REQUIRED)
find_library(MBEDCRYPTO_LIBRARY mbedcrypto REQUIRED)
get_filename_component(ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
set(MQTT "${ROOT}/tests/mqtt_volume_service")
set(MAIN ${_rodak_inc_MAIN})
set(WAKE "${ROOT}/tests/voice_wake_service")
set(RODAK_TASK_RETIREMENT_BUILD_TESTS OFF)
add_subdirectory("${ROOT}/tests/task_retirement" "${CMAKE_CURRENT_BINARY_DIR}/task-retirement")

add_library(voice_identity_integration_host STATIC
    "${MQTT}/host_runtime.cc"
    "${MQTT}/diagnostics_support.cc"
    "${ROOT}/tests/light_service/host_driver.cc"
    "${ROOT}/managed_components/espressif__cjson/cJSON/cJSON.c"
    "${_rodak_src_1_unified_mqtt_service}"
    "${_rodak_src_2_mqtt_dispatch_handler}"
    "${_rodak_src_3_mqtt_ota_appearance_handler}"
    "${_rodak_src_4_mqtt_shadow_effects_handler}"
    "${_rodak_src_5_mqtt_stream_handler}"
    "${_rodak_src_6_server_trust_route}"
    "${_rodak_src_7_voice_wake_service}"
    "${_rodak_src_8_voice_wake_settings}"
    "${_rodak_src_9_voice_identity}"
    "${_rodak_src_10_voice_identity_record}"
    "${_rodak_src_11_time_service}"
    "${_rodak_src_12_mqtt_command_ledger}"
    "${_rodak_src_13_mqtt_volume_effect}"
    "${_rodak_src_14_mqtt_light_effect}"
    "${_rodak_src_15_light_service}"
    "${_rodak_src_16_mqtt_credential_refresh_policy}"
    "${_rodak_src_17_audio_output_service}"
    "${_rodak_src_18_realtime_voice_contract}"
    "${_rodak_src_19_board_device_adapter}"
    "${_rodak_src_20_audio_codec_output}")
target_include_directories(voice_identity_integration_host BEFORE PUBLIC
    "${ROOT}/tests/task_retirement/fakes"
    "${WAKE}/fakes" "${MQTT}/fakes" "${MQTT}"
    "${ROOT}/tests/light_service/fakes" "${ROOT}/tests/light_service"
    "${ROOT}/tests/app_model/fakes" "${ROOT}/tests/app_model"
    "${ROOT}/managed_components/espressif__cjson/cJSON"
    ${_rodak_inc_MAIN} "${ROOT}/components/rodak_ota_state/include")
target_compile_features(voice_identity_integration_host PUBLIC cxx_std_20)
target_compile_definitions(voice_identity_integration_host PUBLIC RODAK_IDENTITY_WITH_RETIREMENT=1 CONFIG_SOC_CPU_CORES_NUM=2)
target_link_libraries(voice_identity_integration_host PUBLIC Threads::Threads ${MBEDCRYPTO_LIBRARY} rodakos_task_retirement_host)
find_package(Python3 REQUIRED COMPONENTS Interpreter)
include("${ROOT}/cmake/cjson_patch.cmake")
rodak_apply_cjson_patch(voice_identity_integration_host "${ROOT}/managed_components/espressif__cjson"
    "${ROOT}" "${Python3_EXECUTABLE}")
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(voice_identity_integration_host PRIVATE -Wall -Wextra -Wpedantic)
endif()
add_executable(rodakos_voice_identity_integration_tests integration_test.cc "${ROOT}/tests/app_model/test_main.cc")
target_link_libraries(rodakos_voice_identity_integration_tests PRIVATE voice_identity_integration_host)
add_test(NAME rodakos_voice_identity_integration COMMAND rodakos_voice_identity_integration_tests)
set_tests_properties(rodakos_voice_identity_integration PROPERTIES TIMEOUT 40)
add_executable(rodakos_voice_identity_fixture fixture_cli.cc)
target_link_libraries(rodakos_voice_identity_fixture PRIVATE voice_identity_integration_host)
