cmake_minimum_required(VERSION 3.20)
project(rodakos_mqtt_cloud_integration LANGUAGES C CXX)
enable_testing()
find_package(Threads REQUIRED)
find_library(MBEDCRYPTO_LIBRARY mbedcrypto REQUIRED)
find_library(MBEDX509_LIBRARY mbedx509 REQUIRED)
set(MQTT "${CMAKE_CURRENT_SOURCE_DIR}/../mqtt_volume_service")
set(TRUST "${CMAKE_CURRENT_SOURCE_DIR}/../server_trust")
set(APP_MODEL "${CMAKE_CURRENT_SOURCE_DIR}/../app_model")
include("${CMAKE_CURRENT_SOURCE_DIR}/../cmake/rodak_sources.cmake")

rodak_resolve_source(_default_unified_mqtt_cc "phone_os/unified_mqtt_service.cc")
get_filename_component(_default_mqtt_phone_os "${_default_unified_mqtt_cc}" DIRECTORY)
get_filename_component(_default_mqtt_root "${_default_mqtt_phone_os}" DIRECTORY)
rodak_resolve_source(_default_cloud_cc "phone_os/device_cloud_config.cc")
rodak_resolve_source(_default_cloud_hdr "phone_os/device_cloud_config.h")
rodak_resolve_sources(_cloud_extra_sources
    "phone_os/device_cloud_http.cc"
    "phone_os/device_cloud_json.cc"
    "phone_os/device_cloud_nvs.cc"
    "phone_os/device_cloud_transactions.cc"
    "phone_os/server_trust.cc"
    "phone_os/server_trust_route.cc"
    "phone_os/server_trust_transport.cc"
    "phone_os/server_trust_discovery.cc"
    "phone_os/device_pairing_protocol.cc"
    "phone_os/serial_provisioning_protocol.cc"
    "phone_os/serial_provisioning_binding.cc"
    "phone_os/mqtt_command_ledger.cc"
    "phone_os/mqtt_volume_effect.cc"
    "phone_os/mqtt_light_effect.cc"
    "phone_os/light_service.cc"
    "rodakos_adapters/board_device_adapter.cc"
    "phone_os/audio_output_service.cc"
    "phone_os/realtime_voice_contract.cc"
    "phone_os/voice_identity.cc"
    "rodakos_adapters/audio_codec_output.cc"
)
rodak_resolve_sources(_cloud_hash_extra_sources
    "phone_os/device_cloud_http.cc"
    "phone_os/device_cloud_json.cc"
    "phone_os/device_cloud_nvs.cc"
    "phone_os/device_cloud_transactions.cc"
)
rodak_resolve_include_dirs(_rodak_inc_MAIN MAIN OTA_STATE)

set(RODAK_MQTT_SOURCE_ROOT "${_default_mqtt_root}" CACHE PATH "Complete MQTT source/header snapshot root")
set(RODAK_CLOUD_SOURCE "${_default_cloud_cc}" CACHE FILEPATH
    "Complete cloud translation unit for source-negative controls")
add_executable(mqtt_cloud_integration_tests
    mqtt_cloud_integration_test.cc
    "${MQTT}/diagnostic_test_main.cc"
    "${MQTT}/host_runtime.cc"
    "${MQTT}/diagnostics_support.cc"
    "${TRUST}/host_runtime.cc"
    ../light_service/host_driver.cc
    "${RODAK_THIRD_PARTY_CJSON_SOURCE}"
    "${RODAK_MQTT_SOURCE_ROOT}/phone_os/unified_mqtt_service.cc"
    "${RODAK_MQTT_SOURCE_ROOT}/phone_os/mqtt_dispatch_handler.cc"
    "${RODAK_MQTT_SOURCE_ROOT}/phone_os/mqtt_ota_appearance_handler.cc"
    "${RODAK_MQTT_SOURCE_ROOT}/phone_os/mqtt_shadow_effects_handler.cc"
    "${RODAK_MQTT_SOURCE_ROOT}/phone_os/mqtt_stream_handler.cc"
    "${RODAK_MQTT_SOURCE_ROOT}/phone_os/mqtt_stream_peer_commands.cc"
    "${RODAK_CLOUD_SOURCE}"
    "${RODAK_MQTT_SOURCE_ROOT}/phone_os/mqtt_credential_refresh_policy.cc"
    ${_cloud_extra_sources})
target_include_directories(mqtt_cloud_integration_tests BEFORE PRIVATE
    fakes "${MQTT}/fakes" "${TRUST}/fakes" "${MQTT}"
    ../light_service/fakes ../light_service
    "${APP_MODEL}/fakes" "${APP_MODEL}" "${RODAK_THIRD_PARTY_CJSON_DIR}"
    "${RODAK_MQTT_SOURCE_ROOT}" ${_rodak_inc_MAIN})
