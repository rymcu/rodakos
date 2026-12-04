cmake_minimum_required(VERSION 3.20)
project(rodakos_resource_arbiter_tests LANGUAGES CXX)
enable_testing()
find_package(Threads REQUIRED)

# Negative control: point this at an extracted older `main/`, such as the rejected 9dd3cd5 tree,
# so the same API and source regressions run against it and must fail on their own assertions.
set(RESOURCE_ARBITER_MAIN_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../main" CACHE PATH
    "main/ tree that provides phone_os/resource_arbiter.{h,cc}")

add_executable(resource_arbiter_tests
    ../app_model/test_main.cc
    resource_arbiter_test.cc
    "${RESOURCE_ARBITER_MAIN_DIR}/phone_os/resource_arbiter.cc")
target_include_directories(resource_arbiter_tests PRIVATE ../app_model "${RESOURCE_ARBITER_MAIN_DIR}")
target_compile_definitions(resource_arbiter_tests PRIVATE
    RESOURCE_ARBITER_HEADER="${RESOURCE_ARBITER_MAIN_DIR}/phone_os/resource_arbiter.h"
    RESOURCE_ARBITER_SOURCE="${RESOURCE_ARBITER_MAIN_DIR}/phone_os/resource_arbiter.cc")
target_compile_features(resource_arbiter_tests PRIVATE cxx_std_17)
target_compile_options(resource_arbiter_tests PRIVATE -UNDEBUG -Wall -Wextra -Wpedantic -Werror)
# The test replaces global new/delete with a malloc/free pair to count allocations; once
# inlined, GCC pairs the library's new with that free and reports a false mismatch.
set_source_files_properties(resource_arbiter_test.cc PROPERTIES
    COMPILE_OPTIONS -Wno-mismatched-new-delete)
target_link_libraries(resource_arbiter_tests PRIVATE Threads::Threads)
add_test(NAME resource_arbiter_policy COMMAND resource_arbiter_tests)
# A query that waits on itself hangs instead of failing an assertion.
set_tests_properties(resource_arbiter_policy PROPERTIES TIMEOUT 30)

# Busy-gate wiring: compiles the BUSY_GATE_OBSERVATION block of main/main.cc against fake owners,
# so the mapping that ships is the one under test. Point BUSY_GATE_MAIN_CC at another main.cc to
# run the same assertions against it as a negative control.
set(BUSY_GATE_MAIN_CC "${CMAKE_CURRENT_SOURCE_DIR}/../../main/main.cc" CACHE FILEPATH
    "main.cc that provides the BUSY_GATE_OBSERVATION block")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${BUSY_GATE_MAIN_CC}")
file(READ "${BUSY_GATE_MAIN_CC}" busy_gate_main_text)
string(FIND "${busy_gate_main_text}" "// BUSY_GATE_OBSERVATION_BEGIN" busy_gate_begin)
string(FIND "${busy_gate_main_text}" "// BUSY_GATE_OBSERVATION_END" busy_gate_end)
if(busy_gate_begin EQUAL -1 OR busy_gate_end EQUAL -1 OR busy_gate_end LESS busy_gate_begin)
    message(FATAL_ERROR "${BUSY_GATE_MAIN_CC} lacks the BUSY_GATE_OBSERVATION block")
endif()
math(EXPR busy_gate_length "${busy_gate_end} - ${busy_gate_begin}")
string(SUBSTRING "${busy_gate_main_text}" ${busy_gate_begin} ${busy_gate_length} busy_gate_text)
set(busy_gate_generated "${CMAKE_CURRENT_BINARY_DIR}/busy_gate_generated")
file(CONFIGURE OUTPUT "${busy_gate_generated}/busy_gate_observation.inc"
     CONTENT "${busy_gate_text}" @ONLY)

add_executable(busy_gate_wiring_tests
    ../app_model/test_main.cc
    busy_gate_wiring_test.cc)
target_include_directories(busy_gate_wiring_tests PRIVATE
    ../app_model "${RESOURCE_ARBITER_MAIN_DIR}" "${busy_gate_generated}")
target_compile_definitions(busy_gate_wiring_tests PRIVATE
    BUSY_GATE_MAIN_CC="${BUSY_GATE_MAIN_CC}")
target_compile_features(busy_gate_wiring_tests PRIVATE cxx_std_17)
target_compile_options(busy_gate_wiring_tests PRIVATE -UNDEBUG -Wall -Wextra -Wpedantic -Werror)
set_source_files_properties(busy_gate_wiring_test.cc PROPERTIES
    COMPILE_OPTIONS -Wno-mismatched-new-delete)
target_link_libraries(busy_gate_wiring_tests PRIVATE Threads::Threads)
add_test(NAME busy_gate_wiring COMMAND busy_gate_wiring_tests)
set_tests_properties(busy_gate_wiring PROPERTIES TIMEOUT 30)
