cmake_minimum_required(VERSION 3.20)
project(rodakos_mqtt_cloud_integration LANGUAGES C CXX)
enable_testing()
find_package(Threads REQUIRED)
find_library(MBEDCRYPTO_LIBRARY mbedcrypto REQUIRED)
find_library(MBEDX509_LIBRARY mbedx509 REQUIRED)
set(MQTT "${CMAKE_CURRENT_SOURCE_DIR}/../mqtt_volume_service")
set(TRUST "${CMAKE_CURRENT_SOURCE_DIR}/../server_trust")
set(APP_MODEL "${CMAKE_CURRENT_SOURCE_DIR}/../app_model")
include("${CMAKE_CURRENT_SOURCE_DIR}/../cmake/rodak_sources.cmake")

rodak_resolve_source(_default_unified_mqtt_cc "phone_os/unified_mqtt_service.cc")
get_filename_component(_default_mqtt_phone_os "${_default_unified_mqtt_cc}" DIRECTORY)
get_filename_component(_default_mqtt_root "${_default_mqtt_phone_os}" DIRECTORY)
rodak_resolve_source(_default_cloud_cc "phone_os/device_cloud_config.cc")
rodak_resolve_source(_default_cloud_hdr "phone_os/device_cloud_config.h")
rodak_resolve_sources(_cloud_extra_sources
    "phone_os/device_cloud_http.cc"
    "phone_os/device_cloud_json.cc"
    "phone_os/device_cloud_nvs.cc"
    "phone_os/device_cloud_transactions.cc"
    "phone_os/server_trust.cc"
    "phone_os/server_trust_route.cc"
    "phone_os/server_trust_transport.cc"
    "phone_os/server_trust_discovery.cc"
    "phone_os/device_pairing_protocol.cc"
    "phone_os/serial_provisioning_protocol.cc"
    "phone_os/serial_provisioning_binding.cc"
    "phone_os/mqtt_command_ledger.cc"
    "phone_os/mqtt_volume_effect.cc"
    "phone_os/mqtt_light_effect.cc"
    "phone_os/light_service.cc"
    "rodakos_adapters/board_device_adapter.cc"
    "phone_os/audio_output_service.cc"
    "phone_os/realtime_voice_contract.cc"
    "phone_os/voice_identity.cc"
    "rodakos_adapters/audio_codec_output.cc"
)
rodak_resolve_sources(_cloud_hash_extra_sources
    "phone_os/device_cloud_http.cc"
    "phone_os/device_cloud_json.cc"
    "phone_os/device_cloud_nvs.cc"
    "phone_os/device_cloud_transactions.cc"
)
rodak_resolve_include_dirs(_rodak_inc_MAIN MAIN OTA_STATE)

set(RODAK_MQTT_SOURCE_ROOT "${_default_mqtt_root}" CACHE PATH "Complete MQTT source/header snapshot root")
set(RODAK_CLOUD_SOURCE "${_default_cloud_cc}" CACHE FILEPATH
    "Complete cloud translation unit for source-negative controls")
add_executable(mqtt_cloud_integration_tests
    mqtt_cloud_integration_test.cc
    "${MQTT}/diagnostic_test_main.cc"
    "${MQTT}/host_runtime.cc"
    "${MQTT}/diagnostics_support.cc"
    "${TRUST}/host_runtime.cc"
    ../light_service/host_driver.cc
    "${RODAK_THIRD_PARTY_CJSON_SOURCE}"
    "${RODAK_MQTT_SOURCE_ROOT}/phone_os/unified_mqtt_service.cc"
    "${RODAK_MQTT_SOURCE_ROOT}/phone_os/mqtt_dispatch_handler.cc"
    "${RODAK_MQTT_SOURCE_ROOT}/phone_os/mqtt_ota_appearance_handler.cc"
    "${RODAK_MQTT_SOURCE_ROOT}/phone_os/mqtt_shadow_effects_handler.cc"
    "${RODAK_MQTT_SOURCE_ROOT}/phone_os/mqtt_stream_handler.cc"
    "${RODAK_MQTT_SOURCE_ROOT}/phone_os/mqtt_stream_peer_commands.cc"
    "${RODAK_CLOUD_SOURCE}"
    "${RODAK_MQTT_SOURCE_ROOT}/phone_os/mqtt_credential_refresh_policy.cc"
    ${_cloud_extra_sources})
