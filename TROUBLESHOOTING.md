# RodakOS 故障排查指南

[English](docs/en/TROUBLESHOOTING.md)

本文汇总当前固件构建、刷写与运行期常见故障的排查步骤，整合了早期迁移记录、速查卡以及触控与工具链专项说明。

## 未激活 ESP-IDF 环境

现象：

```text
idf.py: command not found
```

处理步骤：

在仓库根目录执行项目本地激活脚本，再核对当前会话的环境变量：

```powershell
cd D:\workspace\rodakos
. .\activate_idf.ps1
echo $env:IDF_PATH
idf.py --version
```

如果本机安装了多个 ESP-IDF 版本，先列出版本再显式指定 `v6.0.2`：

```powershell
. .\activate_idf.ps1 -List
. .\activate_idf.ps1 -Version v6.0.2
```

## 找不到板型 "rymcu_bigsmart"

现象：

```text
Board "rymcu_bigsmart" not found
```

原因：尚未运行 Board Manager 板级生成、生成产物过期，或未传入项目板级扩展目录。

处理步骤：

```powershell
. .\activate_idf.ps1 -Version v6.0.2
.\generate_board_config.ps1
idf.py build
```

若构建其他开发板或声明式产品，请传入 `-Board <board>`、`-Product <product>` 或带 `board_amend.yaml` 的 `-Amend <dir>`。

## 生成代码仍指向 managed_components

现象：出现 `override_path` 报错，或 CMake 找不到 `setup_device.c`。

原因：被 Git 忽略的 `components/gen_bmgr_codes/` 早于当前本地 Board Manager 或 ESP-IDF 6.0.2 基线生成。

处理步骤：

```powershell
. .\activate_idf.ps1 -Version v6.0.2
.\generate_board_config.ps1
idf.py build
```

必要时检查以下生成文件：

- `components/gen_bmgr_codes/idf_component.yml`
- `components/gen_bmgr_codes/CMakeLists.txt`

生成后的 CMake 依赖必须指向 `rodakos_hal_boards`，本地驱动路径必须解析到 `components/rodakos_hal_boards/boards/rymcu/rymcu_bigsmart/` 内部。直接手改 `components/gen_bmgr_codes/` 会在下次生成时被覆盖，切勿恢复已移除的上游板级集合来迁就过期的生成依赖。

## Stage A 或 Post-Project CMake 配置失败

现象：

```text
Unknown RodakOS Stage A feature '<x>'
RodakOS Stage A feature '<x>' requires 'ui'
Stage A violation on board '...': disabled feature '...' still pulled component '...'
Post-project violation on ...: capability '...' requires ...
```

原因：Architecture V2.1–V2.3 在 CMake 配置期执行失败关闭（fail-closed）校验，同时核对 Stage A 特性配方与 `project()` 解析后的 Stage B `sdkconfig.cmake` 及 `BUILD_COMPONENTS`。`appearance` 与 `motion` 已从 `ui` 拆分为独立 Stage A 特性；声明式产品不允许在命令行传入与 `product.json` 不一致的 `-DRODAKOS_FEATURES`；当产品声明 `battery=true` 时，CMake 会校验 `CONFIG_ESP_BOARD_PERIPH_ADC_SUPPORT=y`、`CONFIG_RODAKOS_BATTERY_ADC=y`、`amend_dir/board_amend.yaml` 的路径边界与 `.rodakos_amend_hash` 摘要，以及 `gen_board_metadata.yaml` 中的单次采样外设 `adc_battery_voltage`（`type=adc`、`role=oneshot`）。

处理步骤：

- 在 [Architecture V2 蓝图](docs/architecture-v2-blueprint.md) 中核对 12 个合法 Stage A 特性名称及其前置依赖关系。
- 直接修改 `products/<product>/product.json`，不要从命令行覆盖 `RODAKOS_FEATURES`，或使用 `rodakos_studio.ps1` 可视化编辑与预检。
- 若 `components/gen_bmgr_codes/` 过期或 `.rodakos_amend_hash` 不匹配，重新运行 `.\generate_board_config.ps1`（产品构建加 `-Product <product>`）。

## 找不到 partitions_16m.csv

现象：

```text
FileNotFoundError: partitions_16m.csv
```

