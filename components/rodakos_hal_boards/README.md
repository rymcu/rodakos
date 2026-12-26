# RodakOS HAL 板级定义

[English](../../docs/en/components/rodakos_hal_boards.md)

本组件维护 RodakOS 的板级定义文件。`components/esp_board_manager` 负责生成配置表、注册设备并管理外设生命周期。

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

默认板型为 `rymcu_bigsmart`。在仓库根目录激活 ESP-IDF 6.0.2 后，运行 `./generate_board_config.ps1 -Board <board>` 或 `./build_rodakos.ps1 -Board <board>` 即可显式选择四款受支持板型之一。`components/gen_bmgr_codes/` 与 `build/rodakos_selected_board.cmake` 为构建期生成产物，不纳入 Git 版本控制，切换板型或执行 `-Product` / `-Amend` 时会自动重新生成。

## 来源与许可证

本组件提取自 ESP-Brookesia `hal/brookesia_hal_boards` 0.7.5（`02d1db90d4cdb232850c50c3b179fefccfaba420`），并加入 RodakOS 板级清单（`board.json`）与 `rymcu/ESP32-Open` 系列板级定义。Apache-2.0 许可条款见 [license.txt](license.txt)。独立的 `components/esp_board_manager` 组件保留其自身的许可证与上游来源记录。
