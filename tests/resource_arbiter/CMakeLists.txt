cmake_minimum_required(VERSION 3.20)
project(rodakos_resource_arbiter_tests LANGUAGES CXX)
enable_testing()
find_package(Threads REQUIRED)

add_executable(resource_arbiter_tests
    ../app_model/test_main.cc
    resource_arbiter_test.cc
    ../../main/phone_os/resource_arbiter.cc)
target_include_directories(resource_arbiter_tests PRIVATE ../app_model ../../main)
target_compile_features(resource_arbiter_tests PRIVATE cxx_std_17)
target_compile_options(resource_arbiter_tests PRIVATE -UNDEBUG -Wall -Wextra -Wpedantic -Werror)
target_link_libraries(resource_arbiter_tests PRIVATE Threads::Threads)
add_test(NAME resource_arbiter_policy COMMAND resource_arbiter_tests)
# A probe or hook run under the arbiter lock deadlocks instead of failing an assertion.
set_tests_properties(resource_arbiter_policy PROPERTIES TIMEOUT 30)
