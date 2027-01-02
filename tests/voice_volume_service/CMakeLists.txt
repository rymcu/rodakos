cmake_minimum_required(VERSION 3.20)
project(rodakos_voice_volume_service_tests LANGUAGES C CXX)

enable_testing()
find_package(Threads REQUIRED)
set(APP_MODEL "${CMAKE_CURRENT_SOURCE_DIR}/../app_model")
include("${CMAKE_CURRENT_SOURCE_DIR}/../cmake/rodak_sources.cmake")
rodak_resolve_source(_rodak_src_1_voice_assistant_service "phone_os/voice_assistant_service.cc")
rodak_resolve_source(_rodak_src_2_voice_assistant_service "phone_os/voice_assistant_service.h")
rodak_resolve_source(_rodak_src_3_voice_assistant_reconnect_coordinator "phone_os/voice_assistant_reconnect_coordinator.cc")
rodak_resolve_source(_rodak_src_4_voice_assistant_transport "phone_os/voice_assistant_transport.cc")
rodak_resolve_source(_rodak_src_5_voice_conversation_policy "phone_os/voice_conversation_policy.cc")
rodak_resolve_source(_rodak_src_6_voice_status_light_model "phone_os/voice_status_light_model.cc")
rodak_resolve_source(_rodak_src_7_voice_barge_in_policy "phone_os/voice_barge_in_policy.cc")
rodak_resolve_source(_rodak_src_8_voice_playback_queue "phone_os/voice_playback_queue.cc")
rodak_resolve_source(_rodak_src_9_voice_caption_timeline "phone_os/voice_caption_timeline.cc")
rodak_resolve_source(_rodak_src_10_realtime_voice_contract "phone_os/realtime_voice_contract.cc")
rodak_resolve_source(_rodak_src_11_realtime_voice_reconnect_policy "phone_os/realtime_voice_reconnect_policy.cc")
rodak_resolve_source(_rodak_src_12_audio_output_service "phone_os/audio_output_service.cc")
rodak_resolve_source(_rodak_src_13_audio_codec_output "rodakos_adapters/audio_codec_output.cc")
rodak_resolve_source(_rodak_src_14_main "main.cc")
rodak_resolve_source(_rodak_src_15_realtime_voice_only "phone_os/realtime_voice_only.cc")
rodak_resolve_include_dirs(_rodak_inc_MAIN MAIN)
set(RODAK_TASK_RETIREMENT_BUILD_TESTS OFF)
add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../task_retirement" "${CMAKE_CURRENT_BINARY_DIR}/task-retirement")
set(VOICE_ASSISTANT_SOURCE "${_rodak_src_1_voice_assistant_service}" CACHE FILEPATH "Complete production or negative-control assistant TU")
set(VOICE_ASSISTANT_BASELINE_INCLUDE "" CACHE PATH "Frozen full old-source header tree")
option(RODAK_ASSISTANT_LEGACY_BASELINE "Compile only pre-snapshot tests for the explicit old-source control" OFF)
set(assistant_header "${_rodak_src_2_voice_assistant_service}")
if(VOICE_ASSISTANT_BASELINE_INCLUDE)
    set(assistant_header "${VOICE_ASSISTANT_BASELINE_INCLUDE}/phone_os/voice_assistant_service.h")
endif()
file(SHA256 "${VOICE_ASSISTANT_SOURCE}" source_sha)
file(SHA256 "${assistant_header}" header_sha)
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/production-sources.json"
    "{\n  \"source\": \"${source_sha}\",\n  \"header\": \"${header_sha}\"\n}\n")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${VOICE_ASSISTANT_SOURCE}" "${assistant_header}")

add_executable(rodakos_voice_volume_service_tests
    voice_volume_service_test.cc
    allocation_probe.cc
    host_runtime.cc
    fake_audio_focus.cc
    test_main.cc
    "${RODAK_THIRD_PARTY_CJSON_SOURCE}"
    "${VOICE_ASSISTANT_SOURCE}"
    "${_rodak_src_3_voice_assistant_reconnect_coordinator}"
    "${_rodak_src_4_voice_assistant_transport}"
    "${_rodak_src_5_voice_conversation_policy}"
    "${_rodak_src_6_voice_status_light_model}"
    "${_rodak_src_7_voice_barge_in_policy}"
    "${_rodak_src_8_voice_playback_queue}"
    "${_rodak_src_9_voice_caption_timeline}"
    "${_rodak_src_10_realtime_voice_contract}"
    "${_rodak_src_15_realtime_voice_only}"
    "${_rodak_src_11_realtime_voice_reconnect_policy}"
    "${_rodak_src_12_audio_output_service}"
    "${_rodak_src_13_audio_codec_output}"
)
target_include_directories(rodakos_voice_volume_service_tests BEFORE PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/../task_retirement/fakes"
    "${CMAKE_CURRENT_SOURCE_DIR}/fakes"
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${APP_MODEL}/fakes"
    "${APP_MODEL}"
    "${RODAK_THIRD_PARTY_CJSON_DIR}"
    ${_rodak_inc_MAIN}
)
if(VOICE_ASSISTANT_BASELINE_INCLUDE)
    target_include_directories(rodakos_voice_volume_service_tests BEFORE PRIVATE "${VOICE_ASSISTANT_BASELINE_INCLUDE}")
endif()
target_compile_features(rodakos_voice_volume_service_tests PRIVATE cxx_std_20)
if(RODAK_ASSISTANT_LEGACY_BASELINE)
    target_compile_definitions(rodakos_voice_volume_service_tests PRIVATE RODAK_ASSISTANT_LEGACY_BASELINE=1)
else()
    rodak_resolve_source(serial_diag "phone_os/voice_serial_diagnostics.cc")
    target_sources(rodakos_voice_volume_service_tests PRIVATE "${serial_diag}")
    set_source_files_properties("${serial_diag}" PROPERTIES
        COMPILE_DEFINITIONS "RODAKOS_VOICE_HAS_LOCAL_WAKE=0")
    target_sources(rodakos_voice_volume_service_tests PRIVATE delayed_recording_failure.cc announce_admission_wiring_test.cc)
    set_source_files_properties(delayed_recording_failure.cc PROPERTIES COMPILE_OPTIONS "-fno-access-control")
    set_source_files_properties(announce_admission_wiring_test.cc PROPERTIES
        COMPILE_DEFINITIONS "RODAK_MAIN_SOURCE=\"${_rodak_src_14_main}\"")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_rodak_src_14_main}")
endif()
set(RODAKOS_VOICE_DUCK_DB "9" CACHE STRING "Conversation duck depth under test (0 observes only)")
target_compile_definitions(rodakos_voice_volume_service_tests PRIVATE
    CONFIG_SOC_CPU_CORES_NUM=2 RODAKOS_VOICE_DUCK_DB=${RODAKOS_VOICE_DUCK_DB})
target_link_libraries(rodakos_voice_volume_service_tests PRIVATE Threads::Threads rodakos_task_retirement_host)
target_link_options(rodakos_voice_volume_service_tests PRIVATE "-Wl,--wrap=_Znwm" "-Wl,--wrap=_Znam")
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(rodakos_voice_volume_service_tests PRIVATE -Wall -Wextra -Wpedantic)
endif()
add_test(NAME rodakos_voice_volume_service COMMAND rodakos_voice_volume_service_tests)
set_tests_properties(rodakos_voice_volume_service PROPERTIES TIMEOUT 60)
