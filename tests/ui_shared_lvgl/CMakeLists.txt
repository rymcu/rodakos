cmake_minimum_required(VERSION 3.20)

project(rodakos_ui_shared_lvgl_pilot LANGUAGES C CXX)

enable_testing()

set(CMAKE_C_STANDARD 99)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

get_filename_component(RODAKOS_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
set(LV_BUILD_CONF_PATH "${RODAKOS_ROOT}/tests/home_ui/lv_conf.h" CACHE FILEPATH "" FORCE)
set(CONFIG_LV_BUILD_DEMOS OFF CACHE BOOL "" FORCE)
set(CONFIG_LV_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(CONFIG_LV_USE_THORVG_INTERNAL OFF CACHE BOOL "" FORCE)

add_subdirectory("${RODAKOS_ROOT}/managed_components/lvgl__lvgl" "${CMAKE_CURRENT_BINARY_DIR}/lvgl")

set(RODAK_TASK_RETIREMENT_BUILD_TESTS OFF)
add_subdirectory("${RODAKOS_ROOT}/tests/task_retirement" "${CMAKE_CURRENT_BINARY_DIR}/task-retirement")

add_subdirectory("${RODAKOS_ROOT}/tests/home_ui" "${CMAKE_CURRENT_BINARY_DIR}/home_ui")
add_subdirectory("${RODAKOS_ROOT}/tests/smart_ui" "${CMAKE_CURRENT_BINARY_DIR}/smart_ui")

set(rodak_shared_ui_suites calendar_ui gyro_ui music_ui navigation_ui system_info_ui themes_ui wol_ui)
foreach(suite IN LISTS rodak_shared_ui_suites)
    add_subdirectory("${RODAKOS_ROOT}/tests/${suite}" "${CMAKE_CURRENT_BINARY_DIR}/${suite}")
endforeach()

# The shared build must not leak one suite's link-time wrappers or private fakes into the other.
set(home_wrappers -Wl,--wrap=lv_obj_create -Wl,--wrap=lv_image_create -Wl,--wrap=lv_timer_create)
get_target_property(home_link_options rodakos_home_ui_tests LINK_OPTIONS)
get_target_property(smart_link_options rodakos_smart_ui_tests LINK_OPTIONS)
get_target_property(home_definitions rodakos_home_ui_tests COMPILE_DEFINITIONS)
get_target_property(smart_definitions rodakos_smart_ui_tests COMPILE_DEFINITIONS)
get_target_property(smart_includes rodakos_smart_ui_tests INCLUDE_DIRECTORIES)
foreach(wrapper IN LISTS home_wrappers)
    if(NOT wrapper IN_LIST home_link_options)
        message(FATAL_ERROR "Shared pilot lost Home OOM wrapper ${wrapper}")
    endif()
endforeach()
if(NOT "RODAKOS_TEST_LVGL_WRAPPERS=1" IN_LIST home_definitions)
    message(FATAL_ERROR "Shared pilot lost Home BootAnimation OOM tests")
endif()
if(smart_link_options MATCHES "--wrap" OR smart_definitions MATCHES "RODAKOS_TEST_LVGL_WRAPPERS|RODAKOS_RELEASE_TESTS"
        OR smart_includes MATCHES "screen_jpeg_allocator")
    message(FATAL_ERROR "Home-private wrappers, definitions or fakes leaked into smart_ui")
endif()
# Each suite must keep its own fakes ahead of every shared include and must not inherit Home's wrappers.
set(rodak_shared_ui_targets)
foreach(suite IN LISTS rodak_shared_ui_suites)
    set(target rodakos_${suite}_tests)
    if(NOT TARGET ${target})
        message(FATAL_ERROR "Shared UI build lost ${target}")
    endif()
    list(APPEND rodak_shared_ui_targets ${target})
    get_target_property(suite_link_options ${target} LINK_OPTIONS)
    get_target_property(suite_definitions ${target} COMPILE_DEFINITIONS)
    get_target_property(suite_includes ${target} INCLUDE_DIRECTORIES)
    list(GET suite_includes 0 suite_first_include)
    if(NOT suite_first_include STREQUAL "${RODAKOS_ROOT}/tests/${suite}/fakes")
        message(FATAL_ERROR "${target} no longer resolves its private fakes first: ${suite_first_include}")
    endif()
    if(suite_link_options MATCHES "--wrap" OR suite_definitions MATCHES "RODAKOS_TEST_LVGL_WRAPPERS|RODAKOS_RELEASE_TESTS"
            OR suite_includes MATCHES "screen_jpeg_allocator")
        message(FATAL_ERROR "Home-private wrappers, definitions or fakes leaked into ${suite}")
    endif()
endforeach()
foreach(target IN ITEMS lvgl rodakos_home_ui_tests rodakos_smart_ui_tests ${rodak_shared_ui_targets})
    get_target_property(target_c_standard ${target} C_STANDARD)
    if(NOT target_c_standard EQUAL 99)
        message(FATAL_ERROR "${target} is not C99 in the shared pilot")
    endif()
endforeach()

# Re-runs Home so a silently compiled-out or non-firing BootAnimation OOM case fails the pilot.
add_test(NAME ui_shared_lvgl_home_boot_oom COMMAND "${CMAKE_COMMAND}"
    "-DHOME_UI_TESTS=$<TARGET_FILE:rodakos_home_ui_tests>"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/check_home_boot_oom.cmake")
set_tests_properties(ui_shared_lvgl_home_boot_oom PROPERTIES TIMEOUT 60)
