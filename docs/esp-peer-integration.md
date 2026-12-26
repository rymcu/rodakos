# BigSmart WebRTC Peer 集成

> 语言：**简体中文** | [English](en/esp-peer-integration.md)

RodakOS 使用乐鑫 `esp_peer` 组件承载 BigSmart 摄像头与屏幕画面的 WebRTC `PeerConnection`。本文说明组件来源、仓内定制改动、必选构建配置以及已定位并修复的内存碎片缺陷。各版本固件包的实测记录汇总在 [OTA 发布准备度](ota-release-readiness.md)。

## 组件来源

| 项目 | 取值 |
| --- | --- |
| 上游仓库 | https://github.com/espressif/esp-webrtc-solution |
| 仓内路径 | `rodakos_modules/esp_peer`（由 Stage A 特性 `rtc` 按需选入） |
| 版本 | `1.5.6` |
| 目标芯片 | ESP32-S3 |
| 预编译静态库 | `rodakos_modules/esp_peer/libs/esp32s3/libpeer_default.a` |
| 静态库 SHA-256 | `6b2f3856b9a1639b0480c011688c070c132b6399e9863a74d20d20a271dc7da3` |
| 许可证 | Espressif Modified MIT（`rodakos_modules/esp_peer/LICENSE`） |

该许可证仅授权在乐鑫芯片产品上使用；BigSmart 主控为 ESP32-S3，满足授权条件。依赖项 `esp_libsrtp` 遵循其各自组件许可证。仓内完整保留上游 `include/`、`src/`、`LICENSE` 及各芯片预编译 `libs/`，构建脚本按 `IDF_TARGET` 选择对应静态库。

## 仓内定制改动

`rodakos_modules/esp_peer/src/` 包含四项针对 ESP-IDF 6.0.2 与 PSRAM 内存预算的定制修改，升级上游组件时必须完整保留：

