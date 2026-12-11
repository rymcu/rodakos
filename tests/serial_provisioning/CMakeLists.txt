cmake_minimum_required(VERSION 3.20)
project(rodakos_serial_provisioning_tests LANGUAGES CXX)
enable_testing()
include("${CMAKE_CURRENT_SOURCE_DIR}/../../tests/cmake/rodak_sources.cmake")
rodak_resolve_source(_rodak_src_1_serial_console_transport "main/phone_os/serial_console_transport.cc")
rodak_resolve_source(_rodak_src_2_serial_provisioning_protocol "main/phone_os/serial_provisioning_protocol.cc")
rodak_resolve_source(_rodak_src_3_serial_provisioning_binding "main/phone_os/serial_provisioning_binding.cc")
rodak_resolve_include_dirs(_rodak_inc_MAIN MAIN)
find_library(MBEDCRYPTO_LIBRARY mbedcrypto REQUIRED)
add_executable(serial_provisioning_tests
    ../app_model/test_main.cc
    ../app_model/serial_provisioning_frame_test.cc
    binding_proof_test.cc
    serial_console_transport_test.cc
    "${_rodak_src_1_serial_console_transport}"
    "${_rodak_src_2_serial_provisioning_protocol}"
    "${_rodak_src_3_serial_provisioning_binding}")
target_include_directories(serial_provisioning_tests PRIVATE ../app_model ${_rodak_inc_MAIN})
target_compile_features(serial_provisioning_tests PRIVATE cxx_std_17)
target_compile_options(serial_provisioning_tests PRIVATE -Wall -Wextra -Wpedantic)
target_link_libraries(serial_provisioning_tests PRIVATE "${MBEDCRYPTO_LIBRARY}")
add_test(NAME serial_provisioning COMMAND serial_provisioning_tests)
