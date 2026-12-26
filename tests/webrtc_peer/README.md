# WebRTC Peer 源码协议栈验证（`tests/webrtc_peer`）

本套件直接编译 `rodakos_modules/esp_peer/src/` 下的完整开源 C11 WebRTC 传输栈生产源码（`peer_pal.c`、`peer_stun.c`、`peer_sdp.c`、`peer_ice.c`、`peer_dtls.c`、`peer_sctp.c`、`peer_default.c` 与 `esp_peer.c`），在 Linux / WSL POSIX 宿主机上链接系统 Mbed TLS 3.6+ 并启用 ASan/UBSan/LSan，对真实 UDP Loopback（`127.0.0.1`）双向会话及协议安全边界执行源码级验证。

## 阶段 1 信令与线路契约核查基线

在替换预编译 `libpeer_default.a` 前，已对齐 `components/rodakos_cloud/phone_os/mqtt_stream_peer_commands.cc`、`rodakos_modules/rodakos_rtc/phone_os/webrtc_camera_service.cc` 与 `webrtc_display_service.cc` 的全部线上信令与帧格式契约：

1. **角色与 SDP BUNDLE 协商**：
   - 设备端默认以 `ESP_PEER_ROLE_CONTROLLING` 作为 Offerer 发起连接，`esp_peer_new_connection` 同步回调 `ESP_PEER_STATE_NEW_CONNECTION` 后采集本地 IPv4 UDP `host`（及可选 STUN `srflx`）候选并经 `on_msg(ESP_PEER_MSG_TYPE_SDP)` 输出含 `a=group:BUNDLE 0`、`m=application 9 UDP/DTLS/SCTP webrtc-datachannel`、`a=setup:actpass`、`a=fingerprint:sha-256`、`a=sctp-port:5000` 与 `a=max-message-size:65536` 的完整 SDP Offer。
   - 同时支持 `ESP_PEER_ROLE_CONTROLLED`（Answerer）角色，便于宿主机双实例在真实 POSIX UDP Loopback 上完成端到端对连互测。
   - 远端 Answer 支持一次性 Bundled SDP（内含 `a=candidate:`）与 0 候选初始 SDP + Trickle ICE 增量候选两种标准浏览器路径；远端 `a=setup:active` 时本端切换为 DTLS Server / SCTP Passive，`a=setup:passive` 时切换为 DTLS Client / SCTP Active，拒绝 Answer 中非法的 `a=setup:actpass`。
2. **有界 Trickle ICE 候选摄入**：
   - `esp_peer_send_msg(ESP_PEER_MSG_TYPE_CANDIDATE)` 同时接受浏览器裸字符串 `candidate:...` 及带行尾的 `a=candidate:...`，支持在远端 SDP 到达前预缓存或在 SDP 到达后动态配对探测。
   - 远端唯一候选表上限受 `esp_peer_default_cfg_t::max_candidates`（RodakOS 配置为 `32`）约束；重复候选及不支持的 TCP / IPv6 / `.local` 候选按 RFC 8839 忽略且不触发 DNS 阻塞查询，格式损坏的输入返回错误码。
3. **DataChannel 标签、分片与默认流路由**：
   - `WebRtcCameraService` 在 `ESP_PEER_STATE_DATA_CHANNEL_CONNECTED` 回调内手动创建有序可靠通道 `camera-jpeg`（默认 `10,000 B` JPEG 分片 + `5 B` 分片头：`[seq | (last ? 0x80 : 0), len_be32]`），且发送时 `esp_peer_data_frame_t::stream_id` 保持默认 `0`；当本端为 DTLS Server（首条自建流按 RFC 8832 §4 分配奇数 `stream_id = 1`）且仅存在唯一已打开通道时，`esp_peer_send_data` 自动路由至该唯一活跃通道。
   - `WebRtcDisplayService` 在同一回调内依次创建有序半可靠限时通道 `screen-jpeg`（`PARTIAL_RELIABLE_TIMEOUT = 250 ms`，默认 `20,000 B` 分片）与有序可靠控制通道 `screen-control`（承载最大 `2,048 B` 触控/快捷键/文本 JSON 指令与带 `version/seq/accepted/reason` 的回执），按 `OnChannelOpen` 报告的显式 `stream_id` 隔离收发。

## 覆盖的协议与安全不变量

- **RFC 7983 严格报文分流**：首字节 `0..3` 进入 STUN、`20..63` 进入 DTLS、`128..191` 进入 RTP/RTCP，其余未知首字节直接丢弃。
- **硬件熵 / CSPRNG 凭据与早期 `ClientHello` 门控**：ICE `ufrag`、`pwd`、`tie_breaker`、STUN 事务 ID 与 SCTP 初始标签/TSN 均由 CSPRNG 生成；在候选对完成双向 HMAC-SHA1 ICE 校验提名前，最多缓存 2 个来自待检对端的早期 DTLS `ClientHello`，绝不提前喂入 DTLS 状态机。
- **DTLS 1.2 远端证书 SHA-256 指纹强绑定**：握手期间通过 `mbedtls_ssl_conf_verify` 原地核对远端自签名证书 DER 的 SHA-256 指纹与远端 SDP `a=fingerprint:sha-256`（无需全局开启 `CONFIG_MBEDTLS_SSL_KEEP_PEER_CERTIFICATE`）；指纹缺失或不匹配时立即中止握手，SCTP 与 DataChannel 保持未激活且零字节放行。
- **64 KiB 有界 DCEP 重组与超限丢弃至 `EOR` 恢复**：拒绝分片的 DCEP 控制消息（`PPID = 50`）；应用消息超过 `65,536 B` 时立即清零释放半包缓冲并持续丢弃后续分片直至 `E=1`（`EOR`）边界，确保下一条合法消息完整恢复且无尾部注入。
- **非 Slot-0 同步原语与零泄漏生命周期**：Owner Loop 唤醒在 ESP-IDF 下使用独立二值信号量、在 POSIX 下使用 `CLOCK_MONOTONIC` 条件变量，绝不触碰 ESP-IDF `pthread_join` 占用的 FreeRTOS Task Notification Slot 0；包含 100 轮连续 `open -> connect -> data -> close` 内存与文件描述符零泄漏回归及 STUN/SDP/SCTP/DCEP 畸形语料测试。

## 本地运行命令（WSL Debian）

```sh
cmake -S tests/webrtc_peer -B ~/.cache/rodakos-122/asan-webrtc_peer -G Ninja \
  -DCMAKE_BUILD_TYPE=Debug \
  -DCMAKE_C_FLAGS='-fsanitize=address,undefined -fno-omit-frame-pointer -g' \
  -DCMAKE_CXX_FLAGS='-fsanitize=address,undefined -fno-omit-frame-pointer -g' \
  -DCMAKE_EXE_LINKER_FLAGS='-fsanitize=address,undefined'
cmake --build ~/.cache/rodakos-122/asan-webrtc_peer -j 6
ASAN_OPTIONS=detect_leaks=1:halt_on_error=1 ctest --test-dir ~/.cache/rodakos-122/asan-webrtc_peer --output-on-failure
```

## 未覆盖边界

宿主机测试使用 POSIX Loopback 套接字与系统 Mbed TLS 3.6+ 验证协议状态机、加密指纹绑定、分片重组与内存生命周期，不替代 ESP32-S3 实机 Wi-Fi 射频抖动、PSRAM/DMA 连续块水位（`internal_largest >= 8,192 B`）、GC0308 摄像头采集与 ST7789 屏幕同传硬件门禁。
