cmake_minimum_required(VERSION 3.20)
project(rodakos_webrtc_peer_tests LANGUAGES C CXX)

enable_testing()

include("${CMAKE_CURRENT_SOURCE_DIR}/../../tests/cmake/rodak_sources.cmake")
rodak_resolve_component_dir(_esp_peer_dir "esp_peer")
rodak_resolve_source(_webrtc_peer_cfg_hdr "main/phone_os/webrtc-peer-config.h")
get_filename_component(_rtc_phone_os_dir "${_webrtc_peer_cfg_hdr}" DIRECTORY)

find_package(Threads REQUIRED)

find_library(MBEDTLS_LIB mbedtls REQUIRED)
find_library(MBEDX509_LIB mbedx509 REQUIRED)
find_library(MBEDCRYPTO_LIB mbedcrypto REQUIRED)

set(ESP_PEER_C_SOURCES
    "${_esp_peer_dir}/src/peer_pal.c"
    "${_esp_peer_dir}/src/peer_stun.c"
    "${_esp_peer_dir}/src/peer_sdp.c"
    "${_esp_peer_dir}/src/peer_ice.c"
    "${_esp_peer_dir}/src/peer_dtls.c"
    "${_esp_peer_dir}/src/peer_sctp.c"
    "${_esp_peer_dir}/src/peer_default.c"
    "${_esp_peer_dir}/src/esp_peer.c"
)

add_executable(rodakos_webrtc_peer_tests
    webrtc_peer_test.cc
    ${ESP_PEER_C_SOURCES}
)

target_compile_features(rodakos_webrtc_peer_tests PRIVATE c_std_11 cxx_std_20)
target_compile_definitions(rodakos_webrtc_peer_tests PRIVATE
    RODAKOS_ESP_PEER_DIR="${_esp_peer_dir}"
)
target_include_directories(rodakos_webrtc_peer_tests PRIVATE
    "${_esp_peer_dir}/include"
    "${_esp_peer_dir}/src"
    "${_rtc_phone_os_dir}"
)

if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(rodakos_webrtc_peer_tests PRIVATE
        -Wall
        -Wextra
        -Wpedantic
    )
endif()

target_link_libraries(rodakos_webrtc_peer_tests PRIVATE
    ${MBEDTLS_LIB}
    ${MBEDX509_LIB}
    ${MBEDCRYPTO_LIB}
    Threads::Threads
)

add_test(NAME rodakos_webrtc_peer COMMAND rodakos_webrtc_peer_tests)
set_tests_properties(rodakos_webrtc_peer PROPERTIES TIMEOUT 90)
