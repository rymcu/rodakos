cmake_minimum_required(VERSION 3.16)
project(rodakos_mqtt_volume_service_tests LANGUAGES C CXX)
enable_testing()
find_package(Threads REQUIRED)
find_library(MBEDCRYPTO_LIBRARY mbedcrypto REQUIRED)
set(APP_MODEL "${CMAKE_CURRENT_SOURCE_DIR}/../app_model")
include("${CMAKE_CURRENT_SOURCE_DIR}/../cmake/rodak_sources.cmake")
rodak_resolve_source(_mv_src_1 "phone_os/mqtt_dispatch_handler.cc")
rodak_resolve_source(_mv_src_2 "phone_os/mqtt_ota_appearance_handler.cc")
rodak_resolve_source(_mv_src_3 "phone_os/mqtt_shadow_effects_handler.cc")
rodak_resolve_source(_mv_src_4 "phone_os/mqtt_stream_handler.cc")
rodak_resolve_source(_mv_src_5 "phone_os/server_trust_route.cc")
rodak_resolve_source(_mv_src_6 "phone_os/mqtt_command_ledger.cc")
rodak_resolve_source(_mv_src_7 "phone_os/mqtt_volume_effect.cc")
rodak_resolve_source(_mv_src_8 "phone_os/mqtt_light_effect.cc")
rodak_resolve_source(_mv_src_9 "phone_os/light_service.cc")
rodak_resolve_source(_mv_src_10 "rodakos_adapters/board_device_adapter.cc")
rodak_resolve_source(_mv_src_11 "phone_os/audio_output_service.cc")
rodak_resolve_source(_mv_src_12 "phone_os/realtime_voice_contract.cc")
rodak_resolve_source(_mv_src_13 "phone_os/voice_identity.cc")
rodak_resolve_source(_mv_src_14 "rodakos_adapters/audio_codec_output.cc")
rodak_resolve_source(_mv_src_peer "phone_os/mqtt_stream_peer_commands.cc")
rodak_resolve_source(_default_mqtt_service_src "phone_os/unified_mqtt_service.cc")
rodak_resolve_source(_default_mqtt_policy_src "phone_os/mqtt_credential_refresh_policy.cc")
rodak_resolve_source(_default_mqtt_service_hdr "phone_os/unified_mqtt_service.h")
rodak_resolve_include_dirs(_rodak_inc_MAIN MAIN OTA_STATE)
set(RODAK_MQTT_SERVICE_SOURCE "${_default_mqtt_service_src}" CACHE FILEPATH
    "Complete MQTT service translation unit for baseline and negative host controls")
set(RODAK_MQTT_POLICY_SOURCE "${_default_mqtt_policy_src}" CACHE FILEPATH
    "Credential refresh policy source paired with the reviewed complete service")
set(RODAK_MQTT_INCLUDE_ROOT "" CACHE PATH
    "Optional complete baseline header root containing phone_os MQTT service/policy headers")
set(RODAK_MQTT_SERVICE_HEADER "${_default_mqtt_service_hdr}")
if(RODAK_MQTT_INCLUDE_ROOT)
    set(RODAK_MQTT_SERVICE_HEADER "${RODAK_MQTT_INCLUDE_ROOT}/phone_os/unified_mqtt_service.h")
endif()
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    "${RODAK_MQTT_SERVICE_SOURCE}" "${RODAK_MQTT_SERVICE_HEADER}")
file(SHA256 "${RODAK_MQTT_SERVICE_SOURCE}" service_sha)
file(SHA256 "${RODAK_MQTT_SERVICE_HEADER}" header_sha)
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/production-sources.json"
    "{\n  \"mode\": \"complete-service-translation-unit\",\n  \"unified_mqtt_service.cc\": \"${service_sha}\",\n  \"unified_mqtt_service.h\": \"${header_sha}\"\n}\n")

