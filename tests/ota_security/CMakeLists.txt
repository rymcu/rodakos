cmake_minimum_required(VERSION 3.20)
project(rodakos_ota_security_tests LANGUAGES C CXX)
enable_testing()
include("${CMAKE_CURRENT_SOURCE_DIR}/../../tests/cmake/rodak_sources.cmake")
rodak_resolve_source(_rodak_src_1_internal_work_slot "phone_os/internal_work_slot.cc")
rodak_resolve_source(_rodak_src_2_ota_direct_ab "phone_os/ota_direct_ab.cc")
rodak_resolve_source(_rodak_src_3_ota_update_service "phone_os/ota_update_service.cc")
rodak_resolve_source(_rodak_src_4_ota_sd_recovery "phone_os/ota_sd_recovery.cc")
rodak_resolve_include_dirs(_rodak_inc_MAIN MAIN)
find_package(Python3 REQUIRED COMPONENTS Interpreter)
find_library(MBEDCRYPTO_LIBRARY mbedcrypto REQUIRED)
set(OTA "${CMAKE_CURRENT_SOURCE_DIR}/../../components/rodak_ota_state")
execute_process(COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/fixtures.py"
    "${CMAKE_CURRENT_BINARY_DIR}" RESULT_VARIABLE generated)
if(NOT generated EQUAL 0)
    message(FATAL_ERROR "Failed to generate isolated OTA cryptographic fixtures")
endif()
add_executable(ota_security_tests
    ../app_model/test_main.cc security_test.cc journal_test.cc
    "${OTA}/rodak_ota_signature.cc" "${OTA}/rodak_ota_signature_format.cc"
    "${OTA}/rodak_ota_state.cc")
target_include_directories(ota_security_tests PRIVATE
    fakes ../app_model "${OTA}/include" "${CMAKE_CURRENT_BINARY_DIR}")
target_compile_features(ota_security_tests PRIVATE cxx_std_17)
target_compile_options(ota_security_tests PRIVATE -Wall -Wextra -Wpedantic)
target_link_libraries(ota_security_tests PRIVATE "${MBEDCRYPTO_LIBRARY}")
add_test(NAME ota_security COMMAND ota_security_tests)
add_executable(ota_fault_tests ../app_model/test_main.cc fault_test.cc "${OTA}/rodak_release_fault.cc")
target_include_directories(ota_fault_tests PRIVATE fakes ../app_model "${OTA}/include")
target_compile_features(ota_fault_tests PRIVATE cxx_std_17)
target_compile_definitions(ota_fault_tests PRIVATE
    RODAK_OTA_FAULT_INJECTION_PHASE="after_image_write" RODAK_RELEASE_TEST_ID="test-1")
add_test(NAME ota_fault_once COMMAND ota_fault_tests)
add_executable(recovery_tests ../app_model/test_main.cc recovery_test.cc
    "${CMAKE_CURRENT_SOURCE_DIR}/../../recovery/main/recovery_main.cc"
    "${OTA}/rodak_ota_state.cc" "${OTA}/rodak_ota_signature.cc" "${OTA}/rodak_ota_signature_format.cc")
target_include_directories(recovery_tests PRIVATE fakes ../app_model "${OTA}/include" "${CMAKE_CURRENT_BINARY_DIR}")
target_compile_features(recovery_tests PRIVATE cxx_std_17)
target_compile_options(recovery_tests PRIVATE -Wall -Wextra -Wpedantic)
target_link_options(recovery_tests PRIVATE -Wl,--wrap=fopen)
target_link_libraries(recovery_tests PRIVATE "${MBEDCRYPTO_LIBRARY}")
add_test(NAME recovery_state_machine COMMAND recovery_tests)

find_package(Threads REQUIRED)
set(RODAK_MAIN ${_rodak_inc_MAIN})
set(REPORT_SHIMS "${CMAKE_CURRENT_BINARY_DIR}/report_shims")
foreach(SHIM IN ITEMS
    esp_app_desc.h esp_cpu.h esp_err.h esp_heap_caps.h esp_http_client.h
    esp_image_format.h esp_log.h esp_memory_utils.h esp_ota_ops.h
    esp_partition.h esp_system.h nvs.h nvs_flash.h
    freertos/FreeRTOS.h freertos/task.h freertos/timers.h)
    file(WRITE "${REPORT_SHIMS}/${SHIM}" "#pragma once\n#include \"ota_report_host.h\"\n")
endforeach()
add_executable(ota_report_service_tests
    ../app_model/test_main.cc
    ota_report_service_test.cc
    internal_work_slot_test.cc
    report_fakes/ota_report_host.cc
    ../../third_party/cjson/cJSON.c
    "${_rodak_src_1_internal_work_slot}"
    "${_rodak_src_2_ota_direct_ab}"
    "${_rodak_src_3_ota_update_service}"
    "${_rodak_src_4_ota_sd_recovery}"
    "${OTA}/rodak_ota_state.cc"
    "${OTA}/rodak_ota_signature.cc"
    "${OTA}/rodak_ota_signature_format.cc"
    "${OTA}/rodak_release_fault.cc")
target_include_directories(ota_report_service_tests BEFORE PRIVATE
    report_fakes "${REPORT_SHIMS}" ../app_model ../../third_party/cjson
    ${_rodak_inc_MAIN} "${OTA}/include" "${CMAKE_CURRENT_BINARY_DIR}")
target_compile_features(ota_report_service_tests PRIVATE cxx_std_20)
target_compile_options(ota_report_service_tests PRIVATE -Wall -Wextra -Wpedantic)
target_link_libraries(ota_report_service_tests PRIVATE "${MBEDCRYPTO_LIBRARY}" Threads::Threads)
add_test(NAME ota_report_service COMMAND ota_report_service_tests)

add_executable(ota_direct_ab_tests
    ../app_model/test_main.cc
    ota_direct_ab_test.cc
    report_fakes/ota_report_host.cc
    ../../third_party/cjson/cJSON.c
    "${_rodak_src_1_internal_work_slot}"
    "${_rodak_src_2_ota_direct_ab}"
    "${_rodak_src_3_ota_update_service}"
    "${OTA}/rodak_ota_state.cc"
    "${OTA}/rodak_ota_signature.cc"
    "${OTA}/rodak_ota_signature_format.cc"
    "${OTA}/rodak_release_fault.cc")
target_include_directories(ota_direct_ab_tests BEFORE PRIVATE
    report_fakes "${REPORT_SHIMS}" ../app_model ../../third_party/cjson
    ${_rodak_inc_MAIN} "${OTA}/include" "${CMAKE_CURRENT_BINARY_DIR}")
target_compile_features(ota_direct_ab_tests PRIVATE cxx_std_20)
target_compile_definitions(ota_direct_ab_tests PRIVATE
    RODAKOS_OTA_DIRECT_AB=1
    RODAKOS_BOARD_NAME="rymcu_esp32c3_devkitm_1")
target_compile_options(ota_direct_ab_tests PRIVATE -Wall -Wextra -Wpedantic)
target_link_libraries(ota_direct_ab_tests PRIVATE "${MBEDCRYPTO_LIBRARY}" Threads::Threads)
add_test(NAME ota_direct_ab COMMAND ota_direct_ab_tests)
