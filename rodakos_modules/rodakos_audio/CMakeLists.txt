set(_rodak_audio_requires
    rodakos_core
    rodakos_cloud
    espressif__esp_codec_dev
    chmorgan__esp-libhelix-mp3
    esp_board_manager
)
set(_rodak_psram_targets esp32 esp32s2 esp32s3 esp32p4)
if(NOT DEFINED IDF_TARGET OR IDF_TARGET STREQUAL "" OR IDF_TARGET IN_LIST _rodak_psram_targets)
    list(APPEND _rodak_audio_requires esp_psram)
endif()

idf_component_register(
    SRCS
        "rodakos_adapters/audio_codec_input.cc"
        "rodakos_adapters/audio_codec_output.cc"
        "phone_os/audio_focus_service.cc"
        "phone_os/audio_output_service.cc"
        "phone_os/audio_service.cc"
        "phone_os/music_player_service.cc"
        "phone_os/recording_service.cc"
    INCLUDE_DIRS "." "rodakos_adapters" "phone_os"
    REQUIRES ${_rodak_audio_requires}
)
