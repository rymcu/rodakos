cmake_minimum_required(VERSION 3.20)
project(rodakos_miniapp_sandbox_tests LANGUAGES C CXX ASM)
enable_testing()

include("${CMAKE_CURRENT_SOURCE_DIR}/../../tests/cmake/rodak_sources.cmake")
rodak_resolve_source(_rodak_src_phone_app_registry "main/phone_os/phone_app_registry.cc")
rodak_resolve_source(_rodak_src_phone_app_host "main/phone_os/phone_app_host.cc")
rodak_resolve_source(_rodak_src_phone_system "main/phone_os/phone_system.cc")
rodak_resolve_source(_rodak_src_phone_navigation "main/phone_os/phone_navigation.cc")
rodak_resolve_source(_rodak_src_deferred_navigation "main/phone_os/deferred_navigation.cc")
rodak_resolve_source(_rodak_src_phone_ui "main/phone_ui/phone_ui.cc")
rodak_resolve_source(_rodak_src_phone_components "main/phone_ui/phone_components.cc")
rodak_resolve_source(_rodak_src_phone_theme "main/phone_ui/phone_theme.cc")
rodak_resolve_source(_rodak_src_rodakos_theme "main/phone_ui/rodakos_theme.cc")
rodak_resolve_include_dirs(_rodak_inc_FONTS FONTS)
rodak_resolve_include_dirs(_rodak_inc_MAIN MAIN)

set(CMAKE_C_STANDARD 99)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

get_filename_component(RODAKOS_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
set(MINIAPP_MOD_DIR "${RODAKOS_ROOT}/rodakos_modules/rodakos_miniapp")
set(WAMR_DIR "${MINIAPP_MOD_DIR}/third_party/wamr")

find_package(Python3 REQUIRED COMPONENTS Interpreter)
find_package(Threads REQUIRED)
find_library(MBEDCRYPTO_LIBRARY mbedcrypto REQUIRED)

execute_process(
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/generate_test_keys.py"
            "${CMAKE_CURRENT_BINARY_DIR}"
    RESULT_VARIABLE _keys_rc
)
if(NOT _keys_rc EQUAL 0)
    message(FATAL_ERROR "Failed to generate RSA-2048 test keys for miniapp_sandbox")
endif()

if(NOT TARGET lvgl)
    set(LV_BUILD_CONF_PATH "${RODAKOS_ROOT}/tests/home_ui/lv_conf.h" CACHE FILEPATH "" FORCE)
    set(CONFIG_LV_BUILD_DEMOS OFF CACHE BOOL "" FORCE)
    set(CONFIG_LV_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
    set(CONFIG_LV_USE_THORVG_INTERNAL OFF CACHE BOOL "" FORCE)
    add_subdirectory("${RODAKOS_ROOT}/managed_components/lvgl__lvgl" "${CMAKE_CURRENT_BINARY_DIR}/lvgl")
endif()

if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|amd64|AMD64)$")
    set(_wamr_invoke_src "${WAMR_DIR}/core/iwasm/common/arch/invokeNative_em64.s")
    set(_wamr_target_def "BUILD_TARGET_X86_64=1")
elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64)$")
    set(_wamr_invoke_src "${WAMR_DIR}/core/iwasm/common/arch/invokeNative_aarch64.s")
    set(_wamr_target_def "BUILD_TARGET_AARCH64=1")
else()
    set(_wamr_invoke_src "${WAMR_DIR}/core/iwasm/common/arch/invokeNative_general.c")
    set(_wamr_target_def "BUILD_TARGET_X86_64=1")
endif()

