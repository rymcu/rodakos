cmake_minimum_required(VERSION 3.16)
project(rodakos_wifi_adapter_tests LANGUAGES CXX)
enable_testing()
include("${CMAKE_CURRENT_SOURCE_DIR}/../../tests/cmake/rodak_sources.cmake")
rodak_resolve_source(_rodak_src_1_wifi_adapter "main/rodakos_adapters/wifi_adapter.cc")
rodak_resolve_source(_rodak_src_2_wifi_connection_policy "main/rodakos_adapters/wifi_connection_policy.cc")
rodak_resolve_source(_rodak_src_3_wifi_config "components/rodakos_core/rodakos_adapters/wifi_config.cc")
rodak_resolve_source(_rodak_src_4_settings "components/rodakos_core/settings.cc")
rodak_resolve_include_dirs(_rodak_inc_MAIN MAIN)
find_package(Threads REQUIRED)
get_filename_component(RODAKOS_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
add_executable(rodakos_wifi_adapter_tests
    wifi_adapter_test.cc host_runtime.cc
    "${RODAKOS_ROOT}/tests/app_model/test_main.cc"
    "${_rodak_src_1_wifi_adapter}"
    "${_rodak_src_2_wifi_connection_policy}"
    "${_rodak_src_3_wifi_config}"
    "${_rodak_src_4_settings}")
target_include_directories(rodakos_wifi_adapter_tests BEFORE PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/fakes" "${RODAKOS_ROOT}/tests/app_model"
    ${_rodak_inc_MAIN})
target_compile_features(rodakos_wifi_adapter_tests PRIVATE cxx_std_17)
target_link_libraries(rodakos_wifi_adapter_tests PRIVATE Threads::Threads)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(rodakos_wifi_adapter_tests PRIVATE -Wall -Wextra -Werror)
endif()
add_test(NAME rodakos_wifi_adapter COMMAND rodakos_wifi_adapter_tests)
set_tests_properties(rodakos_wifi_adapter PROPERTIES TIMEOUT 30)
