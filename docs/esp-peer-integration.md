# BigSmart WebRTC Peer 集成

> 语言：**简体中文** | [English](en/esp-peer-integration.md)

RodakOS 使用仓内纯 C11 开源 `esp_peer` 组件承载 BigSmart 摄像头与屏幕画面的 WebRTC `PeerConnection`。本文说明组件来源、协议栈安全边界、必选构建配置以及已定位并修复的内部堆碎片缺陷。各版本固件包的实测记录汇总在 [OTA 发布准备度](ota-release-readiness.md)。

## 组件来源

| 项目 | 取值 |
| --- | --- |
| 架构参考 | `sepfy/libpeer`（MIT）与 WebRTC DataChannel RFC 8445 / 7983 / 8827 / 4960 / 3758 / 8832 |
| 仓内路径 | `rodakos_modules/esp_peer`（由 Stage A 特性 `rtc` 按需选入） |
| 版本 | `2.0.0`（纯 C11 双后端源码实现，原预编译静态库 `rodakos_modules/esp_peer/libs/esp32s3/libpeer_default.a` 已移除） |
| 编译后端 | ESP-IDF 6.0.2（ESP32-S3 / Mbed TLS 4 PSA）与 POSIX/Linux Host（Mbed TLS 3.6 ASan/UBSan/LSan） |
| 源码组成 | `rodakos_modules/esp_peer/src/peer_pal.c`、`peer_stun.c`、`peer_sdp.c`、`peer_ice.c`、`peer_dtls.c`、`peer_sctp.c`、`peer_default.c`、`esp_peer.c` |
| 许可证 | Apache-2.0（`rodakos_modules/esp_peer/LICENSE`）、MIT（`rodakos_modules/esp_peer/LICENSE.libpeer`）与 `rodakos_modules/esp_peer/NOTICE` |

组件完全由开源 C11 源码编译，不含任何闭源 `.a` 预编译库或芯片厂商绑定条款，也不再声明 `MBEDTLS_DECLARE_PRIVATE_IDENTIFIERS`。托管依赖 `esp_libsrtp` 保持原有版本锁定并遵循其自身许可证。

## 协议栈与安全边界

`rodakos_modules/esp_peer/src/` 按职责拆分为四个协议层与平台抽象层，同时支持固件目标与主机消毒器回归：

1. **PSRAM 优先分配与独立唤醒原语（`peer_pal.c`）**：开启 `CONFIG_SPIRAM` 时，会话结构体、DTLS 队列及 SCTP 发送环与重组缓冲优先走 `MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT`，无 PSRAM 目标（如 `ci_rtc_display_probe`）自动回退常规堆。事件唤醒在 ESP-IDF 上使用独立 FreeRTOS 二值信号量（在 POSIX 主机上使用 `CLOCK_MONOTONIC` 条件变量），绝不占用 ESP-IDF `pthread_join` 保留的 FreeRTOS Task Notification Slot 0。
2. **RFC 7983 严格分流与双向 HMAC ICE 提名（`peer_stun.c`、`peer_ice.c`）**：单端口 UDP 严格按首字节划分 STUN（`0..3`）、DTLS（`20..63`）与 RTP（`128..191`）并丢弃未知字节包。ICE 凭据全部由硬件真随机源生成，有界远端候选表（默认 `32` 项）同时兼容 Bundled SDP Answer 与增量 Trickle ICE；在双向 HMAC-SHA1 STUN 校验完成提名前，最多仅缓存 `2` 个早期 DTLS `ClientHello`，且提名后仅放行来自获选远端地址的报文。
3. **DTLS 1.2 远端证书 SHA-256 指纹强校验（`peer_dtls.c`）**：强制使用 DTLS 1.2（`ECDHE-ECDSA-WITH-AES-128-GCM-SHA256`）、防重放窗口与服务端无状态 Cookie。由于固件默认关闭 `CONFIG_MBEDTLS_SSL_KEEP_PEER_CERTIFICATE` 节省内存，指纹校验直接在 `mbedtls_ssl_conf_verify` 握手回调内计算远端叶证书 SHA-256 并与 SDP `a=fingerprint:sha-256` 常量时间比对，握手返回后再二次核验已验证标志；失配或空证书链立即终止握手，零字节进入 SCTP。
4. **64 KiB 有界 SCTP/DCEP 重组与超长恢复（`peer_sctp.c`、`peer_default.c`）**：支持 `RELIABLE` 与 `PARTIAL_RELIABLE_TIMEOUT`（如 `screen-jpeg` `250 ms` 过期触发 RFC 3758 `FORWARD-TSN`），拒绝分片 `PPID=50` 控制帧，单条 DCEP 消息上限固定为 `64 KiB`（`65,536 B`）。当收到超过 `64 KiB` 的恶意或异常分片流时，引擎立即清空当前重组缓冲并持续丢弃后续分片直至 `EOR`（`E=1`），同时正常回复 `SACK` 维持关联不断连，下一条合法消息即可自动恢复投递。