set(_mv_host_sources
    host_runtime.cc
    diagnostics_support.cc
    ../light_service/host_driver.cc
    "${RODAK_THIRD_PARTY_CJSON_SOURCE}"
    "${RODAK_MQTT_SERVICE_SOURCE}"
    "${_mv_src_1}"
    "${_mv_src_2}"
    "${_mv_src_3}"
    "${_mv_src_4}"
    "${_mv_src_5}"
    "${_mv_src_6}"
    "${_mv_src_7}"
    "${_mv_src_8}"
    "${_mv_src_9}"
    "${_mv_src_10}"
    "${RODAK_MQTT_POLICY_SOURCE}"
    "${_mv_src_11}"
    "${_mv_src_12}"
    "${_mv_src_13}"
    "${_mv_src_14}"
)
# rodakos_cloud drops the native stream peer unit from recipes without peers. The trimmed host
# compiles the same service without it, so the peerless replies and the link fence are tested.
add_library(mqtt_volume_host STATIC ${_mv_host_sources} "${_mv_src_peer}")
add_library(mqtt_volume_host_trimmed STATIC ${_mv_host_sources})
foreach(_mv_host IN ITEMS mqtt_volume_host mqtt_volume_host_trimmed)
target_include_directories(${_mv_host} BEFORE PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/fakes"
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${RODAK_MQTT_INCLUDE_ROOT}"
    "${CMAKE_CURRENT_SOURCE_DIR}/../light_service/fakes"
    "${CMAKE_CURRENT_SOURCE_DIR}/../light_service"
    "${APP_MODEL}/fakes"
    "${APP_MODEL}"
    "${RODAK_THIRD_PARTY_CJSON_DIR}"
    ${_rodak_inc_MAIN}
)
target_compile_features(${_mv_host} PUBLIC cxx_std_20)
target_link_libraries(${_mv_host} PUBLIC Threads::Threads ${MBEDCRYPTO_LIBRARY})
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(${_mv_host} PRIVATE -Wall -Wextra -Wpedantic)
endif()
endforeach()
# rodakos_cloud defines this exactly when it registers the peer unit.
target_compile_definitions(mqtt_volume_host PRIVATE RODAKOS_CLOUD_STREAM_PEERS=1)
# The pure-value collaborators must stay C++17 and need no SDK fakes.
add_executable(rodakos_mqtt_outbound_backoff_unit_tests
    mqtt_outbound_backoff_unit_test.cc "${APP_MODEL}/test_main.cc")
target_include_directories(rodakos_mqtt_outbound_backoff_unit_tests PRIVATE "${APP_MODEL}" ${_rodak_inc_MAIN})
set_target_properties(rodakos_mqtt_outbound_backoff_unit_tests PROPERTIES
    CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(rodakos_mqtt_outbound_backoff_unit_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()
add_test(NAME rodakos_mqtt_outbound_backoff_unit COMMAND rodakos_mqtt_outbound_backoff_unit_tests)
set_tests_properties(rodakos_mqtt_outbound_backoff_unit PROPERTIES TIMEOUT 20)

add_executable(rodakos_mqtt_volume_service_tests mqtt_volume_service_test.cc mqtt_light_service_test.cc "${APP_MODEL}/test_main.cc")
target_link_libraries(rodakos_mqtt_volume_service_tests PRIVATE mqtt_volume_host)
add_test(NAME rodakos_mqtt_volume_service COMMAND rodakos_mqtt_volume_service_tests)
set_tests_properties(rodakos_mqtt_volume_service PROPERTIES TIMEOUT 40)

add_executable(rodakos_mqtt_volume_fixture mqtt_volume_fixture.cc)
target_link_libraries(rodakos_mqtt_volume_fixture PRIVATE mqtt_volume_host)

add_executable(rodakos_mqtt_light_fixture mqtt_volume_fixture.cc)
target_compile_definitions(rodakos_mqtt_light_fixture PRIVATE LIGHT_EFFECT_FIXTURE=1)
target_link_libraries(rodakos_mqtt_light_fixture PRIVATE mqtt_volume_host)

add_executable(rodakos_mqtt_command_fixture mqtt_command_fixture.cc)
target_link_libraries(rodakos_mqtt_command_fixture PRIVATE mqtt_volume_host)

add_executable(rodakos_mqtt_command_service_tests mqtt_command_service_test.cc mqtt_command_epoch_test.cc mqtt_stream_lifecycle_test.cc mqtt_command_ledger_test.cc mqtt_command_replay_test.cc "${APP_MODEL}/test_main.cc")
target_link_libraries(rodakos_mqtt_command_service_tests PRIVATE mqtt_volume_host)
add_test(NAME rodakos_mqtt_command_service COMMAND rodakos_mqtt_command_service_tests)
set_tests_properties(rodakos_mqtt_command_service PROPERTIES TIMEOUT 40)

# Suites that never bind a stream peer run unchanged on the trimmed service, beside the trimmed
# stream contract.
add_executable(rodakos_mqtt_trimmed_stream_tests
    mqtt_stream_trimmed_test.cc mqtt_command_service_test.cc mqtt_command_ledger_test.cc
    mqtt_volume_service_test.cc mqtt_light_service_test.cc mqtt_voice_identity_test.cc
    "${APP_MODEL}/test_main.cc")
target_link_libraries(rodakos_mqtt_trimmed_stream_tests PRIVATE mqtt_volume_host_trimmed)
add_test(NAME rodakos_mqtt_trimmed_stream COMMAND rodakos_mqtt_trimmed_stream_tests)
set_tests_properties(rodakos_mqtt_trimmed_stream PROPERTIES TIMEOUT 120)

# A peer injection must not build without the peer unit: the trimmed service would otherwise
# answer stream_unavailable for a peer the caller believes it bound.
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/trimmed_peer_injection.cc" [=[
#include "service_fixture.h"
int main() {
    mqtt_host::Fixture fixture;
    rodakos::WebRtcCameraService camera;
    fixture.service.SetWebRtcCameraService(&camera);
    return 0;
}
]=])
foreach(_mv_link IN ITEMS trimmed full)
    add_executable(rodakos_mqtt_${_mv_link}_peer_injection
        "${CMAKE_CURRENT_BINARY_DIR}/trimmed_peer_injection.cc")
    set_target_properties(rodakos_mqtt_${_mv_link}_peer_injection PROPERTIES
        EXCLUDE_FROM_ALL ON EXCLUDE_FROM_DEFAULT_BUILD ON)
    add_test(NAME rodakos_mqtt_${_mv_link}_peer_injection_link
        COMMAND "${CMAKE_COMMAND}" --build "${CMAKE_BINARY_DIR}"
                --target rodakos_mqtt_${_mv_link}_peer_injection)
    set_tests_properties(rodakos_mqtt_${_mv_link}_peer_injection_link PROPERTIES TIMEOUT 240)
