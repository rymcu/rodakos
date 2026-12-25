# RodakOS 系统架构

[English](en/architecture.md)

RodakOS 将固件清晰划分为三层：跨目标常驻的必选系统核心（`components/rodakos_core`、`components/rodakos_cloud`）、按需启用的功能模块（`rodakos_modules/*`），以及声明式产品层（`products/<product>/` 与 `main/`）。根 `CMakeLists.txt` 在 `project()` 之前执行 Stage A 模块选择，随后由 Stage B Kconfig 裁剪已启用模块内部的叶子驱动，详见 [架构 V2 蓝图](architecture-v2-blueprint.md) 与 [模块化 AIoT 与多开发板架构设计](modular-aiot-design.md)。无论是 Tier 2 旗舰手持设备（`rymcu_bigsmart` Phone OS）还是 Tier 1 标准 AIoT 节点（`rodak::RunStandardProduct`），均共享固定的 12 阶段启动执行器 `rodak::Run(...)`。

```mermaid
flowchart TD
  "app_main (rodak::Run / RunStandardProduct)" --> "NVS + Factory reset gate"
  "app_main (rodak::Run / RunStandardProduct)" --> "Optional USB MSC boot gate (rodakos_usb_msc)"
  "app_main (rodak::Run / RunStandardProduct)" --> "esp_board_manager (rodakos_hal_boards)"
  "esp_board_manager (rodakos_hal_boards)" --> "display_lcd / lcd_touch / board_rgb / buttons / i2c_master"
  "esp_board_manager (rodakos_hal_boards)" --> "audio_dac / audio_adc / fs_sdcard / camera"
  "app_main (rodak::Run / RunStandardProduct)" --> "Tier 2 Phone OS (rodakos_ui + rodakos_apps)"
  "app_main (rodak::Run / RunStandardProduct)" --> "Tier 1 Standard Product (UserApp + AppActorLoop + rodakos_iot_kit)"
  "Tier 2 Phone OS (rodakos_ui + rodakos_apps)" --> "PhoneUi / PhoneSystem / PhoneShell / Built-in Apps"
  "Tier 2 Phone OS (rodakos_ui + rodakos_apps)" --> "PhoneServices (Audio/Voice/Camera/WebRTC/Storage/Inbox)"
  "Tier 1 Standard Product (UserApp + AppActorLoop + rodakos_iot_kit)" --> "SensorHubService / ActuatorHub / HeadlessStatusLed"
  "PhoneServices (Audio/Voice/Camera/WebRTC/Storage/Inbox)" --> "rodakos_cloud (UnifiedMqtt + Provisioning + OTA)"
  "Tier 1 Standard Product (UserApp + AppActorLoop + rodakos_iot_kit)" --> "rodakos_cloud (UnifiedMqtt + Provisioning + OTA)"
  "rodakos_cloud (UnifiedMqtt + Provisioning + OTA)" --> "SD Recovery (ota_0) or Direct A/B (ota_ab)"
```

## 开发板、硬件抽象与产品层

硬件板级层由 RodakOS 维护的 `rodakos_hal_boards` 组件、Espressif Board Manager 及其生成代码共同构成。开发板定义与硬件初始化钩子收敛在板级组件内，运行时设备适配分别位于 `components/rodakos_core/rodakos_adapters/` 与各业务模块的 `rodakos_modules/*/rodakos_adapters/` 下；仓库中不存在并行的 `main/board/` 实现（禁止新增）。

### 开发板与产品清单

开发板（Board）描述 PCB、主控芯片、存储容量、分区布局与板载外设。`components/rodakos_hal_boards/boards/<vendor>/<board>/` 下的每个板级目录均包含 `board.json`、YAML 硬件描述文件与板级默认配置。

产品（Product）选定一块基础开发板，并在 `products/<product>/product.json` 中声明特性模块、引脚连线与 `UserApp` 业务源码。可选的 `products/<product>/amend/board_amend.yaml` 用于叠加扩展外设定义，`sdkconfig.defaults.user` 提供最高优先级的产品配置；每款产品默认在 `build/<product>/` 下拥有相互隔离的 `sdkconfig` 与 `dependencies.lock`。

| 示例产品 | 基础开发板 | 显示方案 |
| --- | --- | --- |
| `esp32_oled_button_node` | `rymcu_esp32_devkitc` | `iot_kit` 内的 `Ssd1306DisplaySession`（不依赖 LVGL） |
| `env_display_node` | `rymcu_esp32s3_devkitc_1` | 基于 LVGL 的 `CompactDisplaySession` |
| `esp32s3_devkitc_psram_node` | `rymcu_esp32s3_devkitc_1` | 无屏幕 |

### 运行时入口分层

两类产品均走 `rodak::Run(...)` 的固定 12 阶段时序，详见 [架构 V2 蓝图](architecture-v2-blueprint.md)：

- **Tier 1 标准产品（Standard）**：三款无屏 DevKit 基线与三款声明式产品示例统一调用 `rodak::RunStandardProduct(...)`。`main/headless_runtime.cc` 中的板级默认入口绑定 `kHeadlessDefaultApp`，声明式产品入口调用 `tools/generate_product_compose.py` 生成的 `ComposeStandard`，并在 `app_main` Actor 循环上串行执行用户回调。
- **Tier 2 高级产品（Advanced）**：BigSmart 调用 `rodak::Run(kBigSmartHooks)`，由专属钩子编排 USB 磁盘门禁、DMA 内存预留、桌面外壳与多媒体服务。默认构建使用根目录 `build/`、`dependencies.lock` 及 Recovery 签名打包刷写脚本；清单校验器同样为未来的复杂产品保留了 `tier: "advanced"`。

### 构建、刷写与可视化配置工具

- `generate_board_config.ps1` 与 `build_rodakos.ps1` 负责 Board Manager 代码生成（支持 `-Board` 与 `-Product`）、`-Amend` 目录哈希脏检查、按目标隔离 `build/<target>/` + `SDKCONFIG` + `DEPENDENCIES_LOCK`，以及生成路径归一化。
- `flash_rodakos.ps1` 提供跨 16 MiB 不可变 Recovery 与 4/8/16 MiB Direct A/B 分区架构的统一安全刷写，支持 `PreserveNvs`、`AppOnly`、`SignedBundle`、`VerifyOnly` 与 `EraseAll`（整片擦除前默认自动备份板端 NVS 至 `build/device-backup/`）。
- `rodakos_studio.ps1` 启动 `tools/configurator/` 下的本地 [可视化裁剪与构建工作台](../tools/configurator/README.md)，提供 `开发板 -> 模组规格 -> 产品` 三层硬件建模、2D/3D 引脚冲突检测、Stage A/B 裁剪依赖图、浏览器草稿恢复及一键编译刷写。
- `rodakos_hal_boards` 仅编译一次 BigSmart `setup_device.c`，生成组件依赖它并只编译生成表；`recovery/` 拥有仅依赖 `rodak_ota_state` 的独立工程构建。

