# 设备外观资源定制

> [English](en/appearance-customization.md)

RodakOS 支持加载经签名的本地外观资源包，包含开机标志、桌面壁纸与主题配色。Rodak 在桌面端将文本、TTF 字体与 PNG/JPEG 素材编译为像素与有界时间轴，ESP32-S3 直接接收编译后的像素与时间轴数据。固件保留内置 EDIX `RODAKOS` 开机动画；外观资源不会改动主固件、不可变 Recovery 或分区表。

在 V2.1 架构（`rodakos_modules/rodakos_ui/CMakeLists.txt`）下，`appearance` 是独立于轻量 `ui` 与 `motion` 的 Stage A 特性。启用 `appearance` 会编译 `rodakos_modules/rodakos_ui/phone_ui/boot_animation.cc`、`rodakos_modules/rodakos_ui/phone_ui/theme_presets.cc` 与 `rodakos_modules/rodakos_ui/phone_os/appearance_service.cc`，链接 `rodakos_modules/rodak_appearance/`，并开启 `RODAKOS_APP_THEMES` 与 `RODAKOS_SETTINGS_THEMES`（`rodakos_modules/rodakos_apps/apps/app_features.h`）。默认 `rymcu_bigsmart` 板级配方已包含 `appearance` 与 `motion`；声明式产品配方须显式列出 `appearance`。

本文描述当前固件实现。主机测试、编译检查与固件构建不能替代无线实机验收；触屏信任确认、资源下载、重启生效、中断恢复、SD 卡耗时与屏幕可读性均需独立的真机证据。

<a id="device-workflow-and-publisher-pinning"></a>
## 设备端流程与发布端公钥固定

1. 将 BigSmart 与 Rodak 配对，并配置可达的设备服务端地址。当前支持的产品标识（Product Key）为 `rymcu-bigsmart`。
2. 在 Rodak 中编辑外观、生成预览并发布该预览版本。默认配置为 EDIX `RODAKOS`、时长 2500 ms、逐字母入场。
3. 打开设备端 **主题** 应用，依次点击 **发布端**、**读取/刷新**，核对屏幕上的 **发布端指纹** 与 Rodak 显示值一致。退出远程控制后，在设备屏幕上用手指真机触控点击 **指纹一致，确认信任**。按下与抬起事件都必须来自真实触屏硬件，且屏幕展示的公钥不得在确认中途变化；远程指针与串口注入事件均无法授予信任。
4. 等待状态变为 `pending_reboot` 后重启设备。下载过程不会打断或重启当前正在运行的应用；重启后可根据设备上报的 `applied` 与 `activeRevision` 核对生效情况。

部署清单采用 RSA-2048 / SHA-256 签名，`keyId` 为 SPKI DER 的 SHA-256 摘要，界面指纹展示前 32 位十六进制字符（每 4 位一组）。设备在 `appearance` NVS 命名空间持久化完整 `keyId`、公钥与服务端源地址。该机制是公钥固定（public-key pinning），而非数字 PIN 码。更换密钥或变更源地址都必须重新在真机触屏确认；设备身份撤销会一并清除发布端信任。

Rodak 传统服务模式在受信任局域网内使用 HTTP：RSA 签名能够认证资源包完整性与来源，但不会加密 Bearer 令牌、下载票据或包内容，也未强制限制私有 IP 网段，因此公网明文 HTTP 不可用于生产环境。可选的 [可信服务器传输](trusted-server-discovery.md) 提供 Rodak 直连 HTTPS 监听与经 USB 安装的证书/主机名固定记录；启用该模式后，所有外观接口与制品下载均强制走已固定的 HTTPS 源地址，不回退公共 CA 或明文 HTTP。

首次从 HTTP 切换到 HTTPS 会改变发布端源地址，仍需一次真机触屏确认。常规局域网 IP 变动因保持稳定逻辑主机名而无需重认，但修改 HTTPS 端口会再次改变源地址。服务器自动发现绝不会越过设备所有者自行改写 `appearance` 发布端信任。

所有请求均须携带设备身份认证。下载票据同时绑定设备、部署单与 `tokenVersion`，10 分钟后过期，并自动拒绝已被新版本取代的部署单。固件在已配置的源地址下拼接固定路径，并关闭 HTTP 自动重定向：

- `GET /api/v1/aiot/appearance/publisher`
- `POST /api/v1/aiot/appearance/download-ticket`
- `GET /api/v1/aiot/appearance/manifests/:deploymentId?ticketId=…`
- `GET /api/v1/aiot/appearance/artifacts/:deploymentId?ticketId=…`

服务端支持单段 `Range` 请求。固件首次发起完整 `GET`，中断后对合法半成品以 `Range: bytes=N-` 断点续传。HTTP 206 响应的起止偏移、总长度与剩余字节数必须精确吻合；收到 HTTP 200 时先重置本地临时文件再重新写入。临时网络错误按 5 / 15 / 60 秒退避重试，最多重试 3 次。遇到 HTTP 401 时刷新一次设备认证，第二次仍被拒绝则视为终态失败；重试耗尽后需排查原因并在桌面端重新发布新修订号。