target_include_directories(mqtt_cloud_integration_tests BEFORE PRIVATE
    fakes "${MQTT}/fakes" "${TRUST}/fakes" "${MQTT}"
    ../light_service/fakes ../light_service
    "${APP_MODEL}/fakes" "${APP_MODEL}" "${RODAK_THIRD_PARTY_CJSON_DIR}"
    "${RODAK_MQTT_SOURCE_ROOT}" ${_rodak_inc_MAIN})
target_compile_features(mqtt_cloud_integration_tests PRIVATE cxx_std_20)
target_compile_definitions(mqtt_cloud_integration_tests PRIVATE
    RODAK_MQTT_REAL_CLOUD=1 RODAKOS_CLOUD_STREAM_PEERS=1 TEST_CA_PATH="${TRUST}/test-ca.pem")
target_compile_options(mqtt_cloud_integration_tests PRIVATE -Wall -Wextra -Wpedantic)
target_link_libraries(mqtt_cloud_integration_tests PRIVATE
    Threads::Threads "${MBEDCRYPTO_LIBRARY}" "${MBEDX509_LIBRARY}")
add_test(NAME mqtt_cloud_integration COMMAND mqtt_cloud_integration_tests)
set_tests_properties(mqtt_cloud_integration PROPERTIES TIMEOUT 60)

# Battery Stage B leaf: the production BatteryMonitor and shadow handler built with the resolved
# leaf on, with it off (no CONFIG_RODAKOS_BATTERY_ADC in sdkconfig.h, as kconfgen writes an off or
# unmet bool), and a leaf-off negative control whose monitor reports a guessed zero battery.
rodak_resolve_source(_battery_monitor_cc "phone_os/battery_monitor.cc")
rodak_resolve_source(_battery_level_model_cc "phone_os/battery_level_model.cc")
rodak_resolve_sources(_battery_shadow_sources
    "phone_os/mqtt_shadow_effects_handler.cc"
    "phone_os/mqtt_ota_appearance_handler.cc"
    "phone_os/mqtt_volume_effect.cc"
    "phone_os/mqtt_light_effect.cc"
    "phone_os/realtime_voice_contract.cc"
    "phone_os/light_service.cc"
    "rodakos_adapters/board_device_adapter.cc")
set(_battery_generated "${CMAKE_CURRENT_BINARY_DIR}/battery_leaf")
foreach(_battery_header IN ITEMS esp_adc/adc_cali.h esp_adc/adc_cali_scheme.h)
    file(WRITE "${_battery_generated}/fakes/${_battery_header}"
        "#pragma once\n#include \"esp_board_manager_includes.h\"\n")
endforeach()
file(READ "${_battery_monitor_cc}" _battery_monitor_text)
set(_battery_off_read "BatterySnapshot BatteryMonitor::Read() {\n    std::lock_guard<std::mutex> lock(mutex_);\n    return BatterySnapshot{};\n}")
string(FIND "${_battery_monitor_text}" "${_battery_off_read}" _battery_off_at)
if(_battery_off_at LESS 0)
    message(FATAL_ERROR "Battery leaf-off Read() boundary drifted; update the negative control")
endif()
string(REPLACE "${_battery_off_read}"
    "BatterySnapshot BatteryMonitor::Read() {\n    std::lock_guard<std::mutex> lock(mutex_);\n    BatterySnapshot guessed;\n    guessed.level_percent = 0;\n    return guessed;\n}"
    _battery_guessed_text "${_battery_monitor_text}")
file(WRITE "${_battery_generated}/guessed_zero/battery_monitor.cc" "${_battery_guessed_text}")
# Counted BatteryMonitor: a generated copy of its header whose mutex member derives from std::mutex
# and counts its construction and destruction. On the device each BatteryMonitor mutex is a
# pthread_mutex_init with a heap block and a FreeRTOS mutex, so the count is the resource the
# shadow handler's battery storage must never duplicate beside an injected provider.
rodak_resolve_source(_battery_monitor_h "phone_os/battery_monitor.h")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_battery_monitor_h}")
file(READ "${_battery_monitor_h}" _battery_monitor_h_text)
string(REPLACE "\r\n" "\n" _battery_monitor_h_text "${_battery_monitor_h_text}")
set(_battery_mutex_member "    mutable std::mutex mutex_;\n")
set(_battery_mutex_include "#include <mutex>\n")
foreach(_anchor_text IN ITEMS "${_battery_mutex_member}" "${_battery_mutex_include}")
    string(FIND "${_battery_monitor_h_text}" "${_anchor_text}" _anchor_first)
    string(FIND "${_battery_monitor_h_text}" "${_anchor_text}" _anchor_last REVERSE)
    if(_anchor_first LESS 0 OR NOT _anchor_first EQUAL _anchor_last)
        message(FATAL_ERROR "BatteryMonitor mutex anchor drifted; update the counted monitor")
    endif()
