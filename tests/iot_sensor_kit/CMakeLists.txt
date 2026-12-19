cmake_minimum_required(VERSION 3.16)
project(rodakos_iot_sensor_kit_tests LANGUAGES C CXX)
enable_testing()
find_package(Threads REQUIRED)
find_library(MBEDCRYPTO_LIBRARY mbedcrypto REQUIRED)

set(APP_MODEL "${CMAKE_CURRENT_SOURCE_DIR}/../app_model")
set(MQTT "${CMAKE_CURRENT_SOURCE_DIR}/../mqtt_volume_service")
set(LIGHT "${CMAKE_CURRENT_SOURCE_DIR}/../light_service")
include("${CMAKE_CURRENT_SOURCE_DIR}/../cmake/rodak_sources.cmake")
rodak_resolve_source(_rodak_src_1_temp_humidity_codec "iot_kit/temp_humidity_codec.cc")
rodak_resolve_source(_rodak_src_2_temp_humidity_i2c_sensor "iot_kit/temp_humidity_i2c_sensor.cc")
rodak_resolve_source(_rodak_src_3_sensor_hub_service "iot_kit/sensor_hub_service.cc")
rodak_resolve_source(_rodak_src_4_headless_status_led "iot_kit/headless_status_led.cc")
rodak_resolve_source(_rodak_src_5_unified_mqtt_service "phone_os/unified_mqtt_service.cc")
rodak_resolve_source(_rodak_src_6_mqtt_dispatch_handler "phone_os/mqtt_dispatch_handler.cc")
rodak_resolve_source(_rodak_src_7_mqtt_ota_appearance_handler "phone_os/mqtt_ota_appearance_handler.cc")
rodak_resolve_source(_rodak_src_8_mqtt_shadow_effects_handler "phone_os/mqtt_shadow_effects_handler.cc")
rodak_resolve_source(_rodak_src_9_mqtt_stream_handler "phone_os/mqtt_stream_handler.cc")
rodak_resolve_source(_rodak_src_10_server_trust_route "phone_os/server_trust_route.cc")
rodak_resolve_source(_rodak_src_11_mqtt_command_ledger "phone_os/mqtt_command_ledger.cc")
rodak_resolve_source(_rodak_src_12_mqtt_volume_effect "phone_os/mqtt_volume_effect.cc")
rodak_resolve_source(_rodak_src_13_mqtt_light_effect "phone_os/mqtt_light_effect.cc")
rodak_resolve_source(_rodak_src_14_light_service "phone_os/light_service.cc")
rodak_resolve_source(_rodak_src_15_board_device_adapter "rodakos_adapters/board_device_adapter.cc")
rodak_resolve_source(_rodak_src_16_mqtt_credential_refresh_policy "phone_os/mqtt_credential_refresh_policy.cc")
rodak_resolve_source(_rodak_src_17_audio_output_service "phone_os/audio_output_service.cc")
rodak_resolve_source(_rodak_src_18_realtime_voice_contract "phone_os/realtime_voice_contract.cc")
rodak_resolve_source(_rodak_src_19_voice_identity "phone_os/voice_identity.cc")
rodak_resolve_source(_rodak_src_20_audio_codec_output "rodakos_adapters/audio_codec_output.cc")
rodak_resolve_source(_rodak_src_21_actuator_hub "iot_kit/actuator_hub.cc")
rodak_resolve_source(_rodak_src_22_relay_gpio_driver "iot_kit/relay_gpio_driver.cc")
rodak_resolve_source(_rodak_src_23_ssd1306_canvas "iot_kit/ssd1306_oled_canvas.cc")
rodak_resolve_source(_rodak_src_24_ssd1306_i2c "iot_kit/ssd1306_i2c_oled.cc")
rodak_resolve_include_dirs(_rodak_inc_MAIN MAIN)
rodak_resolve_include_dirs(_rodak_inc_OTA_STATE OTA_STATE)

# Pure C++20 target with zero ESP-IDF fake include paths: proves thing_capability.h,
# temp_humidity_codec.{h,cc}, and actuator_hub.{h,cc} remain free of ESP-IDF dependencies.
add_executable(rodakos_temp_humidity_codec_unit_tests
    temp_humidity_codec_test.cc
    "${APP_MODEL}/test_main.cc"
    "${_rodak_src_1_temp_humidity_codec}"
    "${_rodak_src_21_actuator_hub}"
    "${_rodak_src_23_ssd1306_canvas}"
)
target_include_directories(rodakos_temp_humidity_codec_unit_tests PRIVATE
    "${APP_MODEL}"
    ${_rodak_inc_MAIN}
)
set_target_properties(rodakos_temp_humidity_codec_unit_tests PROPERTIES
    CXX_STANDARD 20
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF
)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(rodakos_temp_humidity_codec_unit_tests PRIVATE
        -Wall -Wextra -Wpedantic -Werror
    )
