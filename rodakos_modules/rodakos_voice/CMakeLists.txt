set(_rodak_voice_requires
    rodakos_core
    rodakos_cloud
    rodakos_audio
    espressif__esp_websocket_client
    espressif__esp-sr
    78__esp-opus
    78__esp-opus-encoder
)
set(_rodak_psram_targets esp32 esp32s2 esp32s3 esp32p4)
if(NOT DEFINED IDF_TARGET OR IDF_TARGET STREQUAL "" OR IDF_TARGET IN_LIST _rodak_psram_targets)
    list(APPEND _rodak_voice_requires esp_psram)
endif()

set(_rodak_voice_srcs
    "phone_os/realtime_voice_frame_assembler.cc"
    "phone_os/realtime_voice_reconnect_policy.cc"
    "phone_os/realtime_voice_transport.cc"
    "phone_os/voice_aec_diagnostic_capture.cc"
    "phone_os/voice_aec_diagnostic_console.cc"
    "phone_os/voice_assistant_reconnect_coordinator.cc"
    "phone_os/voice_assistant_service.cc"
    "phone_os/voice_audio_frontend.cc"
    "phone_os/voice_dual_mic_sidechannel.cc"
    "phone_os/voice_barge_in_policy.cc"
    "phone_os/voice_caption_timeline.cc"
    "phone_os/voice_conversation_output_mixer.cc"
    "phone_os/voice_conversation_policy.cc"
    "phone_os/voice_diagnostic_audio_buffer.cc"
    "phone_os/voice_identity.cc"
    "phone_os/voice_identity_record.cc"
    "phone_os/voice_mic_selector.cc"
    "phone_os/voice_pcm_assembler.cc"
    "phone_os/voice_playback_queue.cc"
    "phone_os/voice_recorder_service.cc"
    "phone_os/voice_serial_diagnostics.cc"
    "phone_os/voice_status_light_model.cc"
    "phone_os/voice_status_light_service.cc"
    "phone_os/voice_wake_echo_diagnostic.cc"
    "phone_os/voice_wake_evaluator.cc"
    "phone_os/voice_wake_frontend.cc"
    "phone_os/voice_wake_service.cc"
    "phone_os/voice_wake_settings.cc"
)

if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    foreach(_rodak_voice_leaf LOCAL_WAKE DIAGNOSTICS DUAL_MIC_DUCK)
        if(NOT DEFINED CONFIG_RODAKOS_VOICE_${_rodak_voice_leaf})
            message(FATAL_ERROR
                "rodakos_voice: CONFIG_RODAKOS_VOICE_${_rodak_voice_leaf} is missing from "
                "the resolved sdkconfig")
        endif()
    endforeach()
    if(CONFIG_RODAKOS_VOICE_LOCAL_WAKE AND CONFIG_RODAKOS_WAKE_AEC)
        list(APPEND _rodak_voice_srcs "phone_os/wake_echo_filter.cc")
        if(CONFIG_RODAKOS_VOICE_DIAGNOSTICS)
            list(APPEND _rodak_voice_srcs "phone_os/wake_echo_onset.cc")
        endif()
    endif()
    if(NOT CONFIG_RODAKOS_VOICE_LOCAL_WAKE)
        list(REMOVE_ITEM _rodak_voice_srcs
            "phone_os/voice_wake_frontend.cc"
            "phone_os/voice_wake_service.cc"
            "phone_os/voice_wake_settings.cc")
    endif()
    if(NOT CONFIG_RODAKOS_VOICE_DIAGNOSTICS)
        list(REMOVE_ITEM _rodak_voice_srcs
            "phone_os/voice_aec_diagnostic_capture.cc"
            "phone_os/voice_aec_diagnostic_console.cc"
            "phone_os/voice_diagnostic_audio_buffer.cc"
            "phone_os/voice_serial_diagnostics.cc"
            "phone_os/voice_wake_echo_diagnostic.cc"
            "phone_os/voice_wake_evaluator.cc")
    endif()
    if(NOT CONFIG_RODAKOS_VOICE_DUAL_MIC_DUCK)
        list(REMOVE_ITEM _rodak_voice_srcs
            "phone_os/voice_dual_mic_sidechannel.cc")
    endif()
endif()

idf_component_register(
    SRCS ${_rodak_voice_srcs}
    INCLUDE_DIRS "." "phone_os"
    REQUIRES ${_rodak_voice_requires}
)

if(CONFIG_IDF_TARGET_ESP32S3)
    # Keep hot code compact for the 16 KiB shared ICache while preserving FP contraction
    # and hand-written PIE kernels inside the dual-mic detector.
    set_source_files_properties("phone_os/voice_dual_mic_sidechannel.cc" PROPERTIES
        COMPILE_OPTIONS "-Os;-ffast-math")
endif()