endforeach()
string(REPLACE "${_battery_mutex_member}" "    mutable battery_lifecycle::CountedMutex mutex_;\n"
    _battery_counted_h "${_battery_monitor_h_text}")
string(REPLACE "${_battery_mutex_include}" "${_battery_mutex_include}#include \"battery_lifecycle.h\"\n"
    _battery_counted_h "${_battery_counted_h}")
set(_battery_counted "${_battery_generated}/counted")
file(WRITE "${_battery_counted}/phone_os/battery_monitor.h" "${_battery_counted_h}")
file(WRITE "${_battery_counted}/battery_lifecycle.h"
    "#pragma once\n#include <mutex>\nnamespace battery_lifecycle {\n"
    "inline int constructed = 0;\ninline int destroyed = 0;\n"
    "struct CountedMutex : std::mutex {\n    CountedMutex() { ++constructed; }\n"
    "    ~CountedMutex() { ++destroyed; }\n};\n}  // namespace battery_lifecycle\n")
# Shadow handler mutants for the lifecycle oracles. "coexisting" restores the old shape, a
# fallback monitor built beside the storage whatever was injected; "transient" builds the fallback
# first and then replaces it with the injected pointer. Each must be caught by the monitor count.
rodak_resolve_source(_shadow_handler_h "phone_os/mqtt_shadow_effects_handler.h")
rodak_resolve_source(_shadow_handler_cc "phone_os/mqtt_shadow_effects_handler.cc")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_shadow_handler_h}" "${_shadow_handler_cc}")
file(READ "${_shadow_handler_h}" _shadow_handler_h_text)
file(READ "${_shadow_handler_cc}" _shadow_handler_cc_text)
string(REPLACE "\r\n" "\n" _shadow_handler_h_text "${_shadow_handler_h_text}")
string(REPLACE "\r\n" "\n" _shadow_handler_cc_text "${_shadow_handler_cc_text}")
set(_shadow_storage_member "    BatteryStorage battery_;\n")
set(_shadow_storage_init "      battery_(MakeBatteryStorage(battery_provider)) {}\n")
foreach(_anchor_pair IN ITEMS "h|${_shadow_storage_member}" "cc|${_shadow_storage_init}")
    string(REPLACE "|" ";" _anchor_pair "${_anchor_pair}")
    list(GET _anchor_pair 0 _anchor_file)
    list(GET _anchor_pair 1 _anchor_text)
    string(FIND "${_shadow_handler_${_anchor_file}_text}" "${_anchor_text}" _anchor_first)
    string(FIND "${_shadow_handler_${_anchor_file}_text}" "${_anchor_text}" _anchor_last REVERSE)
    if(_anchor_first LESS 0 OR NOT _anchor_first EQUAL _anchor_last)
        message(FATAL_ERROR "Shadow handler battery storage anchor drifted; update the lifecycle mutants")
    endif()
endforeach()
set(_shadow_mutants "${_battery_generated}/shadow_mutants")
string(REPLACE "${_shadow_storage_member}"
    "${_shadow_storage_member}    BatteryMonitor fallback_battery_monitor_;\n"
    _shadow_coexisting_h "${_shadow_handler_h_text}")
file(WRITE "${_shadow_mutants}/coexisting/phone_os/mqtt_shadow_effects_handler.h" "${_shadow_coexisting_h}")
file(WRITE "${_shadow_mutants}/coexisting/mqtt_shadow_effects_handler.cc" "${_shadow_handler_cc_text}")
string(REPLACE "${_shadow_storage_init}"
    "      battery_(std::in_place_type<BatteryMonitor>) {\n    if (battery_provider != nullptr) {\n        battery_.emplace<BatteryStateProvider*>(battery_provider);\n    }\n}\n"
    _shadow_transient_cc "${_shadow_handler_cc_text}")
