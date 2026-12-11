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
    REQUIRES
        rodakos_core
        rodakos_cloud
        espressif__esp_codec_dev
        chmorgan__esp-libhelix-mp3
        esp_board_manager
        esp_psram
)
