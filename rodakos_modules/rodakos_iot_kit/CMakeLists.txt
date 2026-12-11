idf_component_register(
    SRCS
        "iot_kit/temp_humidity_codec.cc"
        "iot_kit/temp_humidity_i2c_sensor.cc"
        "iot_kit/sensor_hub_service.cc"
        "iot_kit/headless_status_led.cc"
    INCLUDE_DIRS "." "iot_kit"
    REQUIRES
        rodakos_core
        rodakos_cloud
        esp_board_manager
        esp_driver_i2c
        esp_driver_gpio
        esp_timer
)
