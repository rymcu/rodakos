cmake_minimum_required(VERSION 3.20)

project(rodakos_home_ui_tests LANGUAGES C CXX)

enable_testing()
include("${CMAKE_CURRENT_SOURCE_DIR}/../../tests/cmake/rodak_sources.cmake")
rodak_resolve_source(_rodak_src_1_rodakos_icons_20_4 "components/rodakos_fonts/src/rodakos_icons_20_4.c")
rodak_resolve_source(_rodak_src_2_rodakos_icons_30_4 "components/rodakos_fonts/src/rodakos_icons_30_4.c")
rodak_resolve_source(_rodak_src_3_home_app "main/apps/home/home_app.cc")
rodak_resolve_source(_rodak_src_4_home_collection_modal "main/apps/home/home_collection_modal.cc")
rodak_resolve_source(_rodak_src_5_home_arrange_controller "main/apps/home/home_arrange_controller.cc")
rodak_resolve_source(_rodak_src_6_home_layout_model "main/apps/home/home_layout_model.cc")
rodak_resolve_source(_rodak_src_7_home_layout_codec "main/apps/home/home_layout_codec.cc")
rodak_resolve_source(_rodak_src_8_home_layout_store "main/apps/home/home_layout_store.cc")
rodak_resolve_source(_rodak_src_9_phone_app_registry "main/phone_os/phone_app_registry.cc")
rodak_resolve_source(_rodak_src_10_phone_components "main/phone_ui/phone_components.cc")
rodak_resolve_source(_rodak_src_11_boot_animation "main/phone_ui/boot_animation.cc")
rodak_resolve_source(_rodak_src_12_phone_theme "main/phone_ui/phone_theme.cc")
rodak_resolve_source(_rodak_src_13_phone_ui "main/phone_ui/phone_ui.cc")
rodak_resolve_source(_rodak_src_14_rodakos_layout "main/phone_ui/rodakos_layout.cc")
rodak_resolve_source(_rodak_src_15_rodakos_theme "main/phone_ui/rodakos_theme.cc")
rodak_resolve_source(_rodak_src_16_soft_keyboard "main/phone_ui/soft_keyboard.cc")
rodak_resolve_source(_rodak_src_17_display_service "main/phone_os/display_service.cc")
rodak_resolve_source(_rodak_src_18_screen_jpeg_allocation "main/phone_os/screen_jpeg_allocation.cc")
rodak_resolve_source(_rodak_src_19_rodak_appearance "components/rodak_appearance/rodak_appearance.cc")
rodak_resolve_source(_rodak_src_20_rodak_appearance_json "components/rodak_appearance/rodak_appearance_json.c")
rodak_resolve_source(_rodak_src_21_phone_widget_registry "rodakos_modules/rodakos_ui/phone_os/phone_widget_registry.cc")
rodak_resolve_include_dirs(_rodak_inc_APPEARANCE APPEARANCE)
rodak_resolve_include_dirs(_rodak_inc_FONTS FONTS)
rodak_resolve_include_dirs(_rodak_inc_MAIN MAIN)

set(CMAKE_C_STANDARD 99)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