endif()
add_test(NAME rodakos_temp_humidity_codec_unit COMMAND rodakos_temp_humidity_codec_unit_tests)
set_tests_properties(rodakos_temp_humidity_codec_unit PROPERTIES TIMEOUT 20)

# Complete production service integration target: compiles unmodified TempHumidityI2cSensor,
# SensorHubService, ActuatorHub, GpioRelayDriver, HeadlessStatusLed, LightService,
# MqttShadowEffectsHandler, and UnifiedMqttService against deterministic I2C, GPIO, RMT light,
# and ESP-MQTT host fakes.
add_executable(rodakos_iot_sensor_kit_tests
    iot_sensor_kit_test.cc
    fake_i2c.cc
    fake_gpio.cc
    "${APP_MODEL}/test_main.cc"
    "${MQTT}/host_runtime.cc"
    "${MQTT}/diagnostics_support.cc"
    "${LIGHT}/host_driver.cc"
    "${RODAK_THIRD_PARTY_CJSON_SOURCE}"
    "${_rodak_src_1_temp_humidity_codec}"
    "${_rodak_src_2_temp_humidity_i2c_sensor}"
    "${_rodak_src_3_sensor_hub_service}"
    "${_rodak_src_4_headless_status_led}"
    "${_rodak_src_5_unified_mqtt_service}"
    "${_rodak_src_6_mqtt_dispatch_handler}"
    "${_rodak_src_7_mqtt_ota_appearance_handler}"
    "${_rodak_src_8_mqtt_shadow_effects_handler}"
    "${_rodak_src_9_mqtt_stream_handler}"
    "${_rodak_src_10_server_trust_route}"
    "${_rodak_src_11_mqtt_command_ledger}"
    "${_rodak_src_12_mqtt_volume_effect}"
    "${_rodak_src_13_mqtt_light_effect}"
    "${_rodak_src_14_light_service}"
    "${_rodak_src_15_board_device_adapter}"
    "${_rodak_src_16_mqtt_credential_refresh_policy}"
    "${_rodak_src_17_audio_output_service}"
    "${_rodak_src_18_realtime_voice_contract}"
    "${_rodak_src_19_voice_identity}"
    "${_rodak_src_20_audio_codec_output}"
    "${_rodak_src_21_actuator_hub}"
    "${_rodak_src_22_relay_gpio_driver}"
    "${_rodak_src_23_ssd1306_canvas}"
    "${_rodak_src_24_ssd1306_i2c}"
)
target_include_directories(rodakos_iot_sensor_kit_tests BEFORE PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/fakes"
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${MQTT}/fakes"
    "${MQTT}"
    "${LIGHT}/fakes"
    "${LIGHT}"
    "${APP_MODEL}/fakes"
    "${APP_MODEL}"
    "${RODAK_THIRD_PARTY_CJSON_DIR}"
    ${_rodak_inc_MAIN}
    ${_rodak_inc_OTA_STATE}
)
target_compile_features(rodakos_iot_sensor_kit_tests PRIVATE cxx_std_20)
target_link_libraries(rodakos_iot_sensor_kit_tests PRIVATE Threads::Threads ${MBEDCRYPTO_LIBRARY})
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(rodakos_iot_sensor_kit_tests PRIVATE
        -Wall -Wextra -Wpedantic -Werror
    )
endif()
add_test(NAME rodakos_iot_sensor_kit COMMAND rodakos_iot_sensor_kit_tests)
set_tests_properties(rodakos_iot_sensor_kit PROPERTIES TIMEOUT 60)

