cmake_minimum_required(VERSION 3.20)
project(rodakos_voice_audio_frontend_identity_tests LANGUAGES C CXX)

enable_testing()
include("${CMAKE_CURRENT_SOURCE_DIR}/../../tests/cmake/rodak_sources.cmake")
rodak_resolve_source(_rodak_src_1_voice_audio_frontend "main/phone_os/voice_audio_frontend.cc")
rodak_resolve_source(_rodak_src_2_voice_feed_progress_observer "main/phone_os/voice_feed_progress_observer.cc")
rodak_resolve_source(_rodak_src_3_voice_identity "main/phone_os/voice_identity.cc")
rodak_resolve_source(_rodak_src_4_voice_pcm_assembler "main/phone_os/voice_pcm_assembler.cc")
rodak_resolve_source(_rodak_src_11_voice_barge_in_policy "main/phone_os/voice_barge_in_policy.cc")
rodak_resolve_source(_rodak_src_12_voice_conversation_output_mixer "main/phone_os/voice_conversation_output_mixer.cc")
rodak_resolve_source(_rodak_src_5_voice_mic_selector "main/phone_os/voice_mic_selector.cc")
rodak_resolve_source(_rodak_src_6_voice_aec_diagnostic_capture "main/phone_os/voice_aec_diagnostic_capture.cc")
rodak_resolve_source(_rodak_src_7_voice_diagnostic_audio_buffer "main/phone_os/voice_diagnostic_audio_buffer.cc")
rodak_resolve_source(_rodak_src_8_voice_wake_evaluator "main/phone_os/voice_wake_evaluator.cc")
rodak_resolve_source(_rodak_src_9_voice_wake_frontend "main/phone_os/voice_wake_frontend.cc")
rodak_resolve_source(_rodak_src_10_voice_tick_observer "main/phone_os/voice_tick_observer.cc")
rodak_resolve_source(_dual_mic "phone_os/voice_dual_mic_sidechannel.cc")
rodak_resolve_source(_wake_echo_filter "main/phone_os/wake_echo_filter.cc")
rodak_resolve_source(_wake_echo_onset "main/phone_os/wake_echo_onset.cc")
rodak_resolve_include_dirs(_rodak_inc_MAIN MAIN)
find_package(Python3 REQUIRED COMPONENTS Interpreter)
find_package(Threads REQUIRED)
get_filename_component(RODAKOS_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
set(ESP_SR_ROOT "${RODAKOS_ROOT}/managed_components/espressif__esp-sr")
# 所有权结论只覆盖固定 SDK 与已反汇编的模型库；升级时必须重新审计。
set(MN_CONTRACT_FILES
    "src/esp_mn_speech_commands.c|57c14f35dc3107db84d038f9e16d560831106698280895d7bae73a7a3cfd7885"
    "src/include/esp_mn_speech_commands.h|26c86a0195cc24f3e0e8bc26ac9fc346a06cb01828d8d22c8066c60dd4f7b342"
    "include/esp32s3/esp_mn_iface.h|74f031979ac525cfee66e088cc9c856052727d562489b64e3bee6be3b5e05349"
    "lib/esp32s3/libmultinet.a|92431596a614dcc2671a8dd36231f4f4fef5f793e232601ee178134759aa910b")
foreach(CONTRACT IN LISTS MN_CONTRACT_FILES)
    string(REPLACE "|" ";" PARTS "${CONTRACT}")
    list(GET PARTS 0 RELATIVE_PATH)
    list(GET PARTS 1 EXPECTED_HASH)
    file(SHA256 "${ESP_SR_ROOT}/${RELATIVE_PATH}" ACTUAL_HASH)
    if(NOT ACTUAL_HASH STREQUAL EXPECTED_HASH)
        message(FATAL_ERROR "ESP-SR 2.2.2 MultiNet ownership contract changed: ${RELATIVE_PATH}")
    endif()
endforeach()
# 输出字节账本依赖 1MIC 的固定 feed/fetch/ring/WebRTC 二进制合同；升级须重新反汇编。
set(AFE_CONTRACT_FILES
    "lib/esp32s3/libesp_audio_front_end.a|0f8b45d5fe9267479dbe9a35148b4f0820ae61375d134a886215f535d6fac2dd"
    "lib/esp32s3/libesp_audio_processor.a|9499e6548944fc39b40b0246719e7a7446d2e839f72f50a9a35e718785334178"
    "lib/esp32s3/libdl_lib.a|0299cea1f4fde129641069c9d180ca92b5657c9c780693dfe961f2b3d7111d8f")
foreach(CONTRACT IN LISTS AFE_CONTRACT_FILES)
    string(REPLACE "|" ";" PARTS "${CONTRACT}")
    list(GET PARTS 0 RELATIVE_PATH)
    list(GET PARTS 1 EXPECTED_HASH)
    file(SHA256 "${ESP_SR_ROOT}/${RELATIVE_PATH}" ACTUAL_HASH)
    if(NOT ACTUAL_HASH STREQUAL EXPECTED_HASH)
        message(FATAL_ERROR "ESP-SR 2.2.2 AFE output contract changed: ${RELATIVE_PATH}")
    endif()
endforeach()
set(RODAK_VOICE_FRONTEND_SOURCE "${_rodak_src_1_voice_audio_frontend}"
    CACHE FILEPATH "Complete production frontend TU or frozen negative control")
set(RODAK_VOICE_FRONTEND_INCLUDE_ROOT "" CACHE PATH "Frozen matching frontend header override")
set(RODAK_FEED_PROGRESS_SOURCE "${_rodak_src_2_voice_feed_progress_observer}"
    CACHE FILEPATH "Complete production feed observer TU or precise negative control")
option(RODAK_FRONTEND_LEGACY_PROBE "Compile only the legacy-compatible retirement probe" OFF)
option(RODAK_FRONTEND_NEGATIVE_CHILD "Skip recursive negative controls" OFF)
option(RODAK_FRONTEND_DEVICE_AEC "Exercise the compiled device AEC input contract" ON)
option(RODAK_FRONTEND_OBSERVATION_TESTS "Compile current diagnostic-stage integration probes" ON)
option(RODAK_FRONTEND_TEST_OBSERVER_INTEGRATION "Compile complete TEST frontend with actual observers" OFF)
add_subdirectory("${RODAKOS_ROOT}/tests/task_retirement" "task_retirement")

add_executable(rodakos_voice_audio_frontend_identity_tests
    test_main.cc
    voice_audio_frontend_identity_test.cc
    retirement_test.cc
    allocation_observer.cc
    host_runtime.cc
    observation_control.cc
    afe_fetch_control.cc
    afe_fetch_lifecycle_test.cc
    afe_output_flow_test.cc
    mn_runtime.cc
    mn_registry.c
    mn_ownership_test.cc
    "${RODAK_VOICE_FRONTEND_SOURCE}"
    "${_rodak_src_3_voice_identity}"
    "${_rodak_src_4_voice_pcm_assembler}"
    "${_rodak_src_11_voice_barge_in_policy}"
    "${_rodak_src_12_voice_conversation_output_mixer}"
    "${_rodak_src_5_voice_mic_selector}"
    "${_rodak_src_6_voice_aec_diagnostic_capture}"
    "${_rodak_src_7_voice_diagnostic_audio_buffer}"
    "${_rodak_src_8_voice_wake_evaluator}"
    "${_rodak_src_9_voice_wake_frontend}"
    "${_dual_mic}"
    "${_wake_echo_filter}"
    "${_wake_echo_onset}"
    wake_frontend_runtime.cc)
if(NOT RODAK_FRONTEND_NEGATIVE_CHILD)
    add_executable(rodakos_dual_mic_replay dual_mic_replay.cc "${_dual_mic}")
    target_compile_features(rodakos_dual_mic_replay PRIVATE cxx_std_20)
    target_compile_definitions(rodakos_dual_mic_replay PRIVATE
        RODAKOS_HOST_DUAL_MIC_REPLAY=1 RODAKOS_VOICE_HAS_LOCAL_WAKE=0 RODAKOS_VOICE_HAS_DIAGNOSTICS=0)
    target_include_directories(rodakos_dual_mic_replay PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/fakes" ${_rodak_inc_MAIN})
    target_compile_options(rodakos_dual_mic_replay PRIVATE -Wall -Wextra -Werror)
    add_test(NAME voice_dual_mic_replay
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/dual_mic_replay_test.py"
            "${RODAKOS_ROOT}/tools/replay_dual_mic.py" $<TARGET_FILE:rodakos_dual_mic_replay>)

    target_sources(rodakos_voice_audio_frontend_identity_tests PRIVATE
        wake_frontend_test.cc dual_mic_sidechannel_test.cc dual_mic_kernels_test.cc)
    # Frozen negative-control frontends predate the wake evaluation and announce work APIs.
    target_sources(rodakos_voice_audio_frontend_identity_tests PRIVATE
        wake_evaluation_test.cc
        announce_work_test.cc
        adc_headroom_test.cc)
    # Drives the private gain-selection steps directly with the controlled host clock.
    set_source_files_properties(adc_headroom_test.cc PROPERTIES COMPILE_OPTIONS "-fno-access-control")
endif()
if(RODAK_FRONTEND_OBSERVATION_TESTS)
    target_sources(rodakos_voice_audio_frontend_identity_tests PRIVATE afe_observation_test.cc)
    # Internal gate/snapshot probes only; production TU and header tokens remain unchanged.
    set_source_files_properties(afe_observation_test.cc PROPERTIES COMPILE_OPTIONS "-fno-access-control")
endif()

if(RODAK_FRONTEND_TEST_OBSERVER_INTEGRATION)
    # Keep the ESP-sized observer mux private to this object target; retirement's
    # pthread mux and platform symbols must never be shared across the two ABIs.
    add_library(rodakos_frontend_observer_modules OBJECT
        observer_platform.cc
        "${_rodak_src_10_voice_tick_observer}"
        "${RODAK_FEED_PROGRESS_SOURCE}")
    target_compile_features(rodakos_frontend_observer_modules PRIVATE cxx_std_20)
    target_compile_definitions(rodakos_frontend_observer_modules PRIVATE RODAKOS_RELEASE_TESTS=1)
    target_include_directories(rodakos_frontend_observer_modules PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/observer_fakes"
        "${CMAKE_CURRENT_SOURCE_DIR}" ${_rodak_inc_MAIN})
    target_compile_options(rodakos_frontend_observer_modules PRIVATE -Wall -Wextra -Werror)

    add_executable(rodakos_voice_frontend_observer_tests
        test_main.cc frontend_observer_test.cc allocation_observer.cc host_runtime.cc
        observation_control.cc afe_fetch_control.cc mn_runtime.cc mn_registry.c
        "${RODAK_VOICE_FRONTEND_SOURCE}"
        "${_rodak_src_3_voice_identity}"
        "${_rodak_src_4_voice_pcm_assembler}"
        "${_rodak_src_11_voice_barge_in_policy}"
        "${_rodak_src_12_voice_conversation_output_mixer}"
        "${_rodak_src_5_voice_mic_selector}"
        "${_rodak_src_6_voice_aec_diagnostic_capture}"
        "${_rodak_src_7_voice_diagnostic_audio_buffer}"
        "${_rodak_src_8_voice_wake_evaluator}"
        "${_rodak_src_9_voice_wake_frontend}"
        "${_dual_mic}"
        "${_wake_echo_filter}"
        "${_wake_echo_onset}"
        wake_frontend_runtime.cc
        $<TARGET_OBJECTS:rodakos_frontend_observer_modules>)
    target_compile_features(rodakos_voice_frontend_observer_tests PRIVATE cxx_std_20)
    target_compile_definitions(rodakos_voice_frontend_observer_tests PRIVATE
        RODAKOS_RELEASE_TESTS=1
        RODAK_ESP_SR_COMMANDS_SOURCE="${ESP_SR_ROOT}/src/esp_mn_speech_commands.c"
        CONFIG_SOC_CPU_CORES_NUM=2 CONFIG_USE_DEVICE_AEC=1)
    target_include_directories(rodakos_voice_frontend_observer_tests BEFORE PRIVATE
        "${RODAKOS_ROOT}/tests/task_retirement/fakes"
        "${CMAKE_CURRENT_SOURCE_DIR}/fakes" "${CMAKE_CURRENT_SOURCE_DIR}"
        "${RODAKOS_ROOT}/tests/app_model" ${_rodak_inc_MAIN})
    target_include_directories(rodakos_voice_frontend_observer_tests PRIVATE
        "${ESP_SR_ROOT}/include/esp32s3" "${ESP_SR_ROOT}/src/include")
    if(RODAK_VOICE_FRONTEND_INCLUDE_ROOT)
        target_include_directories(rodakos_voice_frontend_observer_tests BEFORE PRIVATE
            "${RODAK_VOICE_FRONTEND_INCLUDE_ROOT}")
    endif()
    set_source_files_properties(frontend_observer_test.cc PROPERTIES COMPILE_OPTIONS "-fno-access-control")
    target_link_libraries(rodakos_voice_frontend_observer_tests PRIVATE rodakos_task_retirement_host)
    target_link_options(rodakos_voice_frontend_observer_tests PRIVATE
        -Wl,--wrap=retirement_host_enter_critical
        -Wl,--wrap=_ZdlPv -Wl,--wrap=_ZdlPvm
        -Wl,--wrap=esp_mn_commands_alloc -Wl,--wrap=esp_mn_commands_free
        -Wl,--wrap=esp_mn_commands_clear)
    target_compile_options(rodakos_voice_frontend_observer_tests PRIVATE -Wall -Wextra -Wpedantic)
    add_test(NAME voice_frontend_test_observer_integration COMMAND rodakos_voice_frontend_observer_tests)
    set_tests_properties(voice_frontend_test_observer_integration PROPERTIES TIMEOUT 40)
    if(NOT RODAK_FRONTEND_NEGATIVE_CHILD)
        add_test(NAME voice_frontend_test_observer_negative_controls
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/run_frontend_observer_negative.py"
            --idf-path "${RODAKOS_IDF_PATH}"
            --output "${CMAKE_CURRENT_BINARY_DIR}/frontend-observer-negative-controls")
        set_tests_properties(voice_frontend_test_observer_negative_controls PROPERTIES TIMEOUT 180)
    endif()
endif()
target_compile_features(rodakos_voice_audio_frontend_identity_tests PRIVATE cxx_std_20)
target_compile_definitions(rodakos_voice_audio_frontend_identity_tests PRIVATE
    RODAK_ESP_SR_COMMANDS_SOURCE="${ESP_SR_ROOT}/src/esp_mn_speech_commands.c"
    CONFIG_SOC_CPU_CORES_NUM=2
    CONFIG_USE_DEVICE_AEC=$<BOOL:${RODAK_FRONTEND_DEVICE_AEC}>)
if(RODAK_FRONTEND_LEGACY_PROBE)
    target_compile_definitions(rodakos_voice_audio_frontend_identity_tests PRIVATE
        RODAK_FRONTEND_LEGACY_PROBE=1)
endif()
target_include_directories(rodakos_voice_audio_frontend_identity_tests BEFORE PRIVATE
    "${RODAKOS_ROOT}/tests/task_retirement/fakes"
    "${CMAKE_CURRENT_SOURCE_DIR}/fakes"
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${RODAKOS_ROOT}/tests/app_model"
    ${_rodak_inc_MAIN})
target_include_directories(rodakos_voice_audio_frontend_identity_tests PRIVATE
    "${ESP_SR_ROOT}/include/esp32s3"
    "${ESP_SR_ROOT}/src/include")
if(RODAK_VOICE_FRONTEND_INCLUDE_ROOT)
    target_include_directories(rodakos_voice_audio_frontend_identity_tests BEFORE PRIVATE
        "${RODAK_VOICE_FRONTEND_INCLUDE_ROOT}")
endif()
target_link_libraries(rodakos_voice_audio_frontend_identity_tests PRIVATE rodakos_task_retirement_host)
target_link_options(rodakos_voice_audio_frontend_identity_tests PRIVATE
    -Wl,--wrap=retirement_host_enter_critical
    -Wl,--wrap=_ZdlPv -Wl,--wrap=_ZdlPvm
    -Wl,--wrap=esp_mn_commands_alloc -Wl,--wrap=esp_mn_commands_free
    -Wl,--wrap=esp_mn_commands_clear)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(rodakos_voice_audio_frontend_identity_tests PRIVATE -Wall -Wextra -Wpedantic)
endif()

add_test(NAME rodakos_voice_audio_frontend_identity
    COMMAND rodakos_voice_audio_frontend_identity_tests)
set_tests_properties(rodakos_voice_audio_frontend_identity PROPERTIES TIMEOUT 40)
if(NOT RODAK_FRONTEND_NEGATIVE_CHILD)
    add_test(NAME voice_frontend_retirement_negative_controls
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/run_negative.py"
        --idf-path "${RODAKOS_IDF_PATH}"
        --output "${CMAKE_CURRENT_BINARY_DIR}/negative-controls")
    set_tests_properties(voice_frontend_retirement_negative_controls PROPERTIES TIMEOUT 180)
    add_test(NAME voice_frontend_multinet_negative_controls
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/run_mn_negative.py"
        --idf-path "${RODAKOS_IDF_PATH}"
        --output "${CMAKE_CURRENT_BINARY_DIR}/mn-negative-controls")
    set_tests_properties(voice_frontend_multinet_negative_controls PROPERTIES TIMEOUT 180)
    add_test(NAME voice_frontend_afe_negative_controls
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/run_afe_negative.py"
        --idf-path "${RODAKOS_IDF_PATH}"
        --output "${CMAKE_CURRENT_BINARY_DIR}/afe-negative-controls")
    set_tests_properties(voice_frontend_afe_negative_controls PROPERTIES TIMEOUT 240)
    add_test(NAME voice_frontend_observation_negative_controls
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/run_observation_negative.py"
        --idf-path "${RODAKOS_IDF_PATH}"
        --output "${CMAKE_CURRENT_BINARY_DIR}/observation-negative-controls")
    set_tests_properties(voice_frontend_observation_negative_controls PROPERTIES TIMEOUT 180)
endif()