单通道发送方（如 `WebRtcCameraService`）将 `esp_peer_data_frame_t::stream_id` 置 `0` 时，若当前仅打开唯一一条 DataChannel（包括本端作为 DTLS Server 按 RFC 8832 分配奇数 `stream_id = 1` 的场景），发送路径自动路由至该打开通道；多通道会话（如 `WebRtcDisplayService`）则严格按显式 `stream_id` 投递。

## 必选构建配置

在 ESP-IDF 6.0.2 下编译 `esp_peer` 的 DTLS 通路必须开启以下三项配置：

```ini
CONFIG_MBEDTLS_SSL_PROTO_DTLS=y
CONFIG_MBEDTLS_SSL_DTLS_SRTP=y
CONFIG_MBEDTLS_X509_CREATE_C=y
```

固件同时设置 `CONFIG_MBEDTLS_EXTERNAL_MEM_ALLOC=y`，将 DTLS 记录缓冲、握手状态与密钥材料放入 PSRAM。若关闭该项，当语音唤醒监听与 DVP 摄像头 DMA 同时运行时，内部 RAM 最大连续空闲块不足以容纳 DTLS 输入缓冲，`esp_peer_open` 会报 `ESP_PEER_ERR_NO_MEM (-2)`。`esp_peer` 会话缓冲、相机任务栈与 JPEG 编码任务栈同样全部驻留 PSRAM。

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
| DataChannel 传输模式 | 有序（`camera-jpeg` 与 `screen-control` 可靠；`screen-jpeg` `250 ms` 半可靠） |
| IPv6 候选 | 关闭（语法合法的 IPv6 / TCP / `.local` Trickle 候选自动静默跳过） |
| TCP 候选 | 关闭 |

纯 C11 引擎默认远端候选上限为 `32`（最大可扩展至 `64`，候选对表上限 `64`）。超过上限的额外候选会被安全丢弃并计数而不会中断当前会话。SCTP 发送环按 `160 KiB` 实施字节级背压，满载时返回 `ESP_PEER_ERR_WOULD_BLOCK (-9)` 供发送线程让出 API 锁；接收端按需在 PSRAM 中扩展单流重组缓冲，硬上限为 `64 KiB`。

## 已实现特性

- RodakOS MQTT 信令客户端与 `esp_peer` 主事件循环集成。
- 通过 WebRTC DataChannel 分片传输 JPEG 视频帧。
- 支持 `camera.stream.start` 与 `camera.stream.stop` 远端摄像头推流命令。
- 完整的 Bundled SDP / Trickle ICE 协商与接收端 JPEG 分片重组播放。
- 屏幕同传流：基于 `320 × 240` LVGL 局部刷新区域合成、独立 JPEG 编码线程与单帧最新队列（自动丢弃陈旧未发帧）。
- 双屏幕 DataChannel：`screen-jpeg`（默认只读监看）与 `screen-control`（需显式授予远控权限）。
- 远程输入控制：板载实体触控优先级最高，保留抬起坐标，并支持向当前聚焦的可见输入框注入 UTF-8 文本。
- 支持远程触发桌面（Home）、返回（Back）、文本确认、收起软键盘，并在停流或断连时自动撤销远控状态。

## 信令编码边界

Mbed TLS Base64 编码输出缓冲区容量必须至少为 `4 * ceil(n / 3) + 1` 字节（末尾 1 字节存放字符串终止符 `\0`）；若仅按纯编码长度分配缓冲，任何非空 SDP 或 ICE 消息都会触发 `BUFFER_TOO_SMALL`。

此外，MQTT JSON 解析出的 SDP 字符串不保证自带末尾 `\0` 终止符；在调用 `esp_peer_send_msg` 前必须追加终止符，同时保持 `message.size` 等于不含终止符的纯文本字节长度。`peer_sdp.c` 内部亦严格按 `message.size` 边界解析并拒绝含内嵌 `\0`、非法 UTF-8 或超过 `8 KiB` 的畸形 SDP。

## Camera 会话连接截止时间

`WebRtcCameraService::Config::connect_timeout_ms` 为远端摄像头会话设置连接与握手截止时间（默认 `20,000 ms`，`Start` 拒绝传入 `0`）：

1. `Start` 在调用 `esp_peer_new_connection` 前启动截止计时。
2. `camera-jpeg` 数据通道成功打开时立即清零该截止计时。
3. 若超时前数据通道仍未打开，Peer 工作线程按 `CONNECT_FAILED` 走与协议栈报错一致的停止路径：关闭 Peer、停止 JPEG 编码与远端预览租约，并通过 MQTT 向服务端上报 `failed`。

