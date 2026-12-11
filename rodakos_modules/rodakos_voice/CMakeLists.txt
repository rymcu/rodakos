idf_component_register(
    SRCS
        "phone_os/realtime_voice_frame_assembler.cc"
        "phone_os/realtime_voice_reconnect_policy.cc"
        "phone_os/realtime_voice_transport.cc"
        "phone_os/voice_aec_diagnostic_capture.cc"
        "phone_os/voice_aec_diagnostic_console.cc"
        "phone_os/voice_assistant_reconnect_coordinator.cc"
        "phone_os/voice_assistant_service.cc"
        "phone_os/voice_audio_frontend.cc"
        "phone_os/voice_barge_in_policy.cc"
        "phone_os/voice_caption_timeline.cc"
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
    INCLUDE_DIRS "." "phone_os"
    REQUIRES
        rodakos_core
        rodakos_cloud
        rodakos_audio
        espressif__esp_websocket_client
        espressif__esp-sr
        78__esp-opus
        78__esp-opus-encoder
        esp_psram
)

if(RODAKOS_RELEASE_TESTS)
    if(IS_DIRECTORY "${CMAKE_CURRENT_LIST_DIR}/../rodakos_release_diag")
        target_include_directories(${COMPONENT_LIB} PRIVATE
            "${CMAKE_CURRENT_LIST_DIR}/../rodakos_release_diag"
            "${CMAKE_CURRENT_LIST_DIR}/../rodakos_release_diag/phone_os")
    else()
        target_include_directories(${COMPONENT_LIB} PRIVATE
            "${CMAKE_SOURCE_DIR}/main"
            "${CMAKE_SOURCE_DIR}/main/phone_os")
    endif()
endif()

# ESP-SR normally flashes models into a dedicated partition. RodakOS has an
# immutable Recovery layout, so generate the selected MultiNet bundle and embed
# it in ota_0 instead of changing the partition table.
idf_component_get_property(ESP_SR_COMPONENT_DIR espressif__esp-sr COMPONENT_DIR)
idf_component_get_property(ESP_DSP_COMPONENT_LIB espressif__esp-dsp COMPONENT_LIB)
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
