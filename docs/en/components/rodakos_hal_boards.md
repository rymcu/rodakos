# RodakOS HAL Boards

[简体中文](../../../components/rodakos_hal_boards/README.md)

RodakOS maintains its board definitions in this component. `components/esp_board_manager` generates configuration tables, registers devices, and manages peripheral lifetimes.

```text
boards/
└── rymcu/
    ├── rymcu_bigsmart/
    │   ├── board.json
    │   ├── board_info.yaml
    │   ├── board_devices.yaml
    │   ├── board_peripherals.yaml
    │   ├── sdkconfig.defaults.board
    │   ├── setup_device.c
    │   └── components/esp_io_expander_pca9557/
    ├── rymcu_esp32_devkitc/
    │   ├── board.json
    │   ├── board_info.yaml
    │   ├── board_devices.yaml
    │   ├── board_peripherals.yaml
    │   └── sdkconfig.defaults.board
    ├── rymcu_esp32c3_devkitm_1/
    │   ├── board.json
    │   ├── board_info.yaml
    │   ├── board_devices.yaml
    │   ├── board_peripherals.yaml
    │   └── sdkconfig.defaults.board
    └── rymcu_esp32s3_devkitc_1/
        ├── board.json
        ├── board_info.yaml
        ├── board_devices.yaml
        ├── board_peripherals.yaml
        └── sdkconfig.defaults.board
```

`rymcu_bigsmart` is the default board. Activate ESP-IDF 6.0.2 in the repository root before configuring a board. Select one of the four supported boards with `./generate_board_config.ps1 -Board <board>` or `./build_rodakos.ps1 -Board <board>`. Git ignores generated files under `components/gen_bmgr_codes/` and `build/rodakos_selected_board.cmake`. Switching boards or passing `-Product` or `-Amend` regenerates those files.

## Source and License

RodakOS extracted this component from ESP-Brookesia `hal/brookesia_hal_boards` 0.7.5 (`02d1db90d4cdb232850c50c3b179fefccfaba420`). It adds RodakOS `board.json` manifests and `rymcu/ESP32-Open` board definitions. See [license.txt](../../../components/rodakos_hal_boards/license.txt) for Apache-2.0 terms. The separate `components/esp_board_manager` component keeps its own license and provenance.