20 秒截止时间兜底拦截网络半开或远端浏览器静默丢包等握手停滞场景，且长于桌面渲染端 15 秒首帧超时，确保设备不会在桌面界面仍在等待握手时提前掐断会话。

## Display 会话连接截止时间

`WebRtcDisplayService` 对屏幕同传实施同样为 `20,000 ms` 的固定连接截止时间（作为服务内部常量，不经 `Config` 或 MQTT 暴露）：

1. 每次 `Start` 在调用 `esp_peer_new_connection` 前独立启动本轮截止计时。
2. 仅当次 `Start` 对应的 `screen-jpeg` 数据通道打开时才清除截止计时；单独打开 `screen-control` 通道不会解除超时。
3. 通道打开回调与 Peer 线程超时检查共用同一把服务互斥锁，先获锁者裁决；一旦 Peer 线程认领了超时停止，迟到的 `screen-jpeg` 打开事件立即失效。
4. `screen-jpeg` 打开时还必须核验当前流租约有效：当 MQTT 连接代次切换先行吊销租约、但停止命令尚未抵达时，落在该窗口内的通道打开不会启动视频推流或清除截止计时，而是直接以 `DATA_CHANNEL_CLOSED` 请求停流。
5. 超时触发时，Peer 线程仅置位停止请求并退出主循环（不调用阻塞式 `Stop` 等待自身），交由标准 `FinishStop` 路径关闭 Peer、停止截屏与 JPEG 编码并归还挂起缓冲，再由常驻任务回收泵回收线程栈；截屏停止后屏幕同传隐私遮罩同步解除。
6. `FinishStop` 在不持有服务锁与 Peer API 锁的状态下派发终态回调；回调执行期间旧任务仍保持登记，因此新的 `Start` 会被拒绝、外部 `Stop` 会继续等待旧任务收敛，其他线程亦可无死锁访问公开查询接口。
7. `esp_peer_new_connection` 会在函数返回前同步触发 `on_state(NEW_CONNECTION)`（若回调内同步调用 `esp_peer_disconnect`，纯 C11 引擎会立即停止后续候选收集与 SDP 发送并安全返回）。由于此时当前 `Start` 尚未创建工作线程也未生成回收票据，`Start` 从准入起至工作线程发布前会标记独立的启动代次（start generation）：
   - 在执行 `Start` 的同一线程内重入 `Stop` 时，仅登记取消状态（终态码、吊销租约、关闭 ACK 队列），不直接销毁 Peer 也不汇合票据。
   - 待 `esp_peer_new_connection` 返回后（无论成功或报错），`Start` 检测到取消标记即释放服务锁并执行 `FinishStop`（按“先 Peer API 锁、后服务锁”的固定锁序关闭 Peer，出锁后发送终态通知），最终向调用方返回 `false`。
   - 启动代次标记一直保留到终态回调返回为止：期间并发 `Start` 拒绝替换，跨线程 `Stop` 在锁外轮询等待该启动代次清零，终态回调自身的重入 `Stop` 则立即返回。

## 已知缺陷与修复记录

### 历史 DTLS CTR_DRBG 互斥量泄漏与纯源码根治

- **状态**：曾在旧版 `rodakos_modules/esp_peer/src/dtls_srtp_v6.c`（已移除）定位修复，现已由 `rodakos_modules/esp_peer/src/peer_dtls.c` 纯 PSA Crypto 路径彻底替代。
- **历史现象**：旧版组件开机首次建立远端摄像头会话并停止后，内部 RAM 最大连续空闲块从 `8,192 B` 永久跌至 `6,144–6,656 B`。
- **历史根因**：旧版代码在无缓存证书时连续两次调用 `mbedtls_ctr_drbg_seed` 而未先执行 `mbedtls_ctr_drbg_free`，在开启 `MBEDTLS_THREADING_C` 时永久泄漏一个 84 B FreeRTOS 互斥量队列，将唯一的 8,296 B 内部空闲段切碎为 6,232 B 与 1,972 B。
- **当前根治**：在 ESP-IDF 6.0.2（Mbed TLS 4）下，`rodakos_modules/esp_peer/src/peer_dtls.c` 直接使用公开 PSA Crypto 接口（`psa_generate_key`、`psa_hash_compute`、`mbedtls_pk_wrap_psa`）生成自签名 ECDSA P-256 证书，不再分配任何 `mbedtls_ctr_drbg_context`；POSIX 主机后端则在 `peer_dtls_init` / `peer_dtls_deinit` 中严格对称初始化与释放 `CTR_DRBG` 并经 LSan 100 轮压测零泄漏验证。

保持多轮相机流停止后 `>= 8,192 B` 内部连续空闲块，仍需配合以下两项 `main/main.cc` 启动期预热。

### GPIO ISR 服务表落入最大连续空闲块

