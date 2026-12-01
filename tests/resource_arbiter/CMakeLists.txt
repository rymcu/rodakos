cmake_minimum_required(VERSION 3.20)
project(rodakos_resource_arbiter_tests LANGUAGES CXX)
enable_testing()
find_package(Threads REQUIRED)

# Negative control: point this at an extracted older `main/` and set the option, so the same
# regressions run against the old arbiter and must fail on their own assertions.
set(RESOURCE_ARBITER_MAIN_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../main" CACHE PATH
    "main/ tree that provides phone_os/resource_arbiter.{h,cc}")
option(RODAK_ARBITER_NEGATIVE_CONTROL "Build against the 965b446 arbiter API" OFF)
# Rejected-contract control: build against the be42cea main/ tree, whose header told the wiring
# to stop the Camera directly on every unconfirmed result, so the contract hazard regressions
# run that wiring and must fail on their own assertions.
option(RODAK_ARBITER_REJECTED_CONTRACT "Build against the be42cea arbiter contract" OFF)

add_executable(resource_arbiter_tests
    ../app_model/test_main.cc
    resource_arbiter_test.cc
    "${RESOURCE_ARBITER_MAIN_DIR}/phone_os/resource_arbiter.cc")
target_include_directories(resource_arbiter_tests PRIVATE ../app_model "${RESOURCE_ARBITER_MAIN_DIR}")
if(RODAK_ARBITER_NEGATIVE_CONTROL)
    target_compile_definitions(resource_arbiter_tests PRIVATE RODAK_ARBITER_NEGATIVE_CONTROL)
endif()
if(RODAK_ARBITER_REJECTED_CONTRACT)
    target_compile_definitions(resource_arbiter_tests PRIVATE RODAK_ARBITER_REJECTED_CONTRACT)
endif()
target_compile_features(resource_arbiter_tests PRIVATE cxx_std_17)
target_compile_options(resource_arbiter_tests PRIVATE -UNDEBUG -Wall -Wextra -Wpedantic -Werror)
# The test replaces global new/delete with a malloc/free pair to count and fail allocations;
# once inlined, GCC pairs the library's new with that free and reports a false mismatch.
set_source_files_properties(resource_arbiter_test.cc PROPERTIES
    COMPILE_OPTIONS -Wno-mismatched-new-delete)
target_link_libraries(resource_arbiter_tests PRIVATE Threads::Threads)
add_test(NAME resource_arbiter_policy COMMAND resource_arbiter_tests)
# A probe or hook run under the arbiter lock deadlocks instead of failing an assertion.
set_tests_properties(resource_arbiter_policy PROPERTIES TIMEOUT 30)
