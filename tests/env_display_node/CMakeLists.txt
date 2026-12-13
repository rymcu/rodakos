cmake_minimum_required(VERSION 3.16)
project(rodakos_env_display_node_tests LANGUAGES C CXX)
enable_testing()
find_package(Threads REQUIRED)
find_library(MBEDCRYPTO_LIBRARY mbedcrypto REQUIRED)

set(APP_MODEL "${CMAKE_CURRENT_SOURCE_DIR}/../app_model")
set(MQTT "${CMAKE_CURRENT_SOURCE_DIR}/../mqtt_volume_service")
set(LIGHT "${CMAKE_CURRENT_SOURCE_DIR}/../light_service")
set(ENV_PROD "${CMAKE_CURRENT_SOURCE_DIR}/../../products/env_display_node")
include("${CMAKE_CURRENT_SOURCE_DIR}/../cmake/rodak_sources.cmake")

rodak_resolve_source(_rodak_src_actor "phone_os/app_actor_loop.cc")
rodak_resolve_source(_rodak_src_user_app "phone_os/user_app.cc")
rodak_resolve_source(_rodak_src_user_app_rt "phone_os/user_app_runtime.cc")
rodak_resolve_source(_rodak_src_unified_mqtt "phone_os/unified_mqtt_service.cc")
rodak_resolve_source(_rodak_src_mqtt_dispatch "phone_os/mqtt_dispatch_handler.cc")
rodak_resolve_source(_rodak_src_mqtt_ota "phone_os/mqtt_ota_appearance_handler.cc")
rodak_resolve_source(_rodak_src_mqtt_shadow "phone_os/mqtt_shadow_effects_handler.cc")
rodak_resolve_source(_rodak_src_mqtt_stream "phone_os/mqtt_stream_handler.cc")
rodak_resolve_source(_rodak_src_server_trust_route "phone_os/server_trust_route.cc")
rodak_resolve_source(_rodak_src_mqtt_ledger "phone_os/mqtt_command_ledger.cc")
rodak_resolve_source(_rodak_src_mqtt_vol "phone_os/mqtt_volume_effect.cc")
rodak_resolve_source(_rodak_src_mqtt_light "phone_os/mqtt_light_effect.cc")
rodak_resolve_source(_rodak_src_light "phone_os/light_service.cc")
rodak_resolve_source(_rodak_src_board_adapter "rodakos_adapters/board_device_adapter.cc")
rodak_resolve_source(_rodak_src_cred_policy "phone_os/mqtt_credential_refresh_policy.cc")
rodak_resolve_source(_rodak_src_audio_out "phone_os/audio_output_service.cc")
rodak_resolve_source(_rodak_src_voice_contract "phone_os/realtime_voice_contract.cc")
rodak_resolve_source(_rodak_src_voice_id "phone_os/voice_identity.cc")
rodak_resolve_source(_rodak_src_codec_out "rodakos_adapters/audio_codec_output.cc")
rodak_resolve_include_dirs(_rodak_inc_MAIN MAIN)
rodak_resolve_include_dirs(_rodak_inc_OTA_STATE OTA_STATE)
rodak_resolve_include_dirs(_rodak_inc_FONTS FONTS)

add_executable(rodakos_env_display_node_tests
    env_display_app_test.cc
    compact_display_session_test.cc
    env_display_ui_test.cc
    "${ENV_PROD}/env_display_ui.cc"
    "${ENV_PROD}/env_display_app.cc"
    "${APP_MODEL}/test_main.cc"
    "${MQTT}/host_runtime.cc"
    "${MQTT}/diagnostics_support.cc"
    "${LIGHT}/host_driver.cc"
    "${RODAK_THIRD_PARTY_CJSON_SOURCE}"
    "${_rodak_src_actor}"
    "${_rodak_src_user_app}"
    "${_rodak_src_user_app_rt}"
    "${_rodak_src_unified_mqtt}"
    "${_rodak_src_mqtt_dispatch}"
    "${_rodak_src_mqtt_ota}"
    "${_rodak_src_mqtt_shadow}"
    "${_rodak_src_mqtt_stream}"
    "${_rodak_src_server_trust_route}"
    "${_rodak_src_mqtt_ledger}"
    "${_rodak_src_mqtt_vol}"
    "${_rodak_src_mqtt_light}"
    "${_rodak_src_light}"
    "${_rodak_src_board_adapter}"
    "${_rodak_src_cred_policy}"
    "${_rodak_src_audio_out}"
    "${_rodak_src_voice_contract}"
    "${_rodak_src_voice_id}"
    "${_rodak_src_codec_out}"
)
target_include_directories(rodakos_env_display_node_tests BEFORE PRIVATE
    "${ENV_PROD}"
    "${CMAKE_CURRENT_SOURCE_DIR}/fakes"
    "${MQTT}/fakes" "${MQTT}" "${LIGHT}/fakes" "${LIGHT}"
    "${APP_MODEL}/fakes" "${APP_MODEL}" "${RODAK_THIRD_PARTY_CJSON_DIR}"
    ${_rodak_inc_MAIN} ${_rodak_inc_OTA_STATE} ${_rodak_inc_FONTS}
)
target_compile_features(rodakos_env_display_node_tests PRIVATE cxx_std_20)
target_link_libraries(rodakos_env_display_node_tests PRIVATE Threads::Threads ${MBEDCRYPTO_LIBRARY})
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(rodakos_env_display_node_tests PRIVATE -Wall -Wextra -Wpedantic)
endif()
add_test(NAME rodakos_env_display_node COMMAND rodakos_env_display_node_tests)
set_tests_properties(rodakos_env_display_node PROPERTIES TIMEOUT 60)
