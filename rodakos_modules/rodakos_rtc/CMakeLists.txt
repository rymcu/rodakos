idf_build_get_property(_rodak_rtc_features RODAKOS_FEATURES_CSV)
if(_rodak_rtc_features)
    string(REPLACE "," ";" _rodak_rtc_features "${_rodak_rtc_features}")
endif()

# Each peer is selected from the Stage A feature list, which is already final when requirements
# are expanded (before Kconfig exists), so both CMake passes pick the same sources.
set(_rodak_rtc_camera_peer OFF)
set(_rodak_rtc_display_peer OFF)
if(NOT _rodak_rtc_features)
    set(_rodak_rtc_camera_peer ON)
    set(_rodak_rtc_display_peer ON)
else()
    if("camera" IN_LIST _rodak_rtc_features)
        set(_rodak_rtc_camera_peer ON)
    endif()
    if("ui" IN_LIST _rodak_rtc_features)
        set(_rodak_rtc_display_peer ON)
    endif()
    # The root Stage A gate rejects these first; rtc is only scanned when it is selected.
    if("rtc" IN_LIST _rodak_rtc_features)
        if(_rodak_rtc_display_peer AND NOT "jpeg_alloc" IN_LIST _rodak_rtc_features)
            message(FATAL_ERROR
                "rodakos_rtc: 'ui' with 'rtc' selects the display peer, which requires 'jpeg_alloc'")
        endif()
        if(NOT _rodak_rtc_camera_peer AND NOT _rodak_rtc_display_peer)
            message(FATAL_ERROR
                "rodakos_rtc: no transport selected; enable 'camera', or 'ui' with 'jpeg_alloc'")
        endif()
    endif()
endif()

set(_rodak_rtc_srcs "")
set(_rodak_rtc_requires
    rodakos_core
    rodakos_cloud
    esp_peer
)
set(_rodak_psram_targets esp32 esp32s2 esp32s3 esp32p4)
if(NOT DEFINED IDF_TARGET OR IDF_TARGET STREQUAL "" OR IDF_TARGET IN_LIST _rodak_psram_targets)
    list(APPEND _rodak_rtc_requires esp_psram)
endif()

if(_rodak_rtc_camera_peer)
    list(APPEND _rodak_rtc_srcs "phone_os/webrtc_camera_service.cc")
    list(APPEND _rodak_rtc_requires rodakos_camera)
endif()

if(_rodak_rtc_display_peer)
    list(APPEND _rodak_rtc_srcs "phone_os/webrtc_display_service.cc")
    list(APPEND _rodak_rtc_requires rodakos_ui)
endif()

idf_component_register(
    SRCS ${_rodak_rtc_srcs}
    INCLUDE_DIRS "." "phone_os"
    REQUIRES ${_rodak_rtc_requires}
)