# Stage B intra-module leaf driver trimming verification under strict ESP-IDF sdkconfig semantics
# (where bool=n options are omitted/#undef rather than defined to 0).
function(rodak_add_iot_stage_b_test target_name test_name)
    add_executable(${target_name}
        stage_b_trim_test.cc
        fake_i2c.cc
        fake_gpio.cc
        "${APP_MODEL}/test_main.cc"
        "${MQTT}/host_runtime.cc"
        "${MQTT}/diagnostics_support.cc"
        "${_rodak_src_1_temp_humidity_codec}"
        "${_rodak_src_2_temp_humidity_i2c_sensor}"
        "${_rodak_src_21_actuator_hub}"
        "${_rodak_src_22_relay_gpio_driver}"
    )
    target_include_directories(${target_name} BEFORE PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/fakes"
        "${CMAKE_CURRENT_SOURCE_DIR}"
        "${MQTT}/fakes"
        "${MQTT}"
        "${LIGHT}/fakes"
        "${LIGHT}"
        "${APP_MODEL}/fakes"
        "${APP_MODEL}"
        ${_rodak_inc_MAIN}
    )
    target_compile_features(${target_name} PRIVATE cxx_std_20)
    target_compile_definitions(${target_name} PRIVATE ${ARGN})
    target_link_libraries(${target_name} PRIVATE Threads::Threads)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(${target_name} PRIVATE
            -Wall -Wextra -Wpedantic -Werror
        )
    endif()
    add_test(NAME ${test_name} COMMAND ${target_name})
    set_tests_properties(${test_name} PROPERTIES TIMEOUT 20)
endfunction()

rodak_add_iot_stage_b_test(
    rodakos_iot_stage_b_sht3x_only_tests
    rodakos_iot_stage_b_sht3x_only
    RODAKOS_IOT_STRICT_SDKCONFIG=1
    RODAK_TEST_STAGE_B_SHT3X_ONLY=1
    CONFIG_RODAKOS_IOT_DRIVER_SHT3X=1
    CONFIG_RODAKOS_IOT_SENSOR_POLL_INTERVAL_MS=5000
    CONFIG_RODAKOS_IOT_SENSOR_MIN_NOTIFY_INTERVAL_MS=1500
)

rodak_add_iot_stage_b_test(
    rodakos_iot_stage_b_aht20_only_tests
    rodakos_iot_stage_b_aht20_only
    RODAKOS_IOT_STRICT_SDKCONFIG=1
    RODAK_TEST_STAGE_B_AHT20_ONLY=1
    CONFIG_RODAKOS_IOT_DRIVER_AHT20=1
)

rodak_add_iot_stage_b_test(
    rodakos_iot_stage_b_strict_defaults_tests
    rodakos_iot_stage_b_strict_defaults
    RODAKOS_IOT_STRICT_SDKCONFIG=1
    RODAK_TEST_STAGE_B_STRICT_DEFAULTS=1
    CONFIG_RODAKOS_IOT_DRIVER_AHT20=1
    CONFIG_RODAKOS_IOT_DRIVER_SHT3X=1
    CONFIG_RODAKOS_IOT_DRIVER_RELAY=1
    CONFIG_RODAKOS_IOT_DRIVER_SSD1306=1
    CONFIG_RODAKOS_IOT_ACTUATOR_HUB=1
    CONFIG_RODAKOS_IOT_STATUS_LED=1
)

rodak_add_iot_stage_b_test(
    rodakos_iot_stage_b_host_legacy_tests
    rodakos_iot_stage_b_host_legacy
    RODAK_TEST_STAGE_B_HOST_LEGACY=1
    CONFIG_RODAKOS_IOT_DRIVER_SHT3X=0
)

# Double-off link proof: exactly the units the component registers with every leaf off (see the
# all_off registration case) plus host fakes; no sensor, codec, relay or SSD1306 unit is linked.
add_executable(rodakos_iot_stage_b_sensors_off_tests
    stage_b_trim_test.cc
    "${APP_MODEL}/test_main.cc"
    "${MQTT}/host_runtime.cc"
    "${MQTT}/diagnostics_support.cc"
    "${_rodak_src_3_sensor_hub_service}"
)
target_include_directories(rodakos_iot_stage_b_sensors_off_tests BEFORE PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/fakes"
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${MQTT}/fakes"
    "${MQTT}"
    "${LIGHT}/fakes"
    "${LIGHT}"
    "${APP_MODEL}/fakes"
    "${APP_MODEL}"
    ${_rodak_inc_MAIN}
)
target_compile_features(rodakos_iot_stage_b_sensors_off_tests PRIVATE cxx_std_20)
target_compile_definitions(rodakos_iot_stage_b_sensors_off_tests PRIVATE
    RODAKOS_IOT_STRICT_SDKCONFIG=1
    RODAK_TEST_STAGE_B_SENSORS_OFF=1
)
target_link_libraries(rodakos_iot_stage_b_sensors_off_tests PRIVATE Threads::Threads)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(rodakos_iot_stage_b_sensors_off_tests PRIVATE
        -Wall -Wextra -Wpedantic -Werror
    )
endif()
add_test(NAME rodakos_iot_stage_b_sensors_off COMMAND rodakos_iot_stage_b_sensors_off_tests)
set_tests_properties(rodakos_iot_stage_b_sensors_off PROPERTIES TIMEOUT 20)