file(WRITE "${_shadow_mutants}/transient/phone_os/mqtt_shadow_effects_handler.h" "${_shadow_handler_h_text}")
file(WRITE "${_shadow_mutants}/transient/mqtt_shadow_effects_handler.cc" "${_shadow_transient_cc}")
function(rodak_add_battery_leaf_test name monitor_source)
    set(_leaf_sources "${monitor_source}")
    set(_leaf_sdkconfig "${_battery_generated}/${name}/sdkconfig.h")
    if(name STREQUAL "on")
        list(APPEND _leaf_sources "${_battery_level_model_cc}")
        file(WRITE "${_leaf_sdkconfig}"
            "#pragma once\n#define CONFIG_ESP_BOARD_PERIPH_ADC_SUPPORT 1\n#define CONFIG_RODAKOS_BATTERY_ADC 1\n")
    else()
        file(WRITE "${_leaf_sdkconfig}" "#pragma once\n")
    endif()
    add_executable(battery_leaf_${name}_tests
        battery_leaf_test.cc "${APP_MODEL}/test_main.cc" "${MQTT}/diagnostics_support.cc"
        ../light_service/host_driver.cc "${RODAK_THIRD_PARTY_CJSON_SOURCE}"
        ${_leaf_sources} ${_battery_shadow_sources})
    target_include_directories(battery_leaf_${name}_tests BEFORE PRIVATE
        "${_battery_generated}/${name}" battery_fakes "${_battery_generated}/fakes"
        "${MQTT}/fakes" ../light_service/fakes ../light_service "${MQTT}" "${APP_MODEL}"
        "${RODAK_THIRD_PARTY_CJSON_DIR}" ${_rodak_inc_MAIN})
    target_compile_features(battery_leaf_${name}_tests PRIVATE cxx_std_20)
    if(name STREQUAL "on")
        target_compile_definitions(battery_leaf_${name}_tests PRIVATE RODAK_TEST_BATTERY_LEAF_ON=1)
    endif()
    if(name STREQUAL "on" OR name STREQUAL "off")
        target_include_directories(battery_leaf_${name}_tests BEFORE PRIVATE "${_battery_counted}")
        target_compile_definitions(battery_leaf_${name}_tests PRIVATE
            RODAK_TEST_BATTERY_COUNTED=1 RODAK_TEST_BATTERY_LIFECYCLE=1)
    endif()
    target_compile_options(battery_leaf_${name}_tests PRIVATE -Wall -Wextra -Wpedantic)
    target_link_libraries(battery_leaf_${name}_tests PRIVATE Threads::Threads)
endfunction()
rodak_add_battery_leaf_test(on "${_battery_monitor_cc}")
rodak_add_battery_leaf_test(off "${_battery_monitor_cc}")
rodak_add_battery_leaf_test(guessed_zero "${_battery_generated}/guessed_zero/battery_monitor.cc")
# The shadow sources with the handler translation unit swapped for one mutant's copy.
function(rodak_shadow_mutant_sources out_var mutant)
    set(_sources ${_battery_shadow_sources})
    list(FILTER _sources EXCLUDE REGEX "/phone_os/mqtt_shadow_effects_handler\\.cc$")
    list(APPEND _sources "${_shadow_mutants}/${mutant}/mqtt_shadow_effects_handler.cc")
    set(${out_var} ${_sources} PARENT_SCOPE)
