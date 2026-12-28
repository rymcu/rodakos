cmake_minimum_required(VERSION 3.20)
project(rodakos_serial_screen_mirror_tests LANGUAGES CXX)

enable_testing()

include("${CMAKE_CURRENT_SOURCE_DIR}/../../tests/cmake/rodak_sources.cmake")
rodak_resolve_source(_rodak_src_codec
    "rodakos_modules/rodakos_release_diag/phone_os/screen_mirror_codec.cc")
rodak_resolve_source(_rodak_src_diag
    "rodakos_modules/rodakos_release_diag/phone_os/screen_mirror_diagnostic.cc")
rodak_resolve_include_dirs(_rodak_inc_MAIN MAIN)

find_package(Threads REQUIRED)
find_package(Python3 REQUIRED COMPONENTS Interpreter)

add_executable(serial_screen_mirror_tests
    serial_screen_mirror_test.cc
    "${_rodak_src_codec}"
    "${_rodak_src_diag}"
)
target_compile_features(serial_screen_mirror_tests PRIVATE cxx_std_20)
target_compile_definitions(serial_screen_mirror_tests PRIVATE RODAKOS_RELEASE_TESTS=1)
target_include_directories(serial_screen_mirror_tests PRIVATE ${_rodak_inc_MAIN})
target_compile_options(serial_screen_mirror_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
target_link_libraries(serial_screen_mirror_tests PRIVATE Threads::Threads)

# Ordinary production compile without RODAKOS_RELEASE_TESTS must leave zero symbols in the objects.
add_library(serial_screen_mirror_production_off OBJECT
    "${_rodak_src_codec}"
    "${_rodak_src_diag}"
)
target_compile_features(serial_screen_mirror_production_off PRIVATE cxx_std_20)
target_include_directories(serial_screen_mirror_production_off PRIVATE ${_rodak_inc_MAIN})
target_compile_options(serial_screen_mirror_production_off PRIVATE -fno-sanitize=all)

add_test(NAME serial_screen_mirror COMMAND serial_screen_mirror_tests)
set_tests_properties(serial_screen_mirror PROPERTIES TIMEOUT 30)

add_test(
    NAME serial_screen_mirror_production_absence
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/verify_macro_off.py"
            $<TARGET_OBJECTS:serial_screen_mirror_production_off>
    COMMAND_EXPAND_LISTS
)
set_tests_properties(serial_screen_mirror_production_absence PROPERTIES TIMEOUT 20)