get_filename_component(RODAKOS_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
set(LVGL_ROOT "${RODAKOS_ROOT}/managed_components/lvgl__lvgl")

if(NOT TARGET lvgl)
    set(LV_BUILD_CONF_PATH "${CMAKE_CURRENT_SOURCE_DIR}/lv_conf.h" CACHE FILEPATH "" FORCE)
    set(CONFIG_LV_BUILD_DEMOS OFF CACHE BOOL "" FORCE)
    set(CONFIG_LV_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
    set(CONFIG_LV_USE_THORVG_INTERNAL OFF CACHE BOOL "" FORCE)
    add_subdirectory("${LVGL_ROOT}" "${CMAKE_CURRENT_BINARY_DIR}/lvgl")
endif()
if(NOT TARGET rodakos_task_retirement_host)
    set(RODAK_TASK_RETIREMENT_BUILD_TESTS OFF)
    add_subdirectory("${RODAKOS_ROOT}/tests/task_retirement" "${CMAKE_CURRENT_BINARY_DIR}/task-retirement")
endif()

add_executable(rodakos_home_ui_tests
    test_main.cc
    home_ui_test.cc
    boot_animation_test.cc
    lvgl_creation_failures.cc
    remote_text_input_test.cc
    display_capture_test.cc
    icon_font_test.cc
    jpeg_allocator_host.cc
    fakes/test_fonts.cc
    "${_rodak_src_1_rodakos_icons_20_4}"
    "${_rodak_src_2_rodakos_icons_30_4}"
    "${_rodak_src_3_home_app}"
    "${_rodak_src_4_home_collection_modal}"
    "${_rodak_src_5_home_arrange_controller}"
    "${_rodak_src_6_home_layout_model}"
    "${_rodak_src_7_home_layout_codec}"
    "${_rodak_src_8_home_layout_store}"
    "${_rodak_src_9_phone_app_registry}"
    "${_rodak_src_21_phone_widget_registry}"
    "${_rodak_src_10_phone_components}"
    "${_rodak_src_11_boot_animation}"
    "${_rodak_src_12_phone_theme}"
    "${_rodak_src_13_phone_ui}"
    "${_rodak_src_14_rodakos_layout}"
    "${_rodak_src_15_rodakos_theme}"
    "${_rodak_src_16_soft_keyboard}"
    "${_rodak_src_17_display_service}"
    "${_rodak_src_18_screen_jpeg_allocation}"
    "${RODAKOS_ROOT}/tests/screen_jpeg_allocator/original_allocators.cc"
    "${_rodak_src_19_rodak_appearance}"
    "${_rodak_src_20_rodak_appearance_json}"
    "${RODAKOS_ROOT}/third_party/cjson/cJSON.c"
)

target_include_directories(rodakos_home_ui_tests BEFORE PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/fakes"
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${RODAKOS_ROOT}/tests/screen_jpeg_allocator"
    "${RODAKOS_ROOT}/tests/screen_jpeg_allocator/fakes"
    ${_rodak_inc_MAIN}
    "${RODAKOS_ROOT}/third_party/cjson"
    ${_rodak_inc_FONTS}
    ${_rodak_inc_APPEARANCE}
)

target_link_libraries(rodakos_home_ui_tests PRIVATE lvgl rodakos_task_retirement_host)
foreach(symbol jpeg_calloc jpeg_calloc_inner jpeg_calloc_align jpeg_calloc_align_inner)
    target_link_options(rodakos_home_ui_tests PRIVATE "-Wl,--wrap=${symbol}")
endforeach()
target_compile_definitions(rodakos_home_ui_tests PRIVATE RODAKOS_RELEASE_TESTS=1)

if(UNIX)
    find_package(Threads REQUIRED)
    target_link_libraries(rodakos_home_ui_tests PRIVATE m Threads::Threads)
endif()

if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_definitions(rodakos_home_ui_tests PRIVATE RODAKOS_TEST_LVGL_WRAPPERS=1)
    target_link_options(rodakos_home_ui_tests PRIVATE
        "-Wl,--wrap=lv_obj_create"
        "-Wl,--wrap=lv_image_create"
        "-Wl,--wrap=lv_timer_create"
    )
endif()

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(rodakos_home_ui_tests PRIVATE
        -Wall
        -Wextra
        -Wpedantic
    )
endif()

add_test(NAME rodakos_home_ui COMMAND rodakos_home_ui_tests)

# ---- Stage B UI font leaves ----------------------------------------------------------------------
# PASS_REGULAR_EXPRESSION alone ignores the exit code, so a sanitizer abort or leak report after a
# success marker would pass. Every font test runs through this wrapper instead: a positive case needs
# exit 0 and its marker, a negative case a nonzero exit and its diagnostic. Whitespace runs in the
# output fold to one space, so the expected text uses plain spaces.
set(_rodak_run_expect "${CMAKE_CURRENT_BINARY_DIR}/rodak_run_expect.cmake")
file(WRITE "${_rodak_run_expect}" [=[
cmake_minimum_required(VERSION 3.16)
if(NOT EXPECT_EXIT MATCHES "^(zero|nonzero)$" OR "${EXPECT_OUTPUT}" STREQUAL "")
    message(FATAL_ERROR "rodak_run_expect needs EXPECT_EXIT=zero|nonzero and a nonempty EXPECT_OUTPUT")
endif()
set(_command "")
set(_after FALSE)
math(EXPR _last "${CMAKE_ARGC} - 1")
foreach(_at RANGE ${_last})
    if(_after)
        list(APPEND _command "${CMAKE_ARGV${_at}}")
    elseif(CMAKE_ARGV${_at} STREQUAL "--")
        set(_after TRUE)
    endif()
endforeach()
if(NOT _command)
    message(FATAL_ERROR "rodak_run_expect has no command after --")
endif()
execute_process(COMMAND ${_command} RESULT_VARIABLE _result OUTPUT_VARIABLE _out ERROR_VARIABLE _out)
string(REGEX REPLACE "[ \t\r\n]+" " " _flat " ${_out} ")
if(EXPECT_EXIT STREQUAL "zero" AND NOT "${_result}" STREQUAL "0")
    message(FATAL_ERROR "expected exit code 0, got ${_result}\n${_out}")
endif()
if(EXPECT_EXIT STREQUAL "nonzero" AND ("${_result}" STREQUAL "0" OR "${_result}" STREQUAL ""))
    message(FATAL_ERROR "expected a nonzero exit code, got '${_result}'\n${_out}")
endif()
if(NOT _flat MATCHES "${EXPECT_OUTPUT}")
    message(FATAL_ERROR "output does not match '${EXPECT_OUTPUT}' (exit ${_result})\n${_out}")
endif()
message(STATUS "RODAK_RUN_EXPECT_OK exit=${_result}")
]=])
function(rodak_add_expect_test name exit_mode expect)
    add_test(NAME ${name}
        COMMAND "${CMAKE_COMMAND}" "-DEXPECT_EXIT=${exit_mode}" "-DEXPECT_OUTPUT=${expect}"
                -P "${_rodak_run_expect}" -- ${ARGN})
endfunction()
# Self-checks: a success marker with a nonzero exit fails the positive wrapper with its exit diagnostic.
set(_rodak_marker_then_fail "${CMAKE_CURRENT_BINARY_DIR}/rodak_marker_then_fail.cmake")
file(WRITE "${_rodak_marker_then_fail}" [=[
message(STATUS "5 tests, 0 failures")
message(FATAL_ERROR "sanitizer report after the marker")
]=])
rodak_add_expect_test(rodak_run_expect_rejects_marker_with_nonzero_exit nonzero
    " expected exit code 0, got [1-9][0-9]* "
    "${CMAKE_COMMAND}" "-DEXPECT_EXIT=zero" "-DEXPECT_OUTPUT= 5 tests, 0 failures "
    -P "${_rodak_run_expect}" -- "${CMAKE_COMMAND}" -P "${_rodak_marker_then_fail}")
rodak_add_expect_test(rodak_run_expect_accepts_failure_with_diagnostic zero
    " RODAK_RUN_EXPECT_OK exit=[1-9][0-9]* "
    "${CMAKE_COMMAND}" "-DEXPECT_EXIT=nonzero" "-DEXPECT_OUTPUT= sanitizer report after the marker "
    -P "${_rodak_run_expect}" -- "${CMAKE_COMMAND}" -P "${_rodak_marker_then_fail}")
# rodakos_modules/rodakos_fonts/CMakeLists.txt runs unmodified in script mode for both IDF passes.
# The early-expansion pass has no Kconfig values yet, so it registers every font with fixed
# PRIV_REQUIRES; the configured pass registers only the fonts whose leaves resolved on.
rodak_resolve_component_dir(_rodak_fonts_dir rodakos_fonts)
set(_rodak_font_reg_script "${CMAKE_CURRENT_BINARY_DIR}/rodakos_fonts_registration.cmake")
file(WRITE "${_rodak_font_reg_script}" [=[
cmake_minimum_required(VERSION 3.16)
set(_unit_cjk src/font_puhui_16_4.c)
set(_unit_lunar src/font_puhui_lunar_12_4.c)
set(_unit_icons20 src/rodakos_icons_20_4.c)
set(_unit_icons30 src/rodakos_icons_30_4.c)
set(_unit_logo src/font_edix_36_4.c)
macro(idf_component_register)
    cmake_parse_arguments(_reg "" "" "SRCS;INCLUDE_DIRS;REQUIRES;PRIV_REQUIRES" ${ARGN})
    set(_got_srcs ${_reg_SRCS})
    set(_got_requires ${_reg_REQUIRES})
    set(_got_priv ${_reg_PRIV_REQUIRES})
    set(_got_registered TRUE)
    set(COMPONENT_LIB __idf_rodakos_fonts)
endmacro()
function(target_compile_definitions)
endfunction()
function(expect_same label actual expected)
    list(SORT actual)
    list(SORT expected)
    if(NOT "${actual}" STREQUAL "${expected}")
        message(FATAL_ERROR "${label} mismatch\n  actual:   ${actual}\n  expected: ${expected}")
    endif()
endfunction()
# CONFIGS is "CJK=y,LUNAR=,BOOT_LOGO=y": "" is the kconfgen form of a present bool n, and a leaf
# left out is a symbol absent from the resolved sdkconfig.
string(REPLACE "," ";" CONFIGS "${CONFIGS}")
string(REPLACE "," ";" EXPECT "${EXPECT}")
foreach(_pair IN LISTS CONFIGS)
    if(_pair STREQUAL "")
        continue()
    endif()
    string(REPLACE "=" ";" _kv "${_pair}")
    list(GET _kv 0 _name)
    list(LENGTH _kv _len)
    set(_value "")
    if(_len GREATER 1)
        list(GET _kv 1 _value)
    endif()
    set(CONFIG_RODAKOS_UI_${_name}_FONT "${_value}")
endforeach()
set(CMAKE_BUILD_EARLY_EXPANSION ${EARLY})
set(_got_registered FALSE)
include("${COMPONENT}/CMakeLists.txt")
if(NOT _got_registered)
    message(FATAL_ERROR "component did not call idf_component_register")
endif()
if(EXPECT STREQUAL "")
    message(FATAL_ERROR "a registered pass needs a nonempty source expectation")
endif()
set(_expect "")
if(NOT EXPECT STREQUAL "NONE")
    foreach(_key IN LISTS EXPECT)
        list(APPEND _expect "${_unit_${_key}}")
    endforeach()
endif()
expect_same("SRCS" "${_got_srcs}" "${_expect}")
expect_same("REQUIRES" "${_got_requires}" "lvgl")
expect_same("PRIV_REQUIRES" "${_got_priv}" "")
foreach(_src IN LISTS _got_srcs)
    if(NOT EXISTS "${COMPONENT}/${_src}")
        message(FATAL_ERROR "registered source does not exist: ${_src}")
    endif()
endforeach()
message(STATUS "RODAK_FONT_REGISTRATION_OK")
]=])
# A trailing diagnostic makes the case negative: it must exit nonzero with that message.
function(rodak_add_font_registration_test name early configs expect)
    if(ARGN)
        set(_exit nonzero)
        set(_pass "${ARGN}")
    else()
        set(_exit zero)
        set(_pass " RODAK_FONT_REGISTRATION_OK ")
    endif()
    rodak_add_expect_test(rodakos_font_registration_${name} ${_exit} "${_pass}"
        "${CMAKE_COMMAND}" "-DCOMPONENT=${_rodak_fonts_dir}" "-DEARLY=${early}"
        "-DCONFIGS=${configs}" "-DEXPECT=${expect}" -P "${_rodak_font_reg_script}")
endfunction()
set(_rodak_fonts_full "cjk,lunar,icons20,icons30,logo")
rodak_add_font_registration_test(early_no_config 1 "" "${_rodak_fonts_full}")
rodak_add_font_registration_test(early_ignores_off 1 "CJK=,LUNAR=,BOOT_LOGO=,ICON=,LARGE_ICON=" "${_rodak_fonts_full}")
rodak_add_font_registration_test(all_on 0 "CJK=y,LUNAR=y,BOOT_LOGO=y,ICON=y,LARGE_ICON=y" "${_rodak_fonts_full}")
rodak_add_font_registration_test(env 0 "CJK=,LUNAR=,BOOT_LOGO=,ICON=,LARGE_ICON=" "NONE")
rodak_add_font_registration_test(icons_only 0 "CJK=,LUNAR=,BOOT_LOGO=,ICON=y,LARGE_ICON=y" "icons20,icons30")
rodak_add_font_registration_test(icon20_only 0 "CJK=,LUNAR=,BOOT_LOGO=,ICON=y,LARGE_ICON=" "icons20")
rodak_add_font_registration_test(icon30_only 0 "CJK=,LUNAR=,BOOT_LOGO=,ICON=,LARGE_ICON=y" "icons30")
rodak_add_font_registration_test(cjk_off 0 "CJK=,LUNAR=y,BOOT_LOGO=y,ICON=y,LARGE_ICON=y" "lunar,icons20,icons30,logo")
rodak_add_font_registration_test(lunar_off 0 "CJK=y,LUNAR=,BOOT_LOGO=y,ICON=y,LARGE_ICON=y" "cjk,icons20,icons30,logo")
rodak_add_font_registration_test(logo_off 0 "CJK=y,LUNAR=y,BOOT_LOGO=,ICON=y,LARGE_ICON=y" "cjk,lunar,icons20,icons30")
rodak_add_font_registration_test(cjk_only 0 "CJK=y,LUNAR=,BOOT_LOGO=,ICON=y,LARGE_ICON=y" "cjk,icons20,icons30")
rodak_add_font_registration_test(lunar_only 0 "CJK=,LUNAR=y,BOOT_LOGO=,ICON=y,LARGE_ICON=y" "lunar,icons20,icons30")
rodak_add_font_registration_test(logo_only 0 "CJK=,LUNAR=,BOOT_LOGO=y,ICON=y,LARGE_ICON=y" "icons20,icons30,logo")
# A configured pass that lacks a leaf has not resolved rodakos_ui's Kconfig: never "disabled".
foreach(_missing CJK LUNAR BOOT_LOGO ICON LARGE_ICON)
    set(_configs "")
    foreach(_leaf CJK LUNAR BOOT_LOGO ICON LARGE_ICON)
        if(NOT _leaf STREQUAL _missing)
            string(APPEND _configs "${_leaf}=y,")
        endif()
    endforeach()
    string(TOLOWER "${_missing}" _missing_name)
    rodak_add_font_registration_test(missing_${_missing_name} 0 "${_configs}" ""
        "CONFIG_RODAKOS_UI_${_missing}_FONT is missing from the resolved sdkconfig")
endforeach()

# Production PhoneFontsInit, Calendar and BootAnimation per resolved font recipe. A strict variant
# reads a generated sdkconfig.h as ESP-IDF writes it (a disabled bool is absent, never 0); a host
# variant has no sdkconfig.h and keeps the standalone defaults. Every font links from one static
# archive, so the link map shows exactly which font units the production sources reference.
rodak_resolve_source(_rodak_src_phone_fonts "main/phone_ui/phone_fonts.cc")
rodak_resolve_source(_rodak_src_calendar_app "main/apps/calendar/calendar_app.cc")
rodak_resolve_source(_rodak_src_lunar_calendar "main/phone_os/lunar_calendar.cc")
rodak_resolve_source(_rodak_src_font_cjk "components/rodakos_fonts/src/font_puhui_16_4.c")
rodak_resolve_source(_rodak_src_font_lunar "components/rodakos_fonts/src/font_puhui_lunar_12_4.c")
rodak_resolve_source(_rodak_src_font_logo "components/rodakos_fonts/src/font_edix_36_4.c")
add_library(rodakos_font_variant_fonts STATIC
    "${_rodak_src_font_cjk}"
    "${_rodak_src_font_lunar}"
    "${_rodak_src_1_rodakos_icons_20_4}"
    "${_rodak_src_2_rodakos_icons_30_4}"
    "${_rodak_src_font_logo}"
)
target_link_libraries(rodakos_font_variant_fonts PRIVATE lvgl)
target_include_directories(rodakos_font_variant_fonts PRIVATE ${_rodak_inc_FONTS})
# The Calendar clock and navigation fakes come before the Home ones, and the production
# phone_fonts.h declarations (themes_ui) before the Home Montserrat-only fake.
set(_rodak_font_variant_includes
    "${RODAKOS_ROOT}/tests/calendar_ui/fakes"
    "${RODAKOS_ROOT}/tests/themes_ui/fakes"
    "${CMAKE_CURRENT_SOURCE_DIR}/fakes"
    "${CMAKE_CURRENT_SOURCE_DIR}"
    ${_rodak_inc_MAIN}
    "${RODAKOS_ROOT}/third_party/cjson"
    ${_rodak_inc_FONTS}
    ${_rodak_inc_APPEARANCE}
)
# None of these units reads sdkconfig.h, so every variant shares them.
add_library(rodakos_font_variant_common OBJECT
    test_main.cc
    "${_rodak_src_lunar_calendar}"
    "${_rodak_src_9_phone_app_registry}"
    "${_rodak_src_10_phone_components}"
    "${_rodak_src_11_boot_animation}"
    "${_rodak_src_12_phone_theme}"
    "${_rodak_src_13_phone_ui}"
    "${_rodak_src_15_rodakos_theme}"
    "${_rodak_src_19_rodak_appearance}"
    "${_rodak_src_20_rodak_appearance_json}"
    "${RODAKOS_ROOT}/third_party/cjson/cJSON.c"
)
target_include_directories(rodakos_font_variant_common BEFORE PRIVATE ${_rodak_font_variant_includes})
target_compile_definitions(rodakos_font_variant_common PRIVATE LV_LVGL_H_INCLUDE_SIMPLE)
target_link_libraries(rodakos_font_variant_common PRIVATE lvgl)

# CTest splits a ;-list argument into separate words and cmake -P ignores the strays, so PRESENT and
# ABSENT travel as single comma-delimited values and must partition the five font units exactly.
set(_rodak_font_map_check "${CMAKE_CURRENT_BINARY_DIR}/rodakos_font_link_map_check.cmake")
file(WRITE "${_rodak_font_map_check}" [=[
cmake_minimum_required(VERSION 3.16)
set(_units rodakos_icons_20_4 rodakos_icons_30_4 font_puhui_16_4 font_puhui_lunar_12_4 font_edix_36_4)
math(EXPR _last "${CMAKE_ARGC} - 1")
set(_script_next FALSE)
foreach(_at RANGE 1 ${_last})
    set(_arg "${CMAKE_ARGV${_at}}")
    if(_script_next)
        set(_script_next FALSE)
    elseif(_arg STREQUAL "-P")
        set(_script_next TRUE)
    elseif(NOT _arg MATCHES "^-D(MAP|PRESENT|ABSENT)=")
        message(FATAL_ERROR "the link map check got the unexpected argument '${_arg}': pass PRESENT and ABSENT as single comma-delimited values")
    endif()
endforeach()
if("${PRESENT}" STREQUAL "" OR NOT EXISTS "${MAP}")
    message(FATAL_ERROR "the link map check needs an existing map and a nonempty PRESENT list")
endif()
if(NOT DEFINED ABSENT)
    message(FATAL_ERROR "the link map check needs an ABSENT list, even an empty one")
endif()
if("${PRESENT}" STREQUAL "NONE")
    set(_PRESENT "")
else()
    string(REPLACE "," ";" _PRESENT "${PRESENT}")
endif()
string(REPLACE "," ";" _ABSENT "${ABSENT}")
set(_seen_PRESENT "")
set(_seen_ABSENT "")
foreach(_kind PRESENT ABSENT)
    foreach(_unit IN LISTS _${_kind})
        if("${_unit}" STREQUAL "")
            message(FATAL_ERROR "${_kind} has an empty entry: '${${_kind}}'")
        endif()
        if(NOT _unit IN_LIST _units)
            message(FATAL_ERROR "${_kind} names the unknown font unit '${_unit}'")
        endif()
        if(_unit IN_LIST _seen_${_kind})
            message(FATAL_ERROR "${_unit} is listed twice in ${_kind}")
        endif()
        if(_unit IN_LIST _seen_PRESENT OR _unit IN_LIST _seen_ABSENT)
            message(FATAL_ERROR "${_unit} is in both PRESENT and ABSENT")
        endif()
        list(APPEND _seen_${_kind} "${_unit}")
    endforeach()
endforeach()
foreach(_unit IN LISTS _units)
    if(NOT _unit IN_LIST _seen_PRESENT AND NOT _unit IN_LIST _seen_ABSENT)
        message(FATAL_ERROR "${_unit} is in neither PRESENT nor ABSENT")
    endif()
endforeach()
file(READ "${MAP}" _map)
foreach(_unit IN LISTS _PRESENT)
    string(FIND "${_map}" "${_unit}.c.o" _at)
    if(_at EQUAL -1)
        message(FATAL_ERROR "${_unit} was expected in the link but is absent from ${MAP}")
    endif()
endforeach()
foreach(_unit IN LISTS _ABSENT)
    string(FIND "${_map}" "${_unit}.c.o" _at)
    if(NOT _at EQUAL -1)
        message(FATAL_ERROR "${_unit} is linked although its font leaf resolved off (${MAP})")
    endif()
endforeach()
message(STATUS "RODAK_FONT_LINK_MAP_OK PRESENT=${PRESENT} ABSENT=${ABSENT}")
]=])
function(rodak_add_font_map_check_test name map present absent exit_mode expect)
    rodak_add_expect_test(rodakos_font_link_map_check_${name} ${exit_mode} "${expect}"
        "${CMAKE_COMMAND}" "-DMAP=${map}" "-DPRESENT=${present}" "-DABSENT=${absent}"
        -P "${_rodak_font_map_check}")
endfunction()
# Mutations through the same wrapper and checker. The fixture maps name archive members the way GNU
# ld does; "full" links all five units and "early" only the two that every recipe keeps.
set(_rodak_fixture_full "${CMAKE_CURRENT_BINARY_DIR}/font_link_map_fixture_full.map")
set(_rodak_fixture_early "${CMAKE_CURRENT_BINARY_DIR}/font_link_map_fixture_early.map")
set(_rodak_fixture_map "")
foreach(_unit rodakos_icons_20_4 font_puhui_16_4 rodakos_icons_30_4 font_puhui_lunar_12_4 font_edix_36_4)
    string(APPEND _rodak_fixture_map
        "librodakos_font_variant_fonts.a(${_unit}.c.o)\n .rodata.${_unit} 0x0 0x10 librodakos_font_variant_fonts.a(${_unit}.c.o)\n")
    if(_unit STREQUAL "font_puhui_16_4")
        file(WRITE "${_rodak_fixture_early}" "${_rodak_fixture_map}")
    endif()
endforeach()
file(WRITE "${_rodak_fixture_full}" "${_rodak_fixture_map}")
# No production variant links every unit except CJK, so a relocatable link of the shared font archive
# gives the leak cases a real map where the leaked unit is the last ABSENT item scanned.
set(_rodak_fixture_no_cjk "${CMAKE_CURRENT_BINARY_DIR}/font_link_map_fixture_no_cjk.map")
add_custom_command(OUTPUT "${_rodak_fixture_no_cjk}"
    COMMAND "${CMAKE_LINKER}" -r "-Map=${_rodak_fixture_no_cjk}"
            -u rodakos_icons_20_4 -u rodakos_icons_30_4 -u font_puhui_lunar_12_4 -u font_edix_36_4
            -o "${CMAKE_CURRENT_BINARY_DIR}/font_link_map_fixture_no_cjk.o"
            "$<TARGET_FILE:rodakos_font_variant_fonts>"
    DEPENDS rodakos_font_variant_fonts
    VERBATIM)
add_custom_target(rodakos_font_link_map_fixture_no_cjk ALL DEPENDS "${_rodak_fixture_no_cjk}")
set(_i20 rodakos_icons_20_4)
set(_i30 rodakos_icons_30_4)
set(_cjk font_puhui_16_4)
set(_lun font_puhui_lunar_12_4)
set(_edx font_edix_36_4)
rodak_add_font_map_check_test(accepts_empty_absent "${_rodak_fixture_full}"
    "${_i20},${_i30},${_cjk},${_lun},${_edx}" "" zero
    " RODAK_FONT_LINK_MAP_OK PRESENT=${_i20},${_i30},${_cjk},${_lun},${_edx} ABSENT= ")
rodak_add_font_map_check_test(accepts_late_absent "${_rodak_fixture_early}"
    "${_i20},${_cjk}" "${_i30},${_lun},${_edx}" zero
    " RODAK_FONT_LINK_MAP_OK PRESENT=${_i20},${_cjk} ABSENT=${_i30},${_lun},${_edx} ")
foreach(_late i30 lun edx)
    set(_others "")
    set(_other_late "")
    foreach(_unit i20 i30 cjk lun edx)
        if(NOT _unit STREQUAL _late)
            list(APPEND _others "${_${_unit}}")
            if(_unit MATCHES "^(i30|lun|edx)$")
                list(APPEND _other_late "${_${_unit}}")
            endif()
        endif()
    endforeach()
    string(REPLACE ";" "," _others "${_others}")
    string(REPLACE ";" "," _other_late "${_other_late}")
    rodak_add_font_map_check_test(rejects_omitted_${_late} "${_rodak_fixture_full}" "${_others}" "" nonzero
        " ${_${_late}} is in neither PRESENT nor ABSENT ")
    # The target is the last item scanned, so a check that stops after the first item misses it.
    rodak_add_font_map_check_test(rejects_unlinked_${_late} "${_rodak_fixture_early}"
        "${_i20},${_cjk},${_${_late}}" "${_other_late}" nonzero
        " ${_${_late}} was expected in the link but is absent from ")
    rodak_add_font_map_check_test(rejects_leaked_${_late} "${_rodak_fixture_no_cjk}"
        "${_i20},${_other_late}" "${_cjk},${_${_late}}"
        nonzero " ${_${_late}} is linked although its font leaf resolved off ")
endforeach()
rodak_add_font_map_check_test(rejects_duplicate_present "${_rodak_fixture_full}"
    "${_i20},${_i30},${_cjk},${_lun},${_edx},${_i30}" "" nonzero " ${_i30} is listed twice in PRESENT ")
rodak_add_font_map_check_test(rejects_duplicate_absent "${_rodak_fixture_early}"
    "${_i20},${_cjk}" "${_i30},${_lun},${_edx},${_lun}" nonzero " ${_lun} is listed twice in ABSENT ")
rodak_add_font_map_check_test(rejects_overlap "${_rodak_fixture_full}"
    "${_i20},${_i30},${_cjk},${_lun},${_edx}" "${_edx}" nonzero " ${_edx} is in both PRESENT and ABSENT ")
rodak_add_font_map_check_test(rejects_unknown_unit "${_rodak_fixture_full}"
    "${_i20},${_i30},${_cjk},${_lun},${_edx},rodakos_icons_40_4" "" nonzero
    " PRESENT names the unknown font unit 'rodakos_icons_40_4' ")
rodak_add_font_map_check_test(rejects_empty_entry "${_rodak_fixture_early}"
    "${_i20},,${_cjk}" "${_i30},${_lun},${_edx}" nonzero " PRESENT has an empty entry: '${_i20},,${_cjk}' ")
rodak_add_font_map_check_test(rejects_empty_present "${_rodak_fixture_full}" "" "${_i20}" nonzero
    " needs an existing map and a nonempty PRESENT list ")
# The pre-fix ;-list forwarding: CTest splits it and the strays must fail instead of being dropped.
rodak_add_expect_test(rodakos_font_link_map_check_rejects_semicolon_list nonzero
    " the link map check got the unexpected argument '${_i30}': pass PRESENT and ABSENT as single comma-delimited values "
    "${CMAKE_COMMAND}" "-DMAP=${_rodak_fixture_full}" "-DPRESENT=${_i20};${_i30};${_cjk};${_lun};${_edx}"
    "-DABSENT=" -P "${_rodak_font_map_check}")
rodak_add_expect_test(rodakos_font_link_map_check_rejects_missing_absent nonzero
    " the link map check needs an ABSENT list, even an empty one "
    "${CMAKE_COMMAND}" "-DMAP=${_rodak_fixture_full}" "-DPRESENT=${_i20},${_i30},${_cjk},${_lun},${_edx}"
    -P "${_rodak_font_map_check}")

# name|mode|CJK LUNAR BOOT_LOGO ICON LARGE_ICON. "strict" writes sdkconfig.h with the enabled
# leaves only; "host" has no sdkconfig.h and passes a leaf as -DCONFIG_*=0 only where it is off.
set(_rodak_font_variants
    "all_on|strict|1 1 1 1 1"
    "env|strict|0 0 0 0 0"
    "icons_only|strict|0 0 0 1 1"
    "icon20_only|strict|0 0 0 1 0"
    "icon30_only|strict|0 0 0 0 1"
    "cjk_only|strict|1 0 0 1 1"
    "lunar_only|strict|0 1 0 1 1"
    "logo_only|strict|0 0 1 1 1"
    "host_default|host|1 1 1 1 1"
    "host_lunar_logo_zero|host|1 0 0 1 1")
foreach(_variant IN LISTS _rodak_font_variants)
    string(REPLACE "|" ";" _parts "${_variant}")
    list(GET _parts 0 _name)
    list(GET _parts 1 _mode)
    list(GET _parts 2 _flags)
    string(REPLACE " " ";" _flags "${_flags}")
    set(_target rodakos_font_${_name}_tests)
    set(_includes "")
    set(_defs "")
    set(_header "#pragma once\n")
    set(_present "font_puhui_16_4;font_puhui_lunar_12_4;font_edix_36_4;rodakos_icons_20_4;rodakos_icons_30_4")
    set(_absent "")
    set(_index 0)
    foreach(_leaf CJK LUNAR BOOT_LOGO ICON LARGE_ICON)
        list(GET _flags ${_index} _on)
        list(GET _present ${_index} _unit)
        list(APPEND _defs RODAK_FONT_EXPECT_${_leaf}=${_on})
        if(_on)
            string(APPEND _header "#define CONFIG_RODAKOS_UI_${_leaf}_FONT 1\n")
        else()
            list(APPEND _absent "${_unit}")
            if(_mode STREQUAL "host")
                list(APPEND _defs CONFIG_RODAKOS_UI_${_leaf}_FONT=0)
            endif()
        endif()
        math(EXPR _index "${_index} + 1")
    endforeach()
    list(REMOVE_ITEM _present ${_absent})
    if(_present STREQUAL "")
        set(_present "NONE")
    else()
        string(REPLACE ";" "," _present "${_present}")
    endif()
    string(REPLACE ";" "," _absent "${_absent}")
    if(_mode STREQUAL "strict")
        file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/font_${_name}_config/sdkconfig.h" "${_header}")
        list(APPEND _includes "${CMAKE_CURRENT_BINARY_DIR}/font_${_name}_config")
    endif()

    add_executable(${_target}
        icon_font_test.cc
        "${_rodak_src_phone_fonts}"
        "${_rodak_src_calendar_app}"
        $<TARGET_OBJECTS:rodakos_font_variant_common>
    )
    target_include_directories(${_target} BEFORE PRIVATE ${_includes} ${_rodak_font_variant_includes})
    target_compile_definitions(${_target} PRIVATE LV_LVGL_H_INCLUDE_SIMPLE RODAK_FONT_VARIANT=1 ${_defs})
    target_link_libraries(${_target} PRIVATE rodakos_font_variant_fonts lvgl)
    if(UNIX)
        target_link_libraries(${_target} PRIVATE m Threads::Threads)
    endif()
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(${_target} PRIVATE $<$<COMPILE_LANGUAGE:CXX>:-Wall -Wextra -Wpedantic>)
        target_link_options(${_target} PRIVATE "-Wl,-Map=${CMAKE_CURRENT_BINARY_DIR}/${_target}.map")
        rodak_add_expect_test(rodakos_font_${_name}_link_map zero
            " RODAK_FONT_LINK_MAP_OK PRESENT=${_present} ABSENT=${_absent} "
            "${CMAKE_COMMAND}" "-DMAP=${CMAKE_CURRENT_BINARY_DIR}/${_target}.map"
            "-DPRESENT=${_present}" "-DABSENT=${_absent}" -P "${_rodak_font_map_check}")
    endif()
    # Two icon checks and the three recipe checks, all passing, and a clean (sanitizer) exit.
    rodak_add_expect_test(rodakos_font_${_name} zero " 5 tests, 0 failures " $<TARGET_FILE:${_target}>)
    set_tests_properties(rodakos_font_${_name} PROPERTIES TIMEOUT 60 ENVIRONMENT "TZ=UTC")
endforeach()