endfunction()
# Each lifecycle mutant must compile and fail exactly the borrowed-provider monitor count, while
# the original injected, disabled and headless cases keep passing.
foreach(_mutant IN ITEMS coexisting transient)
    rodak_shadow_mutant_sources(_mutant_sources ${_mutant})
    add_executable(battery_lifecycle_${_mutant}_tests
        battery_leaf_test.cc "${APP_MODEL}/test_main.cc" "${MQTT}/diagnostics_support.cc"
        ../light_service/host_driver.cc "${RODAK_THIRD_PARTY_CJSON_SOURCE}"
        "${_battery_monitor_cc}" "${_battery_level_model_cc}" ${_mutant_sources})
    target_include_directories(battery_lifecycle_${_mutant}_tests BEFORE PRIVATE
        "${_shadow_mutants}/${_mutant}" "${_battery_counted}" "${_battery_generated}/on" battery_fakes
        "${_battery_generated}/fakes" "${MQTT}/fakes" ../light_service/fakes ../light_service "${MQTT}"
        "${APP_MODEL}" "${RODAK_THIRD_PARTY_CJSON_DIR}" ${_rodak_inc_MAIN})
    target_compile_features(battery_lifecycle_${_mutant}_tests PRIVATE cxx_std_20)
    target_compile_definitions(battery_lifecycle_${_mutant}_tests PRIVATE RODAK_TEST_BATTERY_LEAF_ON=1
        RODAK_TEST_BATTERY_COUNTED=1 RODAK_TEST_BATTERY_LIFECYCLE=1)
    target_compile_options(battery_lifecycle_${_mutant}_tests PRIVATE -Wall -Wextra -Wpedantic)
    target_link_libraries(battery_lifecycle_${_mutant}_tests PRIVATE Threads::Threads)
    add_test(NAME mqtt_cloud_battery_lifecycle_${_mutant}_negative
        COMMAND battery_lifecycle_${_mutant}_tests)
    set_tests_properties(mqtt_cloud_battery_lifecycle_${_mutant}_negative PROPERTIES TIMEOUT 30
        PASS_REGULAR_EXPRESSION "\\[FAIL\\] Lifecycle: an injected provider is borrowed[^\n]*check failed: battery_lifecycle::constructed == 0"
        FAIL_REGULAR_EXPRESSION "AddressSanitizer;LeakSanitizer;ThreadSanitizer;runtime error:;\\[FAIL\\] (An|A) ;\\[FAIL\\] Leaf on")
endforeach()
add_test(NAME mqtt_cloud_battery_leaf_on COMMAND battery_leaf_on_tests)
add_test(NAME mqtt_cloud_battery_leaf_off COMMAND battery_leaf_off_tests)
# The mutated leaf-off monitor must compile and fail exactly the omitted-battery wire assertion;
# a crash, a sanitizer report or any other failing case does not count as detection.
add_test(NAME mqtt_cloud_battery_leaf_guessed_zero_negative COMMAND battery_leaf_guessed_zero_tests)
set_tests_properties(mqtt_cloud_battery_leaf_guessed_zero_negative PROPERTIES
    PASS_REGULAR_EXPRESSION "\\[FAIL\\] Leaf off: BatteryMonitor reads no ADC[^\n]*check failed: !\\(fields\\.has_battery\\)"
    FAIL_REGULAR_EXPRESSION "AddressSanitizer;LeakSanitizer;ThreadSanitizer;runtime error:;\\[FAIL\\] (An|A) ")
set_tests_properties(mqtt_cloud_battery_leaf_on mqtt_cloud_battery_leaf_off
    mqtt_cloud_battery_leaf_guessed_zero_negative PROPERTIES TIMEOUT 30)

# Standard runtime battery wiring: the production StepInitUnifiedMqtt and its provider prelude,
# cut from main/standard_product_runtime.cc, run once per process (its statics are boot-lifetime)
# against a recorder that keeps the provider argument and feeds the real shadow handler. Every
# variant resolves the leaf on with the BigSmart ADCs declared, so the handler's own fallback
# would report a battery: only the recorded argument proves the injection.
rodak_resolve_source(_standard_runtime_cc "main/standard_product_runtime.cc")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_standard_runtime_cc}")
file(READ "${_standard_runtime_cc}" _standard_runtime_text)
string(REPLACE "\r\n" "\n" _standard_runtime_text "${_standard_runtime_text}")
set(_standard_prelude_begin "#if defined(RODAK_STANDARD_BATTERY_PROVIDER)")
set(_standard_prelude_end "#define RODAK_STANDARD_HAS_BATTERY_PROVIDER 0\n#endif\n")
set(_standard_step_begin "bool StepInitUnifiedMqtt(StandardCtx& ctx) {\n")
string(FIND "${_standard_runtime_text}" "${_standard_prelude_begin}" _prelude_at)
string(FIND "${_standard_runtime_text}" "${_standard_prelude_end}" _prelude_end_at)
string(FIND "${_standard_runtime_text}" "${_standard_step_begin}" _step_at)
if(_prelude_at LESS 0 OR _prelude_end_at LESS _prelude_at OR _step_at LESS 0)
    message(FATAL_ERROR "Standard runtime battery prelude or StepInitUnifiedMqtt drifted; update the wiring test")
