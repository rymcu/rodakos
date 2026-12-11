cmake_minimum_required(VERSION 3.20)
project(rodakos_voice_wake_service_tests LANGUAGES C CXX)
enable_testing()
include("${CMAKE_CURRENT_SOURCE_DIR}/../../tests/cmake/rodak_sources.cmake")
rodak_resolve_source(_rodak_src_1_voice_wake_service "main/phone_os/voice_wake_service.cc")
rodak_resolve_source(_rodak_src_2_voice_wake_service "main/phone_os/voice_wake_service.h")
rodak_resolve_source(_rodak_src_3_voice_wake_settings "main/phone_os/voice_wake_settings.cc")
rodak_resolve_source(_rodak_src_4_voice_identity "main/phone_os/voice_identity.cc")
rodak_resolve_source(_rodak_src_5_voice_identity_record "main/phone_os/voice_identity_record.cc")
rodak_resolve_source(_rodak_src_6_time_service "main/phone_os/time_service.cc")
rodak_resolve_include_dirs(_rodak_inc_MAIN MAIN)
find_package(Threads REQUIRED)
find_package(Python3 REQUIRED COMPONENTS Interpreter)
get_filename_component(RODAKOS_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
set(RODAK_TASK_RETIREMENT_BUILD_TESTS OFF)
add_subdirectory("${RODAKOS_ROOT}/tests/task_retirement" "${CMAKE_CURRENT_BINARY_DIR}/task-retirement")
set(VOICE_WAKE_SOURCE "${_rodak_src_1_voice_wake_service}" CACHE FILEPATH "Complete wake production TU")
set(VOICE_WAKE_BASELINE_INCLUDE "" CACHE PATH "Frozen full old-source header tree")
set(wake_header "${_rodak_src_2_voice_wake_service}")
if(VOICE_WAKE_BASELINE_INCLUDE)
    set(wake_header "${VOICE_WAKE_BASELINE_INCLUDE}/phone_os/voice_wake_service.h")
endif()
file(SHA256 "${VOICE_WAKE_SOURCE}" source_sha)
file(SHA256 "${wake_header}" header_sha)
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/production-sources.json"
    "{\n  \"source\": \"${source_sha}\",\n  \"header\": \"${header_sha}\"\n}\n")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${VOICE_WAKE_SOURCE}" "${wake_header}")
add_executable(rodakos_voice_wake_service_tests
    voice_wake_service_test.cc host_runtime.cc
    test_main.cc
    "${VOICE_WAKE_SOURCE}"
    "${_rodak_src_3_voice_wake_settings}"
    "${_rodak_src_4_voice_identity}"
    "${_rodak_src_5_voice_identity_record}"
    "${_rodak_src_6_time_service}"
    "${RODAKOS_ROOT}/managed_components/espressif__cjson/cJSON/cJSON.c")
target_include_directories(rodakos_voice_wake_service_tests BEFORE PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/retirement_fakes"
    "${RODAKOS_ROOT}/tests/task_retirement/fakes"
    "${CMAKE_CURRENT_SOURCE_DIR}/fakes" "${RODAKOS_ROOT}/tests/app_model"
    ${_rodak_inc_MAIN} "${RODAKOS_ROOT}/managed_components/espressif__cjson/cJSON")
if(VOICE_WAKE_BASELINE_INCLUDE)
    target_include_directories(rodakos_voice_wake_service_tests BEFORE PRIVATE "${VOICE_WAKE_BASELINE_INCLUDE}")
    # The frozen header predates the assistant-handoff runtime hook.
    target_compile_definitions(rodakos_voice_wake_service_tests PRIVATE RODAK_WAKE_BASELINE_HEADER=1)
endif()
target_compile_features(rodakos_voice_wake_service_tests PRIVATE cxx_std_20)
target_compile_definitions(rodakos_voice_wake_service_tests PRIVATE CONFIG_SOC_CPU_CORES_NUM=2)
target_link_libraries(rodakos_voice_wake_service_tests PRIVATE Threads::Threads rodakos_task_retirement_host)
include("${RODAKOS_ROOT}/cmake/cjson_patch.cmake")
rodak_apply_cjson_patch(rodakos_voice_wake_service_tests "${RODAKOS_ROOT}/managed_components/espressif__cjson"
    "${RODAKOS_ROOT}" "${Python3_EXECUTABLE}")
target_link_options(rodakos_voice_wake_service_tests PRIVATE "-Wl,--wrap=gettimeofday")
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(rodakos_voice_wake_service_tests PRIVATE -Wall -Wextra -Werror -Wno-unused-variable)
endif()
add_test(NAME rodakos_voice_wake_service COMMAND rodakos_voice_wake_service_tests)
set_tests_properties(rodakos_voice_wake_service PROPERTIES TIMEOUT 120)
option(RODAK_WAKE_NEGATIVE_CHILD "Skip recursive old-source negative registration" OFF)
if(NOT RODAK_WAKE_NEGATIVE_CHILD)
    add_test(NAME rodakos_voice_wake_legacy_negative
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/run_negative.py"
        --idf-path "${RODAKOS_IDF_PATH}" --output "${CMAKE_CURRENT_BINARY_DIR}/legacy-negative")
    set_tests_properties(rodakos_voice_wake_legacy_negative PROPERTIES TIMEOUT 180)
endif()