endforeach()
target_link_libraries(rodakos_mqtt_trimmed_peer_injection PRIVATE mqtt_volume_host_trimmed)
target_link_libraries(rodakos_mqtt_full_peer_injection PRIVATE mqtt_volume_host)
# The full link is the positive control: the same program links once the peer unit is present.
set_tests_properties(rodakos_mqtt_trimmed_peer_injection_link PROPERTIES
    PASS_REGULAR_EXPRESSION "MqttStreamHandler::SetCameraPeer")
set_tests_properties(rodakos_mqtt_full_peer_injection_link PROPERTIES
    FAIL_REGULAR_EXPRESSION "undefined reference")

add_executable(rodakos_mqtt_voice_identity_tests mqtt_voice_identity_test.cc "${APP_MODEL}/test_main.cc")
target_link_libraries(rodakos_mqtt_voice_identity_tests PRIVATE mqtt_volume_host)
add_test(NAME rodakos_mqtt_voice_identity COMMAND rodakos_mqtt_voice_identity_tests)
set_tests_properties(rodakos_mqtt_voice_identity PROPERTIES TIMEOUT 40)

add_executable(rodakos_mqtt_credential_replacement_tests
    mqtt_credential_replacement_test.cc diagnostic_test_main.cc)
target_link_libraries(rodakos_mqtt_credential_replacement_tests PRIVATE mqtt_volume_host)
add_test(NAME rodakos_mqtt_credential_replacement COMMAND rodakos_mqtt_credential_replacement_tests)
set_tests_properties(rodakos_mqtt_credential_replacement PROPERTIES TIMEOUT 90)

add_executable(rodakos_mqtt_network_route_tests
    mqtt_network_route_test.cc diagnostic_test_main.cc)
target_link_libraries(rodakos_mqtt_network_route_tests PRIVATE mqtt_volume_host)
add_test(NAME rodakos_mqtt_network_route COMMAND rodakos_mqtt_network_route_tests)
set_tests_properties(rodakos_mqtt_network_route PROPERTIES TIMEOUT 60)

add_executable(rodakos_mqtt_queue_diagnostics_tests
    mqtt_queue_diagnostics_test.cc allocation_probe.cc diagnostic_test_main.cc)
target_link_libraries(rodakos_mqtt_queue_diagnostics_tests PRIVATE mqtt_volume_host)
target_link_options(rodakos_mqtt_queue_diagnostics_tests PRIVATE
    "-Wl,--wrap=_ZdlPv" "-Wl,--wrap=_ZdlPvm")
add_test(NAME rodakos_mqtt_queue_diagnostics COMMAND rodakos_mqtt_queue_diagnostics_tests)
set_tests_properties(rodakos_mqtt_queue_diagnostics PROPERTIES TIMEOUT 40)
get_filename_component(selected_service "${RODAK_MQTT_SERVICE_SOURCE}" ABSOLUTE)
get_filename_component(production_service "${_default_mqtt_service_src}" ABSOLUTE)
if(selected_service STREQUAL production_service)
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    add_test(NAME rodakos_mqtt_diagnostic_negative_controls
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/run_negative.py"
        --output "${CMAKE_CURRENT_BINARY_DIR}/negative-controls"
        --c-flags=${CMAKE_C_FLAGS} --cxx-flags=${CMAKE_CXX_FLAGS}
        --link-flags=${CMAKE_EXE_LINKER_FLAGS})
    set_tests_properties(rodakos_mqtt_diagnostic_negative_controls PROPERTIES TIMEOUT 480)
    add_test(NAME rodakos_mqtt_credential_negative_controls
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/run_credential_negative.py"
        --output "${CMAKE_CURRENT_BINARY_DIR}/replacement-negative-controls"
        --c-flags=${CMAKE_C_FLAGS} --cxx-flags=${CMAKE_CXX_FLAGS}
        --link-flags=${CMAKE_EXE_LINKER_FLAGS})
    set_tests_properties(rodakos_mqtt_credential_negative_controls PROPERTIES TIMEOUT 480)
endif()