endif()
string(LENGTH "${_standard_prelude_end}" _prelude_end_len)
math(EXPR _prelude_len "${_prelude_end_at} + ${_prelude_end_len} - ${_prelude_at}")
string(SUBSTRING "${_standard_runtime_text}" ${_prelude_at} ${_prelude_len} _standard_prelude)
string(SUBSTRING "${_standard_runtime_text}" ${_step_at} -1 _standard_step_tail)
string(FIND "${_standard_step_tail}" "\n}\n" _step_end_at)
if(_step_end_at LESS 0)
    message(FATAL_ERROR "StepInitUnifiedMqtt has no closing brace; update the wiring test")
endif()
math(EXPR _step_len "${_step_end_at} + 3")
string(SUBSTRING "${_standard_step_tail}" 0 ${_step_len} _standard_step)
# Mutation anchors: each must occur exactly once in the production text.
set(_standard_injected_arg "nullptr, battery_provider, state.light);")
set(_standard_enable_call "unified_mqtt.SetBatteryEnabled(battery_provider != nullptr);")
foreach(_anchor_text IN ITEMS "${_standard_injected_arg}" "${_standard_enable_call}")
    string(FIND "${_standard_step}" "${_anchor_text}" _anchor_first)
    string(FIND "${_standard_step}" "${_anchor_text}" _anchor_last REVERSE)
    if(_anchor_first LESS 0 OR NOT _anchor_first EQUAL _anchor_last)
        message(FATAL_ERROR "Standard battery wiring anchor '${_anchor_text}' drifted; update the negative controls")
    endif()
endforeach()
string(FIND "${_standard_prelude}" "${_standard_prelude_begin} && RODAK_STANDARD_BATTERY_PROVIDER\n" _guard_at)
if(_guard_at LESS 0)
    message(FATAL_ERROR "Standard battery provider guard drifted; update the negative controls")
endif()
set(_standard_wiring "${_battery_generated}/standard_wiring")
function(rodak_write_standard_step name prelude step)
    file(WRITE "${_standard_wiring}/${name}/standard_battery_step.inc"
        "// Generated from main/standard_product_runtime.cc (${name}).\n${prelude}\n"
        "namespace rodak {\nnamespace {\n${step}}  // namespace\n}  // namespace rodak\n")
endfunction()
rodak_write_standard_step(production "${_standard_prelude}" "${_standard_step}")
string(REPLACE "${_standard_injected_arg}" "nullptr, nullptr, state.light);" _null_injection_step
    "${_standard_step}")
rodak_write_standard_step(null_injection "${_standard_prelude}" "${_null_injection_step}")
string(REPLACE "${_standard_enable_call}"
    "unified_mqtt.SetBatteryEnabled(ctx.spec != nullptr ? ctx.spec->capabilities.battery : false);"
    _spec_enabled_step "${_standard_step}")
rodak_write_standard_step(spec_enabled "${_standard_prelude}" "${_spec_enabled_step}")
string(REPLACE "${_standard_prelude_begin} && RODAK_STANDARD_BATTERY_PROVIDER\n" "#if 1\n"
    _unguarded_prelude "${_standard_prelude}")
rodak_write_standard_step(unguarded "${_unguarded_prelude}" "${_standard_step}")
# provider: value of RODAK_STANDARD_BATTERY_PROVIDER, or "" to leave it undefined as the root gate
# does for every recipe without a validated claim. spec: 0 null, 1 battery=false, 2 battery=true.
# An optional sixth argument names a shadow handler mutant to build in place of the production one.
function(rodak_add_standard_wiring_test name step provider spec expect_injected)
    set(_wiring_shadow_sources ${_battery_shadow_sources})
    set(_wiring_handler_dir)
    if(ARGC GREATER 5)
        rodak_shadow_mutant_sources(_wiring_shadow_sources ${ARGV5})
        set(_wiring_handler_dir "${_shadow_mutants}/${ARGV5}")
    endif()
    add_executable(standard_battery_${name}_tests
        battery_leaf_test.cc "${APP_MODEL}/test_main.cc" "${MQTT}/diagnostics_support.cc"
        ../light_service/host_driver.cc "${RODAK_THIRD_PARTY_CJSON_SOURCE}"
        "${_battery_monitor_cc}" "${_battery_level_model_cc}" ${_wiring_shadow_sources})
    target_include_directories(standard_battery_${name}_tests BEFORE PRIVATE ${_wiring_handler_dir}
        "${_standard_wiring}/${step}" "${_battery_counted}" "${_battery_generated}/on" battery_fakes
        "${_battery_generated}/fakes" "${MQTT}/fakes" ../light_service/fakes ../light_service "${MQTT}"
        "${APP_MODEL}/fakes" "${APP_MODEL}" "${RODAK_THIRD_PARTY_CJSON_DIR}" ${_rodak_inc_MAIN})
    target_compile_features(standard_battery_${name}_tests PRIVATE cxx_std_20)
    target_compile_definitions(standard_battery_${name}_tests PRIVATE RODAK_TEST_BATTERY_LEAF_ON=1
        RODAK_TEST_BATTERY_COUNTED=1 RODAK_TEST_STANDARD_WIRING=1 RODAK_TEST_WIRING_SPEC=${spec}
        RODAK_TEST_WIRING_EXPECT_INJECTED=${expect_injected})
    if(NOT provider STREQUAL "")
        target_compile_definitions(standard_battery_${name}_tests PRIVATE
            RODAK_STANDARD_BATTERY_PROVIDER=${provider})
    endif()
    target_compile_options(standard_battery_${name}_tests PRIVATE -Wall -Wextra -Wpedantic)
    target_link_libraries(standard_battery_${name}_tests PRIVATE Threads::Threads)
    add_test(NAME mqtt_cloud_standard_battery_${name} COMMAND standard_battery_${name}_tests)
    set_tests_properties(mqtt_cloud_standard_battery_${name} PROPERTIES TIMEOUT 30)