1. 在 ESP-IDF 6.0 及以上版本编译 `rodakos_modules/esp_peer/src/dtls_srtp_v6.c`（旧版编译 `rodakos_modules/esp_peer/src/dtls_srtp.c`），并在 `dtls_srtp_v6.c` 中声明所需的 Mbed TLS 4 私有标识符。
2. 使 PSA ECDSA 签名算法与 TLS 协议栈选定的证书类型严格匹配。
3. 在 `rodakos_modules/esp_peer/src/media_lib_weak.c` 中将媒体层动态内存统一路由至 PSRAM。
4. 在 `rodakos_modules/esp_peer/src/dtls_srtp_v6.c` 的自签名证书分支二次播种前，先释放并重新初始化 `CTR_DRBG` 上下文（详见下文 [DTLS CTR_DRBG 互斥量泄漏](#dtls-ctr_drbg-互斥量泄漏)）。

每次升级组件后，必须核对预编译静态库版本与 `src/` C 源码版本出自同一上游发行版。

## 必选构建配置

在 ESP-IDF 6.0.2 下编译 `esp_peer` 的 DTLS-SRTP 通路必须开启以下三项配置：

```ini
CONFIG_MBEDTLS_SSL_PROTO_DTLS=y
CONFIG_MBEDTLS_SSL_DTLS_SRTP=y
CONFIG_MBEDTLS_X509_CREATE_C=y
```

固件同时设置 `CONFIG_MBEDTLS_EXTERNAL_MEM_ALLOC=y`，将 DTLS 记录缓冲、握手状态与密钥材料放入 PSRAM。若关闭该项，当语音唤醒监听与 DVP 摄像头 DMA 同时运行时，内部 RAM 最大连续空闲块不足以容纳 DTLS 输入缓冲，`esp_peer_open` 会报 `ESP_PEER_ERR_NO_MEM (-2)`。`esp_peer` 媒体缓冲、相机任务栈与 JPEG 编码任务栈同样全部驻留 PSRAM。

## Stage A Peer 解耦

`rodakos_modules/rodakos_rtc/CMakeLists.txt` 按 `RODAKOS_FEATURES_CSV` 独立按需编译两路 WebRTC Peer：

- 启用 `camera` 时编译 `webrtc_camera_service.cc` 并依赖 `rodakos_camera`。
- 启用 `ui` 时编译 `webrtc_display_service.cc` 并依赖 `rodakos_ui`。
- 同时启用 `ui` 与 `rtc` 时还必须启用 `jpeg_alloc`；若缺少 `jpeg_alloc`，或启用了 `rtc` 却未选中任何一路 Peer，CMake 配置阶段即以 `FATAL_ERROR` 快速失败（fail-closed）。

`components/rodakos_cloud/CMakeLists.txt` 仅在完整 BigSmart 构建或配方包含 `rtc` 时才编译 `phone_os/mqtt_stream_peer_commands.cc` 并定义 `RODAKOS_CLOUD_STREAM_PEERS=1`。在不含流媒体 Peer 的裁剪配方中，`phone_os/mqtt_stream_handler.cc` 仍正常执行作用域、幂等账本与防重放校验，并向服务端明确返回 `camera_stream_unavailable` 或 `display_stream_unavailable`。

CI 专用组合探针 `ci_rtc_display_probe`（`tests/product_compose/fixtures/rtc_display_probe/product.json`，在 `rymcu_esp32s3_devkitc_1` 上仅开启 `["jpeg_alloc", "ui", "rtc"]`）专门验证不含 `camera`、`audio`、`storage`、`voice` 与 `apps` 时纯屏幕同传 `rodakos_rtc` 可独立编译并链接通过。

## Peer 参数配置

`rodakos_modules/rodakos_rtc/phone_os/webrtc-peer-config.h` 集中定义相机 Peer 与屏幕显示 Peer 共用的底层参数：

| 配置项 | 取值 |
| --- | --- |
| `max_candidates` | `32`（通过 `extra_cfg` 传入） |
| ICE Agent 接收超时 | `50 ms` |
| DataChannel 发送缓存 | `160 KiB` |
| DataChannel 接收缓存 | `64 KiB` |
| DataChannel 传输模式 | 可靠、有序（reliable, ordered） |
| IPv6 候选 | 关闭 |
| TCP 候选 | 关闭 |

对预编译 ESP32-S3 静态库的反汇编与 DWARF 调试信息核验表明：当 `max_candidates` 传 `0` 时，静态库实际默认上限为 `10`（尽管公开头文件注释写为 `16`）。SDK 配置结构体总长 68 字节，`max_candidates` 位于偏移 55。将候选上限从 10 扩至 32 会使每个 Peer 的候选表、候选对表与排序表合计增加 5,984 字节（候选对上限保持 64 不变；其中 176 字节排序表优先使用内部 RAM，其余大表优先分配自 PSRAM，仅在耗尽时回退内部 RAM）。

## 已实现特性

- RodakOS MQTT 信令客户端与 `esp_peer` 主事件循环集成。
- 通过 WebRTC DataChannel 分片传输 JPEG 视频帧。
- 支持 `camera.stream.start` 与 `camera.stream.stop` 远端摄像头推流命令。
- 完整的 SDP / ICE 协商与接收端 JPEG 分片重组播放。
- 屏幕同传流：基于 `320 × 240` LVGL 局部刷新区域合成、独立 JPEG 编码线程与单帧最新队列（自动丢弃陈旧未发帧）。
- 双屏幕 DataChannel：`screen-jpeg`（默认只读监看）与 `screen-control`（需显式授予远控权限）。
- 远程输入控制：板载实体触控优先级最高，保留抬起坐标，并支持向当前聚焦的可见输入框注入 UTF-8 文本。
- 支持远程触发桌面（Home）、返回（Back）、文本确认、收起软键盘，并在停流或断连时自动撤销远控状态。

## 信令编码边界

Mbed TLS Base64 编码输出缓冲区容量必须至少为 `4 * ceil(n / 3) + 1` 字节（末尾 1 字节存放字符串终止符 `\0`）；若仅按纯编码长度分配缓冲，任何非空 SDP 或 ICE 消息都会触发 `BUFFER_TOO_SMALL`。

此外，MQTT JSON 解析出的 SDP 字符串不保证自带末尾 `\0` 终止符；在调用 `esp_peer_send_msg` 前必须追加终止符，同时保持 `message.size` 等于不含终止符的纯文本字节长度。

## Camera 会话连接截止时间

`WebRtcCameraService::Config::connect_timeout_ms` 为远端摄像头会话设置连接与握手截止时间（默认 `20,000 ms`，`Start` 拒绝传入 `0`）：

1. `Start` 在调用 `esp_peer_new_connection` 前启动截止计时。
2. `camera-jpeg` 数据通道成功打开时立即清零该截止计时。
3. 若超时前数据通道仍未打开，Peer 工作线程按 `CONNECT_FAILED` 走与 SDK 内部报错完全一致的停止路径：关闭 Peer、停止 JPEG 编码与远端预览租约，并通过 MQTT 向服务端上报 `failed`。

引入该截止时间的原因是 `esp_peer` 并非对所有握手故障都会回调终态：真机压测中曾复现 DTLS 服务端握手因 `MBEDTLS_ERR_SSL_ALLOC_FAILED` 失败并以 `MBEDTLS_ERR_SSL_UNEXPECTED_MESSAGE` 反复重试，而 `esp_peer` 主循环持续空转且永不上报失败，若无截止时间则会无限期占死 Peer 与摄像头资源。20 秒门限长于桌面渲染端 15 秒首帧超时，确保设备不会在桌面界面仍在等待握手时提前掐断会话。

## Display 会话连接截止时间

`WebRtcDisplayService` 对屏幕同传实施同样为 `20,000 ms` 的固定连接截止时间（作为服务内部常量，不经 `Config` 或 MQTT 暴露）：

1. 每次 `Start` 在调用 `esp_peer_new_connection` 前独立启动本轮截止计时。
2. 仅当次 `Start` 对应的 `screen-jpeg` 数据通道打开时才清除截止计时；单独打开 `screen-control` 通道不会解除超时。
3. 通道打开回调与 Peer 线程超时检查共用同一把服务互斥锁，先获锁者裁决；一旦 Peer 线程认领了超时停止，迟到的 `screen-jpeg` 打开事件立即失效。
4. `screen-jpeg` 打开时还必须核验当前流租约有效：当 MQTT 连接代次切换先行吊销租约、但停止命令尚未抵达时，落在该窗口内的通道打开不会启动视频推流或清除截止计时，而是直接以 `DATA_CHANNEL_CLOSED` 请求停流。
5. 超时触发时，Peer 线程仅置位停止请求并退出主循环（不调用阻塞式 `Stop` 等待自身），交由标准 `FinishStop` 路径关闭 Peer、停止截屏与 JPEG 编码并归还挂起缓冲，再由常驻任务回收泵回收线程栈；截屏停止后屏幕同传隐私遮罩同步解除。
6. `FinishStop` 在不持有服务锁与 Peer API 锁的状态下派发终态回调；回调执行期间旧任务仍保持登记，因此新的 `Start` 会被拒绝、外部 `Stop` 会继续等待旧任务收敛，其他线程亦可无死锁访问公开查询接口。
7. ESP32-S3 预编译库中的 `esp_peer_new_connection` 会在函数返回前同步触发 `on_state(NEW_CONNECTION)`，并在回调返回后继续访问 Peer 指针；若状态回调在此时重入 `Stop`，当前 `Start` 尚未创建工作线程也未生成回收票据（`peer_retirement_` 为空或仍指向已回收的旧会话）。为此，`Start` 从准入起至工作线程发布前会标记独立的启动代次（start generation）：
   - 在执行 `Start` 的同一线程内重入 `Stop` 时，仅登记取消状态（终态码、吊销租约、关闭 ACK 队列），不直接销毁 Peer 也不汇合票据。
   - 待 `esp_peer_new_connection` 返回后（无论成功或报错），`Start` 检测到取消标记即释放服务锁并执行 `FinishStop`（按“先 Peer API 锁、后服务锁”的固定锁序关闭 Peer，出锁后发送终态通知），最终向调用方返回 `false`。
   - 启动代次标记一直保留到终态回调返回为止：期间并发 `Start` 拒绝替换，跨线程 `Stop` 在锁外轮询等待该启动代次清零，终态回调自身的重入 `Stop` 则立即返回。

## 已知缺陷与修复记录

### DTLS CTR_DRBG 互斥量泄漏

- **状态**：已在仓内 `rodakos_modules/esp_peer/src/dtls_srtp_v6.c` 修复（上游待提报）。
- **现象**：开机后首次建立远端摄像头 WebRTC 会话并停止后，内部 RAM 最大连续空闲块从 `8,192 B` 永久跌至 `6,144–6,656 B`；后续重复会话不再继续下降。
- **根因**：`dtls_srtp_try_gen_cert` 先调用 `mbedtls_ctr_drbg_seed` 播种 `dtls_srtp->ctr_drbg`；当尚无缓存证书时紧接着调用 `dtls_srtp_selfsign_cert`，后者对同一个上下文再次调用 `mbedtls_ctr_drbg_seed`。开启 `MBEDTLS_THREADING_C` 时，`mbedtls_ctr_drbg_seed` 每次都会无条件初始化一个新的 84 B FreeRTOS 互斥量队列并覆盖原指针而不释放旧队列（Mbed TLS 文档明确规定重新播种前必须先执行 `mbedtls_ctr_drbg_free` + `mbedtls_ctr_drbg_init`）。由于后续会话直接复用首次生成的缓存证书，每次开机仅在首场会话泄漏一次 84 B 内部块。
- **修复**：在进入 `dtls_srtp_selfsign_cert` 前依次调用 `mbedtls_ctr_drbg_free` 与 `mbedtls_ctr_drbg_init`。
- **取证**：12 帧调用栈堆追踪（`xQueueCreateMutex ← pthread_mutex_init ← mbedtls_mutex_init ← mbedtls_ctr_drbg_seed ← dtls_srtp_try_gen_cert ← peer_open ← esp_peer_open ← WebRtcCameraService::Start`）定位到该 84 B 块恰好落在唯一的 8,296 B 空闲段中央，将其切碎为 6,232 B 与 1,972 B。上游仓库 `espressif/esp-webrtc-solution` 主干源码 `esp-webrtc-solution/components/esp_peer/src/dtls_srtp_v6.c` 存在相同缺陷（Mbed TLS 与 ESP-IDF 自身行为符合各自规范）。

单独修复该泄漏尚不足以恢复 `8,192 B`，还需配合以下两项 `main/main.cc` 启动期预热。

### GPIO ISR 服务表落入最大连续空闲块

- **状态**：已在 `main/main.cc` 修复（属启动初始化次序问题，非 `esp_peer` 缺陷）。
- **现象**：修复 DTLS 泄漏后，首次相机流停止后内部最大连续块仍为 `6,144 B`，紧贴空闲段末尾存在一块 400 B 已用内存。
- **根因**：开机时按键采用轮询且触控中断脚未接，没有任何驱动安装 GPIO ISR 服务；DVP 摄像头驱动在首次 `VIDIOC_STREAMON` 的 `esp_cam_new_dvp_ctlr_ext` 中首次调用 `gpio_install_isr_service`，导致 ESP-IDF 从当时最大的内部连续空闲块中永久划走 `GPIO_NUM_MAX × 8 = 392 B` 中断处理表。
- **修复**：在 `main/main.cc` 的 `app_main` 中、调用 `esp_board_manager_init` 之前，以与 DVP 驱动完全相同的标志 `ESP_INTR_FLAG_LOWMED | ESP_INTR_FLAG_IRAM` 预先安装 `gpio_install_isr_service`；后续 DVP 调用收到 `ESP_ERR_INVALID_STATE` 后直接复用已安装服务。

### CPU 中断向量描述符落入最大连续空闲块

- **状态**：已在 `main/main.cc` 修复（属 ESP-IDF 中断分配生命周期特性，非 `esp_peer` 缺陷）。
- **现象**：修复上述两项后，首次相机流停止后内部最大连续块仍为 `6,144 B`，空闲段末尾残留一块 16 B 已用内存。
- **根因**：ESP-IDF `intr_alloc` 在每个 CPU 核心首次使用某条中断线时动态分配 16 B 的 `vector_desc_t`，且 `esp_intr_free` 仅清除占用标志而不释放描述符。首次 `VIDIOC_STREAMON` 在调用核分配非共享 GDMA RX 中断时新建的 16 B 描述符恰好切入最大空闲段（USB-JTAG 遍历 `vector_desc_head` 确认为 CPU1 11 号中断线）。
- **修复**：`app_main` 在初始化板级外设前通过 `esp_ipc_call_blocking` 在双核上分别遍历固件未使用的外设中断源，循环申请禁用的低/中优先级非共享中断直至耗尽空闲中断线，随后一次性全部释放（CPU0 预热 10 条、CPU1 预热 15 条）。所有 `vector_desc_t` 由此永久固定在低地址 `0x3fce9xxx` 区，使 8,296 B 连续空闲段在多轮远端相机流启停后完整保持 `>= 8,192 B`。

## 发布测试诊断命令

以下串口命令仅在 `RODAKOS_RELEASE_TESTS=ON` 构建中编译，常规生产配置固件不含这些入口：

| 串口命令 | 功能说明 |
| --- | --- |
| `RODAK_RELEASE_TEST_V1 heap_map` | 列出内部堆所有 `>= 512 B` 空闲段及其前后相邻已用块大小 |
| `RODAK_RELEASE_TEST_V1 heap_trace_start` | 启动独立堆泄漏追踪（需临时开启 `CONFIG_HEAP_TRACING_STANDALONE=y`） |
| `RODAK_RELEASE_TEST_V1 heap_trace_dump` | 停止追踪并打印仍存活的内部 RAM 分配栈 |
| `RODAK_RELEASE_TEST_V1 hold_dma <limit>` | 按小块持续占用内部 DMA 可用内存，直至最大连续块低于 `limit` 字节 |
| `RODAK_RELEASE_TEST_V1 release_dma` | 释放 `hold_dma` 持有的全部内存块 |

`heap_map` 与追踪缓冲自身均分配在 PSRAM 中，不污染被测内部堆布局；严禁将 `CONFIG_HEAP_TRACING_STANDALONE=y` 提交至正式 `sdkconfig`。

## 测试覆盖

`tests/display_control_ack_service` 直接编译生产源码 `webrtc_camera_service.cc` 与 `webrtc_display_service.cc`（以宿主替身替换底层 SDK 调用），覆盖参数透传、建连失败清理、ICE 候选转发、20 秒连接截止时间、启动代次并发取消以及外部任务回收；宿主测试不替代 SDK 真实缓冲容量、DMA 连续块恢复或真机画质核验。

`tests/remote_input` 结合真实宿主 LVGL 9.3 验证远程输入控制器与手势取消重置边界。

## 演进历史

各候选固件包的制品哈希、真机日志与门禁状态统一归档在发布准备度与专题文档中：

| 变更批次 | 关联记录 |
| --- | --- |
| 2026-10-01：首次集成、屏幕推流与远程文本输入 | 本文件 Git 历史 |
| 2026-10-06（026）：流实例隔离与精确停止 | [MQTT 命令语义](mqtt-command-semantics.md) |
| 027：显式候选容量扩容与资源采样 | [OTA 发布准备度](ota-release-readiness.md) |
| 018：控制 ACK 有界重试、取消与设备限流 | [Photos 与 Files 浏览](media-browsing.md#018-camera-分配保护ack-与阶段诊断) |
| 019：远程手势取消重置修复 | [Photos 与 Files 浏览](media-browsing.md#019-取消远程手势的修正与制品) |
| 084：Camera 会话 20 秒连接截止时间 | [OTA 发布准备度](ota-release-readiness.md) |
| Wave 3 3C1：Display `screen-jpeg` 20 秒连接截止时间 | 本文“Display 会话连接截止时间”一节 |
| 087：修复 `dtls_srtp_v6.c` CTR_DRBG 互斥量泄漏 | [Camera 关闭阶段诊断](camera-teardown-diagnostics.md) 与 [OTA 发布准备度](ota-release-readiness.md) |
| 091：启动期预安装 GPIO ISR 服务表 | [Camera 关闭阶段诊断](camera-teardown-diagnostics.md) 与 [OTA 发布准备度](ota-release-readiness.md) |
| 094：启动期双核预热中断向量描述符 | [Camera 关闭阶段诊断](camera-teardown-diagnostics.md) 与 [OTA 发布准备度](ota-release-readiness.md) |
