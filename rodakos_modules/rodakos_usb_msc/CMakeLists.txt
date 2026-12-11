idf_component_register(
    SRCS
        "usb_msc_mode.cc"
    INCLUDE_DIRS "."
    REQUIRES
        rodakos_core
        rodakos_storage
        esp_tinyusb
        fatfs
        sdmmc
        esp_board_manager
        esp_driver_gpio
        nvs_flash
)
