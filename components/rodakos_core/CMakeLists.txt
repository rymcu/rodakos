idf_component_register(
    SRCS
        "settings.cc"
        "factory_reset.cc"
        "rodakos_adapters/board_device_adapter.cc"
        "rodakos_adapters/wifi_adapter.cc"
        "rodakos_adapters/wifi_config.cc"
        "rodakos_adapters/wifi_connection_policy.cc"
        "phone_os/battery_level_model.cc"
        "phone_os/battery_monitor.cc"
        "phone_os/internal_work_slot.cc"
        "phone_os/light_service.cc"
        "phone_os/product_stage_runner.cc"
        "phone_os/task-retirement.cc"
        "phone_os/time_service.cc"
    INCLUDE_DIRS "." "rodakos_adapters" "phone_os"
    REQUIRES
        nvs_flash
        esp_wifi
        esp_adc
        esp_netif
        lwip
        esp_board_manager
        esp_driver_gpio
        esp_timer
        heap
        spi_flash
        led_strip
        button
)
idf_build_get_property(_rodak_board_json RODAKOS_BOARD_JSON)
if(NOT _rodak_board_json OR _rodak_board_json STREQUAL "NOTFOUND")
    set(_rodak_board_json
        "${CMAKE_CURRENT_LIST_DIR}/../rodakos_hal_boards/boards/rymcu/rymcu_bigsmart/board.json")
endif()
if(NOT EXISTS "${_rodak_board_json}")
    message(FATAL_ERROR "Missing RODAKOS_BOARD_JSON '${_rodak_board_json}'")
endif()

file(READ "${_rodak_board_json}" _rodak_bj_text)
string(JSON _rodak_board GET "${_rodak_bj_text}" "board")
string(JSON _rodak_is_headless GET "${_rodak_bj_text}" "headless")
string(JSON _rodak_ota_mode GET "${_rodak_bj_text}" "ota_mode")
string(JSON _rodak_ota_target_slot GET "${_rodak_bj_text}" "ota_target_slot")
string(JSON _rodak_console GET "${_rodak_bj_text}" "console")
string(JSON _rodak_product_key GET "${_rodak_bj_text}" "product_key")
string(JSON _rodak_board_type GET "${_rodak_bj_text}" "board_type")
string(JSON _rodak_device_name GET "${_rodak_bj_text}" "device_name")
string(JSON _rodak_hw_version GET "${_rodak_bj_text}" "hardware_version")

set(_rodak_ota_direct_ab 0)
if(_rodak_ota_mode STREQUAL "direct_ab")
    set(_rodak_ota_direct_ab 1)
endif()

target_compile_definitions(${COMPONENT_LIB} PUBLIC
    RODAKOS_OTA_DIRECT_AB=${_rodak_ota_direct_ab}
    RODAKOS_BOARD_NAME="${_rodak_board}"
    RODAKOS_PRODUCT_KEY="${_rodak_product_key}"
    RODAKOS_BOARD_TYPE="${_rodak_board_type}"
    RODAKOS_DEVICE_DISPLAY_NAME="${_rodak_device_name}"
    RODAKOS_HARDWARE_VERSION="${_rodak_hw_version}"
    RODAKOS_OTA_TARGET_SLOT="${_rodak_ota_target_slot}"
)
if(_rodak_is_headless)
    target_compile_definitions(${COMPONENT_LIB} PUBLIC RODAKOS_HEADLESS=1)
endif()
if(_rodak_console STREQUAL "uart")
    target_compile_definitions(${COMPONENT_LIB} PUBLIC RODAKOS_CONSOLE_UART=1)
elseif(_rodak_console STREQUAL "dual_uart_usb_jtag")
    target_compile_definitions(${COMPONENT_LIB} PUBLIC RODAKOS_CONSOLE_DUAL_UART_USB_JTAG=1)
endif()

idf_build_get_property(_rodak_release_tests RODAKOS_RELEASE_TESTS)
if(_rodak_release_tests OR RODAKOS_RELEASE_TESTS)
    target_compile_definitions(${COMPONENT_LIB} PUBLIC RODAKOS_RELEASE_TESTS=1)
endif()
