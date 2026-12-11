cmake_minimum_required(VERSION 3.20)
project(rodakos_appearance_tests LANGUAGES C CXX)
enable_testing()
include("${CMAKE_CURRENT_SOURCE_DIR}/../../tests/cmake/rodak_sources.cmake")
rodak_resolve_source(_rodak_src_1_rodak_appearance "components/rodak_appearance/rodak_appearance.cc")
rodak_resolve_source(_rodak_src_2_rodak_appearance_crypto "components/rodak_appearance/rodak_appearance_crypto.cc")
rodak_resolve_source(_rodak_src_3_rodak_appearance_policy "components/rodak_appearance/rodak_appearance_policy.cc")
rodak_resolve_source(_rodak_src_4_rodak_appearance_json "components/rodak_appearance/rodak_appearance_json.c")
rodak_resolve_include_dirs(_rodak_inc_APPEARANCE APPEARANCE)
find_package(Python3 REQUIRED COMPONENTS Interpreter)
find_library(MBEDCRYPTO_LIBRARY mbedcrypto REQUIRED)
execute_process(COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/fixtures.py"
    "${CMAKE_CURRENT_BINARY_DIR}" RESULT_VARIABLE generated)
if(NOT generated EQUAL 0)
    message(FATAL_ERROR "Failed to generate appearance signing fixtures")
endif()
add_executable(appearance_tests ../app_model/test_main.cc package_test.cc crypto_test.cc policy_test.cc json_allocator_test.cc
    "${_rodak_src_1_rodak_appearance}"
    "${_rodak_src_2_rodak_appearance_crypto}"
    "${_rodak_src_3_rodak_appearance_policy}"
    "${_rodak_src_4_rodak_appearance_json}"
    ../../third_party/cjson/cJSON.c)
target_include_directories(appearance_tests PRIVATE ../app_model ../../third_party/cjson
    ${_rodak_inc_APPEARANCE} ../../components/rodak_ota_state/include "${CMAKE_CURRENT_BINARY_DIR}")
target_compile_features(appearance_tests PRIVATE cxx_std_17)
target_compile_options(appearance_tests PRIVATE -Wall -Wextra -Wpedantic)
target_link_libraries(appearance_tests PRIVATE "${MBEDCRYPTO_LIBRARY}")
add_test(NAME appearance_package_and_signature COMMAND appearance_tests)

add_executable(appearance_contract_check contract_check.cc
    "${_rodak_src_1_rodak_appearance}"
    "${_rodak_src_4_rodak_appearance_json}")
target_include_directories(appearance_contract_check PRIVATE ../../third_party/cjson
    ${_rodak_inc_APPEARANCE})
target_compile_features(appearance_contract_check PRIVATE cxx_std_17)
target_compile_options(appearance_contract_check PRIVATE -Wall -Wextra -Wpedantic)
