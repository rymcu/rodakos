if(NOT DEFINED RODAKOS_BOARD OR RODAKOS_BOARD STREQUAL "")
    set(_rodak_sel_candidates "")
    if(DEFINED BUILD_DIR AND NOT BUILD_DIR STREQUAL "")
        list(APPEND _rodak_sel_candidates "${BUILD_DIR}/rodakos_selected_board.cmake")
    endif()
    if(DEFINED CMAKE_BINARY_DIR AND NOT CMAKE_BINARY_DIR STREQUAL "")
        list(APPEND _rodak_sel_candidates "${CMAKE_BINARY_DIR}/rodakos_selected_board.cmake")
    endif()
    list(APPEND _rodak_sel_candidates "${CMAKE_SOURCE_DIR}/build/rodakos_selected_board.cmake")
    foreach(_rodak_sel_file IN LISTS _rodak_sel_candidates)
        if(EXISTS "${_rodak_sel_file}")
            include("${_rodak_sel_file}")
            break()
        endif()
    endforeach()
endif()
if(DEFINED RODAKOS_BOARD AND NOT RODAKOS_BOARD STREQUAL "")
    set(_rodak_board "${RODAKOS_BOARD}")
else()
    set(_rodak_board "rymcu_bigsmart")
endif()
file(GLOB _rodak_board_jsons
    "${CMAKE_SOURCE_DIR}/components/rodakos_hal_boards/boards/*/*/board.json"
)
set(_rodak_board_found OFF)
set(_rodak_is_headless OFF)
set(_rodak_chip "")
set(_rodak_ota_mode "")
set(_rodak_ota_target_slot "")
set(_rodak_console "")
set(_rodak_product_key "")
set(_rodak_board_type "")
set(_rodak_device_name "")
set(_rodak_hw_version "")
foreach(_rodak_bj IN LISTS _rodak_board_jsons)
    file(READ "${_rodak_bj}" _rodak_bj_text)
    string(JSON _cand_board GET "${_rodak_bj_text}" "board")
    if(_cand_board STREQUAL _rodak_board)
        string(JSON _rodak_is_headless GET "${_rodak_bj_text}" "headless")
        string(JSON _rodak_chip GET "${_rodak_bj_text}" "chip")
        string(JSON _rodak_ota_mode GET "${_rodak_bj_text}" "ota_mode")
        string(JSON _rodak_ota_target_slot GET "${_rodak_bj_text}" "ota_target_slot")
        string(JSON _rodak_console GET "${_rodak_bj_text}" "console")
        string(JSON _rodak_product_key GET "${_rodak_bj_text}" "product_key")
        string(JSON _rodak_board_type GET "${_rodak_bj_text}" "board_type")
        string(JSON _rodak_device_name GET "${_rodak_bj_text}" "device_name")
        string(JSON _rodak_hw_version GET "${_rodak_bj_text}" "hardware_version")
        set(_rodak_board_found ON)
        break()
    endif()
endforeach()
if(NOT _rodak_board_found)
    message(FATAL_ERROR "Unsupported RODAKOS_BOARD '${_rodak_board}'")
endif()
if(_rodak_is_headless)
    idf_component_register(
        SRCS
            "main.cc"
            "headless_runtime.cc"
        INCLUDE_DIRS "."
        REQUIRES
            rodakos_core
            rodakos_cloud
            rodakos_iot_kit
    )
    return()
endif()

set(_rodak_main_requires
    rodakos_core
    rodakos_cloud
    rodakos_storage
    rodakos_usb_msc
    rodakos_jpeg_alloc
    rodakos_ui
    rodakos_audio
    rodakos_voice
    rodakos_camera
    rodakos_rtc
    rodakos_apps
    esp_board_manager
    esp_lvgl_port
    lvgl
    cjson
    esp_driver_gpio
    esp_timer
)
if(RODAKOS_RELEASE_TESTS)
    list(APPEND _rodak_main_requires rodakos_release_diag)
endif()

idf_component_register(
    SRCS
        "main.cc"
    INCLUDE_DIRS "."
    REQUIRES ${_rodak_main_requires}
)
