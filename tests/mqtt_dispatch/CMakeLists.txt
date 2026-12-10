cmake_minimum_required(VERSION 3.16)
project(rodakos_mqtt_dispatch_tests LANGUAGES C CXX)
enable_testing()
find_package(Threads REQUIRED)
find_library(MBEDCRYPTO_LIBRARY mbedcrypto REQUIRED)
set(APP_MODEL "${CMAKE_CURRENT_SOURCE_DIR}/../app_model")
set(MQTT "${CMAKE_CURRENT_SOURCE_DIR}/../mqtt_volume_service")
set(LIGHT "${CMAKE_CURRENT_SOURCE_DIR}/../light_service")
include("${CMAKE_CURRENT_SOURCE_DIR}/../cmake/rodak_sources.cmake")
set(MAIN "${RODAK_MAIN_DIR}")

# The complete production service and dispatch units run on the shared MQTT host SDK fakes.
add_executable(rodakos_mqtt_dispatch_tests
    mqtt_dispatch_test.cc
    "${APP_MODEL}/test_main.cc"
    "${MQTT}/host_runtime.cc"
    "${MQTT}/diagnostics_support.cc"
    "${LIGHT}/host_driver.cc"
    "${RODAK_THIRD_PARTY_CJSON_SOURCE}"
    "${MAIN}/phone_os/unified_mqtt_service.cc"
    "${MAIN}/phone_os/mqtt_dispatch_handler.cc"
    "${MAIN}/phone_os/mqtt_ota_appearance_handler.cc"
    "${MAIN}/phone_os/mqtt_shadow_effects_handler.cc"
    "${MAIN}/phone_os/mqtt_stream_handler.cc"
    "${MAIN}/phone_os/server_trust_route.cc"
    "${MAIN}/phone_os/mqtt_command_ledger.cc"
    "${MAIN}/phone_os/mqtt_volume_effect.cc"
    "${MAIN}/phone_os/mqtt_light_effect.cc"
    "${MAIN}/phone_os/light_service.cc"
    "${MAIN}/rodakos_adapters/board_device_adapter.cc"
    "${MAIN}/phone_os/mqtt_credential_refresh_policy.cc"
    "${MAIN}/phone_os/audio_output_service.cc"
    "${MAIN}/phone_os/realtime_voice_contract.cc"
    "${MAIN}/phone_os/voice_identity.cc"
    "${MAIN}/rodakos_adapters/audio_codec_output.cc")
target_include_directories(rodakos_mqtt_dispatch_tests BEFORE PRIVATE
    "${MQTT}/fakes" "${MQTT}" "${LIGHT}/fakes" "${LIGHT}"
    "${APP_MODEL}/fakes" "${APP_MODEL}" "${RODAK_THIRD_PARTY_CJSON_DIR}"
    "${MAIN}" "${MAIN}/../components/rodak_ota_state/include")
target_compile_features(rodakos_mqtt_dispatch_tests PRIVATE cxx_std_20)
target_link_libraries(rodakos_mqtt_dispatch_tests PRIVATE Threads::Threads ${MBEDCRYPTO_LIBRARY})
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(rodakos_mqtt_dispatch_tests PRIVATE -Wall -Wextra -Wpedantic)
endif()
add_test(NAME rodakos_mqtt_dispatch COMMAND rodakos_mqtt_dispatch_tests)
set_tests_properties(rodakos_mqtt_dispatch PROPERTIES TIMEOUT 60)
