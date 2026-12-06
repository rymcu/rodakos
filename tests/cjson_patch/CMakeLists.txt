cmake_minimum_required(VERSION 3.20)
project(rodakos_cjson_patch_tests LANGUAGES C CXX)
enable_testing()
find_package(Threads REQUIRED)
find_package(Python3 REQUIRED COMPONENTS Interpreter)
get_filename_component(RODAKOS_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
set(cjson_component "${RODAKOS_ROOT}/managed_components/espressif__cjson")
set(cjson_upstream "${cjson_component}/cJSON/cJSON.c")

# The unmodified upstream source is compiled under an upstream_ prefix as the semantic and race
# reference, so the controls run against the real original code rather than a hand-made mutant.
file(READ "${cjson_component}/cJSON/cJSON.h" cjson_header)
string(REGEX MATCHALL "CJSON_PUBLIC\\([^)]*\\)[ \t]*cJSON_[A-Za-z_]+" cjson_public "${cjson_header}")
set(prefix_header "/* Generated: upstream_ prefix for the unmodified cJSON reference. */\n")
foreach(declaration IN LISTS cjson_public)
    string(REGEX REPLACE ".*(cJSON_[A-Za-z_]+)$" "\\1" symbol "${declaration}")
    string(APPEND prefix_header "#define ${symbol} upstream_${symbol}\n")
endforeach()
string(APPEND prefix_header "#define cJSON_Duplicate_rec upstream_cJSON_Duplicate_rec\n")
set(reference_dir "${CMAKE_CURRENT_BINARY_DIR}/upstream_reference")
file(WRITE "${reference_dir}/upstream_cjson.c"
    "${prefix_header}#include \"${cjson_upstream}\"\n")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${cjson_component}/cJSON/cJSON.h")

add_executable(rodakos_cjson_patch_tests
    cjson_patch_test.cc
    "${cjson_upstream}"
    "${reference_dir}/upstream_cjson.c")
set_source_files_properties("${reference_dir}/upstream_cjson.c" PROPERTIES
    INCLUDE_DIRECTORIES "${cjson_component}/cJSON" OBJECT_DEPENDS "${cjson_upstream}")
include("${RODAKOS_ROOT}/cmake/cjson_patch.cmake")
rodak_apply_cjson_patch(rodakos_cjson_patch_tests "${cjson_component}" "${RODAKOS_ROOT}" "${Python3_EXECUTABLE}"
    VENDORED "${RODAKOS_ROOT}/tests/app_model/third_party/cjson/cJSON.c")
target_include_directories(rodakos_cjson_patch_tests PRIVATE "${RODAKOS_ROOT}/tests/app_model")
target_compile_features(rodakos_cjson_patch_tests PRIVATE cxx_std_17)
target_link_libraries(rodakos_cjson_patch_tests PRIVATE Threads::Threads)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(rodakos_cjson_patch_tests PRIVATE
        $<$<COMPILE_LANGUAGE:CXX>:-Wall -Wextra -Werror>)
endif()
add_test(NAME rodakos_cjson_patch COMMAND rodakos_cjson_patch_tests)
set_tests_properties(rodakos_cjson_patch PROPERTIES TIMEOUT 120)

# Negative control: the same stress on the unmodified upstream parser must report the
# global_error write/write race. Only a TSan build can observe it.
if(CMAKE_CXX_FLAGS MATCHES "-fsanitize=thread")
    add_test(NAME rodakos_cjson_upstream_race_negative
        COMMAND rodakos_cjson_patch_tests --upstream-race)
    set_tests_properties(rodakos_cjson_upstream_race_negative PROPERTIES TIMEOUT 120
        PASS_REGULAR_EXPRESSION
        "WARNING: ThreadSanitizer: data race.*Write of size [0-9]+.*upstream_cJSON_ParseWithLengthOpts [^\n]*espressif__cjson/cJSON/cJSON.c:(1153|1154|1220).*Previous write of size [0-9]+.*upstream_cJSON_ParseWithLengthOpts [^\n]*espressif__cjson/cJSON/cJSON.c:(1153|1154|1220).*Location is global 'global_error'")
endif()
