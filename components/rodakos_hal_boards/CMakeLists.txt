if((NOT DEFINED RODAKOS_BOARD OR RODAKOS_BOARD STREQUAL "") AND COMMAND idf_build_get_property)
    idf_build_get_property(_rodakos_prop_board RODAKOS_BOARD)
    if(_rodakos_prop_board)
        set(RODAKOS_BOARD "${_rodakos_prop_board}")
    endif()
endif()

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

file(GLOB rodakos_board_json_files
    "${CMAKE_CURRENT_LIST_DIR}/boards/*/*/board.json"
)
set(rodakos_board_found OFF)
set(board_dir "")
set(board_requires "")
foreach(rodakos_board_json IN LISTS rodakos_board_json_files)
    file(READ "${rodakos_board_json}" rodakos_board_json_text)
    string(JSON candidate_board GET "${rodakos_board_json_text}" "board")
    if(candidate_board STREQUAL rodakos_board)
        get_filename_component(rodakos_board_abs_dir "${rodakos_board_json}" DIRECTORY)
        file(RELATIVE_PATH board_dir "${CMAKE_CURRENT_LIST_DIR}" "${rodakos_board_abs_dir}")
        string(JSON req_count LENGTH "${rodakos_board_json_text}" "hal_requires")
        if(req_count GREATER 0)
            math(EXPR last_req "${req_count} - 1")
            foreach(req_idx RANGE 0 ${last_req})
                string(JSON req_item GET "${rodakos_board_json_text}" "hal_requires" ${req_idx})
                list(APPEND board_requires "${req_item}")
            endforeach()
        endif()
        set(rodakos_board_found ON)
        break()
    endif()
endforeach()

if(NOT rodakos_board_found)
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
