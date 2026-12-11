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
        "src/font_puhui_16_4.c"
        "src/font_puhui_lunar_12_4.c"
        "src/rodakos_icons_20_4.c"
        "src/rodakos_icons_30_4.c"
        "src/font_edix_36_4.c"
    INCLUDE_DIRS "include"
    PRIV_REQUIRES lvgl
)

target_compile_definitions(${COMPONENT_LIB} PUBLIC LV_LVGL_H_INCLUDE_SIMPLE)