处理步骤：保持 `partitions_16m.csv` 位于仓库根目录。当前 16 MiB BigSmart 分区布局如下：

```csv
# Name,    Type, SubType, Offset,   Size,     Flags
nvs,       data, nvs,     0x9000,   0x6000,
otadata,   data, ota,     0xf000,   0x2000,
phy_init,  data, phy,     0x11000,  0x1000,
ota_state, data, nvs,     0x12000,  0x6000,
recovery,  app,  factory, 0x20000,  0x280000,
app,       app,  ota_0,   0x2a0000, 0xd50000,
coredump,  data, coredump,0xff0000, 0x10000,
```

4 MiB 无屏开发板与声明式产品默认使用根目录下的 `partitions_4m_ab.csv`（8 MiB / 16 MiB Direct A/B 模组可选 `partitions_8m_ab.csv` 与 `partitions_16m_ab.csv`）。

## 分区表超出 16MB 容量

现象：

```text
Partitions table occupies ... which does not fit in configured flash size 16MB
```

处理步骤：分区大小一律填写精确的十六进制字节数，不得简写为 `1M` 或 `15M`。当前 Recovery 分区为 `2.5 MiB`（`0x280000`），主应用 `ota_0` 分区为 `13.3125 MiB`（`0xd50000`）。

## Recovery 拒绝主镜像或屏幕常黑

现象：

```text
RodakRecovery: Bootloader rejected the main image; refusing an automatic retry
PhoneAppRegistry: App identity 'voice' conflicts between 'recorder' and 'assistant'
PhoneSystem: App registry validation failed
RodakOS: PhoneSystem start failed
```

`ESP_OTA_IMG_ABORTED` 表示主镜像曾进入首次 `PENDING_VERIFY` 启动，但在 `OtaUpdateService::ConfirmRunningImage()` 完成前发生了复位，本身并不直接说明 `ota_0` 字节损坏。屏幕常黑也可能是 LVGL 已启动，但应用注册表、Shell 或 Home 在构建桌面控件前初始化失败。

若应用注册表校验失败，请查看紧邻其前的 `PhoneAppRegistry` 日志。注册表在全局范围归一化并核查应用 ID、标题与别名，一旦冲突即阻止 Home 启动。早期的 Recorder/Assistant 黑屏回归正是由于两者同时声明了 `voice` 别名；现由 Recorder 使用录音专属别名，Assistant 保留 `voice`。此类编译期描述符冲突无法靠擦除 NVS 解决，必须重新编译并刷写修复后的固件。

在已部署 Recovery 布局的设备上构建最新签名包并执行受保护增量刷新：

```powershell
. .\activate_idf.ps1 -Version v6.0.2
.\build_ota_bundle.ps1 `
  -SigningKeyPath C:\secure\ota-dev-private.pem `
  -VerificationKeyPath C:\secure\ota-dev-public.pem `
  -SigningTaskNo <new-rodak-task> -SigningVersion <compiled-version>