## Phone OS 系统内核

`phone_os` 统一管理应用元数据、生命周期、导航路由与系统后台服务：

- `PhoneAppDescriptor`：静态描述应用元数据、角色、别名、分类、能力声明标签与工厂函数。
- `PhoneAppRegistry`：启动前校验应用 ID 唯一性与唯一 Home 角色，随后冻结注册表。
- `PhoneAppHost`：唯一应用生命周期持有者，负责顺序调用 `OnCreate`、`OnResume`、`OnPause` 与 `OnDestroy`，并在不向导航策略暴露应用实例的前提下转发重复按下 Home 键的可选钩子。
- `PhoneNavigation`：统筹应用启动、返回主屏、主题重建、锁屏、控制中心与外壳偏好路由。
- `PhoneShell`：在 `lv_layer_top()` 上挂载锁屏、控制中心与远程控制状态指示条，无需替换或销毁底部正在运行的应用；同时管理底部语音状态条（展示轮次进度，以及由 `VoiceCaptionTimeline` 按自然标点分页的 1–5 行回复字幕），在弹出外壳模态框、软键盘、全屏占底应用、Toast 提示或开启屏幕共享时自动礼让隐藏。
- `PhoneServices`：面向应用暴露的硬件与系统服务依赖容器。
- `DeviceCloudConfigService` 与 `CloudBindingCoordinator`：管理归属绑定、凭据刷新与可选的 USB 注入 TLS 信任根。有界 JSON 解析（`device_cloud_json`）、有状态 HTTP 传输（`device_cloud_http`）、无状态三命名空间 NVS 原语（`device_cloud_nvs`）与跨命名空间提交/回滚事务（`device_cloud_transactions`）统一收口在单一服务锁后，不引入额外锁或影子缓存。`CloudBindingCoordinator` 在 Settings 界面生命周期之外串行化绑定与解绑后台状态流转；单条活跃/待定记录把控可信端点晋升，有界 DNS-SD 发现结果仅提供待 TLS 校验的候选路由，HTTPS、MQTT、实时语音、OTA 与外观下载共用已安装的服务器信任锚点，详见 [可信服务器发现](trusted-server-discovery.md)。
- `AppearanceService`：负责发布端公钥锁定、SD 卡签名资源校验、有界启动加载、版本试运行与本地主题覆盖，独立于固件 OTA 并经 `PhoneServices` 暴露。

RodakOS 采用编译期静态链接应用模型，架构上的“可插拔”是指新应用只需注册描述符与工厂即可由主屏从注册表自动发现。原生能力标志仅作描述性元数据而非安全沙箱边界；未来若引入非授信小程序运行时，**必须**改用独立能力代理、分应用存储隔离、资源配额与签名包，严禁直接传入 `PhoneServices`。

主屏布局状态由 `rodakos_modules/rodakos_apps/apps/home/` 独立持有，包含严格版本化 JSON 编解码、纯精确 ID 模型、注册表对账、最多 8 页网格投影、短生命周期 NVS 存储、顶层离散重排、非嵌套文件夹命令、单次保存草稿会话（`HomeArrangeController`）、文件夹与 `All Apps` 模态框（`HomeCollectionModal`）、合并顶栏定时器，以及工厂注入的 `HomePageSession` 页码锚点。仅落盘成功的存储写入才会推进在线版本号，写入结果不确定时当次会话立即冻结编辑；用户排序与文件夹操作绝不改动静态 `PhoneAppDescriptor` 或注册表原始顺序。

主屏为每个投影页创建稳定容器壳，但仅为当前页及其相邻页驻留网格、按钮与文字子树。纯策略类 `HomePageRenderWindow` 与 `HomePageRenderPlan` 计算驻留窗口并固定按“当前页 -> 上一页 -> 下一页”顺序填充；`LV_EVENT_SCROLL_END` 后，`HomeApp` 投递 LVGL 异步刷新任务，先释放远端页子树再填充新窗口，且仅在相邻页已就绪时开放对应滑动方向。界面销毁前会主动取消挂起的异步刷新，防止导航切换或主题重建访问悬空对象；每次窗口切换与就绪日志均记录驻留页数、内部 SRAM 剩余字节与最大连续空闲块。