## RAP1 容器与签名清单

每个资源包由 16 字节定长包头、UTF-8 JSON 元数据与连续像素区组成。资源偏移量均相对于像素区起点计算，ASCII 魔数之后的包头字段均为小端序。

| 偏移 | 字节数 | 取值 |
| --- | ---: | --- |
| 0 | 4 | ASCII `RAP1` |
| 4 | 2 | 版本 `1` |
| 6 | 2 | 宽度 `320` |
| 8 | 2 | 高度 `240` |
| 10 | 2 | 资源条目数 |
| 12 | 4 | JSON 字节长度 |

`rodak-appearance-v1` 模式（Schema）定义动画类别、模板、配色、时长、图元列表、可选壁纸、主题与资源表。每个图元包含 `resourceId/x/y/startMs/durationMs`（左上角坐标），入场插值采用 SmoothStep：`letters` 与 `rise` 从 `y + 10` 平移入场，`fade` 原地淡入。达到设定展示时长且系统就绪后，根图层执行 220 ms 淡出。LVGL 定时器按 33 ms 周期读取真实流逝节拍推进画面；桌面端预览时长不构成开机总耗时的硬实时承诺。

| 像素格式 | 内存布局 |
| --- | --- |
| `a4` | 每行 `ceil(width/2)` 字节，左像素占高 4 位，解码时每个半字节乘以 17 展开为 A8 |
| `rgb565` | 小端序 RGB565，每像素 2 字节 |
| `rgb565a8` | 先存放完整 RGB565 颜色平面，再紧接完整单字节 Alpha 平面 |

清单信封 `{ signedPayload, signature, keyId }` 直接针对 Base64 解码后的原始 UTF-8 载荷字节做 RSA-2048 / SHA-256 签名；验签前严禁先解析再重序列化。载荷绑定部署 ID、设备 ID/Key、产品标识、修订号、模式、发布版本 ID、资源包大小与 SHA-256、屏幕尺寸及签名公钥标识。从 SD 卡加载资源时，固件会再次复核文件摘要与元数据边界。

期望影子（Desired Shadow）下发 `appearance.{deploymentId,releaseId,revision,mode,keyId}`；上报影子（Reported Shadow）回传设备能力、当前生效/待生效修订号、状态与下载进度、已信任发布端、失败原因、主题来源及耗时指标。局部期望影子更新（如调节灯光）会保留既有外观字段。外观资源状态与签名密钥同固件 OTA 完全独立。

## 启动、内存与 SD 卡预算

| 限制项 | 预算值 |
| --- | --- |
| 显示分辨率 | 320 × 240 |
| 资源包 / JSON 上限 | 512 KiB / 16 KiB |
| 解码后资源总字节数 | ≤ 384 KiB（含开机动画与桌面壁纸） |
| 私有 JSON 分配上限 | ≤ 96 KiB（外观 JSON 节点与序列化缓冲共用，含每次分配 16 字节头部） |
| 输入与暂存缓冲 | 元数据 ≤ 16 KiB，小文件 / HTTP 响应各 ≤ 8193 字节，下载分块 IO 4096 字节 |
| 期望影子外观 JSON | ≤ 1024 字节，严格限定 5 个协议字段，由 MQTT 投影进 384 字节定长缓冲 |
| 动画图元数 | 最多 32 个图元，外加 1 张壁纸 |
| 动画时长 | 1000–5000 ms，默认 2500 ms |
| 桌面壁纸 | RGB565，153600 字节（150 KiB） |
| 开机加载准入窗口 | 自 `BeginBootLoad()` 起 1500 ms |
| 下载前 SD 卡可用空间 | 剩余待下载字节数 + 8192 字节 |

桌面端导入单文件上限为 16 MiB、分辨率最高 4096 × 4096；文本限制单行最多 32 个 Unicode 码点、字号 16–80 px，且所选字体须覆盖全部字符。开机标志必须使用 PNG，壁纸支持 PNG 或 JPEG。设备端不运行任何字体解析器或脚本引擎。

`BeginBootLoad()` 在 Board Manager 初始化后立即启动，与显示屏初始化并行推进；内置模式不等待 SD 卡。`WaitBootAssets()` 只等待剩余预算窗口，缺失、损坏或超时未就绪的资源在当次启动直接回退内置外观，迟到的加载结果绝不中途替换已呈现的界面。该时间预算限制的是主流程等待与采纳窗口，不强行中断底层阻塞式 SD 驱动调用。像素缓冲分配在 PSRAM 中，非壁纸动画缓冲在播放结束后立即释放，仅由 `PhoneUi` 继续持有共享桌面壁纸。

