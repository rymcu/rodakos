# RodakOS HAL Boards

[English](README.md)

本组件维护 RodakOS 板级定义。Board Manager 继续负责生成配置表、注册设备、共享外设和设备生命周期。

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

默认板型为 `rymcu_bigsmart`。在仓库根目录激活 ESP-IDF 6.0.2 后，可通过
`./generate_board_config.ps1 -Board <board>` 或 `./build_rodakos.ps1 -Board <board>`
显式选择四款受支持板型之一。`components/gen_bmgr_codes/` 与
`build/rodakos_selected_board.cmake` 均不纳入版本控制，切换板型时会自动重新生成。

## 来源与许可证

本组件最初提取自 ESP-Brookesia 的 `hal/brookesia_hal_boards` 0.7.5
（`02d1db90d4cdb232850c50c3b179fefccfaba420`），并加入 RodakOS 适配与
`rymcu/ESP32-Open` 系列板级定义。Apache-2.0 条款见 [license.txt](license.txt)；
独立的 `esp_board_manager` 组件继续保留自己的许可证与来源记录。