`tests/app_model/` 将生产级主屏编解码、模型、存储、注册表、宿主与导航代码同轻量宿主机桩联合编译，验证布局容量边界、持久化失败冻结、ID 校验、事务化生命周期顺序、主题重建、重入防护及 1–8 页驻留窗口裁剪。同一测试目标还编译真实的 `AudioOutputService`、`AudioService`、`AudioCodecOutput` 与 `AudioCodecInput`，覆盖音量错误透传、持有者音量上限（`LimitVolumeForOwner`）、配置缓存保留、原子相对调音、首次打开失败回滚及固定四槽位播放帧扩展。`tests/codec_volume/` 验证打补丁后的 `esp_codec_dev` I2S 协商在录音与播放同开时保持共享 TX DMA 环大小不变，并在底层驱动回调处注入故障验证音量修正与软件调音；`tests/voice_volume_service/` 编译真实 `VoiceAssistantService`、入站队列、I/O 循环、播放线程与重连协调器，覆盖早期初始化、`Stop` 取消、过期代际、会话台账重置以及扬声器阻塞时上行音频持续发送。详见 [依赖维护规范](dependency-maintenance.md)、[本地音频实测记录](ota-release-readiness.md#2026-10-06-local-audio-volume-validation) 与 [MQTT 音量关联回执](mqtt-volume-effects.md)。

`tests/home_ui/` 将生产级 `HomeApp`、模型存储、注册表、`PhoneUi`、布局、主题、`BootAnimation`、外观元数据编解码与 `SoftKeyboard` 接入 LVGL 9.3 内存 320x240 帧缓冲，用 LVGL 测试指针驱动真实控件事件树，覆盖点击防抖、单页/跨页拖拽抑制、双向翻页、长按编排、取消/完成持久化、重复按 Home、主题重建、键盘几何尺寸、96/97 应用 `All Apps`、相邻页异步驻留、开机动画生命周期、触控恢复、主屏壁纸及分类图标渐变（见 [图标视觉刷新](icon-visual-refresh.md)），WSL Debug 与 ASan/UBSan 泄漏检查下 55 项用例全部通过。`tests/messages_ui/` 同样在真实 LVGL 9.3 与 `font_puhui_16_4` 字库下核验 `MessagesApp` 文本不重叠与标题摘要去重。

2026-10-01/02 的 COM3 实机记录还验证了多媒体对等流：6 轮 320x240 屏幕共享会话（共 283 帧 JPEG）、摄像头与屏幕流互斥、停止与导航退出清理，以及针对真实 LVGL 控件树的远程文本输入与显式控屏授权。该证据确认了受测设备上的 WebRTC 对等通路，但不提供 HTTP 抓拍/MJPEG 接口，也不承诺持续高帧率视频；两页 13 应用主屏目前仅验证冷启动，翻页手势、图标编排、GT911/ST7789 触控交互、三页远端释放与 LVGL 内存耗尽优雅恢复仍属实机硬件门禁。

## Phone UI 界面层

`phone_ui` 面向 320x240 屏幕封装统一的 LVGL 基础设施：

- `PhoneUi` 与 `PhoneUiLock` 集中管控 LVGL 互斥访问。
- `rodakos_theme` 定义暗色、亮色、蓝色与绿色四套主题令牌。
- `rodakos_layout` 提供顶栏/正文/底栏、网格与弹性行等固定尺寸屏幕布局辅助函数。
- `phone_fonts` 初始化 RodakOS 自有中文字库（`CONFIG_RODAKOS_UI_CJK_FONT`）、农历子集（`CONFIG_RODAKOS_UI_LUNAR_FONT`）、开机字标（`CONFIG_RODAKOS_UI_BOOT_LOGO_FONT`）以及 20 px / 30 px 图标字库（`CONFIG_RODAKOS_UI_ICON_FONT`、`CONFIG_RODAKOS_UI_LARGE_ICON_FONT`）。五套字库均支持 Stage B 独立裁剪，并在 4 MiB 紧凑屏上自动回退至内置 Montserrat 字体；界面图标统一使用 `tools/generate_icon_fonts.py` 从 `rodakos_modules/rodakos_fonts/icons.json` 生成的 `rodakos_icons.h` `ICON_*` 宏。
- `BootAnimation` 按 LVGL 流逝节拍渲染内置 EDIX 字标或已校验的外观动画单元；`PhoneUi` 维护共享 RGB565 主屏壁纸并跟随全局主题色。
- `image_library` 从 `FileService` 托管存储扫描并优先向 SPIRAM 解码 JPG/PNG/BMP 图片。

`InputRouter`（`rodakos_modules/rodakos_ui/phone_os/input_router.h` 与 `rodakos_modules/rodakos_ui/phone_os/input_router.cc`）随 Stage A `apps` 编译：当板级开启 `CONFIG_ESP_BOARD_DEV_LCD_TOUCH_SUPPORT` 时持有 GT911 缓存轮询桥（PSRAM 栈，在 LVGL 锁外访问 I2C），无触控紧凑屏则返回 `nullptr`；同时将 `RemoteInputController` 注入事件合入 LVGL，并交由 `PhoneShell` 展示 `"远程控制中"` 指示条。`PhoneUi` 保有主 LVGL 输入设备句柄，使系统手势无需触碰 GT911 或 I2C 即可监听事件。`rodakos_modules/rodakos_voice/phone_os/voice_serial_diagnostics.h` 与 `rodakos_modules/rodakos_voice/phone_os/voice_serial_diagnostics.cc`（位于 `rodakos_voice`，受 `CONFIG_RODAKOS_VOICE_DIAGNOSTICS` 门控）负责 USB 语音串口诊断；`rodakos_modules/rodakos_release_diag/phone_os/release_test_wiring.h` 与 `rodakos_modules/rodakos_release_diag/phone_os/release_test_wiring.cc` 仅在 `RODAKOS_RELEASE_TESTS=ON` 时参与编译。

## 内置应用矩阵

`rodakos_modules/rodakos_apps/apps/built_in_apps.cc` 在 BigSmart 上默认注册全部 16 款内置应用。`rodakos_modules/rodakos_apps/apps/app_features.h` 中的 Stage A 特性宏与 14 项 Stage B `CONFIG_RODAKOS_APP_*` 开关在保留 `Home` 与 `Settings` 常驻的前提下，可独立裁剪任一可选应用及对应的设置/系统信息入口行。在默认应用叶子全开（`=y`）的最小 `ui` + `apps` 构建中保留 8 款基础应用：Calendar、Clock、Home、Messages、Settings、Smart、System 与 Wake；关闭 `CONFIG_RODAKOS_APP_MESSAGES`、`CONFIG_RODAKOS_APP_WOL` 或 `CONFIG_RODAKOS_APP_CALENDAR` 时，还会联动从所属组件剔除 `inbox_*`、`wake_on_lan_*` 或 `lunar_calendar.cc`。

- Home：手机桌面、状态栏、分页应用网格、文件夹与页码指示点。
- Settings：WiFi、屏幕亮度、USB 磁盘模式、网页/云端文件工具、时间同步、恢复出厂设置以及跳转 Themes 的入口行。恢复出厂设置强制要求远程输入无法伪造的物理 IO10 长按，先尝试请求服务端解绑，再于下次冷启动任何服务打开 NVS 前清空默认 `nvs` 分区，同时完整保留 `ota_state`、应用固件槽与 SD 卡内容。
- Themes（`themes`）：外观预览、本地配色预设、外观资源包状态以及强制物理触控确认的发布端信任页，详见 [主题商店设计](theme-store-design.md)。
- Photos：扫描 `/photos`、`/DCIM` 与兜底根目录图片，严格区分存储读取失败与空图库状态，支持显式重试与缩略图资源释放。
- Camera：按需打开摄像头预览并拍照落盘，仅在 `WriteNewFile` 独占创建、完整写入、刷盘并关闭后才在短时 `FileService` I/O 锁保护下发布完成结果；界面退出可提前撤销共享结果守卫而不中断已准入的后台落盘，详见 [媒体保存边界](media-save.md)。
- Clock：本地时钟展示与网络校时入口。
- Calendar：单格集成农历日期、节气与节日的整月网格（离线 `lunar_calendar`，覆盖 1900–2100 年）及日详情页，支持滑动或箭头翻月，未校时时可在应用内直接触发 SNTP 同步。
- Files（`file_manager`）：浏览 `FileService` 存储目录，读取失败后立即清空陈旧或残缺列表并支持原路径重试，图片支持全屏查看；详情页提供经用户二次确认的直接删除（`DeleteFile`，严禁触碰 `/rodakos`），并由短任务异步统计剩余空间，详见 [媒体浏览边界](media-browsing.md)。
- Gyro：带横滚、俯仰、偏航读数及“归零”“定格”按钮的气泡水平仪（154x154 RGB565 画布）与六轴居中条形图页，传感器异常时展示“重试”页。
- System（`system_info`）：展示固件版本、WiFi、内存与存储状态；未选 Stage A `storage` 时自动省略 SD 卡探测槽与任务。
- Music：扫描 `/music` 并调用音乐与音频服务播放支持格式，独立维护曲库快照与错误快照、工作线程重试、绑定版本号选曲及异步播放回执，详见 [音乐播放架构](music-playback.md)。
- Recorder：提供录音页（计时器、20 段实时输入电平条、快门式录音键、扬声器自检、最新录音回放）与列表页（带进度回放与确认删除）。`RecordingState::input_level` 按 48 dB 量程上报最新音频块峰值；启动准入与保存完成状态解耦，WAV 头部回写、刷盘或关闭失败均如实报错且 `library_error` 不会覆盖已完成保存，路径租约贯穿创建、写数据、回写文件头与清理全过程而不长期独占存储 I/O 锁，详见 [媒体保存边界](media-save.md)。
- Assistant：展示唤醒词、会话阶段、轮次进度与带修复入口的云端诊断卡片，以及唤醒开关、语音状态灯与“连接服务”入口行；语音交互作为系统级服务运行，而非应用内自建的 Talk/Stop 会话，详见 [语音助手集成](voice-assistant.md)。
- Smart：灯光控制应用，单灯直达控制页，多灯先展示总览；每次修改按灯 ID 发送单字段 `ApplyLightPatch`，亮度在松手时提交，关灯状态下选色仅保存预设而不误开灯，并以 500 ms 周期轮询同步 MQTT 变更与语音状态灯覆盖层。
- Wake：持久化最多 8 台局域网设备并经 UDP 广播发送校验后的 Wake-on-LAN 魔术包；卡片左侧打开分组编辑表单（软键盘上方全屏单字段输入），右侧设独立电源发送键（2 秒提示），离线时顶部 Wi-Fi 条直达设置页，列表损坏须经用户确认才重置，遇到更高版本结构则保持只读。
- Messages（`messages`）：展示 `InboxService` 在收到 `inbox/changed` 信号后经锁定证书 HTTPS 同步至纯 RAM 的通知与待办提醒。列表卡片与详情页自动去除与标题相同或前缀重复的摘要文本，并为多日时间戳动态预留右栏像素宽度以杜绝文字重叠；待办支持携带幂等 `opId` 完成或延后 10/30/60 分钟，屏幕共享期间自动隐藏正文，存在未读项时仅在主屏时钟右侧显示可点击直达的红点，详见 [Rodak AIoT v1 协议契约](rodak-aiot-contract-v1.md)。

## 核心服务运行机制

- 标准 AIoT 产品（`components/rodakos_cloud/phone_os/` 下的 `UserApp` 与 `AppActorLoop`）以零额外任务栈在 `app_main` 上串行运行回调（PR #96 后无屏默认 `10,240 B`，BigSmart 保持 `8,192 B`）。每次唤醒优先排空 `PumpInternalWork()`；命令处理器返回 `CmdResult::kDone` 或由 `MqttCommandLedger` `in-flight` 状态跟踪的仅可移动 `DeferredReply`。`CompactDisplaySession`（`main/standard_product_runtime.h`）为 `env_display_node` 等混合产品提供开机单次打开、一次性发布、有界持锁渲染；声明式 `product.json` 支持 9 项选配能力（`status_led`、`temp_humidity_sensor`、`board_buttons`、`compact_display`、`battery`、`relay_actuator`、`sd_storage`、`audio_output`、`motion_sensor`）。
- 可选模块 `rodakos_modules/rodakos_iot_kit/` 提供支持热插拔的 `SensorHubService`（`AHT20`/`SHT3x`，两项驱动均为 `n` 时省略）、零堆分配 `ActuatorHub`（`CONFIG_RODAKOS_IOT_ACTUATOR_HUB`）与预锁存 `GpioRelayDriver`（防抖冷却、定时自动关断脉冲、紧急关断）、`HeadlessStatusLed`（`CONFIG_RODAKOS_IOT_STATUS_LED`）、`Ssd1306DisplaySession`（`CONFIG_RODAKOS_IOT_DRIVER_SSD1306`）以及配套 Stage B 驱动开关。
- `rodakos_core` 用 Stage B `CONFIG_RODAKOS_BATTERY_ADC` 门控 `battery_level_model.cc` 与 ADC 采样实现，同时保持 `BatteryMonitor` 与 `BatteryStateProvider` 接口常驻可用。
- `rodakos_cloud` 按 `RODAKOS_FEATURES_CSV` 与 Stage B 开关裁剪叶子单元：`inbox_*` 仅在 `apps` + `CONFIG_RODAKOS_APP_MESSAGES` 时编译，`wake_on_lan_*` 仅在 `apps` + `CONFIG_RODAKOS_APP_WOL` 时编译，`voice_assistant_transport.cc` 与 `realtime_voice_only.cc` 仅在启用 `voice` 时编译，`mqtt_stream_peer_commands.cc`（`RODAKOS_CLOUD_STREAM_PEERS=1`）仅在启用 `rtc`（或 BigSmart 全量装配）时编译。
- 摄像头抓拍与远程控屏在 BigSmart 上紧凑共享 PSRAM（PR #97）：`rodakos_modules/rodakos_rtc/phone_os/webrtc-peer-config.h` 将 `esp_peer` 的 SCTP 收发缓存从 `800 KiB`（`400 KiB` / `400 KiB`）压降至 `224 KiB`（发送 `160 KiB`、接收 `64 KiB`，最大连续 PSRAM 块增幅待 COM6 复测）；`CameraService::PreviewTask` 原地复用 `latest_frame_.rgb565` 完成 180 度旋转，`JpegEncodeGate`（`rodakos_modules/rodakos_jpeg_alloc/phone_os/jpeg_encode_gate.h`）则在 `DisplayService` 与 `CameraService::CaptureJpeg` 间复用同一块对齐 JPEG 输出暂存区。
- 外观资源由 `rodakos_modules/rodak_appearance` 校验元数据、签名与版本策略，并在 SD 卡 `/rodakos/appearance/` 下维护双校验槽位。后台加载器与屏幕初始化并行运行，仅在总计 1500 ms 预算内验签通过的资源才会进入开机画面；锁定发布端公钥与源站强制要求物理触控确认，运行期下载在多媒体、语音或 OTA 活跃期间自动延后并经下次重启试运行生效，详见 [外观定制架构](appearance-customization.md)。
- SD 卡存储经 `FileService` 按需挂载；USB MSC 模式作为早期启动门禁独立运行，不拉起常规桌面与后台服务。
- `FileService` 写租约自动规范化路径，拒绝空字符、父目录穿越及同路径或父子路径上的并发修改，互不重叠的读写保持畅通。`FileService` 与 `CameraService` 在 `main/main.cc` 中作为静态生命周期服务驻留，调用方**必须**等到工作线程与租约全部退出后才能释放，卸载操作不会自动排空活跃租约。
- `main/main.cc` 集中装配音频、音乐、语音助手、摄像头、网页文件服务与设备云服务，所有重型硬件通路均遵循按需打开原则。
- `AudioOutputService` 统一持有输出音量配置：编解码器已打开时，仅在 `AudioCodecOutput::SetVolume` 成功后才提交新音量；`LimitVolumeForOwner` 支持当前持有者在不改动用户设定值与配置版本号的前提下施加临时有效音量上限，并在关闭或切换持有者时自动解除。`AudioService` 读取该共享值服务播放与界面展示，原子 `set/up/down` 操作在输出互斥锁内串行化计算、硬件下发、版本号推进与回执生成；编解码器关闭时允许先缓存配置供下次打开应用，若打开首步设音量失败则立即关闭当次句柄并清空格式状态以便后续重试。`AudioCodecOutput` 采用三点响度曲线（`1 -> -40 dB`、`50 -> -12 dB`、`100 -> 0 dB`）换算至 `esp_codec_dev` 默认 `-50..0 dB` 线性档位写入，不调用会永久占用内部 SRAM 并切碎语音 WebSocket 连续内存块的 `esp_codec_dev_set_vol_curve()`，持久化与上报值始终保持用户侧 `0..100`。
- ES8311 播放与 ES7210 采集共用 I2S0 总线。`AudioCodecOutput` 统一按采集侧的四槽位 16 位帧（槽掩码 `0x3`）打开播放流，将单声道或立体声 16 位采样复制到两个 32 位 TX 槽的高低半字，避免单声道播放将 TX DMA 环从 `6 x 1,920 B` 缩至 `6 x 480 B` 并在下次唤醒采集重扩时切碎内部 SRAM 连续块导致 `"Device memory low"`。播放仅接受 1–2 声道 16 位 PCM 并复用 PSRAM 暂存缓冲，媒体播放打开总线前会先释放唤醒采集以统一采样率，详见 [音乐播放架构](music-playback.md)。
- MQTT 期望音量下发会核查写入结果并在失败时如实回显原保留值；针对 `esp_codec_dev 1.5.7` 的构建补丁确保精确透传底层编解码器或软件音量错误且仅在成功时更新组件缓存。常规 `shadow/report` 不携带音量效果 ID，关联回执统一通过有界权威账本在 `effects/receipt` 独立发布，连接代际（epoch）随分片重组与工作队列透传，并在 SDK 自定义事件回调中入队以严守 SDK 与服务锁顺序，详见 [Rodak AIoT v1 协议契约](rodak-aiot-contract-v1.md) 与 [MQTT 音量关联回执](mqtt-volume-effects.md)。
- `LightService` 在 Smart 应用与 MQTT 之间共用单一原子补丁路径，驱动报错时保留已接受配置与版本号并更新可用性错误状态；关联回执灯光补丁携带实测灯 ID、复用已认证 epoch/SDK 回执边界并保留最近 64 条结果与单调权威版本水位，由 `tests/light_service/` 与真实 MQTT 服务套件联合验证（见 [MQTT 灯光关联回执](mqtt-light-effects.md)），LCD 背光则保持为独立本地服务。
- 本地语音唤醒无需连云即可运行 MultiNet 监听；命中唤醒词后抢占独占音频焦点并建立单条 Rodak WebSocket 会话，非终结回复排空 TTS 后在同一会话内直接开启下一轮拾音。用户说出“再见”时服务端下发 `session.end`；设备端主动退出已建立的实时会话时，会在关闭传输前先发送携带 `reason: "local-stop"` 的 `session.end` 以免将麦克风尾音误提交识别；服务端提前下发的 `output.stop` 可携带 `reason: "interrupted"` 区分打断停播与正常播完。连续 30 秒跟进静音、传输错误或连接/监听看门狗超时会断开会话并重装本地唤醒（看门狗绝不切断正在播放的 TTS），详见 [语音助手集成](voice-assistant.md) 与 [实时语音 v1 协议契约](rodak-realtime-voice-contract-v1.md)。
- `assistant_io` 任务将 TTS 帧解码推入上限 50 帧（约 3 秒）的 `VoicePlaybackQueue`，由独立的 `assistant_play` 任务（核 1、优先级 5、6 KiB PSRAM 栈）写入编解码器，使 I/O 线程永不被扬声器阻塞，保障随时打断（barge-in）的上行实时性。唤醒监听在 MultiNet 前端串联参考 ES8311 回采通道（`MIC3`）的 ESP-SR AEC 与 AGC 并在命中后播放短提示音；BigSmart 开启 `CONFIG_RODAKOS_WAKE_AEC=y` 后，强播报期间由 `WakeEchoFilter` 启用互补双频段残余回声抑制（仅在强播报期按需申请内部 SRAM 热表）并在纯回声区间重对齐 MultiNet 滑窗，同时跨 TTS 句间停顿锁存 24 dB 会话 ADC 余量，详见 [唤醒回声消除集成](voice-aec-integration.md) 与 [唤醒词评测规范](voice-wake-evaluation.md)。
- `VoiceAssistantService` 组合三个纯头文件无锁值对象：`voice_assistant_audio_codec.h`、`voice_playback_buffer.h`（播放队列、排空截止时间、结束挂起与清空栅栏）及 `voice_display_state.h`（显示与字幕状态），零额外锁与堆分配，所有锁和线程仍归服务本身持有。
- `RodakRealtimeVoiceTransport` 持有三把 `SemaphoreHandle_t`：叶子锁 `mutex_`（保护状态与帧路径）、`client_mutex_` 与 `open_mutex_`；后两者保持分离以消除同 `esp_websocket_client 1.8.0` 内部客户端锁的 AB-BA 死锁，纯传输状态收敛于 `realtime_voice_transport_state.h`。
- MQTT 命令 `voice.announce` 用于请求纯播报语音会话，本地准入与会话拉起流程见下文“服务端主动语音播报准入”；固件侧不注册 MCP 工具，详见 [实时语音 v1 协议契约](rodak-realtime-voice-contract-v1.md)。
- `WiFiConfig` 将 WiFi 凭据持久化在 NVS 中，自动重连在 `PhoneSystem` 就绪后才启动，绝不阻塞开机首屏。
- `MotionService` 暴露稳定的运动传感接口，BigSmart 的 QMI8658 适配器在后台线程经共享 Board Manager I2C 总线采样，确保应用绝不在 LVGL 线程发起 I2C 传输。
- `UnifiedMqttService` 消费引导凭据、上报设备状态并分发 OTA 通知；BigSmart 上由 `OtaUpdateService` 在 SD 卡暂存并验签主固件，仅独立的出厂 `recovery/` 工程有权改写 `ota_0`。安装 USB 服务器信任根后，MQTT 全程走锁定主机名的 MQTTS，OTA Bearer 请求锁定在同一 HTTPS 源站，网络发现绝不会授予或改写外观发布端签名信任。
- 普通命令 ACK 与相机/屏幕侧带消息携带原始 MQTT 代际、epoch 与回执主题，在 SDK 用户事件回调中以直接 QoS 0 发布排空有界队列而无需持久化发件箱，代际切换立即丢弃过期结果；独立操作互斥锁串行化流启停与信令，断线重连撤销实例租约并将对等端销毁延后至 MQTT 回调之外。最近 64 条权威缓存支持幂等重放命令结果，`RemoteInputController` 在最终 LVGL 执行点复核流与控屏授权，`DisplayControlAckTracker` 将回执绑定至不透明对等实例，详见 [MQTT 命令语义与重放边界](mqtt-command-semantics.md)。
- 外壳偏好使用短生命周期 `shell` NVS 命名空间，Settings 显式回传提交结果，杜绝写入失败被误报为成功；`ButtonBindingService` 将锁屏与控制中心编码为稳定动作并允许持久化 `btnbind` 覆盖编译期默认值；`WakeOnLanService` 仅在用户点击唤醒且 WiFi 在线时按需创建 UDP 套接字，设备列表交由 Wake 应用的 `wol/devices` 版本化 NVS 文档持久化。

### 系统后台工作队列底座

`SystemWorkQueue`（`components/rodakos_core/phone_os/system_work_queue.h` 与 `components/rodakos_core/phone_os/system_work_queue.cc`）提供容量固定为 16 项的后台工作队列，包含使用内部 SRAM 栈服务 NVS/Flash/LwIP 操作的内部泳道，以及可选的使用 PSRAM 栈处理常规任务的普通泳道。`Start()` 之后队列本身零动态分配，泳道线程作为 WithCaps 任务由 `task-retirement` 统一回收。

`Start()` 仅创建泳道线程而不预初始化 LwIP；泳道首次调用 netconn 或 socket 时才从内部 RAM 分配 LwIP 线程私有信号量（内存耗尽时可能失败）。受锁定的 ESP-IDF 6.0.2 `sys_thread_sem_init()` 忽略 `pthread_setspecific()` 失败的影响，未注册信号量可能产生 SDK 层泄漏，队列不篡改该上游行为；泳道正常退出时在自身线程调用零分配的 `LWIP_NETCONN_THREAD_SEM_FREE()` 释放已注册信号量。

队列不接管 `WorkItem::context` 所有权：被拒收的 `Post` 既不调 `run` 也不调 `discard`，已接受的 `Post` 精确调用其中之一。`Stop(kDrain)` 执行已到期任务并丢弃未到期延迟项，`Stop(kCancel)` 丢弃全部待处理项；停止后队列不可重启。返回 `true` 的 `Stop` 仅隔离泳道线程与回调，调用方在析构前**必须**先停止所有线程的新提交并等待在途调用全部返回。

默认生产固件不编译该单元：`components/rodakos_core/CMakeLists.txt` 未将 `system_work_queue.cc` 列入源文件，生产代码不引用其头文件，`main/main.cc` 也不创建实例。若未来恢复编译或将现有服务迁入泳道，须重新通过 ESP-IDF 构建、内部 SRAM 水位门禁与实机验证；宿主机单测与模型边界详见 `tests/system_work_queue/` 的 [说明文档](../tests/system_work_queue/README.md)。

### 后台繁忙礼让门禁

外观包下载与 Inbox 同步同属后台云任务，主动向内部 DMA SRAM 与独占硬件的持有者单向礼让。`resource_arbiter.h` 定义了持有者集合与优先级：外观下载礼让 OTA、语音会话（音频焦点、传输与录音）、远程屏幕流与远程摄像头流；Inbox 同步礼让上述全部持有者外加正在执行的外观更新，而外观下载绝不反向礼让 Inbox。

共享头文件 `components/rodakos_core/phone_os/busy_gate_policy.h` 构造两道门禁，并由 `main/main.cc` 直接注入 `AppearanceService` 与 `InboxService`。各门禁在消费方自身工作线程轮询 `OtaUpdateService::IsBusy()`、`VoiceAssistantService::ObserveResources()` 以及 WebRTC 屏幕与摄像头服务的 `ObserveLifecycle()`（Inbox 额外读取 `AppearanceService::IsBusy()`）。语音、摄像头与屏幕快照均为无锁原子读取，轮询永不阻塞在持有者的启停锁上；处于切换过渡态或未知状态的持有者一律按繁忙态推迟后台消费。

上述快照仅作只读观测：逐个顺序采样不构成跨服务原子视图，空闲结果既不预留资源，也不授权任何调用方启动语音传输或视频流，全仓仅外观与 Inbox 两道门禁读取它们。宿主机联编校验见 `tests/resource_arbiter/` 的 [说明文档](../tests/resource_arbiter/README.md)。

### 服务端主动语音播报准入

`voice.announce` 采用本地快速准入：MQTT 工作线程调用 `VoiceAnnounceAdmission::Admit`，不等待凭据刷新、TLS 握手、编解码器或语音会话建立即可回传单次 ACK。当 `wake_notify` 线程直接接纳记录，或语音正忙时成功写入单槽“最新覆盖（latest-wins）”延迟槽，ACK 即返回 `ok`，否则返回 `busy`；既有音乐打断优先级、紧急播报标志、`invalid_payload` 与 `voice_unavailable` 判定保持不变。

准入时一次性为记录打上播报序号、设备单调时钟以及认证该命令的 MQTT 客户端绑定代际（binding epoch），立即执行、延迟槽与重试路径全程原样传递该记录；若准入满 30 秒仍未被会话认领则自动丢弃。会话拉起在 `wake_notify` 上运行，在认领时、准备期间及打开传输前反复核对 30 秒认领窗口与绑定代际，最终提交在云配置锁内仅当该绑定仍在线有效时放行，从而彻底阻断重新绑定、解绑或令牌失效后的陈旧播报；一旦正式提交开始播放，后续时间流逝不会中途切断播报。

重放的 `voice.announce` ACK 仅回传给当初准入该命令的同一绑定身份，跨重绑重放以 `command_result_unavailable` 封闭拒绝。`tests/voice_volume_service/` 已在宿主机针对真实 `VoiceAssistantService` 验证准入状态机与绑定栅栏，实机播报运行记录仍待采集。

### MQTT 路由分发与领域处理器

`UnifiedMqttService` 继续作为 MQTT 传输与权威状态持有者，独占管理 ESP-MQTT 客户端、客户端代际、连接 epoch、效果权威水位、命令账本、绑定作用域重放表、主题选择、分片重组、8 槽工作队列与消息发布；出站队列与凭据刷新退避采用由既有服务锁驱动的纯头文件无锁 C++17 值类型（`mqtt_outbound_queue.h`、`mqtt_credential_refresh_backoff.h`）。领域业务逻辑拆分为一张分发表与三个专用处理器：

- `MqttDispatchTable`（`components/rodakos_cloud/phone_os/mqtt_dispatch_handler.h` 与 `components/rodakos_cloud/phone_os/mqtt_dispatch_handler.cc`）容纳最多 2 条主题路由、4 条命令路由与 2 个连云钩子；首次 `Start()` 后封表禁写，使工作线程与回调可无锁读取。`ping` 与 `voice.announce` 保留为内置命令路由，`main/main.cc` 在此注册 `inbox/changed` 主题路由与连云同步钩子。
- `MqttOtaAppearanceHandler` 持有延迟 OTA 通知单槽、OTA 进度回调绑定以及外观资源的期望与上报状态。
- `MqttShadowEffectsHandler` 持有期望 Shadow 三大子域（音量、灯光与语音身份）、音量与灯光效果账本，以及 `shadow/report` 和遥测字段组装逻辑。
- `MqttStreamHandler` 持有摄像头与屏幕共享流租约、`*.stream.*` 命令、对等信令、远程控屏门禁与桌面状态侧带。原生 WebRTC 对等命令位于 `components/rodakos_cloud/phone_os/mqtt_stream_peer_commands.cc`（`RODAKOS_CLOUD_STREAM_PEERS=1`），仅在启用 `rtc`（或 BigSmart）时编译；未启用 `rtc` 时，`mqtt_stream_handler.cc` 保持相同类布局并照常执行作用域、账本与重放核验，统一回复 `*_stream_unavailable`。

三类入口各自执行独立门禁：

- 主题路由（以及内置 OTA 与桌面状态主题）在核对客户端代际与连接 epoch 后直接在工作线程运行，不进命令账本，也不受效果权威水位门控。
- 连云钩子在 `OnConnected()` 完成代际核对与主题订阅后触发，同样不进命令账本与效果权威检查。
- 唯独命令路由与流控制命令须依次通过客户端代际、连接 epoch、效果权威检查与命令账本准入后才执行，且流命令优先于自定义路由匹配以防被遮蔽。

期望 Shadow 更新同样核对代际、epoch 与效果权威，并走音量与灯光专属效果账本而非命令账本。

各模块严守清晰的锁边界：

- `MqttDispatchTable` 自身无锁：注册阶段由服务的 `lifecycle_mutex_` 保护，首次 `Start()` 封表后全程无锁只读。
- `MqttOtaAppearanceHandler` 仅在读写延迟 OTA 槽位时借用 `mqtt_mutex_`，Shadow 上报标志采用原子变量，外观指针在 `Start()` 前注入固定。
- `MqttShadowEffectsHandler` 不持有互斥锁引用：期望值解析、子域状态、Shadow 上报与遥测均在工作线程无锁运行，服务仅在调用效果下发与权威水位重置时持有 `mqtt_mutex_`。
- `MqttStreamHandler` 借用 `mqtt_mutex_` 保护流租约与控屏门禁采样，并独立持有原属 `UnifiedMqttService` 的 `stream_operation_mutex_`。

因此本次拆分未新增任何锁、线程或发件箱，锁顺序、栈容量与启动顺序完全不变；`tests/mqtt_dispatch/` 将完整服务、分发表与三个处理器接入共享 MQTT 宿主机桩联合验证，详见其 [说明文档](../tests/mqtt_dispatch/README.md)。

### 音视频任务安全回收机制

摄像头预览/JPEG、屏幕 JPEG 以及摄像头/屏幕 WebRTC 对等端共 5 条任务路径统一接入 `components/rodakos_core/phone_os/task-retirement.h` 与 `components/rodakos_core/phone_os/task-retirement.cc`。有界惰性分配的 PSRAM 注册表维护数值型持有者与代际记录：每次 `Start` 在创建 WithCaps 线程前先预留槽位，公共入口等待句柄发布完毕后才进入业务代码；业务清理与回调/局部析构函数彻底返回分为两个独立阶段。`Stop` 捕获精确代际并在服务锁外等待汇合，允许回调析构函数原地拉起替代新线程而不拖住旧 `Stop`；线程创建失败保留旧票据，停机销毁阶段先关闭准入并排空全部历史代际后再释放服务内存。

外部回收器调用锁定的 ESP-IDF `vTaskDeleteWithCaps` 路径，先挂起目标线程、等待所有 CPU 核退出其执行上下文，再安全释放 TCB 与外部栈；主循环的周期性巡检还会自动回收对等线程的自主异常退出，退出路径本身零建线程、零堆分配。031 语音改造同样将 Assistant I/O、前端采集与唤醒监督线程纳入该注册表：常规语音 `Deinit` 保持可重启，仅服务析构时彻底封口排空；采集线程在跑完局部容器析构后才进入回收，Assistant 先关传输再汇合，Wake 按操作代际合并 `Stop/Disable/Deinit` 完成通知，AFE `fetch` 保留既有外部删任务路径，`wake_notify` 则保留常规内部 SRAM 栈，详见 [030 视频任务回收契约](task-retirement.md) 与 [031 语音任务回收契约](voice-task-retirement.md)。

032 语音生命周期诊断仅在 `RODAKOS_RELEASE_TESTS=ON` 时编译，通过单槽状态机接纳规范请求 ID，由常驻内部栈主线程依次执行 Wake `Deinit`、核验线程名彻底消失并尝试单次 Wake `Start`，回调全程在槽位锁外运行且不全局阻塞 UI/MQTT；常规 `OFF` 生产镜像彻底剔除该编译单元、钩子、命令与故障注入标记，详见 [032 诊断与恢复证据](ota-release-readiness.md#2026-10-08-voice-lifecycle-diagnostic-and-restoration-032)。

033 延续上述回收契约：经审计的 `mn5q8_cn` 模型独占持有命令词注册表，AFE 在生命周期锁内分类 `fetch` 后取消并继续排空在途 `feed`，凭据刷新则在 `wake_notify` 内部栈上分步执行 `noinline` 交换、解析与持久化以缩短 NVS 键临时对象生命周期，详见 [033 语音健康与凭据刷新证据](ota-release-readiness.md#2026-10-08-voice-health-and-credential-refresh-033)。

034 以 SDK 实际成功输出字节为准，攒够一整帧输出后才放行当前 AFE `fetch`，在连续 4 帧不确定账本、零 `feed` 伴随不确定库存或信用计数异常时触发静默缓冲/VAD 重同步，按输入代际隔离旧读取与尾音，并在 Assistant 清理阶段双重复核交互代际与传输代际，详见 [034 AFE 输出就绪与恢复证据](ota-release-readiness.md#2026-10-08-afe-output-readiness-and-voice-recovery-034)。

`VoiceAudioFrontend` 在单一 `wake_notify` 内部栈工作线程上暴露 `SubmitAnnounceWork` 承接生产 `voice.announce` 票据，按需分配的 PSRAM 诊断录音缓冲（`VoiceDiagnosticAudioBuffer`）与唤醒统计（`VoiceWakeEvaluator`）保持为独立协作者。`OtaUpdateService` 每次上报任务单次执行后立即退出，改用静态 FreeRTOS 定时器驱动 2 s–30 s 指数退避（`ota_state_retry` 内联执行而不派生嵌套任务），避免弱网休眠期长期霸占 6 KiB 内部栈，并将深层 TLS `RefreshCloudConfig()` 统一经 `RunOnInternalWorkTask()` 路由至 `app_main` 栈执行。

### 内部 SRAM 工作移交槽位

读写 Flash 与 NVS 期间硬件会临时关闭指令/数据缓存，因此栈位于 PSRAM 的线程严禁直接执行此类操作。`components/rodakos_core/phone_os/internal_work_slot.h` 与 `components/rodakos_core/phone_os/internal_work_slot.cc` 为每个有此需求的服务分配独立移交槽，`app_main` 在 UI、串口或 MQTT 可触达服务前完成三槽绑定。提交调用仅借用发起方栈上的函数与上下文（零动态分配）并同步等待 `app_main` 执行完毕；若槽位尚未绑定则直接返回 `false`，绝不退回 PSRAM 栈冒险执行：

- `OtaUpdateService` 持有 20 字节的 `InternalWorkSlot`（双锁分离提交锁与槽位锁），支持多个 OTA 任务并发安全提交。
- `LanOnboardingService` 与 `SetupQrScanService` 各持有 16 字节的 `SingleSubmitterWorkSlot`（复用服务原有的单把内部 RAM 互斥锁）。由于 `busy_` 单飞机制已限制单一工作线程，遇到槽位挂起或运行中的新提交会立即无副作用拒绝；完成标记直接写回发起方栈请求并在同一把锁内唤醒，彻底免疫虚假唤醒与跨次结果串扰。
- 局域网首配工作线程将身份准备与信任锚点落盘移交至内部槽，移交被拒时界面提示 `"设备内部任务未就绪，请稍后重试"` 且不计入防暴力锁定次数。
- 扫码配网工作线程将判定 `will_restart` 的配置读取与保存事务移交至内部槽，移交被拒时不写任何数据并上报 `qr_storage_failed`。
- `Cancel()` 在服务锁内推进取消代际，已投递但尚未被主循环泵取的移交仍会走完回调再安全释放借用的栈对象：回调入口首步核对代际，已取消的局域网探测或扫码预览直接空转退出且不计入锁定；而服务端已接受 `/trust` 后的信任落盘或用户已确认的扫码保存则完整提交，保证存储事务绝不半途回滚，变更引导地址后仍按约重启一次。
- 设置页扫码浮层每次打开仅启动一轮扫描；若因上一轮取消中的扫描尚未退完而被拒，待旧线程退出后自动展示带 `"重新扫码"` 按钮的 `kFailed` 状态，并在解析完毕或放弃密码时立即擦除内存中的明文二维码与密码。
- 主循环通过单一 `PumpInternalWork()` 按固定顺序（OTA -> LAN -> QR）每槽每次最多执行一项移交，每 1 秒节拍以及每次提前唤醒通知时各泵取一轮。

`tests/ota_security/` 覆盖 `InternalWorkSlot`，`tests/lan_trust_setup/` 则在宿主机 WithCaps PSRAM 栈线程上覆盖 `SingleSubmitterWorkSlot` 及真实局域网/扫码服务在未绑定、移交中取消、投递后泵取前取消与三槽并发投递等全部边界。

### 串口与相机延迟导航队列

`PhoneNavigation` 持有一个位于 PSRAM 的 4 槽规范应用 ID 环形队列 `DeferredNavigation`，以及在 `PhoneSystem::Start()` 期间创建的常驻 30 ms LVGL 定时器。串口 `RequestLaunch` 在不分配临时归一化字符串、不争抢 LVGL 锁的前提下解析应用别名并入队；Camera 返回主屏调用 `RequestHome` 并在队列满被拒时弹出重试提示。

定时器每次回调最多消费一条导航请求，停机阶段先撤销准入、取消挂起回调并与 LVGL 完成同步后再销毁应用状态。`PhoneAppHost` 用 RAII 守卫状态切换标志，安全回收半途失败的 `OnCreate`，遇到未知生命周期异常或销毁失败则主动中止进程以防定时器持有悬空指针。`tests/navigation_ui/` 将真实 System、Navigation、Registry、Host、`CameraApp` 与 `PhoneUi` 接入真实 LVGL 验证 12 项用例（含 3 项子进程 `SIGABRT` 安全中止校验），详见 [串口启动应用规范](serial-provisioning.md) 与 [导航宿主机测试说明](../tests/navigation_ui/README.md)。

## 相关文档

- [固件编译与刷写指南](firmware-download.md) 与 [可视化裁剪与构建工作台](../tools/configurator/README.md)
- [BigSmart WebRTC 对等流集成](esp-peer-integration.md)
- [外观包验签机制](appearance-verification.md) 与 [主题商店设计](theme-store-design.md)
- [项目路线图](roadmap.md) 与 [OpenOS 对比评估与架构决策](openos-comparison.md)
- [桌面布局与文件夹设计](home-layout-design.md)
- [Rodak AIoT v1 协议契约](rodak-aiot-contract-v1.md)、[MQTT 命令语义](mqtt-command-semantics.md)、[AIoT 实现说明](aiot-implementation-notes.md)、[机器可读 AIoT 契约](../contracts/rodak-aiot/v1/README.md)
- [Rodak 实时语音 v1 协议契约](rodak-realtime-voice-contract-v1.md)、[机器可读实时语音契约](../contracts/rodak-realtime-voice/v1/README.md)
- [语音助手集成](voice-assistant.md)、[唤醒回声消除集成](voice-aec-integration.md)、[唤醒词评测规范](voice-wake-evaluation.md)、[语音任务安全回收](voice-task-retirement.md)
- [串口配网协议](serial-provisioning.md) 与 [无 USB 局域网首次配网设计](lan-onboarding-design.md)
- [视频任务安全回收与延迟导航](task-retirement.md)
- [Rodak MQTT 与 SD Recovery OTA 升级](mqtt-ota-sd-recovery.md)
- [故障排查](../TROUBLESHOOTING.md)
