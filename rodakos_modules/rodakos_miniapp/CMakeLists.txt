idf_build_get_property(_rodak_miniapp_features RODAKOS_FEATURES_CSV)
if(NOT _rodak_miniapp_features)
    message(FATAL_ERROR "rodakos_miniapp needs the RODAKOS_FEATURES_CSV build property")
endif()
string(REPLACE "," ";" _rodak_miniapp_features "${_rodak_miniapp_features}")
if(NOT "ui" IN_LIST _rodak_miniapp_features OR NOT "apps" IN_LIST _rodak_miniapp_features)
    message(FATAL_ERROR "rodakos_miniapp requires the 'ui' and 'apps' Stage A features")
endif()

set(_rodak_miniapp_requires
    rodakos_core
    rodakos_cloud
    rodak_ota_state
    rodakos_ui
    rodakos_apps
    lvgl
    mbedtls
    cjson
    esp_timer
)

set(_rodak_psram_targets esp32 esp32s2 esp32s3 esp32p4)
if(NOT DEFINED IDF_TARGET OR IDF_TARGET STREQUAL "" OR IDF_TARGET IN_LIST _rodak_psram_targets)
    list(APPEND _rodak_miniapp_requires esp_psram)
endif()

set(_rodak_xtensa_targets esp32 esp32s2 esp32s3)
if(NOT DEFINED IDF_TARGET OR IDF_TARGET STREQUAL "" OR IDF_TARGET IN_LIST _rodak_xtensa_targets)
    set(_rodak_wamr_invoke_src "third_party/wamr/core/iwasm/common/arch/invokeNative_xtensa.s")
    set(_rodak_wamr_arch_def "BUILD_TARGET_XTENSA=1")
else()
    set(_rodak_wamr_invoke_src "third_party/wamr/core/iwasm/common/arch/invokeNative_riscv.S")
    if(IDF_TARGET STREQUAL "esp32p4")
        set(_rodak_wamr_arch_def "BUILD_TARGET_RISCV32_ILP32F=1")
    else()
        set(_rodak_wamr_arch_def "BUILD_TARGET_RISCV32_ILP32=1")
    endif()
endif()

set(_rodak_wamr_srcs
    "third_party/wamr/core/iwasm/interpreter/wasm_interp_classic.c"
    "third_party/wamr/core/iwasm/interpreter/wasm_loader.c"
    "third_party/wamr/core/iwasm/interpreter/wasm_runtime.c"
    "third_party/wamr/core/iwasm/common/wasm_blocking_op.c"
    "third_party/wamr/core/iwasm/common/wasm_c_api.c"
    "third_party/wamr/core/iwasm/common/wasm_exec_env.c"
    "third_party/wamr/core/iwasm/common/wasm_loader_common.c"
    "third_party/wamr/core/iwasm/common/wasm_memory.c"
    "third_party/wamr/core/iwasm/common/wasm_native.c"
    "third_party/wamr/core/iwasm/common/wasm_runtime_common.c"
    "${_rodak_wamr_invoke_src}"
    "third_party/wamr/core/shared/mem-alloc/mem_alloc.c"
    "third_party/wamr/core/shared/mem-alloc/ems/ems_alloc.c"
    "third_party/wamr/core/shared/mem-alloc/ems/ems_hmu.c"
    "third_party/wamr/core/shared/mem-alloc/ems/ems_kfc.c"
    "third_party/wamr/core/shared/utils/bh_assert.c"
    "third_party/wamr/core/shared/utils/bh_bitmap.c"
    "third_party/wamr/core/shared/utils/bh_common.c"
    "third_party/wamr/core/shared/utils/bh_hashmap.c"
    "third_party/wamr/core/shared/utils/bh_leb128.c"
    "third_party/wamr/core/shared/utils/bh_list.c"
    "third_party/wamr/core/shared/utils/bh_log.c"
    "third_party/wamr/core/shared/utils/bh_queue.c"
    "third_party/wamr/core/shared/utils/bh_vector.c"
    "third_party/wamr/core/shared/utils/runtime_timer.c"
    "third_party/wamr/core/shared/platform/common/libc-util/libc_errno.c"
    "third_party/wamr/core/shared/platform/rodakos-espidf/rodak_espidf_platform.c"
)

idf_component_register(
    SRCS
        "miniapp/miniapp_quota_ledger.cc"
        "miniapp/miniapp_package.cc"
        "miniapp/miniapp_wasm_validator.cc"
        "miniapp/miniapp_capability_broker.cc"
        "miniapp/miniapp_sandbox.cc"
        "miniapp/miniapp_phone_app.cc"
        ${_rodak_wamr_srcs}
    INCLUDE_DIRS
        "."
        "third_party/wamr/core/iwasm/include"
    PRIV_INCLUDE_DIRS
        "third_party/wamr/core"
        "third_party/wamr/core/iwasm/common"
        "third_party/wamr/core/iwasm/interpreter"
        "third_party/wamr/core/shared/mem-alloc"
        "third_party/wamr/core/shared/utils"
        "third_party/wamr/core/shared/platform/include"
        "third_party/wamr/core/shared/platform/common/libc-util"
        "third_party/wamr/core/shared/platform/rodakos-espidf"
    REQUIRES ${_rodak_miniapp_requires}
)

target_compile_definitions(${COMPONENT_LIB}
    PUBLIC
        WASM_MEM_ALLOC_WITH_USER_DATA=1
        WASM_MEM_ALLOC_WITH_USAGE=1
    PRIVATE
        ${_rodak_wamr_arch_def}
        BH_PLATFORM_ESP_IDF=1
        BH_MALLOC=wasm_runtime_malloc
        BH_FREE=wasm_runtime_free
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

target_compile_options(${COMPONENT_LIB} PRIVATE
    $<$<COMPILE_LANGUAGE:C>:-Wno-format -Wno-unused-parameter -Wno-sign-compare>
)
