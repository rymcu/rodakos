cmake_minimum_required(VERSION 3.20)
project(rodakos_remote_input_tests LANGUAGES C CXX)
enable_testing()
include("${CMAKE_CURRENT_SOURCE_DIR}/../../tests/cmake/rodak_sources.cmake")
rodak_resolve_source(_rodak_src_1_remote_input_controller "main/phone_os/remote_input_controller.cc")
rodak_resolve_include_dirs(_rodak_inc_MAIN MAIN)
set(CMAKE_C_STANDARD 99)
set(CMAKE_C_STANDARD_REQUIRED ON)
get_filename_component(RODAKOS_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
if(NOT TARGET lvgl)
    set(LV_BUILD_CONF_PATH "${RODAKOS_ROOT}/tests/home_ui/lv_conf.h" CACHE FILEPATH "" FORCE)
    set(CONFIG_LV_BUILD_DEMOS OFF CACHE BOOL "" FORCE)
    set(CONFIG_LV_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
    set(CONFIG_LV_USE_THORVG_INTERNAL OFF CACHE BOOL "" FORCE)
    add_subdirectory("${RODAKOS_ROOT}/managed_components/lvgl__lvgl" "${CMAKE_CURRENT_BINARY_DIR}/lvgl")
endif()
add_executable(rodakos_remote_input_tests
    remote_input_test.cc
    "${_rodak_src_1_remote_input_controller}"
    "${RODAKOS_ROOT}/managed_components/espressif__cjson/cJSON/cJSON.c"
)
target_compile_features(rodakos_remote_input_tests PRIVATE cxx_std_20)
target_include_directories(rodakos_remote_input_tests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/fakes"
    ${_rodak_inc_MAIN} "${RODAKOS_ROOT}/tests/app_model"
    "${RODAKOS_ROOT}/managed_components/espressif__cjson/cJSON")
target_link_libraries(rodakos_remote_input_tests PRIVATE lvgl)
find_package(Python3 REQUIRED COMPONENTS Interpreter)
include("${RODAKOS_ROOT}/cmake/cjson_patch.cmake")
rodak_apply_cjson_patch(rodakos_remote_input_tests "${RODAKOS_ROOT}/managed_components/espressif__cjson"
    "${RODAKOS_ROOT}" "${Python3_EXECUTABLE}")
if(UNIX)
    find_package(Threads REQUIRED)
    target_link_libraries(rodakos_remote_input_tests PRIVATE m Threads::Threads)
endif()
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_link_options(rodakos_remote_input_tests PRIVATE -Wl,--wrap=pthread_mutex_unlock)
endif()
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(rodakos_remote_input_tests PRIVATE -Wall -Wextra -Werror)
endif()
add_test(NAME rodakos_remote_input COMMAND rodakos_remote_input_tests)
set_tests_properties(rodakos_remote_input PROPERTIES TIMEOUT 40)