.\flash_and_test.ps1 -Port COM3 -VerifyOnly
.\flash_and_test.ps1 -Port COM3 -NoMonitor
```

`-VerifyOnly` 只读核对设备端分区表与不可变 Recovery 哈希，不写入 Flash。默认刷新流程再次校验上述区域后，仅写入 `otadata` 与 `ota_0`，完整保留 `nvs` 与独立 `ota_state` 日志（日常开发也可使用 `.\flash_rodakos.ps1 -Mode PreserveNvs`）。仅在首次迁移至 Recovery 布局或确需清空全部设备状态时才传 `-Erase`。脚本会无断层抓取首次启动日志、确认 OTA 启动有效标记，并在启动失败或未完成时拒绝打开交互串口监视器。当镜像仍可能处于待验证状态时，切勿运行默认 `idf.py monitor`（启动时会复位目标板）；仅在确认正常启动后使用 `idf.py -p COM3 monitor --no-reset`。

排查现场已中止（aborted）的镜像时，先回读并计算设备端镜像哈希。如果哈希与本地构建包一致，只需恢复包内的 `ota_data_initial.bin` 并抓取完整的 Recovery 到主镜像启动序列。务必保存第一次失败日志，后续复位会把真实启动错误覆盖为通用的 Recovery 拒绝日志。

## ESP-IDF 或 GCC 工具链版本不匹配

现象：环境门禁脚本报错、编译器路径异常，或误用非 6.0.2 锁定版本的 ESP-IDF 编译失败。

处理步骤：

```powershell
. .\activate_idf.ps1 -Version v6.0.2
.\assert_idf6_environment.ps1
.\generate_board_config.ps1
idf.py build
```

`assert_idf6_environment.ps1` 会校验精确的 ESP-IDF 6.0.2 版本以及 ESP-IDF `tools/tools.json` 锁定的 Xtensa GCC 工具链；构建 `rymcu_esp32c3_devkitm_1` 时还需同一安装目录下的 `riscv32-esp-elf-gcc`。早期 ESP-IDF 5.5.4 的 Clang 响应文件兼容补丁已不再属于当前构建链路。

## LCD 配置字段编译报错

现象：

```text
dev_display_lcd_config_t has no member named x_max
dev_display_lcd_config_t has no member named y_max
```

处理步骤：读取 `dev_display_lcd_config_t` 中的 `lcd_width` 与 `lcd_height` 字段：

```cpp
static PhoneUi ui(lcd_cfg->lcd_width, lcd_cfg->lcd_height);
```

## 背光 LEDC API 调用报错

现象：提示找不到 `dev_ledc_ctrl_set_brightness_percent` 或指针类型转换报错。

原因：Board Manager 的 LEDC 设备层仅暴露外设句柄，RodakOS 直接调用 ESP-IDF 原生 LEDC API 控制占空比亮度。

推荐写法：

```cpp
auto handle = static_cast<periph_ledc_handle_t*>(ledc_handle);
uint32_t duty = (brightness * 8191) / 100;
ledc_set_duty(handle->speed_mode, handle->channel, duty);
ledc_update_duty(handle->speed_mode, handle->channel);
```

## LVGL 死锁或黑屏

核查项：

- 查找 LCD 句柄前先执行 `esp_board_manager_init()`。
- 调用 `PhoneSystem::Start()` 前先完成 `lvgl_port_init()` 与 `lvgl_port_add_disp()`。
- 在 LVGL 显示端口就绪后再初始化并恢复背光亮度。
- BigSmart 上 LVGL 使用两块各 `lcd_width * 24` 像素的片内 RGB565 DMA 缓冲区（320 像素宽共占用 `30,720 B`，相比早期 40 行缓冲节省 `20,480 B` 供唤醒音频与加密 MQTT 使用）。排查内存压力时请保留启动日志中的行数与字节预算输出。增大缓冲会挤占片内 DMA RAM，减小缓冲则会把重绘拆分为更多次刷屏传输。
- LCD 配置启用 `.flags.swap_bytes = true` 完成 RGB565 字节序交换。

`main/main.cc` 中的预期初始化顺序：

```text
NVS
Pending factory reset (clears and re-initializes NVS)
USB MSC boot gate
Board Manager
Theme and PhoneUi
LVGL port and LCD
Touch cached polling
Fonts
Backlight
Services
PhoneSystem
```

## 内部 SRAM、任务栈与 PSRAM 压力

片内内存的真实瓶颈是**最大连续内部空闲块**（`internal_largest`、`dma_largest`），而非总空闲堆或 PSRAM 总量。请在打开相机及执行语音轮次前后对比 `Main health` 日志。

- **PSRAM 任务栈红线**：仅当任务绝不触碰 NVS、OTA 或直接读写 Flash 分区（含 `esp_partition_read()` 与 `esp_flash_read()`）时，才允许使用 `xTaskCreate*WithCaps(..., MALLOC_CAP_SPIRAM)` 将栈放入 PSRAM。Flash 操作期间会关闭缓存，若当前栈位于片外 RAM 将直接触发 IDF 断言崩溃。当前 `touch_poll`、`voice_light`、`btn_bind`、`qmi8658_motion` 与 `camera_capture` 使用 PSRAM 栈；为此 `btn_bind` 仅读取由 `Init` 加载并由 `SetBinding`/`ResetBinding` 同步更新的 RAM 缓存。`mqtt_worker`、`serial_prov` 与 `wake_notify` 会经云配置、WiFi 与配网链路访问 NVS，必须保持片内栈。
- **任务栈与按需热块预算**：`serial_prov` 栈大小设为 `8,192 B`（`kProvisioningTaskStackBytes`，修复 ESP32 DevKitC 首次写入 `server_trust` 时的栈溢出，COM7 实测 `stack_min_free=1,944 B`）。`sdkconfig.defaults.headless` 将 `CONFIG_ESP_MAIN_TASK_STACK_SIZE` 设为 `10240`，BigSmart 保持 `8192`。双频段 `WakeEchoFilter` 将静态 `State::hot` 放在对齐的 PSRAM 中，仅在强播放活跃期间按需申请与释放片内 SRAM 热表块。
- **远程控屏期间的相机抓拍 PSRAM 峰值**：`rodakos_modules/rodakos_rtc/phone_os/webrtc-peer-config.h` 将 `esp_peer` SCTP 发送/接收缓存配置从 `800 KiB`（`400 KiB` / `400 KiB`）下调至 `224 KiB`（发送 `160 KiB` / 接收 `64 KiB`）。`CameraService::PreviewTask` 复用 `latest_frame_.rgb565` 并原地翻转 180 度，消除每帧 `150 KiB` 的重复分配；`rodakos_modules/rodakos_jpeg_alloc/phone_os/jpeg_encode_gate.h` 中的 `JpegEncodeGate` 在 `DisplayService` 与 `CameraService::CaptureJpeg` 之间共享同一块对齐的 JPEG 输出暂存缓冲。
- **WithCaps 任务退出回收**：使用 `WithCaps` 创建的任务退出时必须走统一任务回收路径；直接调用 `vTaskDeleteWithCaps(nullptr)` 会临时创建片内清理任务，一旦片内内存不足即会中止。
- **大体积静态对象放置**：`app_main` 中的大型服务对象使用 `RODAK_EXT_BSS`（启用 `CONFIG_SPIRAM` 时展开为 `EXT_RAM_BSS_ATTR`）。若新增静态变量会被 IRAM 中断服务程序或关缓存路径访问，必须保留在片内 RAM。
- **LVGL 自定义分配器**：LVGL 启用 `CONFIG_LV_USE_CUSTOM_MALLOC` 并绑定 `rodakos_modules/rodakos_ui/phone_ui/lvgl_psram_alloc.c`，优先分配 PSRAM 并在不足时回退至普通片内堆，绝不挤占 `CONFIG_SPIRAM_MALLOC_RESERVE_INTERNAL` 保留的 DMA 池。LCD DMA 刷屏缓冲由 `esp_lvgl_port` 独立分配。开启 `RODAKOS_RELEASE_TESTS` 时，该分配器直接调用 LVGL 故障注入钩子。
- **WiFi 静态 RX 缓冲与 IPv6**：WiFi 静态 RX 缓冲属于片内硬件 DMA 缓冲（每块约 `1.6 KiB`，启用 `CONFIG_SPIRAM_TRY_ALLOCATE_WIFI_LWIP` 时默认 16 块），仅动态缓冲优先走 PSRAM。可信服务端发现与数字 IPv6 候选路由依赖 `CONFIG_LWIP_IPV6`，保持开启。

## 触控无响应

当前设计：启用 `CONFIG_ESP_BOARD_DEV_LCD_TOUCH_SUPPORT` 时，`main/main.cc` 装配 `rodakos_modules/rodakos_ui/phone_os/input_router.cc` 中的 `InputRouter`，以缓存轮询桥驱动 GT911，而不直接调用 `lvgl_port_add_touch()`，避免无 GT911 中断引脚的硬件在 LVGL 任务直接轮询时挂死 I2C 总线。

正常启动日志：

```text
Touch input registered with cached polling
```

若触控失效，请逐项检查：

- 确认生成的 Board Manager 配置中包含 `lcd_touch` 设备。
- 检查 GT911 的 I2C 地址与总线通信状态。
- 查看串口是否反复输出 `Touch read failed` 警告。
- 严禁在 LVGL 事件回调内直接发起 I2C 读取，一律读取缓存桥状态。

## SD 卡或相册显示为空

现象：

```text
sdmmc_init_ocr ... returned 0x107
Photos app shows no photos
```

核查项：

- 插入格式化为 FAT 文件系统的 SD 卡。
- 将图片放入 `/photos` 或 `/DCIM` 目录（Photos 同时支持根目录浅层回退扫描），支持 `.jpg`、`.jpeg`、`.png`、`.bmp`。
- `FileService` 按需挂载 Board Manager 的 `fs_sdcard` 设备。
- USB 读卡器模式走 `rodakos_modules/rodakos_usb_msc/usb_msc_mode.cc` 的启动早期门禁路径。

Photos 与 Files 将存储不可用、服务错误、读取失败与合法空目录区分展示。恢复 SD 卡后点击界面上的重试按钮；刷新失败会丢弃旧列表，防止点击失效条目。同步 I/O 与硬件边界详见 [相册与文件浏览](docs/media-browsing.md)。

### 音乐应用提示不可用或播放失败

Music 将合法空曲库与存储不可用或目录扫描失败严格区分。插入或修复 SD 卡后点击 **Songs → Refresh / Retry**。扫描失败会清空旧可播放列表，界面保留的历史曲目名不代表当前存储就绪；目录扫描在后台工作线程执行，不阻塞 LVGL 回调。

WAV 文件必须包含完整的 16 位 PCM 单声道或立体声帧及合法 RIFF 长度；MP3 文件必须包含完整可解码帧，解码器会自动剥离受支持的 ID3/APE 元数据。异步加载或硬件恢复播放失败时，界面直接展示具体错误原因并取消暂停态工作线程，便于再次点击重试。详见 [音乐播放](docs/music-playback.md)。

### 录音机停止后报错

点击 `Start` 仅提交异步录音任务。Recorder 只有在回写 WAV 数据长度与 RIFF 头并完成 `seek`、落盘、`flush` 与 `close` 全部成功后才显示 **Saved**。读写、音频焦点、任务、封尾或清理阶段的失败均会保留具体错误提示并允许重试；若取消录音时 `flush`、`close` 或删除残余文件失败，同样按错误展示，不会降级显示为 **Cancelled**。

Recorder 以独占方式创建录音文件路径，时间戳重名时尝试有限后缀，并在最终清理前持有路径租约以阻止协同的 `FileService` 删除、重命名或上传操作。`library_error` 仅代表后续目录重扫失败，不影响已显示 **Saved** 的录音文件。详见 [媒体保存边界](docs/media-save.md)。

### 拍照或网页上传提示文件冲突

相机拍照持短时 `FileService` I/O 锁并调用 `WriteNewFile`，仅在完整关闭文件后才发布成功结果。网页上传在接收、刷盘、关闭及失败清理全程持有路径租约。同一路径或父子路径上的并发协同写入会返回冲突错误，待另一操作结束后重试即可；冲突或单次写入失败不会破坏此前已保存成功的照片。

## 加载图片时内存不足

核查项：

- 确认 BigSmart 的 `sdkconfig` 已开启 `CONFIG_SPIRAM`。
- 压缩分辨率过大的原始图片。
- 检查 `ImageLibrary::LoadImage()` 的返回值。
- 使用 `FileService` 扫描得到的路径，不硬编码本地路径。

## WiFi 未自动重连

核查项：

- 必须经 Settings 页面的 `WiFiConfig` 保存凭据。
- 自动重连在 `PhoneSystem::Start()` 之后启动，因此开机早期日志可能先出现 UI 再连上 WiFi。
- 若 NVS 残留旧测试状态，可在 Settings 中清除凭据或重新擦除刷写。

## 音频、语音助手或相机不可用

上述服务均按需打开高开销硬件通道。若应用提示不可用：

- 核对 Board Manager 设备名：`audio_dac`、`audio_adc`、`camera`、`fs_sdcard`。
- 检查编解码器或摄像头初始化阶段的 I2C 报错。
- 确认 SD 卡内存在供 Music 与 Photos 读取的媒体文件。
- 排查语音唤醒与实时会话时，确认已嵌入 MultiNet 模型符号、存在 `components/json`，且启动日志报告已加载 `ni hao da ke` 命令。空闲待机状态下不得出现 `VoiceWs` 连接，WebSocket 仅在检测到唤醒词「你好达克」后按需建立。
- 若 ESP-SR 2.2.x 在 ESP-IDF 6 下链接报 `undefined reference to '_ctype_'`，请保留 `rodakos_modules/rodakos_voice/CMakeLists.txt` 中的链接器符号别名 `_ctype_=_ctype_b+127`，切勿改为 C 指针变量或直接修改 `managed_components/` 下的预编译库。

若检测到 GC0308 但启动预览报 `no mem for CAM DVP DMA receive buffer` 与 `Failed to start camera stream: Not enough space`，请检查**连续片内 DMA SRAM** 而非总空闲堆或 PSRAM。ESP32-S3 DVP 驱动即使在帧缓冲位于 PSRAM 时仍需一块片内 DMA 接收环；默认 `32,768 B` 上限在 320×240 RGB565 下要求 `30,720 B` 连续块，而常驻语音与网络运行时后最大连续块可能仅剩 `20,480 B`。

请在 `sdkconfig` 与 `sdkconfig.defaults` 中同时保持 `CONFIG_CAM_CTRL_DVP_DMA_BUFFER_SIZE=8192`（当前预览分辨率下仅需 `7,680 B` 接收环）。开启唤醒监听并在真机核对：`Starting camera stream` 会打印 DMA 预算，`Camera first frame ready` 证明首帧收流成功；随后在语音交互结束后重新打开相机，观察持续预览是否出现 DVP 溢出或出队错误。

若语音 WebSocket 能连上服务端但握手返回 HTTP 401（设备令牌过期），说明缓存的 AIoT 访问令牌已失效（服务端默认签发 600 秒有效期令牌）。新发起的语音会话会在建流前检查 `expiresIn` 并用已配对设备密钥刷新令牌；若刷新被拒绝则直接终止本次会话，既不打开 WebSocket 也不自动退回配对流程。

开机首次连接 MQTT 前会先刷新 bootstrap 配置，用服务端当前地址替换上一局域网残留的缓存地址。核对 `MQTT health: connected=1`、`Realtime voice session ready` 与 `Sent speech input start`。串口注入的模拟唤醒仅验证建连链路，声学唤醒率与完整语音播报仍须真人实测。

### 音量上报值与扬声器实际表现不一致

上报音量代表共享运行时目标值：编解码器关闭时先更新配置而不唤醒音频硬件，待下次打开播放通道时再生效；若编解码器处于打开态但底层写入失败，输出服务与 UI 缓存均回滚保留原值，建流首设音量失败也会一并中止并清理本次打开尝试。

构建期补丁覆盖层修复了锁定版本编解码器驱动吞掉错误码与污染缓存的问题。若配置期报错 `Codec volume overlay refused`，请按 [依赖与补丁维护](docs/dependency-maintenance.md) 解决上游版本或源码漂移，严禁绕过校验或手改 `managed_components/`。普通 MQTT 影子上报不含音量 `effectId` 或目标修订号，不能充当特定控制指令的回执；详见 [AIoT 实现说明](docs/aiot-implementation-notes.md)。

## USB 磁盘模式未生效

USB 磁盘模式并非普通应用运行态。在 Settings 中启用后会写入一次性启动标志，设备下次重启时在常规 UI 与后台服务启动前直接进入 TinyUSB MSC 模式。

若电脑未识别出磁盘：

- 在 Settings 启用模式后执行重启。
- 确认已插入可用 SD 卡。
- 确认 USB 线缆具备数据线而非仅供电线。
- 仅在板级配置显式声明了 MSC 启动按键时，才支持按键触发进入。

## 语音正常但 MQTT 持续重试

对于已写入服务端信任根（`server_trust`）的设备，先检查服务端绑定的 `.local` 主机名以及 HTTPS/MQTTS 监听端口。固件配网 `READY` 行必须宣告 `server_trust:1`，桌面端才会下发证书；DNS-SD `_rodak._tcp` 发现结果仅作为候选路由，TXT 记录中的服务端 ID 匹配绝不会跳过 TLS 校验。TLS 或认证失败会保留既有绑定，不得自动解绑或覆盖密钥。诊断与取证边界见 [可信服务端发现](docs/trusted-server-discovery.md)。

一旦信任锁存位开启后信任根记录缺失或无法读取，固件严格按失败关闭处理，常规网络重试不会自动修复，更不得自动清空 NVS 或接受新公钥。数字 IP/端口独立候选路由已实现并通过宿主机测试与真机恢复验证，带作用域的链路本地 IPv6 暂不支持。升级固件时请保留 NVS 并确保读取器兼容已存信任记录版本。

### 设备已绑定至不复存在的旧服务端

若串口反复打印 `couldn't get hostname for :rodak-<16 hex>.local` 与 `ServerDiscovery: Found 0 candidate route(s)`，常见原因是临时启动的服务端实例用独立数据目录执行过 USB 配网，而当前运行的服务端持有另一套证书身份。USB 配网不允许覆盖已锁存的信任根，普通解绑也会保留该信任根。

