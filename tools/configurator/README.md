# RodakOS 可视化裁剪与构建工作台（Studio）

[English](../../docs/en/tools/configurator.md)

`tools/configurator/` 提供零外部依赖的本地 Web 工作台，用于可视化配置 RodakOS Architecture V2.3 两阶段编译期裁剪、检视组件与托管包依赖有向无环图（DAG）、保存声明式 `products/<product>/` 产品清单，并驱动本地 ESP-IDF 6.0.2 编译与串口增量刷写。

## 快速启动

在仓库根目录打开 Windows PowerShell 运行启动脚本：

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\rodakos_studio.ps1
```

也可直接使用 Python 3.10+ 启动服务端：

```powershell
python tools/configurator/server.py
```

常用命令行参数：

- `--port 8765`（传入 `--port 0` 可自动分配空闲本地端口）
- `--no-browser`（仅启动本地服务，不自动打开默认浏览器）
- `--check-env`（输出检测到的板型、声明式产品与 ESP-IDF 6.0.2 环境基线 JSON 后退出）

## 变更审阅、草稿恢复与刷写保护

- **多标签隔离草稿备份与恢复**：未保存的自定义草稿按页面键隔离保存在浏览器 `localStorage` 中，刷新页面后顶部恢复栏会提示恢复草稿、向导步骤与工作区模式。内容完全一致的草稿自动合并为单条恢复项，超过 14 天的草稿自动清理。仅当 `tools/configurator/builder.py` 在 `configure`、`build` 或 `build_and_flash` 任务中记录产品落盘成功后，才清除已保存草稿；仅刷写任务、失败任务或已取消任务会保留原草稿备份。
- **单行顶栏与任务操作收拢**：顶栏在 `900 px` 及以上宽度保持单行布局，提供主「编译」按钮、键盘可达的「校验 / 保存 / 仅配置」下拉菜单、引导与专家双模式常驻的「停止」按钮，以及快捷刷写按钮。
- **无损预检与写入前差异对比**：「校验」将草稿暂存至 `build/_studio_validation/<id>/`，不改动 `products/` 目录。保存产品、生成配置与启动编译前均会展示文件差异供确认。
- **卡片网格刷写模式与风险提示**：向导第 5 步与刷写确认弹窗共用同一串口与卡片网格模式选择器。`VerifyOnly` 执行只读分区与镜像核验；`EraseAll` 卡片默认带红色边框与高风险警示标识，并在整片擦除前自动备份 `0x9000` NVS 至 `build/device-backup/`。
- **构建摘要一致性核验**：编译成功后会在固件旁写入 `studio_build.json` 记录配置摘要与镜像哈希。快捷刷写在配置变更、镜像变化或记录缺失时自动重编译；如果在 Studio 外部直接修改了 C/C++ 源码，请先手动触发重编译。宿主机与浏览器冒烟验证见 [配置器回归检查](../../tests/configurator/README.md)。

## 核心能力

1. **双模式工作区与三层硬件模组建模（`Board` -> `Module Spec` -> `Product`）**：
   - **五步引导向导**：按「1. 场景、板型与模组丝印型号 -> 2. 功能模块、传感器驱动与桌面应用 -> 3. 可视化外设与 GPIO 接线 -> 4. Flash 容量瘦身与配网方式 -> 5. 保存策略与编译刷写」渐进推进。含错误或警告的步骤显示状态角标，点击顶部状态胶囊可直接跳转至首个问题步骤，离开含冲突的步骤前会弹出提醒。
   - **唯一权威 PSRAM 推导**：通用开发板（`rymcu_esp32s3_devkitc_1`、`rymcu_esp32_devkitc`、`rymcu_esp32c3_devkitm_1`）提供模组丝印预设（`N4`、`N4R2`、`N8`、`N8R2`、`N8R8`、`N16R8`、`WROOM-32`、`WROVER`、`MINI-1`、`WROOM-02`）以及自定义 Flash（`partitions_4m_ab.csv` / `partitions_8m_ab.csv` / `partitions_16m_ab.csv`）与 PSRAM（`None` / `Quad` / `Octal`）选择。PSRAM 配置严格由模组规格推导：向导第 4 步显示只读摘要，专家模式锁定 `CONFIG_SPIRAM` 开关，不支持 PSRAM 的芯片自动隐藏编辑入口。
   - **专家工作台**：提供可折叠与拖拽宽度的左侧栏（快捷键 `[`）、顶部摘要条、底部构建终端（快捷键 `` ` ``）、一键专注画布与 Stage A/B 手风琴分组。
2. **零依赖本地 3D 核心板预览（`tools/configurator/static/board3d.js` 与 `tools/configurator/convert_obj_to_glb.py`）**：
   - **内置最小 Three.js 运行时**：直接由 `tools/configurator/static/vendor/three/` 提供本地 `three.module.js`、`OrbitControls`、`GLTFLoader` 与 `RoomEnvironment`，配合 `tools/configurator/static/models/` 下三款排针开发板的二进制 PBR `.glb` 模型（`rymcu_esp32c3_devkitm_1` 30 脚、`rymcu_esp32_devkitc` 38 脚、`rymcu_esp32s3_devkitc_1` 44 脚；整机形态 `rymcu_bigsmart` 自动隐藏 3D 排针舞台），无需安装 `node_modules`。
   - **2D/3D 引脚双向联动**：支持正面俯视、背面丝印与立体视角切换，按实时电气规则检查（DRC）状态高亮排针（自定义外设、板载总线/按键、红色脉冲冲突），并与 2D GPIO 矩阵悬停同步。
3. **Board Manager 外设与 GPIO 电气规则检查（`tools/configurator/peripherals.py`）**：
   - **实时引脚冲突定位**：跨 `esp32`、`esp32c3`、`esp32s3` 校验板载外设占用、SPI Flash/PSRAM 保留引脚、`esp32` `GPIO34..39` 仅输入无内部上拉限制、启动 Strapping 引脚、ADC1/ADC2 通道合法性、控制器端口/通道冲突与 I²C 7 位地址冲突，并在接线步骤提供可点击的冲突引脚定位链接。
   - **通用自定义外设与 `amend/` 双向读写**：可视化配置 `UART`（含 RS485）、`ADC`（`oneshot`）、`LEDC PWM`、辅助 `I²C`/`SPI` 总线与 `type: custom` 自定义设备，自动生成 C++20 `dev_custom_<name>_config_t` 调用示例及 `board_amend.yaml`、`peripherals_amend.yaml`、`devices_amend.yaml`、`setup_panel.c`，同时无损保留已有 `products/<id>/amend/` 中的自定义 C 钩子与原生 YAML 片段。
4. **两阶段细粒度编译期裁剪（Architecture V2.3）**：
   - **Stage A（`project()` 前模块图装配）**：管理 12 个可选特性模块（`iot_kit`、`storage`、`usb_msc`、`jpeg_alloc`、`ui`、`appearance`、`motion`、`audio`、`voice`、`camera`、`rtc`、`apps`），支持跨芯片 `ui` / `motion` / `apps`（`esp32`、`esp32c3`、`esp32s3`）、`appearance` PSRAM 芯片门禁、`camera` 与 `audio` 解耦及前置依赖自动补全。
   - **Stage B（模块内 Kconfig 叶子开关）**：管理 10 组共 40 项细粒度开关，涵盖 IoT 驱动叶子、存储恢复与 Web 文件、UI 字库与图标子集（如 `CJK_FONT` 约 1.2 MiB）、音频播放/录音、相机配网二维码与标定、语音唤醒（`LOCAL_WAKE` 约 2.1 MiB `srmodels.bin`）与前端处理、14 个可独立裁剪的内置 `PhoneApp`（`Home` 与 `Settings` 常驻）、云配网通道以及带 `adc_battery_voltage` 校验的 `battery=true` 能力。
5. **四列交互式依赖 DAG、隔离构建与安全刷写（`flash_rodakos.ps1`）**：
   - 四列 SVG 依赖图直观展示「目标入口 -> Stage A 模块 -> 必选系统核与 HAL -> 锁定版本托管组件」，点击节点即可高亮上下游依赖链。
   - 支持落盘构建 `products/<id>/`、不改动 `products/` 的临时配方隔离构建 `build/studio_<id>/`，以及板型隔离构建 `build/<board>/`。
   - 实时汇报 `rodakos.bin` 字节大小、SHA-256、`ota_0` 分区余量与 `build_components`，并在网页端直接枚举串口驱动 `flash_rodakos.ps1`（`PreserveNvs`、`AppOnly`、`SignedBundle`、`VerifyOnly`、`EraseAll` 与可选 `-VerifyBoot` 首启健康采集）。
