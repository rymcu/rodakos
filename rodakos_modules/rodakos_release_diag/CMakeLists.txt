idf_build_get_property(_rodak_diag_features RODAKOS_FEATURES_CSV)
if(_rodak_diag_features)
    string(REPLACE "," ";" _rodak_diag_features "${_rodak_diag_features}")
endif()

macro(_rodak_diag_feature_enabled out_var feature)
    if(NOT _rodak_diag_features OR "${feature}" IN_LIST _rodak_diag_features)
        set(${out_var} ON)
    else()
        set(${out_var} OFF)
    endif()
endmacro()

_rodak_diag_feature_enabled(_rodak_diag_ui ui)
_rodak_diag_feature_enabled(_rodak_diag_jpeg jpeg_alloc)
_rodak_diag_feature_enabled(_rodak_diag_apps apps)
_rodak_diag_feature_enabled(_rodak_diag_audio audio)
_rodak_diag_feature_enabled(_rodak_diag_voice voice)
_rodak_diag_feature_enabled(_rodak_diag_camera camera)
_rodak_diag_feature_enabled(_rodak_diag_rtc rtc)

set(_rodak_diag_srcs
    "phone_os/release_test_wiring.cc"
    "phone_os/screen_mirror_codec.cc"
    "phone_os/screen_mirror_diagnostic.cc"
)
set(_rodak_diag_requires
    rodakos_core
    rodakos_cloud
    esp_timer
    heap
)
set(_rodak_diag_ldfragments "")
set(_rodak_diag_defs "")

if(_rodak_diag_ui)
    list(APPEND _rodak_diag_srcs "phone_os/lvgl_alloc_failure.cc")
    list(APPEND _rodak_diag_requires rodakos_ui lvgl esp_lvgl_port)
    list(APPEND _rodak_diag_defs RODAKOS_RELEASE_DIAG_HAS_UI=1)
endif()
if(_rodak_diag_ui AND _rodak_diag_jpeg)
    list(APPEND _rodak_diag_defs RODAKOS_RELEASE_DIAG_HAS_DISPLAY_SERVICE=1)
endif()
if(_rodak_diag_ui AND _rodak_diag_apps)
    list(APPEND _rodak_diag_defs RODAKOS_RELEASE_DIAG_HAS_PHONE_APPS=1)
endif()
if(_rodak_diag_audio)
    list(APPEND _rodak_diag_requires rodakos_audio)
    list(APPEND _rodak_diag_defs RODAKOS_RELEASE_DIAG_HAS_AUDIO=1)
endif()
if(_rodak_diag_voice)
    list(APPEND _rodak_diag_srcs
        "phone_os/voice_feed_progress_observer.cc"
        "phone_os/voice_lifecycle_diagnostic.cc"
        "phone_os/voice_prepare_priority_diagnostic.cc"
        "phone_os/voice_prepare_priority_observer.cc"
        "phone_os/voice_tick_observer.cc"
    )
    list(APPEND _rodak_diag_ldfragments "voice_feed_progress.lf")
    list(APPEND _rodak_diag_requires rodakos_voice)
    list(APPEND _rodak_diag_defs RODAKOS_RELEASE_DIAG_HAS_VOICE=1)
endif()
if(_rodak_diag_camera)
    list(APPEND _rodak_diag_requires rodakos_camera)
    list(APPEND _rodak_diag_defs RODAKOS_RELEASE_DIAG_HAS_CAMERA=1)
endif()
if(_rodak_diag_rtc)
    list(APPEND _rodak_diag_requires rodakos_rtc)
    list(APPEND _rodak_diag_defs RODAKOS_RELEASE_DIAG_HAS_RTC=1)
endif()

idf_component_register(
    SRCS ${_rodak_diag_srcs}
    INCLUDE_DIRS "." "phone_os"
    LDFRAGMENTS ${_rodak_diag_ldfragments}
    REQUIRES ${_rodak_diag_requires}
    # The voice archive links after this one and references the observers defined here.
    WHOLE_ARCHIVE
)

if(_rodak_diag_defs)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE ${_rodak_diag_defs})
endif()

if(_rodak_diag_ui)
    # lvgl_alloc_failure.cc fails selected LVGL-task allocations for release tests.
    target_link_options(${COMPONENT_LIB} INTERFACE
        "-Wl,--wrap=heap_caps_malloc_default"
        "-Wl,--wrap=heap_caps_realloc_default"
    )
endif()
message(WARNING "RodakOS serial release diagnostics are ENABLED; this is not a production build")
