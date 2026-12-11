cmake_minimum_required(VERSION 3.20)
project(rodakos_lan_trust_setup_tests LANGUAGES C CXX)
enable_testing()
include("${CMAKE_CURRENT_SOURCE_DIR}/../cmake/rodak_sources.cmake")
find_library(MBEDCRYPTO_LIBRARY mbedcrypto REQUIRED)
set(RODAKOS_IDF_PATH "$ENV{IDF_PATH}" CACHE PATH "Reviewed ESP-IDF 6.0.2 source tree")

rodak_resolve_source(_src_trust_setup_protocol "phone_os/trust_setup_protocol.cc")
rodak_resolve_source(_src_server_trust "phone_os/server_trust.cc")
rodak_resolve_source(_src_server_trust_route "phone_os/server_trust_route.cc")
rodak_resolve_source(_src_internal_work_slot "phone_os/internal_work_slot.cc")
rodak_resolve_source(_src_lan_onboarding "phone_os/lan_onboarding_service.cc")
rodak_resolve_source(_src_setup_qr_scan "phone_os/setup_qr_scan_service.cc")
rodak_resolve_source(_src_setup_qr_prov "phone_os/setup_qr_provisioning.cc")
rodak_resolve_source(_src_setup_qr_payload "phone_os/setup_qr_payload.cc")
rodak_resolve_source(_src_serial_prov_proto "phone_os/serial_provisioning_protocol.cc")
rodak_resolve_source(_src_main_cc "main.cc")
rodak_resolve_include_dirs(_rodak_inc_MAIN MAIN)

# 直接编译 ESP-IDF 自带的 esp_srp，而不是重写一份：测试向量必须来自设备端实际运行的代码。
# 源码哈希锁定 v6.0.2（7101770d），IDF 升级时须重新审阅 esp_srp 的填充与长度处理并更新此表。
set(srp "${RODAKOS_IDF_PATH}/components/protocomm")
set(srp_sources
    "src/crypto/srp6a/esp_srp.c=7ab3085f214250c5dacd6003fddbd3842b3d1c884f2d67905d693987a2f67545"
    "src/crypto/srp6a/esp_srp_mpi.c=b87436884952ce5ee9e9d13cbdef5f16e8663bbd95c7d78ce1b0af40681b3c12"
    "src/crypto/srp6a/esp_srp_mpi.h=a99ab0e470b858726cf9f9170f39fd1b73926dbf7112f9c9f483c6001016aa11"
    "include/crypto/srp6a/esp_srp.h=c4e58e8dc697f5a3904ba3fdf250feec9b9d631faff5dce4a96925336ec35ad8")
foreach(entry IN LISTS srp_sources)
    string(REPLACE "=" ";" parts "${entry}")
    list(GET parts 0 relative)
    list(GET parts 1 expected)
    if(NOT EXISTS "${srp}/${relative}")
        message(FATAL_ERROR "esp_srp source missing: ${srp}/${relative}")
    endif()
    file(SHA256 "${srp}/${relative}" actual)
    if(NOT actual STREQUAL expected)
        message(FATAL_ERROR "esp_srp source drift: ${relative} ${actual}")
    endif()
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${srp}/${relative}")
endforeach()

add_executable(lan_trust_setup_tests
    ../app_model/test_main.cc
    lan_trust_setup_test.cc
    protocol_vectors_test.cc
    trust_setup_protocol_test.cc
    "${_src_trust_setup_protocol}"
    "${_src_server_trust}"
    "${_src_server_trust_route}"
    host_random.c
    srp_harness.cc
    "${RODAK_THIRD_PARTY_CJSON_SOURCE}"
    "${srp}/src/crypto/srp6a/esp_srp.c"
    "${srp}/src/crypto/srp6a/esp_srp_mpi.c")
target_include_directories(lan_trust_setup_tests BEFORE PRIVATE
    fakes . ${_rodak_inc_MAIN} ../app_model "${RODAK_THIRD_PARTY_CJSON_DIR}" "${srp}/include/crypto/srp6a" "${srp}/src/crypto/srp6a")
target_compile_definitions(lan_trust_setup_tests PRIVATE
    LAN_TRUST_SETUP_VECTORS="${CMAKE_CURRENT_SOURCE_DIR}/srp6a-esp-vectors.json"
    LAN_TRUST_SETUP_PROTOCOL_VECTORS="${CMAKE_CURRENT_SOURCE_DIR}/trust-setup-protocol-vectors.json"
    LAN_TRUST_SETUP_TEST_CA="${CMAKE_CURRENT_SOURCE_DIR}/../server_trust/test-ca.pem")
