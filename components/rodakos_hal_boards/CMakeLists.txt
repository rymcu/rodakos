if(NOT DEFINED RODAKOS_BOARD OR RODAKOS_BOARD STREQUAL "")
    set(rodakos_selected_board_candidates "")
    if(DEFINED BUILD_DIR AND NOT BUILD_DIR STREQUAL "")
        list(APPEND rodakos_selected_board_candidates "${BUILD_DIR}/rodakos_selected_board.cmake")
    endif()
    if(DEFINED CMAKE_BINARY_DIR AND NOT CMAKE_BINARY_DIR STREQUAL "")
        list(APPEND rodakos_selected_board_candidates "${CMAKE_BINARY_DIR}/rodakos_selected_board.cmake")
    endif()
    list(APPEND rodakos_selected_board_candidates
        "${CMAKE_CURRENT_LIST_DIR}/../../build/rodakos_selected_board.cmake")
    foreach(rodakos_selected_board_file IN LISTS rodakos_selected_board_candidates)
        if(EXISTS "${rodakos_selected_board_file}")
            include("${rodakos_selected_board_file}")
            break()
        endif()
    endforeach()
endif()

if(DEFINED RODAKOS_BOARD AND NOT RODAKOS_BOARD STREQUAL "")
    set(rodakos_board "${RODAKOS_BOARD}")
else()
    set(rodakos_board "rymcu_bigsmart")
endif()

if(rodakos_board STREQUAL "rymcu_bigsmart")
    set(board_dir "boards/rymcu/rymcu_bigsmart")
    set(board_requires
        esp_board_manager
        esp_io_expander_pca9557
        esp_lcd
        esp_lcd_touch_gt911
    )
elseif(rodakos_board STREQUAL "rymcu_esp32_devkitc")
    set(board_dir "boards/rymcu/rymcu_esp32_devkitc")
    set(board_requires
        esp_board_manager
        driver
    )
elseif(rodakos_board STREQUAL "rymcu_esp32c3_devkitm_1")
    set(board_dir "boards/rymcu/rymcu_esp32c3_devkitm_1")
    set(board_requires
        esp_board_manager
        driver
    )
elseif(rodakos_board STREQUAL "rymcu_esp32s3_devkitc_1")
    set(board_dir "boards/rymcu/rymcu_esp32s3_devkitc_1")
    set(board_requires
        esp_board_manager
        driver
    )
else()
    message(FATAL_ERROR "Unsupported RODAKOS_BOARD '${rodakos_board}'")
endif()

set(board_srcs "")
if(EXISTS "${CMAKE_CURRENT_LIST_DIR}/${board_dir}/setup_device.c")
    list(APPEND board_srcs "${board_dir}/setup_device.c")
endif()

if(board_srcs)
    idf_component_register(
        SRCS ${board_srcs}
        INCLUDE_DIRS "${board_dir}"
        REQUIRES ${board_requires}
    )
else()
    idf_component_register(
        INCLUDE_DIRS "${board_dir}"
        REQUIRES ${board_requires}
    )
endif()
