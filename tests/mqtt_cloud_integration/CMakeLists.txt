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

# Battery Stage B leaf: the production BatteryMonitor and shadow handler built with the resolved
# leaf on, with it off (no CONFIG_RODAKOS_BATTERY_ADC in sdkconfig.h, as kconfgen writes an off or
# unmet bool), and a leaf-off negative control whose monitor reports a guessed zero battery.
rodak_resolve_source(_battery_monitor_cc "phone_os/battery_monitor.cc")
rodak_resolve_source(_battery_level_model_cc "phone_os/battery_level_model.cc")
rodak_resolve_sources(_battery_shadow_sources
    "phone_os/mqtt_shadow_effects_handler.cc"
    "phone_os/mqtt_ota_appearance_handler.cc"
    "phone_os/mqtt_volume_effect.cc"
    "phone_os/mqtt_light_effect.cc"
    "phone_os/realtime_voice_contract.cc"
    "phone_os/light_service.cc"
    "rodakos_adapters/board_device_adapter.cc")
set(_battery_generated "${CMAKE_CURRENT_BINARY_DIR}/battery_leaf")
foreach(_battery_header IN ITEMS esp_adc/adc_cali.h esp_adc/adc_cali_scheme.h)
    file(WRITE "${_battery_generated}/fakes/${_battery_header}"
        "#pragma once\n#include \"esp_board_manager_includes.h\"\n")
endforeach()
file(READ "${_battery_monitor_cc}" _battery_monitor_text)
set(_battery_off_read "BatterySnapshot BatteryMonitor::Read() {\n    std::lock_guard<std::mutex> lock(mutex_);\n    return BatterySnapshot{};\n}")
string(FIND "${_battery_monitor_text}" "${_battery_off_read}" _battery_off_at)
if(_battery_off_at LESS 0)
    message(FATAL_ERROR "Battery leaf-off Read() boundary drifted; update the negative control")
endif()
string(REPLACE "${_battery_off_read}"
    "BatterySnapshot BatteryMonitor::Read() {\n    std::lock_guard<std::mutex> lock(mutex_);\n    BatterySnapshot guessed;\n    guessed.level_percent = 0;\n    return guessed;\n}"
    _battery_guessed_text "${_battery_monitor_text}")
file(WRITE "${_battery_generated}/guessed_zero/battery_monitor.cc" "${_battery_guessed_text}")
function(rodak_add_battery_leaf_test name monitor_source)
    set(_leaf_sources "${monitor_source}")
    set(_leaf_sdkconfig "${_battery_generated}/${name}/sdkconfig.h")
    if(name STREQUAL "on")
        list(APPEND _leaf_sources "${_battery_level_model_cc}")
        file(WRITE "${_leaf_sdkconfig}"
            "#pragma once\n#define CONFIG_ESP_BOARD_PERIPH_ADC_SUPPORT 1\n#define CONFIG_RODAKOS_BATTERY_ADC 1\n")
    else()
        file(WRITE "${_leaf_sdkconfig}" "#pragma once\n")
    endif()
    add_executable(battery_leaf_${name}_tests
        battery_leaf_test.cc "${APP_MODEL}/test_main.cc" "${MQTT}/diagnostics_support.cc"
        ../light_service/host_driver.cc "${RODAK_THIRD_PARTY_CJSON_SOURCE}"
        ${_leaf_sources} ${_battery_shadow_sources})
    target_include_directories(battery_leaf_${name}_tests BEFORE PRIVATE
        "${_battery_generated}/${name}" battery_fakes "${_battery_generated}/fakes"
        "${MQTT}/fakes" ../light_service/fakes ../light_service "${MQTT}" "${APP_MODEL}"
        "${RODAK_THIRD_PARTY_CJSON_DIR}" ${_rodak_inc_MAIN})
    target_compile_features(battery_leaf_${name}_tests PRIVATE cxx_std_20)
    if(name STREQUAL "on")
        target_compile_definitions(battery_leaf_${name}_tests PRIVATE RODAK_TEST_BATTERY_LEAF_ON=1)
    endif()
    target_compile_options(battery_leaf_${name}_tests PRIVATE -Wall -Wextra -Wpedantic)
    target_link_libraries(battery_leaf_${name}_tests PRIVATE Threads::Threads)
endfunction()
rodak_add_battery_leaf_test(on "${_battery_monitor_cc}")
rodak_add_battery_leaf_test(off "${_battery_monitor_cc}")
rodak_add_battery_leaf_test(guessed_zero "${_battery_generated}/guessed_zero/battery_monitor.cc")
add_test(NAME mqtt_cloud_battery_leaf_on COMMAND battery_leaf_on_tests)
add_test(NAME mqtt_cloud_battery_leaf_off COMMAND battery_leaf_off_tests)
# The mutated leaf-off monitor must compile and fail exactly the omitted-battery wire assertion;
# a crash, a sanitizer report or any other failing case does not count as detection.
add_test(NAME mqtt_cloud_battery_leaf_guessed_zero_negative COMMAND battery_leaf_guessed_zero_tests)
set_tests_properties(mqtt_cloud_battery_leaf_guessed_zero_negative PROPERTIES
    PASS_REGULAR_EXPRESSION "\\[FAIL\\] Leaf off: BatteryMonitor reads no ADC[^\n]*check failed: !\\(fields\\.has_battery\\)"
    FAIL_REGULAR_EXPRESSION "AddressSanitizer;LeakSanitizer;ThreadSanitizer;runtime error:;\\[FAIL\\] (An|A) ")
set_tests_properties(mqtt_cloud_battery_leaf_on mqtt_cloud_battery_leaf_off
    mqtt_cloud_battery_leaf_guessed_zero_negative PROPERTIES TIMEOUT 30)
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
    add_test(NAME mqtt_cloud_post_project_gate
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/test_post_project_gate.py"
        --cmake "${CMAKE_COMMAND}")
    set_tests_properties(mqtt_cloud_post_project_gate PROPERTIES TIMEOUT 120)
    add_test(NAME mqtt_cloud_fence_negative_controls
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/run_negative.py"
        --output "${CMAKE_CURRENT_BINARY_DIR}/negative-controls"
        --c-flags=${CMAKE_C_FLAGS} --cxx-flags=${CMAKE_CXX_FLAGS}
        --link-flags=${CMAKE_EXE_LINKER_FLAGS})
    set_tests_properties(mqtt_cloud_fence_negative_controls PROPERTIES TIMEOUT 300)
endif()