target_compile_features(mqtt_cloud_integration_tests PRIVATE cxx_std_20)
target_compile_definitions(mqtt_cloud_integration_tests PRIVATE
    RODAK_MQTT_REAL_CLOUD=1 RODAKOS_CLOUD_STREAM_PEERS=1 TEST_CA_PATH="${TRUST}/test-ca.pem")
target_compile_options(mqtt_cloud_integration_tests PRIVATE -Wall -Wextra -Wpedantic)
target_link_libraries(mqtt_cloud_integration_tests PRIVATE
    Threads::Threads "${MBEDCRYPTO_LIBRARY}" "${MBEDX509_LIBRARY}")
add_test(NAME mqtt_cloud_integration COMMAND mqtt_cloud_integration_tests)
set_tests_properties(mqtt_cloud_integration PROPERTIES TIMEOUT 60)
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/production-sources.json"
    "{\n  \"mode\": \"complete-mqtt-and-cloud-translation-units\"")
foreach(source IN ITEMS "${RODAK_MQTT_SOURCE_ROOT}/phone_os/unified_mqtt_service.cc"
    "${RODAK_MQTT_SOURCE_ROOT}/phone_os/unified_mqtt_service.h"
    "${RODAK_MQTT_SOURCE_ROOT}/phone_os/mqtt_outbound_queue.h"
    "${RODAK_MQTT_SOURCE_ROOT}/phone_os/mqtt_credential_refresh_backoff.h"
    "${RODAK_MQTT_SOURCE_ROOT}/phone_os/mqtt_dispatch_handler.cc"
    "${RODAK_MQTT_SOURCE_ROOT}/phone_os/mqtt_dispatch_handler.h"
    "${RODAK_MQTT_SOURCE_ROOT}/phone_os/mqtt_ota_appearance_handler.cc"
    "${RODAK_MQTT_SOURCE_ROOT}/phone_os/mqtt_ota_appearance_handler.h"
    "${RODAK_MQTT_SOURCE_ROOT}/phone_os/mqtt_shadow_effects_handler.cc"
    "${RODAK_MQTT_SOURCE_ROOT}/phone_os/mqtt_shadow_effects_handler.h"
    "${RODAK_MQTT_SOURCE_ROOT}/phone_os/mqtt_stream_handler.cc"
    "${RODAK_MQTT_SOURCE_ROOT}/phone_os/mqtt_stream_handler.h"
    "${RODAK_MQTT_SOURCE_ROOT}/phone_os/mqtt_stream_peer_commands.cc"
    "${RODAK_MQTT_SOURCE_ROOT}/phone_os/mqtt_credential_refresh_policy.cc"
    "${RODAK_MQTT_SOURCE_ROOT}/phone_os/mqtt_credential_refresh_policy.h"
    "${RODAK_CLOUD_SOURCE}"
    ${_cloud_hash_extra_sources} "${_default_cloud_hdr}")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${source}")
    file(SHA256 "${source}" source_sha)
    get_filename_component(source_name "${source}" NAME)
    file(APPEND "${CMAKE_CURRENT_BINARY_DIR}/production-sources.json"
        ",\n  \"${source_name}\": \"${source_sha}\"")
endforeach()
file(APPEND "${CMAKE_CURRENT_BINARY_DIR}/production-sources.json" "\n}\n")
get_filename_component(selected_cloud "${RODAK_CLOUD_SOURCE}" ABSOLUTE)
get_filename_component(production_cloud "${_default_cloud_cc}" ABSOLUTE)
get_filename_component(selected_mqtt "${RODAK_MQTT_SOURCE_ROOT}" ABSOLUTE)
get_filename_component(production_mqtt "${_default_mqtt_root}" ABSOLUTE)
if(selected_cloud STREQUAL production_cloud AND selected_mqtt STREQUAL production_mqtt)
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    add_test(NAME mqtt_cloud_header_isolation
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/test_header_isolation.py"
        --compiler "${CMAKE_CXX_COMPILER}"
        --negative-evidence "${CMAKE_CURRENT_BINARY_DIR}/header-isolation-negative")
    set_tests_properties(mqtt_cloud_header_isolation PROPERTIES TIMEOUT 120)
    add_test(NAME mqtt_cloud_leaf_selection
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/test_cloud_leaf_selection.py"
        --cmake "${CMAKE_COMMAND}")
    set_tests_properties(mqtt_cloud_leaf_selection PROPERTIES TIMEOUT 120)
    add_test(NAME mqtt_cloud_fence_negative_controls
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/run_negative.py"
        --output "${CMAKE_CURRENT_BINARY_DIR}/negative-controls"
        --c-flags=${CMAKE_C_FLAGS} --cxx-flags=${CMAKE_CXX_FLAGS}
        --link-flags=${CMAKE_EXE_LINKER_FLAGS})
    set_tests_properties(mqtt_cloud_fence_negative_controls PROPERTIES TIMEOUT 300)
endif()
