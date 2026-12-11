cmake_minimum_required(VERSION 3.20)
project(rodakos_system_work_queue_tests LANGUAGES C CXX)
enable_testing()
include("${CMAKE_CURRENT_SOURCE_DIR}/../../tests/cmake/rodak_sources.cmake")
rodak_resolve_source(_rodak_src_1_system_work_queue "main/phone_os/system_work_queue.cc")
rodak_resolve_source(_rodak_src_2_system_work_queue "main/phone_os/system_work_queue.h")
rodak_resolve_include_dirs(_rodak_inc_MAIN MAIN)
find_package(Threads REQUIRED)
find_package(Python3 REQUIRED COMPONENTS Interpreter)
get_filename_component(RODAKOS_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
# Production task-retirement TU and the pinned real IDF WithCaps create/delete chain.
set(RODAK_TASK_RETIREMENT_BUILD_TESTS OFF)
add_subdirectory("${RODAKOS_ROOT}/tests/task_retirement" "${CMAKE_CURRENT_BINARY_DIR}/task-retirement")
set(SYSTEM_WORK_QUEUE_SOURCE "${_rodak_src_1_system_work_queue}"
    CACHE FILEPATH "Complete production work queue TU or negative-control copy")
option(RODAK_SWQ_NEGATIVE_CHILD "Skip recursive negative-control registration" OFF)
file(SHA256 "${SYSTEM_WORK_QUEUE_SOURCE}" source_sha)
file(SHA256 "${_rodak_src_2_system_work_queue}" header_sha)
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/production-sources.json"
    "{\n  \"source\": \"${source_sha}\",\n  \"header\": \"${header_sha}\"\n}\n")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    "${SYSTEM_WORK_QUEUE_SOURCE}" "${_rodak_src_2_system_work_queue}")

add_executable(rodakos_system_work_queue_tests
    system_work_queue_test.cc host_runtime.cc "${SYSTEM_WORK_QUEUE_SOURCE}")
# fakes first: tick count, LwIP per-thread semaphore and heap caps for this suite;
# task_retirement fakes then supply the shared FreeRTOS model.
target_include_directories(rodakos_system_work_queue_tests BEFORE PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/fakes" "${CMAKE_CURRENT_SOURCE_DIR}" ${_rodak_inc_MAIN})
target_compile_features(rodakos_system_work_queue_tests PRIVATE cxx_std_20)
target_compile_options(rodakos_system_work_queue_tests PRIVATE -UNDEBUG -Wall -Wextra -Werror)
target_link_libraries(rodakos_system_work_queue_tests PRIVATE rodakos_task_retirement_host Threads::Threads)
target_link_options(rodakos_system_work_queue_tests PRIVATE
    "-Wl,--wrap=xTaskCreatePinnedToCoreWithCaps" "-Wl,--wrap=xTaskNotifyGive")

foreach(scenario start_config lanes capacity admission start_failure lwip_tls
        stop_drain stop_cancel cancel_tag worker_calls delayed poster_race
        concurrent_drain concurrent_cancel discard_inflight stop_reentry drain_tick
        cancel_later_run cancel_later_discard cancel_slot_reuse long_lived)
    add_test(NAME system_work_queue_${scenario} COMMAND rodakos_system_work_queue_tests ${scenario})
    set_tests_properties(system_work_queue_${scenario} PROPERTIES TIMEOUT 30)
endforeach()
if(NOT RODAK_SWQ_NEGATIVE_CHILD)
    add_test(NAME system_work_queue_negative_controls
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/run_negative.py"
        --idf-path "${RODAKOS_IDF_PATH}" --output "${CMAKE_CURRENT_BINARY_DIR}/negative-controls"
        --c-flags "${CMAKE_C_FLAGS}" --cxx-flags "${CMAKE_CXX_FLAGS}")
    set_tests_properties(system_work_queue_negative_controls PROPERTIES TIMEOUT 600)
endif()