若原服务端数据目录仍在，重新启动原实例即可自动恢复连接；否则进入 **Settings → 恢复出厂设置** 并长按 IO10 键约 2 秒。该操作会在下次启动时清空默认 `nvs` 分区（WiFi、服务端信任与绑定、设备身份、Home 布局及全部偏好设置），同时保留固件、不可变 Recovery、`ota_state` 日志与 SD 卡内容。若原服务端仍可达，设备会先请求解绑；不可达时请在服务端手动移除旧设备记录，随后重新经 USB 配网。这是已锁存信任根设备切换服务端的唯一受支持方式，必须由用户现场按键确认。

MQTT 工作线程将 TCP 传输失败与认证拒绝独立计数：连续 3 次 TCP 连接失败后可触发 bootstrap 配置刷新（两次 TCP 恢复尝试间隔不少于 60 秒），一旦连接成功即清零计数；认证拒绝优先级始终高于 TCP 恢复。语音会话活跃期间会延后应用新配置与安全重启，待语音空闲后再按既定策略重启连接，期间不阻塞已入队的 MQTT 消息与遥测。历史 2026-09-28 包（`build/packages/ota/20260928-072926`，主镜像 SHA-256 `a006b10af123feae9aceae4c2516d01afa507a2d49e22f10f373e03c35530740`）的 75 秒断网恢复记录仅用于回溯当次实验，2026-10-01/02 设备基线请参见 [外观硬件验证](docs/appearance-verification.md)。

