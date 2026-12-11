cmake_minimum_required(VERSION 3.20)
project(rodakos_display_control_ack_service_tests LANGUAGES C CXX)

enable_testing()
include("${CMAKE_CURRENT_SOURCE_DIR}/../../tests/cmake/rodak_sources.cmake")
rodak_resolve_source(_rodak_src_1_webrtc_display_service "main/phone_os/webrtc_display_service.cc")
rodak_resolve_source(_rodak_src_2_webrtc_camera_service "main/phone_os/webrtc_camera_service.cc")
rodak_resolve_source(_rodak_src_3_webrtc_display_service "main/phone_os/webrtc_display_service.h")
rodak_resolve_source(_rodak_src_4_display_control_ack_tracker "main/phone_os/display_control_ack_tracker.h")
rodak_resolve_source(_rodak_src_5_remote_input_controller "main/phone_os/remote_input_controller.cc")
rodak_resolve_source(_rodak_src_6_webrtc_camera_service "main/phone_os/webrtc_camera_service.h")
rodak_resolve_source(_rodak_src_7_webrtc_peer_config "main/phone_os/webrtc-peer-config.h")
rodak_resolve_source(_rodak_src_8_webrtc_peer_resources "main/phone_os/webrtc-peer-resources.h")
rodak_resolve_source(_rodak_src_9_esp_peer "components/esp_peer/include/esp_peer.h")
rodak_resolve_source(_rodak_src_10_esp_peer_default "components/esp_peer/include/esp_peer_default.h")
rodak_resolve_include_dirs(_rodak_inc_ESP_PEER ESP_PEER)
rodak_resolve_include_dirs(_rodak_inc_MAIN MAIN)
find_package(Threads REQUIRED)
get_filename_component(RODAKOS_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
set(RODAK_TASK_RETIREMENT_BUILD_TESTS OFF)
add_subdirectory("${RODAKOS_ROOT}/tests/task_retirement" "${CMAKE_CURRENT_BINARY_DIR}/task-retirement")
set(service_source "${_rodak_src_1_webrtc_display_service}")
set(camera_source "${_rodak_src_2_webrtc_camera_service}")
set(RODAK_DISPLAY_NEGATIVE_SOURCE "" CACHE FILEPATH "Generated source for an isolated negative-control build")
set(RODAK_CAMERA_NEGATIVE_SOURCE "" CACHE FILEPATH "Generated camera source for an isolated negative-control build")
set(RODAK_SERVICE_BASELINE_INCLUDE "" CACHE PATH "Original peer header tree for an explicit old-source control")
set(test_mode "complete-production-translation-unit")
if(RODAK_DISPLAY_NEGATIVE_SOURCE)
    get_filename_component(service_source "${RODAK_DISPLAY_NEGATIVE_SOURCE}" ABSOLUTE)
    if(NOT EXISTS "${service_source}")
        message(FATAL_ERROR "Negative-control source does not exist")
    endif()
    set(test_mode "complete-translation-unit-negative-control")
endif()
if(RODAK_CAMERA_NEGATIVE_SOURCE)
    get_filename_component(camera_source "${RODAK_CAMERA_NEGATIVE_SOURCE}" ABSOLUTE)
    if(NOT EXISTS "${camera_source}")
        message(FATAL_ERROR "Negative-control camera source does not exist")
    endif()
    set(test_mode "complete-translation-unit-negative-control")
endif()
set(service_header "${_rodak_src_3_webrtc_display_service}")
if(RODAK_SERVICE_BASELINE_INCLUDE)
    set(service_header "${RODAK_SERVICE_BASELINE_INCLUDE}/phone_os/webrtc_display_service.h")
endif()
set(tracker_header "${_rodak_src_4_display_control_ack_tracker}")
set(input_source "${_rodak_src_5_remote_input_controller}")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    "${service_source}" "${service_header}" "${tracker_header}" "${input_source}")
file(SHA256 "${service_source}" service_sha)
file(SHA256 "${service_header}" header_sha)
file(SHA256 "${tracker_header}" tracker_sha)
file(SHA256 "${input_source}" input_sha)
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/production-sources.json"
    "{\n  \"mode\": \"${test_mode}\",\n  \"webrtc_display_service.cc\": \"${service_sha}\",\n  \"webrtc_display_service.h\": \"${header_sha}\",\n  \"display_control_ack_tracker.h\": \"${tracker_sha}\",\n  \"remote_input_controller.cc\": \"${input_sha}\"\n}\n")
set(camera_header "${_rodak_src_6_webrtc_camera_service}")
if(RODAK_SERVICE_BASELINE_INCLUDE)
    set(camera_header "${RODAK_SERVICE_BASELINE_INCLUDE}/phone_os/webrtc_camera_service.h")
endif()
set(peer_sources
    "${camera_source}"
    "${camera_header}"
    "${_rodak_src_7_webrtc_peer_config}"
    "${_rodak_src_8_webrtc_peer_resources}"
    "${_rodak_src_9_esp_peer}"
    "${_rodak_src_10_esp_peer_default}")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${peer_sources})
