set(_rodak_audio_requires
    rodakos_core
    rodakos_cloud
    espressif__esp_codec_dev
    esp_board_manager
)
set(_rodak_psram_targets esp32 esp32s2 esp32s3 esp32p4)
if(NOT DEFINED IDF_TARGET OR IDF_TARGET STREQUAL "" OR IDF_TARGET IN_LIST _rodak_psram_targets)
    list(APPEND _rodak_audio_requires esp_psram)
endif()

set(_rodak_audio_srcs
    "rodakos_adapters/audio_codec_input.cc"
    "rodakos_adapters/audio_codec_output.cc"
    "phone_os/audio_focus_service.cc"
    "phone_os/audio_output_service.cc"
    "phone_os/audio_service.cc"
    "phone_os/music_player_service.cc"
    "phone_os/recording_service.cc"
    "third_party/minimp3/minimp3.c"
)

if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    foreach(_rodak_audio_leaf MUSIC_PLAYER RECORDER)
        if(NOT DEFINED CONFIG_RODAKOS_AUDIO_${_rodak_audio_leaf})
            message(FATAL_ERROR
                "rodakos_audio: CONFIG_RODAKOS_AUDIO_${_rodak_audio_leaf} is missing from "
                "the resolved sdkconfig")
        endif()
    endforeach()
    if(NOT CONFIG_RODAKOS_AUDIO_MUSIC_PLAYER)
        list(REMOVE_ITEM _rodak_audio_srcs
            "phone_os/audio_service.cc"
            "phone_os/music_player_service.cc"
            "third_party/minimp3/minimp3.c")
    endif()
    if(NOT CONFIG_RODAKOS_AUDIO_RECORDER)
        list(REMOVE_ITEM _rodak_audio_srcs "phone_os/recording_service.cc")
    endif()
endif()

idf_component_register(
    SRCS ${_rodak_audio_srcs}
    INCLUDE_DIRS "." "rodakos_adapters" "phone_os"
    REQUIRES ${_rodak_audio_requires}
)
