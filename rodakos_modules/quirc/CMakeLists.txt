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

if(DEFINED RODAKOS_BOARD AND NOT RODAKOS_BOARD STREQUAL "" AND
   NOT RODAKOS_BOARD STREQUAL "rymcu_bigsmart")
    idf_component_register()
    return()
endif()

idf_component_register(
    SRCS
        "lib/decode.c"
        "lib/identify.c"
        "lib/quirc.c"
        "lib/version_db.c"
    INCLUDE_DIRS "lib")

# Same settings as the upstream ESP-IDF component: the ESP32-S3 FPU handles only single precision.
target_compile_definitions(${COMPONENT_LIB} PRIVATE QUIRC_FLOAT_TYPE=float QUIRC_USE_TGMATH)