# temp_humidity_i2c_sensor.cc refuses to compile when neither sensor driver resolved on, so a
# recipe cannot keep the unit while trimming both drivers.
add_library(rodakos_iot_sensor_unit_without_drivers OBJECT "${_rodak_src_2_temp_humidity_i2c_sensor}")
target_include_directories(rodakos_iot_sensor_unit_without_drivers BEFORE PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/fakes"
    "${MQTT}/fakes"
    "${LIGHT}/fakes"
    "${APP_MODEL}/fakes"
    ${_rodak_inc_MAIN}
)
target_compile_features(rodakos_iot_sensor_unit_without_drivers PRIVATE cxx_std_20)
target_compile_definitions(rodakos_iot_sensor_unit_without_drivers PRIVATE RODAKOS_IOT_STRICT_SDKCONFIG=1)
set_target_properties(rodakos_iot_sensor_unit_without_drivers PROPERTIES
    EXCLUDE_FROM_ALL ON EXCLUDE_FROM_DEFAULT_BUILD ON)
add_test(NAME rodakos_iot_stage_b_sensor_unit_rejects_no_driver
    COMMAND "${CMAKE_COMMAND}" --build "${CMAKE_BINARY_DIR}" --target rodakos_iot_sensor_unit_without_drivers)
set_tests_properties(rodakos_iot_stage_b_sensor_unit_rejects_no_driver PROPERTIES
    PASS_REGULAR_EXPRESSION "TempHumidityI2cSensor needs CONFIG_RODAKOS_IOT_DRIVER_AHT20")