set(_wamr_host_srcs
    "${WAMR_DIR}/core/iwasm/interpreter/wasm_interp_classic.c"
    "${WAMR_DIR}/core/iwasm/interpreter/wasm_loader.c"
    "${WAMR_DIR}/core/iwasm/interpreter/wasm_runtime.c"
    "${WAMR_DIR}/core/iwasm/common/wasm_blocking_op.c"
    "${WAMR_DIR}/core/iwasm/common/wasm_c_api.c"
    "${WAMR_DIR}/core/iwasm/common/wasm_exec_env.c"
    "${WAMR_DIR}/core/iwasm/common/wasm_loader_common.c"
    "${WAMR_DIR}/core/iwasm/common/wasm_memory.c"
    "${WAMR_DIR}/core/iwasm/common/wasm_native.c"
    "${WAMR_DIR}/core/iwasm/common/wasm_runtime_common.c"
    "${_wamr_invoke_src}"
    "${WAMR_DIR}/core/shared/mem-alloc/mem_alloc.c"
    "${WAMR_DIR}/core/shared/mem-alloc/ems/ems_alloc.c"
    "${WAMR_DIR}/core/shared/mem-alloc/ems/ems_hmu.c"
    "${WAMR_DIR}/core/shared/mem-alloc/ems/ems_kfc.c"
    "${WAMR_DIR}/core/shared/utils/bh_assert.c"
    "${WAMR_DIR}/core/shared/utils/bh_bitmap.c"
    "${WAMR_DIR}/core/shared/utils/bh_common.c"
    "${WAMR_DIR}/core/shared/utils/bh_hashmap.c"
    "${WAMR_DIR}/core/shared/utils/bh_leb128.c"
    "${WAMR_DIR}/core/shared/utils/bh_list.c"
    "${WAMR_DIR}/core/shared/utils/bh_log.c"
    "${WAMR_DIR}/core/shared/utils/bh_queue.c"
    "${WAMR_DIR}/core/shared/utils/bh_vector.c"
    "${WAMR_DIR}/core/shared/utils/runtime_timer.c"
    "${WAMR_DIR}/core/shared/platform/common/libc-util/libc_errno.c"
    "${WAMR_DIR}/core/shared/platform/linux/platform_init.c"
    "${WAMR_DIR}/core/shared/platform/common/posix/posix_blocking_op.c"
    "${WAMR_DIR}/core/shared/platform/common/posix/posix_malloc.c"
    "${WAMR_DIR}/core/shared/platform/common/posix/posix_memmap.c"
    "${WAMR_DIR}/core/shared/platform/common/posix/posix_sleep.c"
    "${WAMR_DIR}/core/shared/platform/common/posix/posix_thread.c"
    "${WAMR_DIR}/core/shared/platform/common/posix/posix_time.c"
)

add_library(rodakos_wamr_host STATIC ${_wamr_host_srcs})
target_include_directories(rodakos_wamr_host
    PUBLIC
        "${WAMR_DIR}/core/iwasm/include"
    PRIVATE
        "${WAMR_DIR}/core"
        "${WAMR_DIR}/core/iwasm/common"
        "${WAMR_DIR}/core/iwasm/interpreter"
        "${WAMR_DIR}/core/shared/mem-alloc"
        "${WAMR_DIR}/core/shared/utils"
        "${WAMR_DIR}/core/shared/platform/include"
        "${WAMR_DIR}/core/shared/platform/common/libc-util"
        "${WAMR_DIR}/core/shared/platform/linux"
)
target_compile_definitions(rodakos_wamr_host
    PUBLIC
        WASM_MEM_ALLOC_WITH_USER_DATA=1
        WASM_MEM_ALLOC_WITH_USAGE=1
    PRIVATE
        _GNU_SOURCE=1
        BH_PLATFORM_LINUX=1
        ${_wamr_target_def}
        WASM_HAVE_MREMAP=1
        BH_MALLOC=wasm_runtime_malloc
        BH_FREE=wasm_runtime_free
        WASM_CPU_SUPPORTS_UNALIGNED_ADDR_ACCESS=0
        WASM_ENABLE_INTERP=1
        WASM_ENABLE_FAST_INTERP=0
        WASM_ENABLE_AOT=0
        WASM_ENABLE_JIT=0
        WASM_ENABLE_FAST_JIT=0
        WASM_ENABLE_LIBC_WASI=0
        WASM_ENABLE_LIBC_BUILTIN=0
        WASM_ENABLE_MULTI_MODULE=0
        WASM_ENABLE_SHARED_MEMORY=0
        WASM_ENABLE_BULK_MEMORY=1
        WASM_ENABLE_REF_TYPES=0
        WASM_ENABLE_THREAD_MGR=0
        WASM_ENABLE_INSTRUCTION_METERING=1
        WASM_DISABLE_HW_BOUND_CHECK=1
        WASM_DISABLE_STACK_HW_BOUND_CHECK=1
        WASM_DISABLE_WRITE_GS_BASE=1
        WASM_DISABLE_WAKEUP_BLOCKING_OP=1
)
target_compile_options(rodakos_wamr_host PRIVATE
    $<$<COMPILE_LANGUAGE:C>:-Wno-format -Wno-unused-parameter -Wno-sign-compare>
)