set(peer_manifest "{\n  \"mode\": \"${test_mode}\"")
foreach(peer_source IN LISTS peer_sources)
    file(SHA256 "${peer_source}" peer_sha)
    get_filename_component(peer_name "${peer_source}" NAME)
    string(APPEND peer_manifest ",\n  \"${peer_name}\": \"${peer_sha}\"")
endforeach()
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/peer-config-sources.json" "${peer_manifest}\n}\n")

add_executable(rodakos_display_control_ack_service_tests
    display_control_ack_service_test.cc
    peer_config_test.cc
    task_retirement_test.cc
    camera_lifecycle_test.cc
    host_runtime.cc
    "${service_source}"
    "${camera_source}"
    "${input_source}"
    "${RODAKOS_ROOT}/managed_components/espressif__cjson/cJSON/cJSON.c"
    test_main.cc)
target_compile_features(rodakos_display_control_ack_service_tests PRIVATE cxx_std_20)
target_include_directories(rodakos_display_control_ack_service_tests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/fakes"
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${RODAKOS_ROOT}/tests/app_model"
    ${_rodak_inc_MAIN}
    ${_rodak_inc_ESP_PEER}
    "${RODAKOS_ROOT}/managed_components/espressif__cjson/cJSON")
target_include_directories(rodakos_display_control_ack_service_tests BEFORE PRIVATE
    "${RODAKOS_ROOT}/tests/task_retirement/fakes")
if(RODAK_SERVICE_BASELINE_INCLUDE)
    target_include_directories(rodakos_display_control_ack_service_tests BEFORE PRIVATE "${RODAK_SERVICE_BASELINE_INCLUDE}")
endif()
target_link_libraries(rodakos_display_control_ack_service_tests PRIVATE Threads::Threads rodakos_task_retirement_host)
find_package(Python3 REQUIRED COMPONENTS Interpreter)
include("${RODAKOS_ROOT}/cmake/cjson_patch.cmake")
rodak_apply_cjson_patch(rodakos_display_control_ack_service_tests
    "${RODAKOS_ROOT}/managed_components/espressif__cjson" "${RODAKOS_ROOT}" "${Python3_EXECUTABLE}")
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(rodakos_display_control_ack_service_tests PRIVATE -Wall -Wextra -Wpedantic)
endif()
add_test(NAME rodakos_display_control_ack_service
    COMMAND rodakos_display_control_ack_service_tests)
set_tests_properties(rodakos_display_control_ack_service PROPERTIES TIMEOUT 40)
if(NOT RODAK_DISPLAY_NEGATIVE_SOURCE AND NOT RODAK_CAMERA_NEGATIVE_SOURCE)
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    add_test(NAME rodakos_display_preopen_negative_controls
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/run_negative.py"
        --output "${CMAKE_CURRENT_BINARY_DIR}/negative-controls"
        --c-flags=${CMAKE_C_FLAGS} --cxx-flags=${CMAKE_CXX_FLAGS}
        --link-flags=${CMAKE_EXE_LINKER_FLAGS})
    set_tests_properties(rodakos_display_preopen_negative_controls PROPERTIES TIMEOUT 400)
    add_test(NAME rodakos_peer_config_negative_controls
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/run_peer_config_negative.py"
        --output "${CMAKE_CURRENT_BINARY_DIR}/peer-config-negative-controls"
        --c-flags=${CMAKE_C_FLAGS} --cxx-flags=${CMAKE_CXX_FLAGS}
        --link-flags=${CMAKE_EXE_LINKER_FLAGS})
    set_tests_properties(rodakos_peer_config_negative_controls PROPERTIES TIMEOUT 180)
    set_tests_properties(rodakos_display_preopen_negative_controls rodakos_peer_config_negative_controls
        PROPERTIES ENVIRONMENT "RODAKOS_IDF_PATH=${RODAKOS_IDF_PATH}")
    add_test(NAME rodakos_peer_retirement_negative_controls
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/run_retirement_negative.py"
        --suite peers --output "${CMAKE_CURRENT_BINARY_DIR}/retirement-negative-controls"
        --idf-path "${RODAKOS_IDF_PATH}" --c-flags=${CMAKE_C_FLAGS}
        --cxx-flags=${CMAKE_CXX_FLAGS} --link-flags=${CMAKE_EXE_LINKER_FLAGS})
    set_tests_properties(rodakos_peer_retirement_negative_controls PROPERTIES TIMEOUT 400)
    add_test(NAME rodakos_camera_lifecycle_negative_controls
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/run_camera_negative.py"
        --output "${CMAKE_CURRENT_BINARY_DIR}/camera-lifecycle-negative-controls"
        --c-flags=${CMAKE_C_FLAGS} --cxx-flags=${CMAKE_CXX_FLAGS}
        --link-flags=${CMAKE_EXE_LINKER_FLAGS})
    set_tests_properties(rodakos_camera_lifecycle_negative_controls PROPERTIES TIMEOUT 600
        ENVIRONMENT "RODAKOS_IDF_PATH=${RODAKOS_IDF_PATH}")
endif()