target_compile_features(lan_trust_setup_tests PRIVATE cxx_std_20)
set_source_files_properties(
    "${srp}/src/crypto/srp6a/esp_srp.c" "${srp}/src/crypto/srp6a/esp_srp_mpi.c"
    PROPERTIES COMPILE_OPTIONS "-w")
set_source_files_properties(lan_trust_setup_test.cc protocol_vectors_test.cc
    trust_setup_protocol_test.cc "${_src_trust_setup_protocol}" srp_harness.cc host_random.c
    PROPERTIES COMPILE_OPTIONS "-Wall;-Wextra;-Wpedantic")
find_library(MBEDX509_LIBRARY mbedx509 REQUIRED)
target_link_libraries(lan_trust_setup_tests PRIVATE "${MBEDX509_LIBRARY}" "${MBEDCRYPTO_LIBRARY}")
add_test(NAME lan_trust_setup COMMAND lan_trust_setup_tests)
set_tests_properties(lan_trust_setup PROPERTIES TIMEOUT 120)

# LAN onboarding and setup-QR internal work hand-over: the production services, both internal work
# slots, the QR apply transaction and task-retirement over the pinned ESP-IDF 6.0.2 WithCaps chain.
# ESP_PLATFORM exposes the firmware DeviceSetupQrProvisioningStore declaration; the fixture
# defines it with recording fakes.
find_package(Threads REQUIRED)
find_package(Python3 REQUIRED COMPONENTS Interpreter)
set(RODAK_TASK_RETIREMENT_BUILD_TESTS OFF)
add_subdirectory(../task_retirement "${CMAKE_CURRENT_BINARY_DIR}/task-retirement")
set(work_shims "${CMAKE_CURRENT_BINARY_DIR}/internal_work_shims")
foreach(shim IN ITEMS esp_app_desc.h esp_cpu.h esp_heap_caps.h esp_log.h esp_mac.h
        esp_memory_utils.h esp_timer.h freertos/semphr.h)
    file(WRITE "${work_shims}/${shim}" "#pragma once\n#include \"internal_work_host.h\"\n")
endforeach()
add_executable(lan_qr_internal_work_tests
    internal_work_test.cc
    internal_work_host.cc
    "${_src_internal_work_slot}"
    "${_src_lan_onboarding}"
    "${_src_setup_qr_scan}"
    "${_src_setup_qr_prov}"
    "${_src_setup_qr_payload}"
    "${_src_serial_prov_proto}"
    "${_src_server_trust_route}"
    "${RODAK_THIRD_PARTY_CJSON_SOURCE}")
target_include_directories(lan_qr_internal_work_tests BEFORE PRIVATE
    "${work_shims}" . fakes ${_rodak_inc_MAIN} "${RODAK_THIRD_PARTY_CJSON_DIR}")
target_compile_definitions(lan_qr_internal_work_tests PRIVATE ESP_PLATFORM
    RODAK_MAIN_CC="${_src_main_cc}")
target_compile_features(lan_qr_internal_work_tests PRIVATE cxx_std_20)
target_compile_options(lan_qr_internal_work_tests PRIVATE
    $<$<COMPILE_LANGUAGE:CXX>:-UNDEBUG -Wall -Wextra -Werror>)
target_link_libraries(lan_qr_internal_work_tests PRIVATE rodakos_task_retirement_host
    Threads::Threads)
target_link_options(lan_qr_internal_work_tests PRIVATE
    "-Wl,--wrap=xTaskCreatePinnedToCoreWithCaps" "-Wl,--wrap=xTaskNotifyGive")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_src_main_cc}")
foreach(scenario lan_unbound qr_unbound lan_bound qr_bound lan_cancel qr_cancel
        lan_cancel_queued lan_save_cancel_queued qr_preview_cancel_queued qr_save_cancel_queued
        qr_changed interleave_fair pump_source pump_source_crlf slot_unbound slot_busy
        slot_spurious slot_waiter_exit slot_next_request)
    add_test(NAME lan_qr_internal_work_${scenario}
        COMMAND lan_qr_internal_work_tests ${scenario})
    set_tests_properties(lan_qr_internal_work_${scenario} PROPERTIES TIMEOUT 60)
endforeach()