带上限的私有 JSON 分配器不改动进程全局 cJSON 钩子。RGB 资源直接读入最终 PSRAM 缓冲，A4 格式通过 ≤ 160 字节的内部行缓冲流式展开，解码全程不驻留整包字节或完整包 JSON 树。开机验签在分配像素前还会先行释放云端配置副本、清单文本与验签临时对象。后台下载工作线程会等待开机加载与动画播放全部结束后才启动，使 HTTP 下载缓冲与开机动画像素绝不重叠占用内存；状态持久化与影子上报则仍可在保留壁纸像素期间使用私有 JSON 预算。两项受控预算合计 480 KiB：全屏 RGB565A8 标志加全屏 RGB565 壁纸共占 384000 字节，恰好落在解码上限之内。

上述数值是外观像素与私有 JSON 计数器的受控上限，而非整机总 PSRAM 占用的硬边界：描述符、STL 字符串与容器、JSON 序列化副本、全局 MQTT JSON、SDK 传输层、堆分配器元数据及其他固件服务均在计数器之外（当前构建允许超过 512 字节的常规 `malloc` 进入 PSRAM），真实堆开销与峰值仍须以真机剩余 PSRAM 实测为准。

SD 卡目录 `/rodakos/appearance/` 存放双槽位 `a.rap` / `b.rap`、配套 `.manifest` 清单与临时 `.rap.part` 文件，`a.part.meta` / `b.part.meta` 保存源地址与签名清单。下载工作线程在断点续传前先校验新票据是否仍与该元数据绑定：合法前缀可跨重试与跨重启续传，签名不符、摘要不符、区间异常或部署被取代时立即丢弃重下。工作线程先对非活动槽位完成校验、`fsync` 与原子重命名，最后才将待生效状态写入 NVS。双槽位常驻包约占 1 MiB 加清单，下载临时文件最多再占 1 份包空间。NVS 命名空间 `appearance` 下的 `state` 键保存发布端信息、当前生效/待生效/上一可用修订号、试运行/已拒绝修订号及本地主题覆盖。

待生效版本在开机启用前先落盘为启动试运行（boot trial）状态，待系统完成启动且开机动画播放完毕后，由主循环确认为健康状态。未获确认的试运行版本会在下次启动自动回退，损坏资源可回退至上一份合法外观包或内置资源。文件对与 NVS 切换边界的断电容错仍需专门的硬件断电实测闭环。

## 状态机与本地主题

外观状态集合包括 `idle`、`awaiting_trust`、`waiting_device`、`deferred_busy`、`downloading`、`pending_reboot`、`applied`、`failed`、`fallback` 与 `superseded`，只有 `applied` 代表新外观已正式采纳生效；失败或回退时可查看 `error` 与 `fallbackReason`。处于启动试运行、固件 OTA、语音/录音、屏幕/相机推流期间，或内部 RAM 最大连续空闲块低于 8192 字节时，下载任务自动延后，待 MQTT 连通的主循环周期性重新调度。

在设备端 **主题** 应用中选择预设主题会立即套用该预设及其默认主色，并保存为本地主题覆盖，同时保留当前开机动画与桌面壁纸；常规重启会保留该本地覆盖，而后续采纳更新的在线外观版本时会自动清除该覆盖。全局 RodakOS 控件与 `PhoneUi` 共用同一套语义配色，主按钮前景色按对比度自动择优。

“恢复内置外观”是一条无需下载资源包的签名内置部署指令。当前内置外观为 EDIX 动画、无自定义壁纸、深色（Dark）预设与主色 `#79cbff`；执行后会清除此前的本地主题覆盖，之后用户仍可再次手动选择本地预设主题。

## 代码实现与验证边界

- [AppearanceService](../rodakos_modules/rodakos_ui/phone_os/appearance_service.h)：后台下载线程、发布端公钥固定、SD 双槽位与 NVS 状态机。
- [AppearanceStatusSnapshot](../components/rodakos_cloud/phone_os/appearance_status.h)：向界面层与设备云层暴露的共享状态快照字段。
- `rodakos_modules/rodak_appearance/`：RAP1 元数据解析、RSA 验签与修订号策略。
- [BootAnimation](../rodakos_modules/rodakos_ui/phone_ui/boot_animation.h)：LVGL 动画图层与按真实流逝时间渲染。
- [PhoneUi](../rodakos_modules/rodakos_ui/phone_ui/phone_ui.h) 及桌面、主题、设置应用：桌面壁纸、统一主题配色与真机触屏信任确认。
- `tests/home_ui/`：生产级 LVGL 渲染与生命周期主机测试（内置标志字体在主机测试中使用桩字体）。

Rodak 桌面端提供外观编辑与发布界面。主机测试套件不能替代真机触屏授权、ST7789 屏幕实显、慢速 SD 卡时序及无线分发验收。
