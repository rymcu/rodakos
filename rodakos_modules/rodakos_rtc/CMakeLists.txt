idf_build_get_property(_rodak_rtc_features RODAKOS_FEATURES_CSV)
if(_rodak_rtc_features)
    string(REPLACE "," ";" _rodak_rtc_features "${_rodak_rtc_features}")
endif()

set(_rodak_rtc_srcs
    "phone_os/webrtc_camera_service.cc"
)
set(_rodak_rtc_requires
    rodakos_core
    rodakos_cloud
    rodakos_camera
    esp_peer
    esp_psram
)

if(NOT _rodak_rtc_features OR "ui" IN_LIST _rodak_rtc_features)
    list(APPEND _rodak_rtc_srcs "phone_os/webrtc_display_service.cc")
    list(APPEND _rodak_rtc_requires rodakos_ui)
endif()

idf_component_register(
    SRCS ${_rodak_rtc_srcs}
    INCLUDE_DIRS "." "phone_os"
    REQUIRES ${_rodak_rtc_requires}
)
