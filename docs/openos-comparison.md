# OpenOS 对比评估与 RodakOS 架构决策

[English](en/openos-comparison.md)

本文记录 2026 年 7 月 21 日针对 [openplace1/OpenOS](https://github.com/openplace1/OpenOS) 的源码评审结论。本次评审仅作为产品交互与事务设计的参考输入，不构成引入外部依赖的提案。评审对象为 2026 年 7 月 20 日提交的
[`9205751506fea3fca57ce2f16f0f4ccaff6745eb`](https://github.com/openplace1/OpenOS/commit/9205751506fea3fca57ce2f16f0f4ccaff6745eb) 版本。

## 核心架构决策

RodakOS 继续保留 ESP-IDF 6.0.2、Espressif Board Manager、LVGL 9.3、`PhoneServices` 以及不可变 Recovery / Direct A/B OTA 底座。锁屏（Lock Screen）、控制中心（Control Center）与主屏编排（Home）均作为 RodakOS 原生能力独立实现。RodakOS **不得**引入 OpenOS 的 OSA 脚本运行时、软件包格式、直接绘图 SDK 或可写 SD 卡特权模型。

OpenOS 本质上是运行在经典 ESP32 CYD 开发板上的 Arduino 固件，从 SD 卡加载可替换的 UI 脚本。RodakOS 则是运行在 ESP-IDF 上的多目标系统固件，具备明确的板级适配器、系统服务容器、原生应用生命周期、两阶段编译期裁剪以及签名校验的 OTA 分区机制。两者的可借鉴交集仅限于桌面交互语义与安装事务流程，而非底层实现架构。

## 硬件与平台对比

| 维度 | 评审版本 OpenOS | RodakOS 架构方向 |
| --- | --- | --- |
| 目标硬件 | 经典 ESP32 CYD / ESP32-2432S028R | ESP32-S3 RYMCU BigSmart（`phone-os`）及 4 MiB ESP32 / ESP32-C3 / ESP32-S3 AIoT 节点 |
| 开发框架 | Arduino + PlatformIO | ESP-IDF 6.0.2 |
| 显示与输入 | ILI9341、TFT_eSPI、XPT2046 | ST7789、LVGL 9.3、带缓存的 GT911 触控桥（兼容紧凑型 SPI/I2C 屏幕） |
| 内存假设 | 不依赖 PSRAM | BigSmart 配备 8 MiB PSRAM；4 MiB 标准节点零 PSRAM 依赖 |
| 应用形态 | SD 卡托管的 OSA 脚本与字节码 | 静态链接原生应用 + Stage A/B 编译期裁剪；未来小程序运行时独立隔离 |
| 硬件访问边界 | 脚本内置函数直接调用 WiFi、SD、蓝牙与背光 | 应用经 `PhoneServices` 或 `AppCtx` 访问能力，板级适配器独占底层驱动句柄 |
| 分区与升级 | 3 MiB `huge_app.csv`，无 OTA 升级通路 | BigSmart 采用不可变 Recovery + SD 暂存；4/8/16 MiB 节点采用签名 Direct A/B |
| 蓝牙协议 | 经典蓝牙 SPP | ESP32-S3 与 ESP32-C3 硬件不支持经典蓝牙 |

OpenOS 的硬件配置与构建参数见其仓库
[README](https://github.com/openplace1/OpenOS/blob/9205751506fea3fca57ce2f16f0f4ccaff6745eb/README.md#L52-L63)
与 [PlatformIO 配置文件](https://github.com/openplace1/OpenOS/blob/9205751506fea3fca57ce2f16f0f4ccaff6745eb/platformio.ini#L11-L19)。该配置未锁定 Arduino 框架包版本。在此前使用 PlatformIO 6.1.19 验证构建时，PlatformIO 提示忽略拼写错误的 `oplatform_packages` 选项，表明该工具链覆盖配置并未生效。

## 运行时与应用生命周期

OpenOS 在 [`main.cpp`](https://github.com/openplace1/OpenOS/blob/9205751506fea3fca57ce2f16f0f4ccaff6745eb/src/main.cpp#L222-L230) 中维护四个全局状态：`LOCKSCREEN`、`HOMESCREEN`、`IN_APP` 与 `CONTROLCENTER`。主循环在主屏、锁屏与普通应用之间复用同一个 `OSAApp` 实例，并在打开控制中心时按需分配第二个 `OSAApp` 实例（见 [叠层路径](https://github.com/openplace1/OpenOS/blob/9205751506fea3fca57ce2f16f0f4ccaff6745eb/src/main.cpp#L564-L637)）。关闭控制中心后会重新执行底层应用的初始化逻辑，不存在原生的 `Create/Resume/Pause/Destroy` 生命周期（见 [`OSAApp`](https://github.com/openplace1/OpenOS/blob/9205751506fea3fca57ce2f16f0f4ccaff6745eb/src/Applications/OSAApp.cpp#L14-L90)）。

OSA 是自定义解释器与字节码虚拟机，硬编码了 512 行代码、96 个变量、24 个函数、8 KiB 字节码及指令时间配额等上限（见 [运行时上限](https://github.com/openplace1/OpenOS/blob/9205751506fea3fca57ce2f16f0f4ccaff6745eb/src/Runtime/OSARuntime.h#L6-L19)）。在评审版本中，`OSARuntime.cpp` 约 6,213 行，`PackageManager.cpp` 约 1,586 行。将该运行时迁入 RodakOS 会制造第二套并行的 UI、生命周期、服务与存储模型。

因此，RodakOS 确立以下运行时约束：

- `PhoneAppHost` 是 `OnCreate`、`OnResume`、`OnPause` 与 `OnDestroy` 的唯一生命周期持有者。
- 候选应用创建遵循事务语义：若新应用初始化失败，当前运行中的应用保持存活。
- 锁屏与控制中心作为 `PhoneShell` 持有的 `lv_layer_top()` 顶层叠层运行，不占用 `PhoneApp` 槽位。
- 音乐播放、录音、云同步等持续性任务归属后台系统服务，不依赖常驻后台的 UI 实例。

## 桌面与系统外壳特性

OpenOS 主屏提供了长按编辑、拖拽排序、文件夹归纳与应用卸载等有价值的交互设计。但其顶层网格固定为 16 个 4x4 槽位且不支持分页，单个文件夹最多容纳 12 项（见 [`Home.h`](https://github.com/openplace1/OpenOS/blob/9205751506fea3fca57ce2f16f0f4ccaff6745eb/src/Applications/Home.h#L34-L50)）。同时，`Home.cpp` 按显示名称而非稳定应用 ID 序列化桌面布局（见 [`Home.cpp`](https://github.com/openplace1/OpenOS/blob/9205751506fea3fca57ce2f16f0f4ccaff6745eb/src/Applications/Home.cpp#L177-L263)），一旦应用重名或改名就会破坏持久化状态。

RodakOS 采用更严格的状态不变量落地这些交互思路：

- 从 `PhoneAppRegistry` 动态投影 4x3 LVGL 分页网格，并渲染实时页码指示器。
- 排序与文件夹在带版本号的 JSON 结构中持久化稳定描述符 ID，详见 [桌面布局与文件夹设计](home-layout-design.md)。
- 启动时与注册表对账，自动剔除缺失或重复 ID，并将新注册应用追加至末尾。
- 严格区分长按编排与点击启动事件，松开拖拽手势后不会误触启动应用。
- 明确上报页数或容量溢出状态，绝不静默丢弃已注册应用。

## 安全与能力隔离边界

OpenOS 的沙箱仅在脚本 API 层改写文件路径，不提供进程、FreeRTOS 任务、MPU 或内存空间隔离（见 [文件系统沙箱](https://github.com/openplace1/OpenOS/blob/9205751506fea3fca57ce2f16f0f4ccaff6745eb/src/Runtime/OSARuntime.cpp#L3402-L3443)）。敏感内置函数仍可直接操作 WiFi、SD 卡、蓝牙、背光与系统级动作。虽然其权限检查将 root 权限限制在固定系统路径与官方 OPK 条目（见 [特权路径](https://github.com/openplace1/OpenOS/blob/9205751506fea3fca57ce2f16f0f4ccaff6745eb/src/Runtime/OSARuntime.cpp#L3605-L3628)），但存放在可拔插可写 SD 卡上的系统脚本仍可被直接替换。其已保存的 WiFi 凭据与锁屏密码仅采用固定密钥异或混淆（见 [`Crypto.h`](https://github.com/openplace1/OpenOS/blob/9205751506fea3fca57ce2f16f0f4ccaff6745eb/src/Applications/Crypto.h#L5-L30)）。

在 RodakOS 中，原生应用的 `PhoneCapability` 仅作为描述性元数据，**不得**当作安全隔离边界。未来若引入非授信小程序（MiniApp）运行时，**必须**补齐以下六项隔离机制：

- 在非授信代码与系统服务之间插入独立的能力代理层（Capability Broker）。
- 为每个小程序分配独立的存储根目录与配置命名空间。
- 严格限制内存配额、单次执行时长、LVGL 对象数量与网络访问频次。
- 禁止向小程序暴露原始 `PhoneServices`、板级驱动句柄、LVGL 根屏幕或特权导航对象。
- 强制校验绑定至不可变公钥锚点的应用清单与安装包签名。
- 为摄像头、麦克风、网络、通知及后台任务建立显式授权策略。

RodakOS 现阶段的滑动锁屏仅用于遮挡隐私信息与防止误触，不具备身份认证效力。在未启用安全启动（Secure Boot）、Flash 加密及凭据保护策略前，滑动锁屏无法保护早期 USB MSC 启动盘模式、可插拔 SD 卡内容、外部 Flash 或 NVS 分区。

## 应用包管理经验与信任链分析

OpenOS 的软件包管理器包含多项合理的本地事务设计：稳定的包 ID 与版本字段、路径穿越拦截、单文件与总体积上限、CRC/SHA 完整性校验，以及激活前的暂存、备份与回滚流程（见 [ZIP 校验实现](https://github.com/openplace1/OpenOS/blob/9205751506fea3fca57ce2f16f0f4ccaff6745eb/src/Runtime/PackageManager.cpp#L810-L856)）。

但其网络信任链无法满足 RodakOS 的安全要求：

- 目录拉取与安装包下载均调用了跳过证书校验的 `WiFiClientSecure::setInsecure()`（见 [TLS 调用路径](https://github.com/openplace1/OpenOS/blob/9205751506fea3fca57ce2f16f0f4ccaff6745eb/src/Runtime/PackageManager.cpp#L692-L700)）。
- 预期 SHA-256 摘要与下载 URL 由同一份未经认证的明文目录共同下发。
- 安装包缺少发布者签名与平台签名。
- 单纯依赖 URL 前缀白名单无法阻止网络中间人同时篡改目录、哈希与安装包。

RodakOS 仅可在补齐受信任 TLS 传输、签名元数据、签名载荷、持久化回滚状态与不可变信任根的前提下，以独立代码实现类似的暂存与回滚事务模式。

## 项目成熟度与构建可复现性

截至评审时，OpenOS 共有 23 次提交、1 颗星标、0 个分支派生、0 个正式发布版本，且未配置 CI 工作流与自动化测试。该仓库创建于 2026 年 4 月，并在评审前经历过整仓删除与重新上传。其受控目录 `sd_content/` 已不再包含锁屏与主屏脚本，但启动代码仍强制要求从 SD 卡加载这两个脚本路径（见 [启动加载逻辑](https://github.com/openplace1/OpenOS/blob/9205751506fea3fca57ce2f16f0f4ccaff6745eb/src/main.cpp#L715-L725)）。因此，按当前空白 SD 卡说明部署后无法正常进入主屏或引导 OpenStore，这也与其 `1.0-alpha` 标签一致，仅适合作为设计参考。

此前基于 PlatformIO 6.1.19 的验证可成功编译 OpenOS，生成的 `firmware.bin` 大小为 2,024,560 字节，链接报告占用 RAM 100,780 / 327,680 字节、Flash 2,017,977 / 3,145,728 字节。由于 `oplatform_packages` 被忽略，该构建结果不能证明仓库已锁定目标工具链；评审过程未在 CYD 实机上刷写或测试。

## 许可证合规要求

OpenOS 采用 [MIT 许可证](https://github.com/openplace1/OpenOS/blob/9205751506fea3fca57ce2f16f0f4ccaff6745eb/LICENSE)。RodakOS 独立编写系统外壳与主屏功能，未复制任何 OSA 运行时或系统脚本代码。未来若复制或改编任何 OpenOS 代码，**必须**完整保留 OpenOS 的版权声明与 MIT 许可证文本。

RodakOS 根目录目前尚未设置顶层许可证文件，各第三方与托管组件分别遵循各自许可证。在引入外部第三方源码前，仓库需先明确顶层许可证策略并建立 `THIRD_PARTY_NOTICES` 台账，且不得用单一顶层许可证掩盖各组件的独立授权条款。