endfunction()
rodak_add_standard_wiring_test(claimed production 1 2 1)
rodak_add_standard_wiring_test(claimed_spec_off production 1 1 0)
rodak_add_standard_wiring_test(claimed_null_spec production 1 0 0)
# An unclaimed recipe with Board Manager ADC and the leaf on, whose spec still says battery.
rodak_add_standard_wiring_test(unclaimed_adc_on production "" 2 0)
rodak_add_standard_wiring_test(provider_zero production 0 2 0)
# Each mutant must compile and fail on the assertion that names its defect; a crash or a sanitizer
# report does not count as detection. The null-injection mutant must also keep its telemetry case
# passing: the shadow handler's fallback hides it on the wire, and only the recorded argument shows it.
set(_standard_wiring_fail_regex "AddressSanitizer;LeakSanitizer;ThreadSanitizer;runtime error:")
rodak_add_standard_wiring_test(null_injection_negative null_injection 1 2 1)
set_tests_properties(mqtt_cloud_standard_battery_null_injection_negative PROPERTIES
    PASS_REGULAR_EXPRESSION "\\[FAIL\\] Standard runtime injects[^\n]*check failed: wiring\\.provider != nullptr"
    FAIL_REGULAR_EXPRESSION "${_standard_wiring_fail_regex};\\[FAIL\\] Standard runtime telemetry")
rodak_add_standard_wiring_test(spec_enabled_negative spec_enabled "" 2 0)
set_tests_properties(mqtt_cloud_standard_battery_spec_enabled_negative PROPERTIES
    PASS_REGULAR_EXPRESSION "\\[FAIL\\] Standard runtime telemetry[^\n]*check failed: !\\(fields\\.has_battery\\)"
    FAIL_REGULAR_EXPRESSION "${_standard_wiring_fail_regex}")
rodak_add_standard_wiring_test(unguarded_negative unguarded "" 2 0)
set_tests_properties(mqtt_cloud_standard_battery_unguarded_negative PROPERTIES
    PASS_REGULAR_EXPRESSION "\\[FAIL\\] Standard runtime injects[^\n]*check failed: wiring\\.provider == nullptr"
    FAIL_REGULAR_EXPRESSION "${_standard_wiring_fail_regex}")
# The validated claim with the old handler shape: the injected monitor plus a second fallback
# monitor. Only the monitor count shows it; the wire and the recorded provider stay correct.
rodak_add_standard_wiring_test(claimed_coexisting_negative production 1 2 1 coexisting)
set_tests_properties(mqtt_cloud_standard_battery_claimed_coexisting_negative PROPERTIES
    PASS_REGULAR_EXPRESSION "\\[FAIL\\] Standard runtime injects[^\n]*check failed: wiring\\.monitors_constructed == 1"
    FAIL_REGULAR_EXPRESSION "${_standard_wiring_fail_regex};\\[FAIL\\] Standard runtime telemetry")
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/production-sources.json"
    "{\n  \"mode\": \"complete-mqtt-and-cloud-translation-units\"")
