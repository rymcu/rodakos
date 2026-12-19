set(_rodak_iot_kit_srcs
    "iot_kit/actuator_hub.cc"
    "iot_kit/relay_gpio_driver.cc"
    "iot_kit/ssd1306_oled_canvas.cc"
    "iot_kit/ssd1306_i2c_oled.cc"
    "iot_kit/temp_humidity_codec.cc"
    "iot_kit/temp_humidity_i2c_sensor.cc"
    "iot_kit/sensor_hub_service.cc"
    "iot_kit/headless_status_led.cc"
)

# Stage B leaf trimming. The early-expansion pass runs before Kconfig has produced any value, so it
# registers the full list and REQUIRES never depends on CONFIG. A configured pass without one of the
# leaf symbols means this component's Kconfig was not resolved; that must not read as "disabled".
if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    foreach(_rodak_iot_leaf
            DRIVER_AHT20 DRIVER_SHT3X DRIVER_RELAY DRIVER_SSD1306 ACTUATOR_HUB STATUS_LED)
        if(NOT DEFINED CONFIG_RODAKOS_IOT_${_rodak_iot_leaf})
            message(FATAL_ERROR
                "rodakos_iot_kit: CONFIG_RODAKOS_IOT_${_rodak_iot_leaf} is missing from the "
                "resolved sdkconfig")
        endif()
    endforeach()
    if(NOT CONFIG_RODAKOS_IOT_ACTUATOR_HUB)
        list(REMOVE_ITEM _rodak_iot_kit_srcs "iot_kit/actuator_hub.cc")
    endif()
    if(NOT CONFIG_RODAKOS_IOT_STATUS_LED)
        list(REMOVE_ITEM _rodak_iot_kit_srcs "iot_kit/headless_status_led.cc")
    endif()
    if(NOT CONFIG_RODAKOS_IOT_DRIVER_RELAY)
        list(REMOVE_ITEM _rodak_iot_kit_srcs "iot_kit/relay_gpio_driver.cc")
    endif()
    if(NOT CONFIG_RODAKOS_IOT_DRIVER_SSD1306)
        list(REMOVE_ITEM _rodak_iot_kit_srcs
            "iot_kit/ssd1306_oled_canvas.cc"
            "iot_kit/ssd1306_i2c_oled.cc")
    endif()
    if(NOT CONFIG_RODAKOS_IOT_DRIVER_AHT20 AND NOT CONFIG_RODAKOS_IOT_DRIVER_SHT3X)
        list(REMOVE_ITEM _rodak_iot_kit_srcs
            "iot_kit/temp_humidity_codec.cc"
            "iot_kit/temp_humidity_i2c_sensor.cc"
            "iot_kit/sensor_hub_service.cc")
    endif()
endif()

idf_component_register(
    SRCS ${_rodak_iot_kit_srcs}
    INCLUDE_DIRS "." "iot_kit"
    REQUIRES
        rodakos_core
        rodakos_cloud
        esp_board_manager
        esp_driver_i2c
        esp_driver_gpio
        esp_timer
)
