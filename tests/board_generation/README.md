# 板级生成、多板型选择与条件补丁回归

在仓库根目录运行：

```powershell
python -m unittest discover -s tests/board_generation
```

或在 WSL 中运行：

```bash
python3 -m unittest discover -s tests/board_generation
```

需要 Python 的 PyYAML、CMake，以及（用于 PowerShell 脚本路径归一化与参数校验子用例的）`pwsh` 或 `powershell`。

测试覆盖四款受支持板型（默认 `rymcu_bigsmart` 以及 `rymcu/ESP32-Open` 三款无屏板型 `rymcu_esp32_devkitc`、`rymcu_esp32c3_devkitm_1`、`rymcu_esp32s3_devkitc_1`）：

- BigSmart 默认不变性：`setup_device.c` 仅由 `rodakos_hal_boards` 注册，`REQUIRES` 保持完整显示/触摸/IO 扩展依赖，`sdkconfig.defaults` 与 `partitions_16m.csv` 保持原样。
- 三款 `ESP32-Open` 板级 YAML 经真实 Board Manager 外设/设备解析器生成预期芯片目标、BOOT 按键（`long_press_time=5000`、`short_press_time=300`）、WS2812 RGB 灯（`board_rgb`）与 I2C Master 引脚，且 `ESP32-WROOM-32` 不触碰内部 SPI Flash 引脚 `GPIO6..11`。
- `components/rodakos_hal_boards/CMakeLists.txt` 与根 `CMakeLists.txt` 支持 `RODAKOS_BOARD` 与 `build/rodakos_selected_board.cmake` 持久化；三款无屏板型仅请求 `esp_board_manager` + `driver`，跳过 LVGL / Codec / Screen-JPEG / Camera-DVP / AES-DMA 补丁并保留 MQTT / WebSocket（按需）/ cJSON 补丁。
- `partitions_4m_ab.csv` 严格使用十六进制偏移与大小且完全位于 `0x400000`（4 MiB）内；`sdkconfig.defaults.headless` 启用 4 MB Direct A/B 回滚与内部 RAM 分配且不启用 `CONFIG_SPIRAM`。
- `fix_gen_paths.ps1` 与 `generate_board_config.ps1` 路径归一化幂等且板型参数校验严密，不污染仓库追踪文件。
