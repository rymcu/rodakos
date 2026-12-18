idf_component_register(
    SRCS
        "phone_os/lvgl_alloc_failure.cc"
        "phone_os/release_test_wiring.cc"
        "phone_os/voice_feed_progress_observer.cc"
        "phone_os/voice_lifecycle_diagnostic.cc"
        "phone_os/voice_prepare_priority_diagnostic.cc"
        "phone_os/voice_prepare_priority_observer.cc"
        "phone_os/voice_tick_observer.cc"
    INCLUDE_DIRS "." "phone_os"
    LDFRAGMENTS "voice_feed_progress.lf"
    REQUIRES
        rodakos_core
        rodakos_cloud
        rodakos_audio
        rodakos_voice
        rodakos_camera
        rodakos_rtc
    # The voice archive links after this one and references the observers defined here.
    WHOLE_ARCHIVE
)

# lvgl_alloc_failure.cc fails selected LVGL-task allocations for release tests.
target_link_options(${COMPONENT_LIB} INTERFACE
    "-Wl,--wrap=heap_caps_malloc_default"
    "-Wl,--wrap=heap_caps_realloc_default"
)
message(WARNING "RodakOS serial release diagnostics are ENABLED; this is not a production build")
