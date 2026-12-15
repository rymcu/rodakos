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
