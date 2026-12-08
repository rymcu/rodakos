# RodakOS HAL Boards

[中文说明](README_CN.md)

RodakOS owns the board definitions in this component. Board Manager remains
responsible for generated configuration tables, device registration and
peripheral lifetime management.

```text
boards/
└── rymcu/
    ├── rymcu_bigsmart/
    │   ├── board_info.yaml
    │   ├── board_devices.yaml
    │   ├── board_peripherals.yaml
    │   ├── sdkconfig.defaults.board
    │   ├── setup_device.c
    │   └── components/esp_io_expander_pca9557/
    ├── rymcu_esp32_devkitc/
    │   ├── board_info.yaml
    │   ├── board_devices.yaml
    │   ├── board_peripherals.yaml
    │   └── sdkconfig.defaults.board
    ├── rymcu_esp32c3_devkitm_1/
    │   ├── board_info.yaml
    │   ├── board_devices.yaml
    │   ├── board_peripherals.yaml
    │   └── sdkconfig.defaults.board
    └── rymcu_esp32s3_devkitc_1/
        ├── board_info.yaml
        ├── board_devices.yaml
        ├── board_peripherals.yaml
        ├── sdkconfig.defaults.board
        └── sdkconfig.psram.overlay
```

`rymcu_bigsmart` is the default board. Select one of the four supported boards
explicitly through `./generate_board_config.ps1 -Board <board>` or
`./build_rodakos.ps1 -Board <board>`. Generated configuration in
`components/gen_bmgr_codes/` and `build/rodakos_selected_board.cmake` is
gitignored and regenerated when switching boards.

## Source and license

This component was extracted from ESP-Brookesia's `hal/brookesia_hal_boards`
0.7.5 (`02d1db90d4cdb232850c50c3b179fefccfaba420`) with RodakOS adaptations and
additions for `rymcu/ESP32-Open` boards. See [license.txt](license.txt) for
Apache-2.0 terms. The separate `esp_board_manager` component retains its own
license and provenance.