foreach(source IN ITEMS "${RODAK_MQTT_SOURCE_ROOT}/phone_os/unified_mqtt_service.cc"
    "${RODAK_MQTT_SOURCE_ROOT}/phone_os/unified_mqtt_service.h"
    "${RODAK_MQTT_SOURCE_ROOT}/phone_os/mqtt_outbound_queue.h"
    "${RODAK_MQTT_SOURCE_ROOT}/phone_os/mqtt_credential_refresh_backoff.h"
    "${RODAK_MQTT_SOURCE_ROOT}/phone_os/mqtt_dispatch_handler.cc"
    "${RODAK_MQTT_SOURCE_ROOT}/phone_os/mqtt_dispatch_handler.h"
    "${RODAK_MQTT_SOURCE_ROOT}/phone_os/mqtt_ota_appearance_handler.cc"
    "${RODAK_MQTT_SOURCE_ROOT}/phone_os/mqtt_ota_appearance_handler.h"
    "${RODAK_MQTT_SOURCE_ROOT}/phone_os/mqtt_shadow_effects_handler.cc"
    "${RODAK_MQTT_SOURCE_ROOT}/phone_os/mqtt_shadow_effects_handler.h"
    "${RODAK_MQTT_SOURCE_ROOT}/phone_os/mqtt_stream_handler.cc"
    "${RODAK_MQTT_SOURCE_ROOT}/phone_os/mqtt_stream_handler.h"
    "${RODAK_MQTT_SOURCE_ROOT}/phone_os/mqtt_stream_peer_commands.cc"
    "${RODAK_MQTT_SOURCE_ROOT}/phone_os/mqtt_credential_refresh_policy.cc"
    "${RODAK_MQTT_SOURCE_ROOT}/phone_os/mqtt_credential_refresh_policy.h"
    "${RODAK_CLOUD_SOURCE}"
    ${_cloud_hash_extra_sources} "${_default_cloud_hdr}")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${source}")
    file(SHA256 "${source}" source_sha)
    get_filename_component(source_name "${source}" NAME)
    file(APPEND "${CMAKE_CURRENT_BINARY_DIR}/production-sources.json"
        ",\n  \"${source_name}\": \"${source_sha}\"")
endforeach()
file(APPEND "${CMAKE_CURRENT_BINARY_DIR}/production-sources.json" "\n}\n")
get_filename_component(selected_cloud "${RODAK_CLOUD_SOURCE}" ABSOLUTE)
get_filename_component(production_cloud "${_default_cloud_cc}" ABSOLUTE)
get_filename_component(selected_mqtt "${RODAK_MQTT_SOURCE_ROOT}" ABSOLUTE)
get_filename_component(production_mqtt "${_default_mqtt_root}" ABSOLUTE)
if(selected_cloud STREQUAL production_cloud AND selected_mqtt STREQUAL production_mqtt)
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    add_test(NAME mqtt_cloud_header_isolation
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/test_header_isolation.py"
        --compiler "${CMAKE_CXX_COMPILER}"
        --negative-evidence "${CMAKE_CURRENT_BINARY_DIR}/header-isolation-negative")
    set_tests_properties(mqtt_cloud_header_isolation PROPERTIES TIMEOUT 120)
    add_test(NAME mqtt_cloud_leaf_selection
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/test_cloud_leaf_selection.py"
        --cmake "${CMAKE_COMMAND}")
    set_tests_properties(mqtt_cloud_leaf_selection PROPERTIES TIMEOUT 120)
    add_test(NAME mqtt_cloud_post_project_gate
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/test_post_project_gate.py"
        --cmake "${CMAKE_COMMAND}")
    set_tests_properties(mqtt_cloud_post_project_gate PROPERTIES TIMEOUT 120)
    add_test(NAME mqtt_cloud_standard_battery_wiring
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/test_standard_battery_wiring.py")
    set_tests_properties(mqtt_cloud_standard_battery_wiring PROPERTIES TIMEOUT 120)
    add_test(NAME mqtt_cloud_fence_negative_controls
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/run_negative.py"
        --output "${CMAKE_CURRENT_BINARY_DIR}/negative-controls"
        --c-flags=${CMAKE_C_FLAGS} --cxx-flags=${CMAKE_CXX_FLAGS}
        --link-flags=${CMAKE_EXE_LINKER_FLAGS})
    set_tests_properties(mqtt_cloud_fence_negative_controls PROPERTIES TIMEOUT 300)
endif()