add_executable(rodakos_miniapp_sandbox_tests
    miniapp_sandbox_test.cc
    "${RODAKOS_ROOT}/tests/home_ui/test_main.cc"
    "${RODAKOS_ROOT}/tests/home_ui/fakes/test_fonts.cc"
    "${MINIAPP_MOD_DIR}/miniapp/miniapp_quota_ledger.cc"
    "${MINIAPP_MOD_DIR}/miniapp/miniapp_package.cc"
    "${MINIAPP_MOD_DIR}/miniapp/miniapp_wasm_validator.cc"
    "${MINIAPP_MOD_DIR}/miniapp/miniapp_capability_broker.cc"
    "${MINIAPP_MOD_DIR}/miniapp/miniapp_sandbox.cc"
    "${MINIAPP_MOD_DIR}/miniapp/miniapp_phone_app.cc"
    "${_rodak_src_phone_app_registry}"
    "${_rodak_src_phone_app_host}"
    "${_rodak_src_phone_system}"
    "${_rodak_src_phone_navigation}"
    "${_rodak_src_deferred_navigation}"
    "${_rodak_src_phone_ui}"
    "${_rodak_src_phone_components}"
    "${_rodak_src_phone_theme}"
    "${_rodak_src_rodakos_theme}"
    "${RODAKOS_ROOT}/third_party/cjson/cJSON.c"
)

target_include_directories(rodakos_miniapp_sandbox_tests BEFORE PRIVATE
    "${CMAKE_CURRENT_BINARY_DIR}"
    "${RODAKOS_ROOT}/tests/navigation_ui/fakes"
    "${RODAKOS_ROOT}/tests/camera_ui/fakes"
    "${RODAKOS_ROOT}/tests/home_ui/fakes"
    "${RODAKOS_ROOT}/tests/home_ui"
    "${MINIAPP_MOD_DIR}"
    "${RODAKOS_ROOT}/components/rodak_ota_state/include"
    "${RODAKOS_ROOT}/third_party/cjson"
    ${_rodak_inc_MAIN}
    ${_rodak_inc_FONTS}
)

target_compile_definitions(rodakos_miniapp_sandbox_tests PRIVATE
    RODAKOS_MINIAPP_ENABLED=1
    RODAKOS_MINIAPP_API_JSON_PATH="${MINIAPP_MOD_DIR}/api.json"
)
target_compile_options(rodakos_miniapp_sandbox_tests PRIVATE
    $<$<COMPILE_LANGUAGE:CXX>:-Wall -Wextra -Wpedantic>
)
target_link_libraries(rodakos_miniapp_sandbox_tests PRIVATE
    rodakos_wamr_host
    lvgl
    "${MBEDCRYPTO_LIBRARY}"
    Threads::Threads
    m
)

add_test(NAME rodakos_miniapp_sandbox COMMAND rodakos_miniapp_sandbox_tests)
set_tests_properties(rodakos_miniapp_sandbox PROPERTIES TIMEOUT 90)
