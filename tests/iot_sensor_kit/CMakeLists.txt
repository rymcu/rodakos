cmake_minimum_required(VERSION 3.16)
project(rodakos_iot_sensor_kit_tests LANGUAGES C CXX)
enable_testing()
find_package(Threads REQUIRED)
find_library(MBEDCRYPTO_LIBRARY mbedcrypto REQUIRED)

set(APP_MODEL "${CMAKE_CURRENT_SOURCE_DIR}/../app_model")
set(MQTT "${CMAKE_CURRENT_SOURCE_DIR}/../mqtt_volume_service")
set(LIGHT "${CMAKE_CURRENT_SOURCE_DIR}/../light_service")
include("${CMAKE_CURRENT_SOURCE_DIR}/../cmake/rodak_sources.cmake")
set(MAIN "${RODAK_MAIN_DIR}")

# Pure C++17 target with zero ESP-IDF fake include paths: proves thing_capability.h and
# temp_humidity_codec.{h,cc} remain free of ESP-IDF dependencies.
add_executable(rodakos_temp_humidity_codec_unit_tests
    temp_humidity_codec_test.cc
    "${APP_MODEL}/test_main.cc"
    "${MAIN}/iot_kit/temp_humidity_codec.cc"
)
target_include_directories(rodakos_temp_humidity_codec_unit_tests PRIVATE
    "${APP_MODEL}"
    "${MAIN}"
)
set_target_properties(rodakos_temp_humidity_codec_unit_tests PROPERTIES
    CXX_STANDARD 17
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
# SensorHubService, HeadlessStatusLed, LightService, MqttShadowEffectsHandler, and
# UnifiedMqttService against deterministic I2C, RMT light, and ESP-MQTT host fakes.
add_executable(rodakos_iot_sensor_kit_tests
    iot_sensor_kit_test.cc
    fake_i2c.cc
    "${APP_MODEL}/test_main.cc"
    "${MQTT}/host_runtime.cc"
    "${MQTT}/diagnostics_support.cc"
    "${LIGHT}/host_driver.cc"
    "${RODAK_THIRD_PARTY_CJSON_SOURCE}"
    "${MAIN}/iot_kit/temp_humidity_codec.cc"
    "${MAIN}/iot_kit/temp_humidity_i2c_sensor.cc"
    "${MAIN}/iot_kit/sensor_hub_service.cc"
    "${MAIN}/iot_kit/headless_status_led.cc"
    "${MAIN}/phone_os/unified_mqtt_service.cc"
    "${MAIN}/phone_os/mqtt_dispatch_handler.cc"
    "${MAIN}/phone_os/mqtt_ota_appearance_handler.cc"
    "${MAIN}/phone_os/mqtt_shadow_effects_handler.cc"
    "${MAIN}/phone_os/mqtt_stream_handler.cc"
    "${MAIN}/phone_os/server_trust_route.cc"
    "${MAIN}/phone_os/mqtt_command_ledger.cc"
    "${MAIN}/phone_os/mqtt_volume_effect.cc"
    "${MAIN}/phone_os/mqtt_light_effect.cc"
    "${MAIN}/phone_os/light_service.cc"
    "${MAIN}/rodakos_adapters/board_device_adapter.cc"
    "${MAIN}/phone_os/mqtt_credential_refresh_policy.cc"
    "${MAIN}/phone_os/audio_output_service.cc"
    "${MAIN}/phone_os/realtime_voice_contract.cc"
    "${MAIN}/phone_os/voice_identity.cc"
    "${MAIN}/rodakos_adapters/audio_codec_output.cc"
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
    "${MAIN}"
    "${MAIN}/../components/rodak_ota_state/include"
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
