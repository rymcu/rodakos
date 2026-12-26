# Photos 与 Files 的读取失败和重试

> 语言：**简体中文** | [English](en/media-browsing.md)

Photos 和 Files 将扫描失败与正常空列表分别显示。失败时清除旧列表和部分结果，保留明确错误及重试入口；缺失服务、SD 不可用、目录不可用和一般读取失败不再统一显示为空目录。没有足够错误信息时使用一般失败提示，不推断为文件损坏或内存不足。

当前设备已更新至 025，见[凭据刷新与后续屏幕验证](ota-release-readiness.md#2026-10-07-mqtt-credential-client-replacement-025)。以下保留媒体基线 024（`aebd5e6` / `20261007-180119`），新增 MQTT 丢弃原因诊断。普通信令突发下确认了 4 次入站队列拒绝和 10 次出站条数上限。临时 200 ms 对照之后，桌面主进程按 ACK 串行派送的独立生产路径实测也取得 19/19 ACK、真实 320×240 首帧，停流回 Home 后观察 79.967 秒且没有队列告警或 reset/panic 标记；该轮没有固定候选延时，仍有 8 条 SDK 候选超限日志。另一次桌面重启窗口出现固件凭据恢复重启及旧持久信令补发的 41 次队列拒绝，成功窗口不能覆盖这项失败，也不证明 SDK 接纳全部候选。023 首帧、022 Camera 窗口与 021 停滞历史保留，发布仍为 **NO_GO**。见 [024 诊断与对照](ota-release-readiness.md#2026-10-07-mqtt-queue-diagnostics-and-pacing-comparison-024)、[023 首帧](ota-release-readiness.md#2026-10-07-static-screen-first-frame-validation-023)、[022 窗口](ota-release-readiness.md#2026-10-07-camera-teardown-diagnostics-022)与[021 历史实测](#021-屏幕-jpeg-作用域-psram-分配与实测边界)。

## 目录扫描

Photos 通过 `ImageLibrary::ScanPhotoLibrary` 先读取根目录，确认可选的 `/photos`、`/DCIM` 是否存在，再按原有深度扫描相册。相册为空时仍使用根目录扫描回退。任一受扫描目录读取失败都会清除部分集合并显示错误。

照片按文件修改时间从新到旧排列。时间相同的照片按文件名降序排列，忽略大小写。通过电脑复制的文件或设备时钟同步前拍摄的照片，文件修改时间可能不准确。

Files 在每次读取前记录目标目录并清除旧 entries。进入子目录失败后，「重试」重试该目录，返回键尝试父目录；刷新失败不能继续打开旧文件行。真实空目录显示「空文件夹」与「刷新」；失败分别写「存储服务不可用」「读不到 SD 卡」「目录不存在」「无法读取目录」。服务稍后注册或 SD 恢复后可以显式重试。`ListDirectory` 的未挂载失败设置 `ENODEV`，目录读取错误在日志输出后保留原 errno；调用者先清 errno，不借前一次操作的错误猜测原因。

## 预览与资源

相册页头左右分别是返回箭头和刷新图标，中间显示「相册 · 照片数」。网格每页四列两行共 8 张，每格 78×78 px，格间 2 px，缩略图按铺满裁切。底栏左右是翻页箭头，中间用圆点表示页码，超过 8 页改为「3 / 12」。还没解码的格子先画灰色占位，解码失败的格子显示图片图标和格式名（如 JPG），同页其他缩略图照常显示；失败格仍可点开，在单图里看原因并重试。空库显示「还没有照片」和放图位置，扫描失败显示具体原因和「重试」。缩略图定时器分配失败时显示「缩略图没有加载」和「重试」。

点击整格打开单图。照片按比例铺满整屏，上方半透明条是返回键和「序号 / 总数」，下方半透明条是文件名和拍摄时间，左右边缘各有半透明箭头。拍摄时间取文件修改时间：今天显示「今天 21:16」，今年显示「11月20日」，更早加年份；早于 2020 年或设备时钟未同步时不显示。点一下画面收起或显示这些叠加层，不重新解码。原图打不开时显示「打不开这张照片」、具体原因和「重试」，叠加层保持显示。在图片区横向滑动至少 40 px 且水平位移至少为垂直位移的 1.5 倍时，松手翻一页或切一张，并取消该次点击。首尾停在边界。单图的返回键和系统返回都回到最后查看的照片所在页，网格返回桌面。

图像接口返回成功、格式不支持、读取失败、已知分配失败或一般解码失败。完整读取和资源所有权分别检查；不把类型未知的解码错误都归为内存不足。Files 的图片预览与相册单图一致：铺满整屏，点画面收起或显示上下栏，右上信息按钮打开文件详情，从详情返回回到预览。预览错误写「打不开这张图片」和具体原因，「重试」保留原文件路径；重试前重新检查 FileService 和存储状态，成功后隐藏错误和按钮。

Files 详情页用键值表写类型、大小和修改时间，底部「删除文件」先弹确认框。确认后直接调用 `FileService::DeleteFile`，它自己检查写租约；外层再包同一路径的 `WithWriteLease` 会因租约已被占用而返回 `EBUSY`。`/rodakos` 下的系统文件不提供删除。根目录的剩余空间由短任务查询，界面先绘制。

PNG 完整读取后直接通过真实 `lodepng_decode32` 生成像素，并由 LVGL 9.3.0 的 checked overlay 保护原始行宽、最终 ARGB8888 行宽和 16 位几何字段。成功结果转换为 LVGL 的 ARGB8888 字节布局并由图像对象持续持有，绘制时不再进行第二次 PNG 解码；只读到尺寸不算成功。保留的像素会一直占用内存到图像释放。BMP 校验头、偏移、尺寸和完整像素范围，保留 24/32 位直接像素及明确 RGB565 masks 的 16 位 bitfields，拒绝调色板、RLE、top-down 等当前未支持形式。BMP 随后仍按 filesystem source 渲染，文件后来被修改/拔卡不在本次加载结果保证内。

替换、返回、刷新与销毁先从 LVGL image 对象分离旧 source，再丢弃 cache 和拥有的图像。相册进入单图前停止缩略图定时器并释放网格及缩略图，返回网格前释放原图。关闭应用会取消其待执行 Home 请求，销毁须先取得 LVGL 所有权。

扫描、挂载和图像读取仍是同步操作，重试不新增后台 worker。底层慢卡可能阻塞调用；这项改动不承诺读取期间导航响应或有界取消。显式失败状态、资源安全与真实 SD/内存耗尽是分别验证的范围。

## 验证与开放边界

- `tests/photos_ui` 编译生产 Photos 和 ImageLibrary，覆盖扫描结果、读取/解码失败、缩略图及重试；硬件依赖和 JPEG 解码使用明确替身。
- `tests/file_manager_ui` 编译生产 Files、PhoneAppHost 与真实 LVGL；FileService 和图像结果为可控替身，单独验证目录/预览状态、路径、操作和释放顺序。
- `tests/camera_capture` 使用生产 FileService 与真实临时主机目录，验证未挂载/缺失目录错误经过 adapter 传播；底层目录读取故障另由 `tests/file_directory` 覆盖。

`tests/file_manager_ui` 自 2026-11 改版起使用生产字体，截图显示真实中文和图标；`tests/photos_ui` 的截图仍为 host 替身。两者都不证明设备字体渲染或 GT911 实体触摸。软件工作由 [#35](https://github.com/rymcu/rodakos/issues/35) 跟踪；真实 SD 缺失/拔卡/慢卡、功能恢复、任意 OOM、并发和资源归还、八小时 soak 由 [#28](https://github.com/rymcu/rodakos/issues/28) 保留。正常读取关闭不证明掉电持久性；012–021 的历史软件、启动与有限设备证据分别见下节，022–024 的后续窗口见上方链接，均不关闭这些门禁。

## 当前源码位置与 Stage A 裁剪（Architecture V2.1）

- 应用与服务位置：Photos 与 Files 位于 `rodakos_modules/rodakos_apps/apps/photos/` 与 `rodakos_modules/rodakos_apps/apps/file_manager/`；图像解码与缩略图缓存位于 `rodakos_modules/rodakos_ui/phone_ui/image_library.h` 与 `rodakos_modules/rodakos_ui/phone_ui/image_library.cc`；SD 存储适配与目录读取位于 `rodakos_modules/rodakos_storage/rodakos_adapters/`；共享 JPEG 门禁与作用域分配器位于 `rodakos_modules/rodakos_jpeg_alloc/phone_os/`。
- Stage A 与 Stage B 裁剪边界：`rodakos_modules/rodakos_apps/apps/app_features.h` 通过 `RODAKOS_APP_PHOTOS` 和 `RODAKOS_APP_FILES` 将两个应用门控在 `storage` + `jpeg_alloc` 特性及 `CONFIG_RODAKOS_APP_PHOTOS`、`CONFIG_RODAKOS_APP_FILES` 上，缺少任一条件时不编译也不注册；Settings 中的 Web Files 与 USB Disk 页面分别门控在 `storage` + `CONFIG_RODAKOS_STORAGE_WEB_FILES` 与 `usb_msc` + `storage`。
- JPEG 编码输出复用（PR #97）与审计作用域（PR #98）：`JpegEncodeGate`（`rodakos_modules/rodakos_jpeg_alloc/phone_os/jpeg_encode_gate.h`）在 `ScratchLease` 下向 `DisplayService::EncodeJpeg` 和 `CameraService::CaptureJpeg` 共享 16 字节对齐的 PSRAM 输出缓冲，避免 100 KiB 逐帧分配抖动。`cmake/screen_jpeg_allocator.cmake` 与 `tools/check_screen_jpeg_allocator.py` 在全部产品构建中继续按 `full` 上下文强制审计 `DisplayService::EncodeJpeg`、`CameraService::CaptureJpeg` 和 `ImageLibrary::LoadMemoryImage` 三个调用者，仅对 CI 专用 `rtc_display_probe`（`ui+rtc+jpeg_alloc`）开放 `display-encoder` 单调用者审计。

## 2026-10-07 初始软件验证

源码提交：`8b0a03131549f2245dd7ce48ab1c3e91fa34b72c`。

| 套件 | 每种构建通过数 | 实际覆盖 |
| --- | ---: | --- |
| Photos / ImageLibrary | 23 | 生产 UI/loader、真实 PNG/BMP decoder、文件读取和失败注入；ESP JPEG decoder 为替身 |
| Files UI | 15 | 生产 UI/生命周期与真实 LVGL；FileService/image 结果为替身 |
| Camera / FileService | 16 | 生产 adapter、真实临时主机目录及保存链；相机/JPEG 为替身，含新增未挂载/缺目录错误传播 |
| Directory | 8 | 生产目录读取器、真实 POSIX 文件与 opendir/readdir/stat/closedir 故障 |

共 62 项，分别通过 Debug 和 ASan/UBSan/泄漏检查；不是 124 项不同场景。Photos 四张和 Files 两张 host 画面已核对，独立代码审查通过。release host runner 已接入两个新 UI suite。原始记录为 `.codex-temp/media-*-last-test.log`，生产文件冻结摘要为 `media-browsing-production-freeze.json`。

提交后的 ESP-IDF 6.0.2 增量构建通过：`build/rodakos.bin` 为 **7,106,432 B**，SHA-256 **`a6e2620fac3ac673dbc635e41a52385c9423b4aef79df22c2416583a1184b060`**，位于 13,959,168 B 的 `ota_0` 容量以内。Home 测试人口和 release fault injection 关闭，原验证公钥、sdkconfig 和依赖锁保持原基线。该软件阶段未操作设备；后续打包、刷写与有限实测单独记录如下。

## 012–013 实机与长名称修正

012（`20261007-053630`）保留 NVS 刷写后，Photos 扫描到 41 张图片，真实 `a1.jpg` 可显示；`A3.PNG` 显示一般加载错误并可 Retry，重试仍失败，在该次记录中尚未归因。Files 的长目录名覆盖了 `Folder` 说明，由 `3504308ce13b631fe67727b5e120670899050c1f` 修正：列表名称和信息标题按实际字体固定单行省略，垂直 padding 调为 6，行高与间距保持。Files 15 和 Photos 23 项再次分别通过 Debug/ASan/UBSan/leak；Photos 仅扩展既有指针测试，生产代码未改。

013（`20261007-055040` / `media-browsing-layout-013`）的 main 为 **7,106,528 B**，SHA-256 **`91344e3508c4bada6f6dd05c5ec2145016317dc3d367c46333c93ea5460bbc60`**。真实画面确认长目录名及文件信息不再重叠，JPEG 打开/Retry 成功并返回相册。后续对 crash ELF 和终止路径的核对表明，`A3.PNG` Retry 已实际触发，但终止点是并发 `DisplayService` JPEG 路径未处理的 `std::bad_alloc`，随后进入 abort；它不是 `A3.PNG` 已被证明为 16 位 PNG 的证据，也不能把 abort 归因于 PNG 位深或 LodePNG 覆盖层。013 未得到成功或失败后的稳定 PNG 画面。

013 在后续 A3 Retry abort 探测之前，退出屏幕后两轮 WSS 静音、MQTT 共存、唤醒监听恢复及两条新遥测通过；原 ID、bound 和 tokenVersion=4 保持，COM3 释放。这一历史窗口不能作为后续 abort 后恢复证据。内部堆历史最低 **335 B** 在首次 WebSocket 任务创建/握手前已有记录，此时语音准备及 HTTPS 刷新已进行；现有采样无法定位低点所属阶段。停止后可观察到资源回升，但不能证明容量充足、无泄漏或全并发安全。真实触摸/声学、SD/慢卡/OOM/soak 继续开放。包身份与结束状态汇总见 [OTA 发布准备度](ota-release-readiness.md)。

## 014–016 软件修复、包身份与实机结果

014 先把 capture/frame 复制、RGB565→RGB888、JPEG encoder scratch、紧凑输出和 callback 所有权等分配失败收敛为可报告错误，保证互斥量和 codec/buffer 资源释放，并对持续失败按帧率节流；callback 抛出 `bad_alloc` 后不重放旧序号，下一张新帧仍可恢复。PNG 路径保留一次成功的 ARGB8888 解码结果，避免绘制阶段二次解码。015 进一步让非交错 RGBA8 PNG 在 LodePNG 的 decompression allocation 内完成 unfilter/compact，并把该分配直接交给 LVGL draw buffer，去掉同时存在的第二份完整 ARGB8888 像素缓冲。016 再修正独立的屏幕 JPEG 峰值：不再为 worker 深拷贝 153,600 B RGB565 帧，而是在一块 230,400 B 缓冲内锁中复制 RGB565、锁外反向原地扩展为 RGB888；输出 scratch 固定为上游 320 x 240 示例使用的 100 KiB，超出上限时安全丢弃该帧并允许新帧恢复。

LVGL 9.3.0 LodePNG 继续采用 build-local checked overlay，11 个上游文件的 provenance、组件锁和目标替换均 fail closed；详情见 [依赖维护](dependency-maintenance.md#lvgl-lodepng-decode-overlay)。以下为截至 017 的定向软件证据，均通过 Debug 和 ASan/UBSan（含泄漏检查）；018 新增保护与测试单独记录在后节：

| 套件 | 通过数 | 边界 |
| --- | ---: | --- |
| DisplayService | 24 | 生产 capture/JPEG worker、原地转换、100 KiB 上限、分配失败、锁、停止和恢复；codec/LVGL/RTOS 边界为明确替身 |
| Home UI | 43 | 真实 LVGL partial-flush 镜像与既有 Home/UI 回归 |
| Photos / ImageLibrary | 24 | 生产 loader/UI、真实 LodePNG/BMP、一次解码后保留 ARGB8888；ESP JPEG 为替身 |
| Camera / FileService | 21 | 生产 CameraService/FileService、末位 owner 退出及异常 DQBUF 后归还帧、并发快照与停止发布顺序；V4L2/JPEG/board 为替身 |
| LodePNG overlay | 11 + 2 | 11 个 8/16 位、RGBA filter 及 Adam7 PNG 变体（含 471 × 423 合成 RGBA8），加 2 个几何/stride 拒绝；另核对分配预算、三个拒绝点及恢复 |

016 的 DisplayService 定向 Debug 和 ASan 各 24 项通过；该包完整 release host runner 通过 30 个 suite、42 个 CTest，以及四组 Python 检查 17、15、8、12 项。ESP-IDF 6.0.2 构建通过。这组完整 runner 结果属于 016，不能自动作为 017 的全量验证。应用持有的 heap-caps 编码峰值由约 614,400 B 降为 332,800 B；真实 codec 另使用约 46,080 B PSRAM，不计入该应用峰值。

历史 014 源码为 `89705604e6d84bdff5db62f1b98d623b19743267`，包目录 `build/packages/ota/20261007-092426`，taskNo `media-png-display-recovery-014`，version `0.1.2-dev.1`。main 为 **7,108,688 B**，SHA-256 **`44e2a1130e2d551d34e2971dc47ed59dda9dc8cfee86f6ca8e3179dc7ee631f4`**，ZIP SHA-256 为 **`5449af4f51da1d312800ac15a9b8e332aef003b804fa5d1a1afa7966e2af512e`**。同一屏幕会话确认 `/sdcard/photos/A3.PNG` 为 **69,200 B、471 x 423、8-bit、color type 6 (RGBA)**；首次打开和两次 Retry 均返回 LodePNG error 83 / `Not enough image memory`。屏幕 JPEG 持续出帧，没有 abort、panic 或 reboot。014 因而修复了 013 的致命终止，但没有显示 A3。

015 源码 `bf1bf248056a47e9a902b111f163afb60b0c2718` 打包为 `build/packages/ota/20261007-100828`，taskNo `media-png-inplace-015`，version `0.1.2-dev.1`。main 为 **7,108,624 B**，SHA-256 **`3cf1e0b8566cf8f40f5fb9b0fefe9be699c26fe69bd8faecd4fac2be908f9eaa`**；ZIP SHA-256 为 **`474d62301da21dbf94f10a9350d891852cfcedf35cf565d13824a4c03baf9b86`**。A3 首次打开 190 ms 解码成功，两次 Retry 分别 260 ms、185 ms 并显示成功，验证了 RGBA8 in-place 路径。PNG 常驻后，旧 DisplayService 峰值却使多轮 JPEG stats 的 attempts 为 12 或 13、encoded 为 0，所有尝试均失败；仅在替换间隙成功编码一帧。015 因而不是可接受的显示流结果。

历史 016 源码提交为 `dc2bff4d25b7b4637a010f600e68d4e3b90b0ccb`，包目录 `build/packages/ota/20261007-103517`，taskNo `media-display-stream-016`，version `0.1.2-dev.1`。这是 `buildFlavor=production` 的开发签名普通包，Home 测试人口和 release fault injection 均关闭。`rodakos.bin` 为 **7,108,752 B**，SHA-256 **`95ee90d27e97e39956e56f557e4d76c1ed1a4881df40315cc5bfb789151d0126`**；包 ZIP SHA-256 为 **`97e48b12385c62fca24e3dd6bbbd7a61e38a22b00d832f098367030bc46b6c7c`**。Recovery SHA-256 为 **`ffa412ebe30c714c691bba73c8ab6e4efcaaab14fce5229f595707a8a08f75fd`**，与 015 相同。

016 先完成包核验，再以非 Erase 增量方式保留 NVS 刷写；Recovery → main、Home 启动和本地 OTA 确认均通过。干净重启后的同一屏幕验证中，A3 五次解码全部成功，耗时依次为 **186、180、202、191、184 ms**。截图确认首次打开、两次 Retry 和额外两次压力重复都显示 A3；DisplayService 累计 **34 attempts / 34 encoded / 0 failed**，全程无 abort、panic 或 reboot。

这仍是定向短时结果。PNG 驻留时 PSRAM free 约 **532 KiB**，largest 通常为 **360–426 KiB**；一次替换前采样只有 **229,376 B**，低于下一次 RGB888 所需的 **230,400 B** 单块。当前实现仍保留 ARGB8888 PNG，不在本轮引入 RGB565 retention。真实 SD 缺失/移除/慢卡、Camera/Voice/MQTT 等更宽并发、任意 LVGL/CLIB OOM、长期资源归还和八小时 soak 门禁继续开放，不能把 016 写成彻底稳定。

## 017 相机退出与 PNG 分配峰值

017 源码为 `860752e44474625fdbcd589b71e47b36374f4d21`，修复两条独立资源路径。CameraService 在最后一个 local/remote 预览 owner 停止或 DQBUF 异常退出时清除 `has_frame` 并归还最后一帧的 vector 分配；另一 owner 仍持有预览时保留其帧。任务停止标记移到最后一次服务访问之后，避免 Stop/析构与 worker 尾部竞争。已经复制给调用者的帧仍由调用者拥有，停止不会使这些副本失效。

LodePNG 的 Huffman inflate 在每轮（包括 end code 后）要求 260 B 余量。原先只预留 **797,355 B** 的 A3 同尺寸 scanlines，在结束阶段仍可能触发 vector 约 50% 扩容至 **1,196,213 B**；017 在已知输出长度路径预留 `expected_size + 260`，包含加法溢出检查和分配失败返回，最大请求降为 **797,615 B**。这不改变 ARGB8888 持有方式，也不改变未知输出长度或自定义 zlib 路径。

Camera 21 项 Debug/ASan/UBSan/leak 通过；旧生产源码负对照有 6 项失败，仅 `clear()` 而保留 vector capacity 的变异也有 6 项失败。PNG 使用 471 × 423 合成 RGBA8、11 个有效变体及 2 个几何拒绝场景。单块预算 **1,081,344 B** 下，旧 reserve 实际请求 1,196,213 B 并返回 error 83；修复后最大请求 797,615 B，成功解码并归还全部跟踪分配。IDAT、inflate reserve、收养 draw-buffer descriptor 三个拒绝点均返回 83，清理后再次成功。合成文件压缩输入为 **9,673 B**，其 `peak_live=818804` 只代表 host ledger，不能作为真实 **69,200 B** A3 的设备峰值。017 完整 release host runner 另行通过 **30 个 suite / 42 项 CTest / 17 + 15 + 8 + 12 = 52 项 Python**，关键源文件哈希在运行前后保持一致。

017 历史设备包为 `build/packages/ota/20261007-112648`，taskNo `media-camera-png-recovery-017`，version `0.1.2-dev.1`；main **7,108,864 B**，SHA-256 **`507eab226775a848afef1b4df3657b7d02f80d8d812b7a0597844ac052497175`**，ZIP SHA-256 **`3db39d56efcb388c71baa12493cde68c6de07b60dc9d0ca48dba37fb027a60eb`**。VerifyOnly、保留 NVS 的非 Erase 增量刷写、Recovery → main → Home 与本地 OTA 确认通过；immutable 资产与 016 相同，仍为原开发签名链，原设备 ID / bound / tokenVersion=4 保持。

017 首轮先开屏幕同传再进 Camera，两次相机初始化都在 DVP DMA 分配失败，失败前最大连续 DMA 块分别为 **6,656 / 4,352 B**。随后 185 ms 的 A3 成功仅发生在相机未真正启动后的路径，不能作为“相机运行后恢复”的证据。停止屏幕同传后，Camera 才真正启动；重开屏幕后持续预览 **32.304 秒 / 467 帧**并退出，再打开 A3 及两次 Retry 均最终成功解码，耗时 **201 / 203 / 191 ms**。后一次 Retry 的桌面控制报告 timeout，串口随后记录成功解码与显示；因此该次证明设备执行结果，不证明远控 ACK 全通过。第二轮同样先启动 Camera 再开屏幕同传，实际预览 **21.960 秒 / 332 帧**；退出后 A3 再次在 **185 ms** 成功解码，真实像素截图已核对。两次真正运行 Camera 后共四次解码成功，与此前相机启动失败后的 185 ms 分开计数。

作为同板对照，016 在 Camera **24 秒 / 327 帧**后打开 A3 返回 error 83，停止后 PSRAM free/largest 为 **2,411,168 / 1,081,344 B**。017 首个完整循环退出后的 MQTT 采样为 PSRAM free/largest **2,561,940 / 1,507,328 B**。两轮结束后，屏幕同传与远控均停止并回到 Home；周期 JPEG 统计合计 **106 attempts / 106 encoded / 0 failed**，这是已记录周期的合计，不是完整逐帧账本。连续记录未出现 abort、panic 或重启。

最终两条 MQTT health 的 PSRAM free 分别为 **2,558,664 / 2,557,636 B**，largest 均为 **1,507,328 B**；internal free 为 **24,971 / 24,935 B**，largest 均为 **7,680 B**，MQTT worker 最低剩余栈 **2,828 B**。最终 voice health 为 enabled=1 / listening=1；internal 历史最低从首轮 235 B 进一步降为 **131 B**，PSRAM 历史最低 **418,800 B**。内部最大连续块 **7,680 B** 仍低于 soak 的 **8 KiB** 门槛，不能称资源余量充足、无泄漏或发布稳定。结束时原 ID / bound / tokenVersion=4 保持，MQTT 在线、voice inactive，COM3 已释放。原始连续日志、汇总与最终设备状态分别位于 Rodak `.codex-temp/camera-resource-017/serial.log`、`result.json` 与 `device-final.json`。

017 已扩展“真正运行 Camera → 退出 → A3 首开/Retry”的定向通过范围。屏幕先开时的 DMA 失败、迟到输入与 ACK/timeout、跨服务并发 OOM、资源长期归还、真实 SD/慢卡、物理触摸/声学和八小时 soak 仍开放；不能以解码成功覆盖这些失败与未测项。

同 017 固件的后续独立窗口位于 Rodak `.codex-temp/resource-window-017/`：一次真实 Camera 运行 **88.576 秒 / 1,081 帧**后退出。完整 RX 的第三屏幕会话只确认 A3 首开/Retry1 **181 / 200 ms**；Retry2 的 seq72/73 未见 ACK，串口也没有第三次加载，随后 disable74 的 accepted 回执迟到 **4.006 秒**。较早仅记录 TX 的文件不能证明 ACK 丢失，这段结果也不能被早期“timeout 后最终解码成功”覆盖。

## 018 Camera 分配保护、ACK 与阶段诊断

018 源码 `d2517914e22337880b1ba38ee5013f143f994733` 包含 Camera 保护 `5c973fd`、ACK 修正 `c48d55a` 与 JPEG 阶段采样。Camera 的快照、错误/状态字符串、callback 复制、编码和保存结果发布等已知分配边界使用 RAII/catch 归还锁与资源；预览丢帧后 requeue 驱动缓冲，保存路径在写入前准备、成功后 move 发布。短错误不再为已处理的 OOM 增加长字符串分配。这不覆盖 CameraApp/LVGL 任意分配、exception emergency pool 耗尽、真实驱动或 IDF 任务清理分配。

屏幕 ACK 仅在原 peer instance 内重试 `WOULD_BLOCK/NO_MEM`，保持 FIFO，最多从首次发送尝试起 **1 秒或 50 次**；输入动作不重放。重试时继续 peer loop 并暂停 JPEG 发送，部分 JSON 不发送，入队 OOM/溢出或重试耗尽关闭原实例。page transition/local touch/disable 对尚待处理输入返回明确拒绝；pointer accepted 只证明输入样本在最终读取入口获准，不等于后续点击业务成功。该一秒预算不是浏览器点击到回执的端到端承诺，桌面三秒 timeout 未改变。

定向 Debug / ASan / UBSan / leak 均通过：Camera **33**、完整生产 ACK **21**、真实 host LVGL input **20**、DisplayService **24** 项。Camera 旧 017 生产 TU 的六个选定负对照全部失败；ACK/input 同旧源码分别为 **8 / 4** 项失败。018 完整 runner 独立通过 **30 suite / 42 CTest / 52 Python**；追加 ACK/input 两个独立 suite/CTest 后，合计 **32 suite / 44 CTest**，**682 个**源文件运行前后哈希一致。事实源为 WSL `~/.cache/rodakos-release-media-018/result-018.json` 及其 `runner.log`、`source-hashes-before.json`、`source-hashes-after.json`；该冻结先于 019 变更，不证明后续源码。

设备包 `build/packages/ota/20261007-120809`，taskNo `media-resource-ack-018`，version `0.1.2-dev.1`；main **7,116,480 B**，SHA-256 **`d2e4b2447834bd018a25530c7f93f57f8c81e12bb8948e50a8b730ab3a490db8`**；ZIP SHA-256 **`8d10f136bf99280d446ead87245f2f454c44d41c0d6fde4943c20ec49529fff2`**。普通 production flavor、开发签名，Home 测试人口和 fault injection 关闭。VerifyOnly、保留 NVS 刷写、Recovery → main → Home → OTA 确认通过。

实机证据必须拆成两个窗口：

- 第一窗口先开 screen，再进入 Camera；设备时间 **34,767 ms** 记录 first frame。**77,897 ms** 的最后日志是 `Closing app: camera`，之后串口持续静默，直到 root 通过 RTS 受控复位；没有 panic 日志，但未取得退出完成，不能记作无故障通过或已定位死锁。
- 复位后的独立窗口正常预览 **18.080 秒 / 243 帧**并退出，A3 三次实际加载/显示成功，解码 **193 / 190 / 192 ms**。第三次伴随桌面 timeout：down83 accepted 回执迟到 **7.745 秒**，up84 在 **7.741 秒**后收到 `accepted=false / control_disabled`，自动 disable85 的 accepted 回执迟到 **4.741 秒**。前两次 down/up79–82 为 **475 / 608 / 932 / 1,086 ms**。因此三次解码成功不是三次远控操作完整通过；被取消的 release 与后续 LVGL 点击的关系仍需单独验证。

JPEG 首帧同 seq 的 DMA free 从 **14,983 B** 降至 open 后 **6,899 B**，process 后 **6,863 B**、close 后 **14,947 B**；open/close 对应约 **8,084 B** 内部瞬时占用，largest **8,192 → 5,376 → 8,192 B**。018 只增加观测，**没有修改 JPEG allocator**。`JPEG heap min` 每项是独立最低值，时间/序号只关联 dma_largest；after_close 时输出 scratch 仍在外层生命周期内，不能据该点 PSRAM 未回升判定泄漏。

回到 Home 并停止 screen/remote 后，两条 MQTT health 的 internal free 为 **36,075 / 36,039 B**、largest **11,776 B**；PSRAM free **2,552,400 / 2,552,436 B**、largest **1,409,024 B**，MQTT stack_min **2,956 B**。wake listening=1，internal 历史最低仅 **47 B**。不同复位/运行历史下的最终 largest 不能宣称修复 DMA 容量。设备仍为 `44:1b:f6:c3:b4:30` / `c78845a8-06c9-4dcd-b7ff-d33e599f23ff`、bound、tokenVersion=4、MQTT connected、voice inactive。

原始记录为 Rodak `.codex-temp/resource-window-018/serial.log`、`after-reset/serial.log`、`after-reset/control-final.json` 和 `device-final.json`。Camera 退出停顿、迟到控制与取消 release 的动作语义、JPEG 内部工作区/DMA 竞争、任意 OOM/SD/音频/TLS 并发和八小时 soak 均继续开放，发布 **NO_GO** 不变。后续软件修复及设备包须以新的源码/包身份另记，不能计入 018。

## 019 取消远程手势的修正与制品

019 源码 `42b12ccd183577a331433a69218c8fcc6191a0ee` 修复一个由真实 LVGL 负对照确认的动作边界：远程 down 已交给 LVGL 后，disable 等取消清除了待处理 up，旧 bridge 随后返回普通 RELEASED，仍可能让 LVGL 触发 CLICKED。018 的明确拒绝 ACK 并不自动撤销 LVGL 已持有的按下状态；软件机制已复现，但这不是对 018 所有迟到时延的唯一归因。

取消现在无条件推进代次，controller 先交付一次取消释放，再处理新按下；bridge 仅对已交付的远程手势调用 `lv_indev_reset`。物理触摸先发布、`OnLocalTouch` 后到的接管同样重置旧远程手势。LVGL 读循环先令旧 `prev_state` 归 RELEASED，再接受新 press，避免把新手势继承到已取消的对象。物理触摸自身点击、正常远程 up、重新授权和旧实例隔离保持各自语义；输入已在最终入口获准后发生的撤销仍不能物理回滚。

RemoteInput **30 项 Debug/ASan/UBSan/leak**、ACK **21 项 ASan**、Home **43 项 ASan**通过；取消代次恢复旧条件的变异有 **2 项失败**，移除 LVGL reset 的变异有 **8 项失败**。用例覆盖 disable/revoke/page transition/local takeover、快速重新授权/新 down，以及 up 出队后到最终准入前的取消。独立审查已核对冻结源码和实际日志；记录为 WSL `~/.cache/rodakos-cancel-019-evidence/` 与 `rodakos-cancel-019-negative/`。这些是生产 controller/bridge 与真实 host LVGL 的证据，不代替 GT911 物理测试。

同包的 `13b8d3f` 仅为 Camera App 销毁、StopPreview、STREAMOFF、fd close 和 device release 增加成对阶段日志；Camera **33 项 Debug**通过。它用于定位 018 的退出停顿，没有声称修复该停顿。018 的 **32 suite / 44 CTest / 52 Python** 全量结果保持原冻结身份，不能作为 019 全量通过。

019 包为 `build/packages/ota/20261007-122610`，taskNo `media-control-cancel-019`，version `0.1.2-dev.1`；main **7,119,152 B**，SHA-256 **`665fffea5212885d839290bebaec20500d7690367b80cfb89436281cd454e278`**，ZIP SHA-256 **`e842df1f271f8c413a678ca479de4f37ebd64427a4789019a11811ed6fd99799`**。普通 production flavor、开发签名、Home 测试人口/fault injection OFF；VerifyOnly、保留 NVS 刷写、Recovery → main → Home → OTA 确认通过，原 bound/tokenVersion=4 与 MQTT 连接保持。JPEG allocator 未迁移，发布保持 **NO_GO**。

019 首次先开 screen 再进 Camera，仍在最大连续 DMA 块 **6,656 B** 时启动失败。停止 screen 后重新进入 Camera，实际运行 **56.779 秒 / 792 帧**；退出时 UI cleanup、STREAMOFF、fd close、device release、worker stopped、audio release 均有完成日志，本次没有重现停顿。这条成功路径不定位或关闭 018 的退出故障。

正常首开 A3 **189 ms** 解码成功。随后只发送 held-down93，收到 accepted（**1,188 ms**）后，通过 UI 停用远控：up94 被拒绝 `control_disabled`（**20 ms**），disable95 accepted（**22 ms**），该取消窗口没有新的 `Loading photo` 或 PNG decode。重新 enable96 后，正常 retry97/98 均 accepted（**800 / 860 ms**），A3 **190 ms** 成功。因此本次定向实机结果支持“取消旧手势不再产生额外加载，重新授权后正常点击可用”。

下一次压力 Retry 仍触发桌面 timeout。设备在同一日志时间 **187,345 ms** 才处理 down99/up100/disable101；down/up 均拒绝 `control_disabled`（**3,870 / 3,869 ms**），disable101 accepted（**868 ms**）。没有第三次 PNG 加载，取消动作语义保持，但端到端时延没有收口。串口入口日志到达主机分别为发送后 **3,861 / 3,860 / 857 ms**，回执只晚于对应日志到达 **9–11 ms**，日志未记录 `control ACK retry`。这将主要等待范围收窄到 controller 入口之前，仍需进一步拆分 SDK、网络和调度；USB/日志缓冲包含在主机到达时间内，不能把它当成精确网络包时延，也不能归为发送端 ACK 有界重试或重新执行了点击。

原始证据为 Rodak `.codex-temp/resource-window-019/serial.log`、`serial-timing.jsonl`、`control-final.json`、`result.json` 及 `device-final.json`。已记录周期 JPEG 合计 **148 attempts / 148 encoded / 0 failed**，不是完整逐帧账本；窗口无 panic/abort/reboot，收尾未另行重启。最终回到 Home 并停止 screen/remote，COM3 已释放；原 ID / bound / tokenVersion=4 保持、MQTT connected、voice inactive。两条 MQTT health 的 internal free **33,159 / 33,071 B**、largest **7,680 B**，PSRAM free **2,553,000 / 2,553,032 B**、largest **1,343,488 B**；MQTT stack_min **2,956 B**，wake enabled/listening=1、supervisor stack_min **2,424 B**，internal 历史最低 **467 B**。最终内部连续块仍低于 **8 KiB** soak 门槛；取消误点击的定向通过不覆盖控制迟到、018 Camera 退出故障、DMA 余量、物理触摸和全并发/soak 门禁。

## 020 控制时延与并发资源诊断

历史 020 未更改 JPEG 分配策略。ACK/timing28 和生产 MQTT57 分别通过 Debug/ASan；
纯 Photos 在没有先运行 Camera 时复现约 7.9 秒回执，三条消息集中进入设备回调，
回调各约 1.5 ms，对应 peer 循环/锁没有秒级阻塞。下一步定位 UDP/SCTP 交付，
不能据此扩大超时或撤销可靠有序与授权语义。

Camera 预览 77.997 秒/1,197 帧并完整退出，但启动屏幕流时出现 AES 分配失败和
MQTT 断线后恢复；静态 Photos 后续首帧未就绪。最终内部连续块仍为 7,680 B，
原绑定/tokenVersion=4 保持，NO_GO 不变。包身份、资源值和未执行项见
[020 发布记录](ota-release-readiness.md#2026-10-07-peer-timing-diagnostics-020)。

## 021 屏幕 JPEG 作用域 PSRAM 分配与实测边界

源码 `6cb19f5bd3b0a50e30d6047c7edfc5673be876bc`，包 `20261007-134645`，taskNo
`media-jpeg-psram-021`，version `0.1.2-dev.1`；main **7,125,712 B**，SHA-256
**`702cdb576c2fce3092b0e8857439afcbbc77dd3f561b2c200d2ad65132d98d8b`**，ZIP SHA-256
**`d7259288b9baed0c6cc223dcf7dd6e0eda8761de81348815a9c9afa5530eda3b`**。
Build3、最终 ELF 门禁、VerifyOnly、保留 NVS 的刷写及启动确认通过；原开发签名根和五项
immutable 制品保持，普通 production flavor，Home 测试人口及 fault injection OFF。

`ScreenJpegAllocationScope` 仅在 `DisplayService::EncodeJpeg` 当前任务中把四个 JPEG
allocator 路由至 PSRAM；不足时返回失败，不回退 INTERNAL。scope 外保留原策略，Camera/
decoder 不建立该 scope（082 起 Camera 编码和 ImageLibrary JPEG 解码也进入该 scope，见
[ota-release-readiness](ota-release-readiness.md)），`task_enable=false` 不变。DisplayService **30**、Home **43**、
allocator **10** 项分别通过 Debug/ASan/UBSan/leak；检查器 **26** 项、真实最终 ELF/map
正向与 allocator bypass 负对照通过独立审查。native TLS 对齐总量仍为 **32 B/任务**，
相对冻结 020 ELF 增量 **0 B**。这些不构成全量软件或硬件并发通过。

首次屏幕 JPEG 的同 seq2 四阶段 DMA free 为 **14,527 → 14,527 → 14,563 → 14,563 B**，
largest 均为 **8,192 B**；open 时 PSRAM 净减少 **38,688 B**，close 时净增加同量。
这组点采样支持该帧 open 没有 DMA-free 净下降，但共享堆包含并发活动，不是排他的分配计量；
`JPEG heap min` 仍为逐列独立最低值，不能相减为同帧成本。

屏幕先开后，Camera 在 logger **69,689 ms** 成功启动，准入 DMA free/largest 为
**32,311 / 16,384 B**，预览截图正常。切换 Photos 时，Photos 完成初始化，旧 Camera
却停在 logger **133,299 ms / `CloseStream: STREAMOFF begin`**；随后串口静默
**127.583 秒**，没有 STREAMOFF complete、device release 或 preview stopped，最终执行
受控 RTS 重启。此为 **Camera 退出与 Photos 切换失败**，不能把初始化页面或旧截图当成功。
第一窗口没有 pointer TX，不包含 Photos 点击/取消验收；该次启动的 internal 历史最低为 **59 B**。

复位后的独立窗口中，A3 首次打开和一次 Retry 分别在 **188 / 187 ms** 解码成功。
后续 down124/up125 在 **3,535 / 3,533 ms** 后被拒，没有多一次 PNG load。
held down128 在 **117 ms** 获准，取消后的 up129 在 **22 ms** 被拒，同样没有多一次 load。
重新授权131后，down132/up133仍在 **3,197 / 3,193 ms** 超时后被拒；因此没有取得
“重新授权后正常 Retry 恢复”的证据。021 没有修复 UDP/SCTP 交付迟到或静态页面首帧门禁。

收尾在 logger **170,618 ms** 回到 Home，停止屏幕/远控、恢复诊断 hooks，记录至
**269,818 ms**（约99秒收尾观察）并释放 COM3。最终 MQTT health（246,478 ms）为
internal free/largest **21,083 / 8,192 B**，DMA **19,307 / 8,192 B**，PSRAM
**2,569,488 / 1,507,328 B**，MQTT stack_min **2,772 B**；main（244,838 ms）为
internal **21,307 / 8,192 B**。wake（243,688 ms）enabled/listening=1、supervisor
stack_min **2,424 B**，该次启动的 internal 历史最低 **651 B**。原设备 ID、bound、tokenVersion=4
保持，MQTT 在线、voice 连接 inactive。重启前59 B与重启后651 B属不同历史，不能写成最低值改善。

原始证据为 Rodak `.codex-temp/resource-window-021/first-window/` 冻结副本及
`after-reset/` 的 `result.json`、控制日志和 serial/device final；127.583秒最终静默取自
`first-window/stall-final.json`，不使用早期49秒观察替代。恢复窗口不覆盖前一窗口的停滞。
021 只取得限定的 JPEG/DMA 改善，Camera STREAMOFF、迟到控制、静态首帧、任意 OOM/音频/TLS
并发与八小时 soak 均保持开放，发布 **NO_GO**。
