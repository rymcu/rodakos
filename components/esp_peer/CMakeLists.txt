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

if(NOT rodakos_board STREQUAL "rymcu_bigsmart" OR
   NOT EXISTS "${CMAKE_CURRENT_LIST_DIR}/libs/${IDF_TARGET}/libpeer_default.a")
    idf_component_register()
    return()
endif()

idf_build_get_property(idf_ver_major IDF_VERSION_MAJOR)

set(COMPONENT_SRCS src/esp_peer.c src/media_lib_weak.c)

if("${IDF_VERSION_MAJOR}.${IDF_VERSION_MINOR}" VERSION_GREATER_EQUAL "6.0")
  list(APPEND COMPONENT_SRCS "src/dtls_srtp_v6.c")
else()
  list(APPEND COMPONENT_SRCS "src/dtls_srtp.c")
endif()
list(APPEND COMPONENT_SRCS "src/peer_utils.c")

list(APPEND COMPONENT_SRCS "src/transport/udp.c"
     "src/transport/tcp.c"
     "src/transport/tls.c"
     "src/transport/peer_tls_esp.c")

set(PRIVATE_INC "./src")

idf_component_register(INCLUDE_DIRS ./include
                       PRIV_INCLUDE_DIRS ${PRIVATE_INC}
                       SRCS ${COMPONENT_SRCS}
                       PRIV_REQUIRES mbedtls esp-tls esp_netif)

if(idf_ver_major GREATER_EQUAL 6)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE
                               MBEDTLS_DECLARE_PRIVATE_IDENTIFIERS)
endif()

get_filename_component(BASE_DIR ${CMAKE_CURRENT_SOURCE_DIR} NAME)
add_prebuilt_library(${BASE_DIR} "${CMAKE_CURRENT_SOURCE_DIR}/libs/${IDF_TARGET}/libpeer_default.a"
                     PRIV_REQUIRES ${BASE_DIR} esp_timer)
target_link_libraries(${COMPONENT_LIB} PRIVATE "-L ${CMAKE_CURRENT_SOURCE_DIR}/libs/${IDF_TARGET}")
target_link_libraries(${COMPONENT_LIB} PRIVATE ${BASE_DIR})
