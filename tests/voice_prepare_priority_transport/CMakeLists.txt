cmake_minimum_required(VERSION 3.20)
project(rodakos_voice_prepare_priority_transport LANGUAGES C CXX)
enable_testing()
include("${CMAKE_CURRENT_SOURCE_DIR}/../../tests/cmake/rodak_sources.cmake")
rodak_resolve_source(_rodak_src_1_realtime_voice_transport "phone_os/realtime_voice_transport.cc")
rodak_resolve_source(_rodak_src_2_device_cloud_config "phone_os/device_cloud_config.cc")
rodak_resolve_source(_rodak_src_3_device_cloud_http "phone_os/device_cloud_http.cc")
rodak_resolve_source(_rodak_src_4_device_cloud_json "phone_os/device_cloud_json.cc")
rodak_resolve_source(_rodak_src_5_device_cloud_nvs "phone_os/device_cloud_nvs.cc")
rodak_resolve_source(_rodak_src_6_device_cloud_transactions "phone_os/device_cloud_transactions.cc")
rodak_resolve_source(_rodak_src_7_server_trust "phone_os/server_trust.cc")
rodak_resolve_source(_rodak_src_8_server_trust_route "phone_os/server_trust_route.cc")
rodak_resolve_source(_rodak_src_9_server_trust_transport "phone_os/server_trust_transport.cc")
rodak_resolve_source(_rodak_src_10_server_trust_discovery "phone_os/server_trust_discovery.cc")
rodak_resolve_source(_rodak_src_11_device_pairing_protocol "phone_os/device_pairing_protocol.cc")
rodak_resolve_source(_rodak_src_12_serial_provisioning_protocol "phone_os/serial_provisioning_protocol.cc")
rodak_resolve_source(_rodak_src_13_serial_provisioning_binding "phone_os/serial_provisioning_binding.cc")
rodak_resolve_source(_rodak_src_14_realtime_voice_contract "phone_os/realtime_voice_contract.cc")
rodak_resolve_source(_rodak_src_15_voice_assistant_transport "phone_os/voice_assistant_transport.cc")
rodak_resolve_source(_rodak_src_16_voice_prepare_priority_observer "phone_os/voice_prepare_priority_observer.cc")
rodak_resolve_source(_rodak_src_17_realtime_voice_frame_assembler "phone_os/realtime_voice_frame_assembler.cc")
rodak_resolve_source(_rodak_src_18_realtime_voice_only "phone_os/realtime_voice_only.cc")
rodak_resolve_include_dirs(_rodak_inc_MAIN MAIN)
find_package(Python3 REQUIRED COMPONENTS Interpreter)
find_library(MBEDCRYPTO_LIBRARY mbedcrypto REQUIRED)
find_library(MBEDX509_LIBRARY mbedx509 REQUIRED)
get_filename_component(ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
set(TRUST "${ROOT}/tests/server_trust")
set(MAIN ${_rodak_inc_MAIN})
set(RODAK_PREPARE_TRANSPORT_SOURCE "${_rodak_src_1_realtime_voice_transport}" CACHE FILEPATH
    "Complete transport TU; may select a frozen precise negative control")
set(HOST_INCLUDES "${CMAKE_CURRENT_SOURCE_DIR}/fakes" "${CMAKE_CURRENT_SOURCE_DIR}"
    "${TRUST}/fakes" "${TRUST}" "${ROOT}/tests/app_model"
    "${ROOT}/third_party/cjson" ${_rodak_inc_MAIN})

add_library(prepare_cloud_host STATIC
    "${TRUST}/host_runtime.cc"
    "${ROOT}/third_party/cjson/cJSON.c"
    "${_rodak_src_2_device_cloud_config}"
    "${_rodak_src_3_device_cloud_http}"
    "${_rodak_src_4_device_cloud_json}"
    "${_rodak_src_5_device_cloud_nvs}"
    "${_rodak_src_6_device_cloud_transactions}"
    "${_rodak_src_7_server_trust}"
    "${_rodak_src_8_server_trust_route}"
    "${_rodak_src_9_server_trust_transport}"
    "${_rodak_src_10_server_trust_discovery}"
    "${_rodak_src_11_device_pairing_protocol}"
    "${_rodak_src_12_serial_provisioning_protocol}"
    "${_rodak_src_13_serial_provisioning_binding}"
    "${_rodak_src_14_realtime_voice_contract}"
    "${_rodak_src_18_realtime_voice_only}"
    "${_rodak_src_15_voice_assistant_transport}")
target_include_directories(prepare_cloud_host PRIVATE ${HOST_INCLUDES})
target_compile_features(prepare_cloud_host PRIVATE cxx_std_20)
target_compile_definitions(prepare_cloud_host PRIVATE TEST_CA_PATH="${TRUST}/test-ca.pem")

foreach(flavor IN ITEMS test off)
    add_library(prepare_transport_${flavor} OBJECT "${RODAK_PREPARE_TRANSPORT_SOURCE}")
    target_compile_features(prepare_transport_${flavor} PRIVATE cxx_std_20)
    target_include_directories(prepare_transport_${flavor} PRIVATE ${HOST_INCLUDES})
    target_compile_options(prepare_transport_${flavor} PRIVATE -Wall -Wextra -Wpedantic)
endforeach()
target_compile_definitions(prepare_transport_test PRIVATE RODAKOS_RELEASE_TESTS=1)
# Keep the OFF specimen free of sanitizer file-path registration strings.
target_compile_options(prepare_transport_off PRIVATE -fno-sanitize=all)

add_executable(voice_prepare_priority_transport_tests transport_test.cc frame_assembler_test.cc
    transport_state_test.cc sdk_runtime.cc
    "${ROOT}/tests/app_model/test_main.cc"
    "${_rodak_src_16_voice_prepare_priority_observer}"
    "${_rodak_src_17_realtime_voice_frame_assembler}"
    $<TARGET_OBJECTS:prepare_transport_test>)
target_compile_features(voice_prepare_priority_transport_tests PRIVATE cxx_std_20)
target_include_directories(voice_prepare_priority_transport_tests PRIVATE ${HOST_INCLUDES})
target_compile_definitions(voice_prepare_priority_transport_tests PRIVATE RODAKOS_RELEASE_TESTS=1)
target_compile_options(voice_prepare_priority_transport_tests PRIVATE -Wall -Wextra -Wpedantic)
target_link_libraries(voice_prepare_priority_transport_tests PRIVATE prepare_cloud_host
    "${MBEDX509_LIBRARY}" "${MBEDCRYPTO_LIBRARY}")
target_link_options(voice_prepare_priority_transport_tests PRIVATE -Wl,--wrap=cJSON_Parse
    -Wl,--wrap=_ZN7rodakos24DeviceCloudConfigService18PrepareVoiceConfigERNS_17DeviceCloudConfigERKSt8functionIFbvEEPNS_19CloudDiagnosticCodeE)
add_test(NAME voice_prepare_priority_transport COMMAND voice_prepare_priority_transport_tests)
set_tests_properties(voice_prepare_priority_transport PROPERTIES TIMEOUT 20)
add_test(NAME voice_prepare_priority_transport_off_absence
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/verify_off.py"
    --object "$<TARGET_OBJECTS:prepare_transport_off>" --nm "${CMAKE_NM}" --objcopy "${CMAKE_OBJCOPY}")
set_tests_properties(voice_prepare_priority_transport_off_absence PROPERTIES TIMEOUT 20)
