cmake_minimum_required(VERSION 3.20)
project(rodakos_resource_arbiter_tests LANGUAGES CXX)
enable_testing()
find_package(Threads REQUIRED)
include("${CMAKE_CURRENT_SOURCE_DIR}/../cmake/rodak_sources.cmake")

rodak_resolve_source(_default_arbiter_hdr "phone_os/resource_arbiter.h")
get_filename_component(_default_arbiter_phone_os "${_default_arbiter_hdr}" DIRECTORY)
get_filename_component(_default_arbiter_root "${_default_arbiter_phone_os}" DIRECTORY)
rodak_resolve_include_dirs(_rodak_inc_MAIN MAIN)

# Negative control: point this at an extracted older `main/`, such as the rejected 9dd3cd5 tree,
# so the same policy and source regressions run against it and must fail on their own assertions.
set(RESOURCE_ARBITER_MAIN_DIR "${_default_arbiter_root}" CACHE PATH
    "Source root that provides phone_os/resource_arbiter.h and phone_os/busy_gate_policy.h")

add_executable(resource_arbiter_tests
    ../app_model/test_main.cc
    resource_arbiter_test.cc)
target_include_directories(resource_arbiter_tests PRIVATE ../app_model "${RESOURCE_ARBITER_MAIN_DIR}" ${_rodak_inc_MAIN})
target_compile_definitions(resource_arbiter_tests PRIVATE
    RESOURCE_ARBITER_HEADER="${RESOURCE_ARBITER_MAIN_DIR}/phone_os/resource_arbiter.h")
target_compile_features(resource_arbiter_tests PRIVATE cxx_std_17)
target_compile_options(resource_arbiter_tests PRIVATE -UNDEBUG -Wall -Wextra -Wpedantic -Werror)
target_link_libraries(resource_arbiter_tests PRIVATE Threads::Threads)
add_test(NAME resource_arbiter_policy COMMAND resource_arbiter_tests)
set_tests_properties(resource_arbiter_policy PROPERTIES TIMEOUT 30)

# Busy-gate wiring: co-compiles phone_os/busy_gate_policy.h against fake owners,
# so the mapping that ships is the one under test. Point BUSY_GATE_MAIN_CC at another main.cc
# to run the wiring assertions against it as a negative control.
rodak_resolve_source(_default_main_cc "main.cc")
set(BUSY_GATE_MAIN_CC "${_default_main_cc}" CACHE FILEPATH
    "main.cc that wires AppearanceBusyGate and InboxBusyGate")

add_executable(busy_gate_wiring_tests
    ../app_model/test_main.cc
    busy_gate_wiring_test.cc)
target_include_directories(busy_gate_wiring_tests PRIVATE
    ../app_model "${RESOURCE_ARBITER_MAIN_DIR}" ${_rodak_inc_MAIN})
target_compile_definitions(busy_gate_wiring_tests PRIVATE
    BUSY_GATE_POLICY_HEADER="${RESOURCE_ARBITER_MAIN_DIR}/phone_os/busy_gate_policy.h"
    BUSY_GATE_MAIN_CC="${BUSY_GATE_MAIN_CC}")
target_compile_features(busy_gate_wiring_tests PRIVATE cxx_std_17)
target_compile_options(busy_gate_wiring_tests PRIVATE -UNDEBUG -Wall -Wextra -Wpedantic -Werror)
set_source_files_properties(busy_gate_wiring_test.cc PROPERTIES
    COMPILE_OPTIONS -Wno-mismatched-new-delete)
target_link_libraries(busy_gate_wiring_tests PRIVATE Threads::Threads)
add_test(NAME busy_gate_wiring COMMAND busy_gate_wiring_tests)
set_tests_properties(busy_gate_wiring PROPERTIES TIMEOUT 30)