## 签名 OTA 与发版验证注意事项

生产 OTA 采用清单 v2 与可配置 RSA-2048 公钥，主固件与不可变 Recovery 必须嵌入相同的 `RODAK_OTA_PUBLIC_KEY`；未配置公钥的构建会拒绝 OTA 验签。打包签名参数见 [固件构建与刷写](docs/firmware-download.md)。已刷入旧公钥的不可变 Recovery 只能经有线刷写迁移，仅修改清单字段无法升级其验签器。默认构建不内置生产公钥，测试密钥通过不代表达到生产放行条件。

干净检出工作树后，Board Manager 默认递归扫描不会深入 `components/rodakos_hal_boards/boards/rymcu/rymcu_bigsmart`；`generate_board_config.ps1` 会显式传入 `--customer-path`、规范化生成路径并完成重配置，切勿手写板级设备表来掩盖缺失的 `g_esp_board_devices` 链接符号。

各模块清单显式锁定传递依赖版本（如 `rodakos_modules/rodakos_camera/idf_component.yml` 锁定 `esp_sccb_intf`、`usb_host_uvc` 与 `usb`，`rodakos_modules/rodakos_usb_msc/idf_component.yml` 锁定 `tinyusb`），并由 `tools/check_dependency_pins.py` 强制校验，防止新装 ESP-IDF 静默升级依赖。Linux 发布宿主机回归由 `tools/run_release_host_checks.sh` 驱动，需安装 CMake、Ninja、C++ 编译器、`libmbedtls-dev`、`ruff==0.15.12` 与 Python `cryptography`，并将 `RODAKOS_IDF_PATH`（或 `IDF_PATH`）指向 Linux 可见的 ESP-IDF 6.0.2 源码树（如 `/mnt/c/esp/v6.0.2/esp-idf`）。

测试专用的单次资源故障注入仅验证命名边界处的清理逻辑，不代表任意 LVGL 堆耗尽均可自愈。在真机实测结果写入 [OTA 发布就绪记录](docs/ota-release-readiness.md) 之前，该门禁与真实断电、有线签名迁移及 8 小时稳定性烤机均保持未关闭状态。
