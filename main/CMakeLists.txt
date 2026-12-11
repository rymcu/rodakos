idf_build_get_property(_rodak_is_headless RODAKOS_HEADLESS)
idf_build_get_property(_rodak_features RODAKOS_FEATURES)
idf_build_get_property(_rodak_release_tests RODAKOS_RELEASE_TESTS)

if(_rodak_is_headless STREQUAL "" OR _rodak_is_headless STREQUAL "NOTFOUND")
    idf_build_get_property(_rodak_board_json RODAKOS_BOARD_JSON)
    if(NOT _rodak_board_json OR _rodak_board_json STREQUAL "NOTFOUND")
        set(_rodak_board_json
            "${CMAKE_CURRENT_LIST_DIR}/../components/rodakos_hal_boards/boards/rymcu/rymcu_bigsmart/board.json")
    endif()
    file(READ "${_rodak_board_json}" _rodak_bj_text)
    string(JSON _rodak_is_headless GET "${_rodak_bj_text}" "headless")
endif()

if(NOT _rodak_features OR _rodak_features STREQUAL "NOTFOUND")
    if(_rodak_is_headless)
        set(_rodak_features "iot_kit")
    else()
        set(_rodak_features "storage;usb_msc;jpeg_alloc;ui;audio;voice;camera;rtc;apps")
    endif()
endif()

set(_rodak_main_requires
    rodakos_core
    rodakos_cloud
)
foreach(_rodak_feat IN LISTS _rodak_features)
    if(_rodak_feat STREQUAL "iot_kit")
        list(APPEND _rodak_main_requires rodakos_iot_kit)
    elseif(_rodak_feat STREQUAL "storage")
        list(APPEND _rodak_main_requires rodakos_storage)
    elseif(_rodak_feat STREQUAL "usb_msc")
        list(APPEND _rodak_main_requires rodakos_usb_msc)
    elseif(_rodak_feat STREQUAL "jpeg_alloc")
        list(APPEND _rodak_main_requires rodakos_jpeg_alloc)
    elseif(_rodak_feat STREQUAL "ui")
        list(APPEND _rodak_main_requires rodakos_ui esp_lvgl_port lvgl)
    elseif(_rodak_feat STREQUAL "audio")
        list(APPEND _rodak_main_requires rodakos_audio)
    elseif(_rodak_feat STREQUAL "voice")
        list(APPEND _rodak_main_requires rodakos_voice)
    elseif(_rodak_feat STREQUAL "camera")
        list(APPEND _rodak_main_requires rodakos_camera)
    elseif(_rodak_feat STREQUAL "rtc")
        list(APPEND _rodak_main_requires rodakos_rtc)
    elseif(_rodak_feat STREQUAL "apps")
        list(APPEND _rodak_main_requires rodakos_apps)
    endif()
endforeach()

if(_rodak_is_headless)
    idf_component_register(
        SRCS
            "main.cc"
            "headless_runtime.cc"
        INCLUDE_DIRS "."
        REQUIRES ${_rodak_main_requires}
    )
    return()
endif()

list(APPEND _rodak_main_requires
    esp_board_manager
    cjson
    esp_driver_gpio
    esp_timer
)
if(_rodak_release_tests AND NOT _rodak_release_tests STREQUAL "NOTFOUND")
    list(APPEND _rodak_main_requires rodakos_release_diag)
elseif(RODAKOS_RELEASE_TESTS)
    list(APPEND _rodak_main_requires rodakos_release_diag)
endif()
list(REMOVE_DUPLICATES _rodak_main_requires)

idf_component_register(
    SRCS
        "main.cc"
    INCLUDE_DIRS "."
    REQUIRES ${_rodak_main_requires}
)
