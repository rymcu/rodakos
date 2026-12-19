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

set(rodak_shared_ui_suites calendar_ui gyro_ui messages_ui music_ui navigation_ui themes_ui wol_ui)
set(rodak_wrapped_ui_suites camera_ui file_manager_ui recorder_ui assistant_ui remote_input system_info_ui)
foreach(suite IN LISTS rodak_shared_ui_suites rodak_wrapped_ui_suites)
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
# These suites inject faults through their own linker wrappers; each must keep exactly its own set, since a
# wrapper missing from the link fails on __real_*, and one leaked in from a neighbour has no __wrap_* here.
set(camera_ui_target rodakos_camera_ui_tests)
set(camera_ui_wrappers lv_async_call lv_image_set_src lv_label_set_text lv_obj_invalidate lv_timer_create)
set(file_manager_ui_target rodakos_file_manager_ui_tests)
set(file_manager_ui_wrappers lv_async_call lv_timer_create)
set(recorder_ui_target rodakos_recorder_ui_tests)
set(recorder_ui_wrappers open close fdopen fopen fwrite fread ferror fseek fflush fclose remove time lv_timer_create)
set(assistant_ui_target assistant_ui_tests)
set(assistant_ui_wrappers lv_async_call)
set(remote_input_target rodakos_remote_input_tests)
set(remote_input_wrappers)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    set(remote_input_wrappers pthread_mutex_unlock)
endif()
set(system_info_ui_target rodakos_system_info_ui_tests)
set(system_info_ui_wrappers lv_timer_create)
foreach(suite IN LISTS rodak_wrapped_ui_suites)
    set(target ${${suite}_target})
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
    set(suite_wrappers)
    foreach(option IN LISTS suite_link_options)
        if(option MATCHES "^-Wl,--wrap=(.+)$")
            list(APPEND suite_wrappers "${CMAKE_MATCH_1}")
        elseif(option MATCHES "--wrap")
            message(FATAL_ERROR "${target} has an unrecognised wrapper option ${option}")
        endif()
    endforeach()
    set(expected_wrappers ${${suite}_wrappers})
    list(SORT suite_wrappers)
    list(SORT expected_wrappers)
    if(NOT suite_wrappers STREQUAL expected_wrappers)
        message(FATAL_ERROR "${target} wrappers changed in the shared build: '${suite_wrappers}' != '${expected_wrappers}'")
    endif()
    if(suite_definitions MATCHES "RODAKOS_TEST_LVGL_WRAPPERS|RODAKOS_RELEASE_TESTS"
            OR suite_includes MATCHES "screen_jpeg_allocator")
        message(FATAL_ERROR "Home-private definitions or fakes leaked into ${suite}")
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

# Re-runs each wrapped suite and requires the cases whose assertions only hold when its wrapper fired, so a
# shared link that silently bypasses a wrapper cannot pass on the exit code alone. Names are '|'-separated.
set(rodak_wrapped_cases_script "${CMAKE_CURRENT_BINARY_DIR}/check_wrapped_cases.cmake")
file(WRITE "${rodak_wrapped_cases_script}" [==[
# CTest ignores the exit code once PASS_REGULAR_EXPRESSION is set, so check both here.
execute_process(COMMAND "${SUITE_TESTS}" RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
message("${output}${error}")
if(NOT result EQUAL 0)
    message(FATAL_ERROR "${SUITE_TESTS} exited with ${result}")
endif()
string(REPLACE "|" ";" expected_cases "${EXPECTED_CASES}")
foreach(expected_case IN LISTS expected_cases)
    string(FIND "${output}" "[PASS] ${expected_case}\n" case_passed)
    if(case_passed EQUAL -1)
        message(FATAL_ERROR "Wrapper-dependent case did not run and pass: ${expected_case}")
    endif()
endforeach()
]==])
set(camera_ui_cases
    "steady preview reuses the frame buffer and invalidates only when pixels update"
    "preview allocation failure leaves the displayed image valid and retries the frame"
    "result timer allocation failure fails creation and cleans the partial UI"
    "preview start timer allocation failure cleans the already-created result timer"
    "capture completion does not need a worker LVGL lock or async allocation")
set(file_manager_ui_cases
    "home requests are deduplicated and async allocation failure is visible"
    "capacity probe: reaper timer, task creation and restart failures stay visible and retryable"
    "capacity probe: a card-wait timer that cannot be created keeps the retry button")
set(system_info_ui_cases
    "storage probe: one failed reaper timer keeps the first mount check, which runs once")
set(recorder_ui_cases
    "final WAV header failure is visible in the real Recorder UI"
    "final flush failure is visible in the real Recorder UI"
    "final close failure is visible in the real Recorder UI"
    "failed recording can retry through the record and stop buttons"
    "list page shows Chinese dates, the playing row and its progress"
    "refresh timer allocation failure rejects creation and cleans the partial UI"
    "theme refresh timer allocation failure is reported and remains safely destroyable")
set(assistant_ui_cases
    "A rejected UI completion remains distinct from an older rejected credential diagnosis"
    "Cloud summary task, payload, config and delivery failures each leave the row refreshable"
    "USB probe: task creation and delivery failures keep entry disabled and stay retryable"
    "USB probe: a queued callback for A cannot deliver B's sample after B's delivery is rejected"
    "USB probe: the slot drops each dialog's owner outside its lock and keeps none afterwards")
set(remote_input_cases)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    set(remote_input_cases "real LVGL cancellation between dequeue up and final admission cannot click")
endif()
foreach(suite IN LISTS rodak_wrapped_ui_suites)
    if(NOT ${suite}_cases)
        continue()
    endif()
    list(JOIN ${suite}_cases "|" expected_cases)
    add_test(NAME ui_shared_lvgl_${suite}_wrapped_faults COMMAND "${CMAKE_COMMAND}"
        "-DSUITE_TESTS=$<TARGET_FILE:${${suite}_target}>"
        "-DEXPECTED_CASES=${expected_cases}"
        -P "${rodak_wrapped_cases_script}")
    set_tests_properties(ui_shared_lvgl_${suite}_wrapped_faults PROPERTIES TIMEOUT 60)
endforeach()