set(RODAKOS_VOICE_DUCK_DB "9" CACHE STRING "Conversation duck depth in dB (0 observes only)")
set_property(CACHE RODAKOS_VOICE_DUCK_DB PROPERTY STRINGS 0 6 9)
if(NOT RODAKOS_VOICE_DUCK_DB MATCHES "^(0|6|9)$")
    message(FATAL_ERROR "RODAKOS_VOICE_DUCK_DB must be 0, 6 or 9")
endif()
set(RODAKOS_VOICE_WIDEBAND_BYPASS "1" CACHE STRING "Enable wideband non-playback uplink bypass (0 disables)")
set_property(CACHE RODAKOS_VOICE_WIDEBAND_BYPASS PROPERTY STRINGS 0 1)
if(NOT RODAKOS_VOICE_WIDEBAND_BYPASS MATCHES "^(0|1)$")
    message(FATAL_ERROR "RODAKOS_VOICE_WIDEBAND_BYPASS must be 0 or 1")
endif()
set_source_files_properties(
    "phone_os/voice_assistant_service.cc"
    PROPERTIES
    COMPILE_DEFINITIONS "RODAKOS_VOICE_DUCK_DB=${RODAKOS_VOICE_DUCK_DB}")
set_source_files_properties(
    "phone_os/voice_audio_frontend.cc"
    PROPERTIES
    COMPILE_DEFINITIONS
    "RODAKOS_VOICE_DUCK_DB=${RODAKOS_VOICE_DUCK_DB};RODAKOS_VOICE_WIDEBAND_BYPASS=${RODAKOS_VOICE_WIDEBAND_BYPASS}")

idf_build_get_property(_rodak_release_tests RODAKOS_RELEASE_TESTS)
if(_rodak_release_tests OR RODAKOS_RELEASE_TESTS)
    target_include_directories(${COMPONENT_LIB} PRIVATE
        "${CMAKE_CURRENT_LIST_DIR}/../rodakos_release_diag"
        "${CMAKE_CURRENT_LIST_DIR}/../rodakos_release_diag/phone_os")
endif()

# ESP-SR normally flashes models into a dedicated partition. RodakOS has an
# immutable Recovery layout, so generate the selected MultiNet bundle and embed
# it in ota_0 instead of changing the partition table.
idf_component_get_property(ESP_SR_COMPONENT_DIR espressif__esp-sr COMPONENT_DIR)
idf_component_get_property(ESP_DSP_COMPONENT_LIB espressif__esp-dsp COMPONENT_LIB)
if(CMAKE_BUILD_EARLY_EXPANSION OR (CONFIG_RODAKOS_VOICE_LOCAL_WAKE AND CONFIG_RODAKOS_WAKE_AEC))
    target_link_libraries(${COMPONENT_LIB} PRIVATE ${ESP_DSP_COMPONENT_LIB})
endif()
idf_build_get_property(RODAKOS_BUILD_DIR BUILD_DIR)
set(RODAKOS_SR_MODELS_BIN "${RODAKOS_BUILD_DIR}/srmodels/srmodels.bin")
file(GLOB_RECURSE RODAKOS_SR_MODEL_INPUTS CONFIGURE_DEPENDS
    "${ESP_SR_COMPONENT_DIR}/model/*"
)

# ESP-DSP 1.6.0 relies on transitive math declarations that GCC 15 no longer
# places in std::. Keep the managed component untouched and inject <cmath>.
target_compile_options(${ESP_DSP_COMPONENT_LIB} PRIVATE
    $<$<COMPILE_LANGUAGE:CXX>:-include>
    $<$<COMPILE_LANGUAGE:CXX>:cmath>
)

if(CMAKE_BUILD_EARLY_EXPANSION OR CONFIG_RODAKOS_VOICE_LOCAL_WAKE)
    # ESP-SR 2.2.x is built against newlib and its prebuilt FST library references
    # the legacy byte-table symbol. IDF 6 uses picolibc, where the same table base
    # is exposed as `_ctype_b + 127` but the `_ctype_` symbol is no longer emitted.
    if(IDF_VERSION_MAJOR GREATER_EQUAL 6)
        idf_build_set_property(
            LINK_OPTIONS
            "-Wl,--defsym=_ctype_=_ctype_b+127"
            APPEND
        )
    endif()

    add_custom_command(
        OUTPUT "${RODAKOS_SR_MODELS_BIN}"
        COMMAND "${PYTHON}" "${ESP_SR_COMPONENT_DIR}/model/movemodel.py"
                -d1 "${SDKCONFIG}"
                -d2 "${ESP_SR_COMPONENT_DIR}"
                -d3 "${RODAKOS_BUILD_DIR}"
        DEPENDS "${SDKCONFIG}" ${RODAKOS_SR_MODEL_INPUTS}
        COMMENT "Pack embedded RodakOS voice models"
        VERBATIM
    )

    target_add_binary_data(
        ${COMPONENT_LIB}
        "${RODAKOS_SR_MODELS_BIN}"
        BINARY
        RENAME_TO rodakos_voice_models
        DEPENDS "${SDKCONFIG}" ${RODAKOS_SR_MODEL_INPUTS}
    )
endif()
