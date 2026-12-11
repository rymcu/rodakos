cmake_minimum_required(VERSION 3.20)
project(rodakos_server_trust_tests LANGUAGES C CXX)
enable_testing()
include("${CMAKE_CURRENT_SOURCE_DIR}/../../tests/cmake/rodak_sources.cmake")
rodak_resolve_source(_rodak_src_1_server_trust "main/phone_os/server_trust.cc")
rodak_resolve_source(_rodak_src_2_server_trust_route "main/phone_os/server_trust_route.cc")
rodak_resolve_source(_rodak_src_3_server_trust_transport "main/phone_os/server_trust_transport.cc")
rodak_resolve_source(_rodak_src_4_server_trust_discovery "main/phone_os/server_trust_discovery.cc")
rodak_resolve_source(_rodak_src_5_device_cloud_config "main/phone_os/device_cloud_config.cc")
rodak_resolve_source(_rodak_src_6_device_cloud_http "main/phone_os/device_cloud_http.cc")
rodak_resolve_source(_rodak_src_7_device_cloud_json "main/phone_os/device_cloud_json.cc")
rodak_resolve_source(_rodak_src_8_device_cloud_nvs "main/phone_os/device_cloud_nvs.cc")
rodak_resolve_source(_rodak_src_9_device_cloud_transactions "main/phone_os/device_cloud_transactions.cc")
rodak_resolve_source(_rodak_src_10_device_pairing_protocol "main/phone_os/device_pairing_protocol.cc")
rodak_resolve_source(_rodak_src_11_realtime_voice_contract "main/phone_os/realtime_voice_contract.cc")
rodak_resolve_source(_rodak_src_12_serial_provisioning_protocol "main/phone_os/serial_provisioning_protocol.cc")
rodak_resolve_source(_rodak_src_13_serial_provisioning_binding "main/phone_os/serial_provisioning_binding.cc")
rodak_resolve_include_dirs(_rodak_inc_MAIN MAIN)
find_library(MBEDCRYPTO_LIBRARY mbedcrypto REQUIRED)
find_library(MBEDX509_LIBRARY mbedx509 REQUIRED)
add_executable(server_trust_tests
    ../app_model/test_main.cc
    server_trust_test.cc
    device_cloud_json_test.cc
    host_runtime.cc
    ../../third_party/cjson/cJSON.c
    "${_rodak_src_1_server_trust}"
    "${_rodak_src_2_server_trust_route}"
    "${_rodak_src_3_server_trust_transport}"
    "${_rodak_src_4_server_trust_discovery}"
    "${_rodak_src_5_device_cloud_config}"
    "${_rodak_src_6_device_cloud_http}"
    "${_rodak_src_7_device_cloud_json}"
    "${_rodak_src_8_device_cloud_nvs}"
    "${_rodak_src_9_device_cloud_transactions}"
    "${_rodak_src_10_device_pairing_protocol}"
    "${_rodak_src_11_realtime_voice_contract}"
    "${_rodak_src_12_serial_provisioning_protocol}"
    "${_rodak_src_13_serial_provisioning_binding}")
target_include_directories(server_trust_tests BEFORE PRIVATE
    fakes . ../app_model ../../third_party/cjson ${_rodak_inc_MAIN})
target_compile_definitions(server_trust_tests PRIVATE TEST_CA_PATH="${CMAKE_CURRENT_SOURCE_DIR}/test-ca.pem")
target_compile_features(server_trust_tests PRIVATE cxx_std_20)
target_compile_options(server_trust_tests PRIVATE -Wall -Wextra -Wpedantic)
find_package(Threads REQUIRED)
target_link_libraries(server_trust_tests PRIVATE "${MBEDX509_LIBRARY}" "${MBEDCRYPTO_LIBRARY}" Threads::Threads)
add_test(NAME server_trust COMMAND server_trust_tests)