# ---- Stage B component registration: rodakos_modules/rodakos_iot_kit/CMakeLists.txt in script mode ----
# Both IDF passes run the unmodified component file. The early-expansion pass has no Kconfig values
# yet, so it must register the full list with fixed REQUIRES; the configured pass trims the leaves.
get_filename_component(_rodak_iot_root "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
set(_rodak_iot_reg_script "${CMAKE_CURRENT_BINARY_DIR}/rodakos_iot_kit_registration.cmake")
file(WRITE "${_rodak_iot_reg_script}" [=[
cmake_minimum_required(VERSION 3.16)
set(_full canvas i2c_oled relay codec sensor hub led actuator)
set(_unit_canvas iot_kit/ssd1306_oled_canvas.cc)
set(_unit_i2c_oled iot_kit/ssd1306_i2c_oled.cc)
set(_unit_relay iot_kit/relay_gpio_driver.cc)
set(_unit_codec iot_kit/temp_humidity_codec.cc)
set(_unit_sensor iot_kit/temp_humidity_i2c_sensor.cc)
set(_unit_hub iot_kit/sensor_hub_service.cc)
set(_unit_led iot_kit/headless_status_led.cc)
set(_unit_actuator iot_kit/actuator_hub.cc)
set(_requires rodakos_core rodakos_cloud esp_board_manager esp_driver_i2c esp_driver_gpio esp_timer)
macro(idf_component_register)
    cmake_parse_arguments(_reg "" "" "SRCS;INCLUDE_DIRS;REQUIRES;PRIV_REQUIRES" ${ARGN})
    set(_got_srcs ${_reg_SRCS})
    set(_got_requires ${_reg_REQUIRES})
    set(_got_priv ${_reg_PRIV_REQUIRES})
    set(_got_registered TRUE)
endmacro()
function(expect_same label actual expected)
    list(SORT actual)
    list(SORT expected)
    if(NOT "${actual}" STREQUAL "${expected}")
        message(FATAL_ERROR "${label} mismatch\n  actual:   ${actual}\n  expected: ${expected}")
    endif()
endfunction()
# CONFIGS is "AHT20=y,SHT3X=,RELAY=y,SSD1306=": "" is the kconfgen form of a present bool n, and a
# leaf left out is a symbol absent from the resolved sdkconfig.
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
    if(_name STREQUAL "ACTUATOR_HUB" OR _name STREQUAL "STATUS_LED")
        set(CONFIG_RODAKOS_IOT_${_name} "${_value}")
    else()
        set(CONFIG_RODAKOS_IOT_DRIVER_${_name} "${_value}")
    endif()
endforeach()
set(CMAKE_BUILD_EARLY_EXPANSION ${EARLY})
set(_got_registered FALSE)
include("${COMPONENT}/CMakeLists.txt")
if(NOT _got_registered)
    message(FATAL_ERROR "component did not call idf_component_register")
endif()
set(_expect "")
foreach(_key IN LISTS EXPECT)
    list(APPEND _expect "${_unit_${_key}}")
endforeach()
expect_same("SRCS" "${_got_srcs}" "${_expect}")
expect_same("REQUIRES" "${_got_requires}" "${_requires}")
expect_same("PRIV_REQUIRES" "${_got_priv}" "")
foreach(_src IN LISTS _got_srcs)
    if(NOT EXISTS "${COMPONENT}/${_src}")
        message(FATAL_ERROR "registered source does not exist: ${_src}")
    endif()
endforeach()
message(STATUS "RODAK_IOT_REGISTRATION_OK")
]=])
function(rodak_add_iot_registration_test name early configs expect)
    add_test(NAME rodakos_iot_registration_${name}
        COMMAND "${CMAKE_COMMAND}" "-DCOMPONENT=${_rodak_iot_root}/rodakos_modules/rodakos_iot_kit"
                "-DEARLY=${early}" "-DCONFIGS=${configs}" "-DEXPECT=${expect}"
                -P "${_rodak_iot_reg_script}")
    if(ARGN)
        set_tests_properties(rodakos_iot_registration_${name} PROPERTIES
            PASS_REGULAR_EXPRESSION "${ARGN}")
    else()
        set_tests_properties(rodakos_iot_registration_${name} PROPERTIES
            PASS_REGULAR_EXPRESSION "RODAK_IOT_REGISTRATION_OK")
    endif()
endfunction()
set(_rodak_iot_full "canvas,i2c_oled,relay,codec,sensor,hub,led,actuator")
# Early expansion: no CONFIG at all, and CONFIG left over that says off, both register everything.
rodak_add_iot_registration_test(early_no_config 1 "" "${_rodak_iot_full}")
rodak_add_iot_registration_test(early_ignores_off 1 "AHT20=,SHT3X=,RELAY=,SSD1306=,ACTUATOR_HUB=,STATUS_LED=" "${_rodak_iot_full}")
rodak_add_iot_registration_test(all_on 0 "AHT20=y,SHT3X=y,RELAY=y,SSD1306=y,ACTUATOR_HUB=y,STATUS_LED=y" "${_rodak_iot_full}")
rodak_add_iot_registration_test(env 0 "AHT20=y,SHT3X=y,RELAY=,SSD1306=,ACTUATOR_HUB=,STATUS_LED=y"
    "codec,sensor,hub,led")
rodak_add_iot_registration_test(oled_node 0 "AHT20=y,SHT3X=y,RELAY=,SSD1306=y,ACTUATOR_HUB=,STATUS_LED=y"
    "canvas,i2c_oled,codec,sensor,hub,led")
rodak_add_iot_registration_test(aht20_only 0 "AHT20=y,SHT3X=,RELAY=y,SSD1306=y,ACTUATOR_HUB=y,STATUS_LED=y" "${_rodak_iot_full}")
rodak_add_iot_registration_test(sht3x_only 0 "AHT20=,SHT3X=y,RELAY=y,SSD1306=y,ACTUATOR_HUB=y,STATUS_LED=y" "${_rodak_iot_full}")
rodak_add_iot_registration_test(sensors_off 0 "AHT20=,SHT3X=,RELAY=y,SSD1306=y,ACTUATOR_HUB=y,STATUS_LED=y"
    "canvas,i2c_oled,relay,led,actuator")
rodak_add_iot_registration_test(all_off 0 "AHT20=,SHT3X=,RELAY=,SSD1306=,ACTUATOR_HUB=,STATUS_LED=" "")
# A configured pass that lacks a leaf has not resolved this component's Kconfig: never "disabled".
foreach(_missing AHT20 SHT3X RELAY SSD1306 ACTUATOR_HUB STATUS_LED)
    set(_configs "")
    foreach(_leaf AHT20 SHT3X RELAY SSD1306 ACTUATOR_HUB STATUS_LED)
        if(NOT _leaf STREQUAL _missing)
            string(APPEND _configs "${_leaf}=y,")
        endif()
    endforeach()
    if(_missing STREQUAL "ACTUATOR_HUB" OR _missing STREQUAL "STATUS_LED")
        set(_expect_missing "rodakos_iot_kit: CONFIG_RODAKOS_IOT_${_missing} is missing")
    else()
        set(_expect_missing "rodakos_iot_kit: CONFIG_RODAKOS_IOT_DRIVER_${_missing} is missing")
    endif()
    rodak_add_iot_registration_test(missing_${_missing} 0 "${_configs}" "" "${_expect_missing}")
endforeach()