- **状态**：已在 `main/main.cc` 修复（属启动初始化次序问题，非 `esp_peer` 缺陷）。
- **现象**：首次相机流停止后内部最大连续块跌至 `6,144 B`，紧贴空闲段末尾存在一块 400 B 已用内存。
- **根因**：开机时按键采用轮询且触控中断脚未接，没有任何驱动安装 GPIO ISR 服务；DVP 摄像头驱动在首次 `VIDIOC_STREAMON` 的 `esp_cam_new_dvp_ctlr_ext` 中首次调用 `gpio_install_isr_service`，导致 ESP-IDF 从当时最大的内部连续空闲块中永久划走 `GPIO_NUM_MAX × 8 = 392 B` 中断处理表。
- **修复**：在 `main/main.cc` 的 `app_main` 中、调用 `esp_board_manager_init` 之前，以与 DVP 驱动完全相同的标志 `ESP_INTR_FLAG_LOWMED | ESP_INTR_FLAG_IRAM` 预先安装 `gpio_install_isr_service`；后续 DVP 调用收到 `ESP_ERR_INVALID_STATE` 后直接复用已安装服务。

### CPU 中断向量描述符落入最大连续空闲块

- **状态**：已在 `main/main.cc` 修复（属 ESP-IDF 中断分配生命周期特性，非 `esp_peer` 缺陷）。
- **现象**：修复上述两项后，首次相机流停止后内部最大连续块仍为 `6,144 B`，空闲段末尾残留一块 16 B 已用内存。
- **根因**：ESP-IDF `intr_alloc` 在每个 CPU 核心首次使用某条中断线时动态分配 16 B 的 `vector_desc_t`，且 `esp_intr_free` 仅清除占用标志而不释放描述符。首次 `VIDIOC_STREAMON` 在调用核分配非共享 GDMA RX 中断时新建的 16 B 描述符恰好切入最大空闲段（USB-JTAG 遍历 `vector_desc_head` 确认为 CPU1 11 号中断线）。
- **修复**：`app_main` 在初始化板级外设前经由 `esp_ipc_call_blocking` 在双核上分别遍历固件未使用的外设中断源，循环申请禁用的低/中优先级非共享中断直至耗尽空闲中断线，随后一次性全部释放（CPU0 预热 10 条、CPU1 预热 15 条）。所有 `vector_desc_t` 由此永久固定在低地址 `0x3fce9xxx` 区，使 8,296 B 连续空闲段在多轮远端相机流启停后完整保持 `>= 8,192 B`。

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

`tests/webrtc_peer` 直接编译 `rodakos_modules/esp_peer/src/*.c` 全部生产 C 源码并在 `tools/run_release_host_checks.sh` 的 ASan/UBSan/LSan 门禁下运行，覆盖 POSIX Loopback `20 KiB` / `10 KiB` 双向 DataChannel 分片传输、单通道奇偶流号默认路由、无内嵌候选 SDP + 增量 Trickle ICE 与 32 项队列上限、DTLS 证书 SHA-256 指纹失配零字节阻断、RFC 7983 首字节分流与最多 2 个早期 `ClientHello` 门控及 DTLS 重放拦截、`> 64 KiB` 超长 DCEP 分片自动丢弃至 `EOR` 恢复、非 Slot 0 唤醒与 `pthread_join` 并发共存、100 轮建连断连零内存与零文件描述符泄漏，以及 STUN / SDP / SCTP 确定性畸形输入语料测试。

`tests/display_control_ack_service` 直接编译生产源码 `webrtc_camera_service.cc` 与 `webrtc_display_service.cc`（以宿主替身验证服务层状态机），覆盖参数透传、建连失败清理、ICE 候选转发、20 秒连接截止时间、启动代次并发取消以及外部任务回收；`tests/remote_input` 结合真实宿主 LVGL 9.3 验证远程输入控制器与手势取消重置边界。宿主测试不替代真机 Wi-Fi 吞吐、DMA 连续块恢复或实机画质核验。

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
| 087：定位旧版 `CTR_DRBG` 互斥量泄漏 | [Camera 关闭阶段诊断](camera-teardown-diagnostics.md) 与 [OTA 发布准备度](ota-release-readiness.md) |
| 091：启动期预安装 GPIO ISR 服务表 | [Camera 关闭阶段诊断](camera-teardown-diagnostics.md) 与 [OTA 发布准备度](ota-release-readiness.md) |
| 094：启动期双核预热中断向量描述符 | [Camera 关闭阶段诊断](camera-teardown-diagnostics.md) 与 [OTA 发布准备度](ota-release-readiness.md) |
| #122：纯 C11 开源 WebRTC DataChannel 协议栈替代预编译库并接入 Host ASan | `rodakos_modules/esp_peer` 与 `tests/webrtc_peer` |
