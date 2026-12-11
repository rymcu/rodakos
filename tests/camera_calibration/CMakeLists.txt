cmake_minimum_required(VERSION 3.16)
project(rodakos_camera_calibration_tests LANGUAGES C CXX)
enable_testing()
include("${CMAKE_CURRENT_SOURCE_DIR}/../../tests/cmake/rodak_sources.cmake")
rodak_resolve_source(_rodak_src_1_camera_calibration "main/phone_os/camera_calibration.cc")
rodak_resolve_source(_rodak_src_2_setup_qr_decoder "main/phone_os/setup_qr_decoder.cc")
rodak_resolve_source(_rodak_src_3_setup_qr_payload "main/phone_os/setup_qr_payload.cc")
rodak_resolve_source(_rodak_src_4_serial_provisioning_protocol "main/phone_os/serial_provisioning_protocol.cc")
rodak_resolve_source(_rodak_src_5_decode "components/quirc/lib/decode.c")
rodak_resolve_source(_rodak_src_6_identify "components/quirc/lib/identify.c")
rodak_resolve_source(_rodak_src_7_quirc "components/quirc/lib/quirc.c")
rodak_resolve_source(_rodak_src_8_version_db "components/quirc/lib/version_db.c")
rodak_resolve_include_dirs(_rodak_inc_MAIN MAIN)
rodak_resolve_include_dirs(_rodak_inc_QUIRC QUIRC)

add_executable(camera_calibration_tests
    ../app_model/test_main.cc
    camera_calibration_test.cc
    "${_rodak_src_1_camera_calibration}"
    "${_rodak_src_2_setup_qr_decoder}"
    "${_rodak_src_3_setup_qr_payload}"
    "${_rodak_src_4_serial_provisioning_protocol}"
    "${_rodak_src_5_decode}"
    "${_rodak_src_6_identify}"
    "${_rodak_src_7_quirc}"
    "${_rodak_src_8_version_db}"
)
target_include_directories(camera_calibration_tests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/../app_model"
    ${_rodak_inc_MAIN}
    ${_rodak_inc_QUIRC}
)
# Match components/quirc/CMakeLists.txt so the host decodes with the firmware's float settings.
set_source_files_properties(
    "${_rodak_src_5_decode}"
    "${_rodak_src_6_identify}"
    "${_rodak_src_7_quirc}"
    "${_rodak_src_8_version_db}"
    PROPERTIES COMPILE_DEFINITIONS "QUIRC_FLOAT_TYPE=float;QUIRC_USE_TGMATH")
# quirc_resize copies `min(old, new)` bytes from the old image, which is NULL with size 0 on the
# first resize. That memcpy is harmless; keep the vendored source unchanged and only stop UBSan
# from flagging it, so every other UBSan check still covers quirc.
if(CMAKE_C_FLAGS MATCHES "undefined" AND CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    set_source_files_properties("${_rodak_src_7_quirc}"
        PROPERTIES COMPILE_OPTIONS "-fno-sanitize=nonnull-attribute")
endif()
target_compile_definitions(camera_calibration_tests PRIVATE
    "RODAK_CALIBRATION_FIXTURES=\"${CMAKE_CURRENT_SOURCE_DIR}/fixtures\"")
target_compile_features(camera_calibration_tests PRIVATE cxx_std_17)
if(UNIX)
    target_link_libraries(camera_calibration_tests PRIVATE m)
endif()
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(camera_calibration_tests PRIVATE
        $<$<COMPILE_LANGUAGE:CXX>:-Wall -Wextra -Wpedantic>)
endif()
add_test(NAME rodakos_camera_calibration COMMAND camera_calibration_tests)
