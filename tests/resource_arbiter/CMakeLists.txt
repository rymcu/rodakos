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
