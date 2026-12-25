# AIoT 固件实现说明

> [English](en/aiot-implementation-notes.md)
>
> *说明性（Informative）。*本文说明 RodakOS 如何实现 [Rodak AIoT v1](rodak-aiot-contract-v1.md)，不新增任何线路协议要求。服务端实现者可跳过本文；固件维护者须随源码演进同步更新。

## 云组件目录与叶子裁剪

`components/rodakos_cloud/CMakeLists.txt` 始终编译核心云端协议：MQTT 解析与路由、`MqttCommandLedger`、授权域状态、`MqttStreamHandler` 公共作用域与租约检查、音量与灯光关联编解码器，以及面向声明式 `UserAppDescriptor` 产品的 `UserAppRuntime`（`components/rodakos_cloud/phone_os/user_app_runtime.h` 与 `components/rodakos_cloud/phone_os/user_app_runtime.cc`）。

`rodakos_cloud` 中的特性派生叶子单元仅在完整 BigSmart 接线或对应 Stage A 特性启用时参与编译（由 `RODAKOS_FEATURES_CSV` 控制，并由 `tests/mqtt_cloud_integration/test_cloud_leaf_selection.py` 守卫）：

- `components/rodakos_cloud/phone_os/inbox_model.cc`、`components/rodakos_cloud/phone_os/inbox_service.cc`、`components/rodakos_cloud/phone_os/wake_on_lan_packet.cc` 与 `components/rodakos_cloud/phone_os/wake_on_lan_service.cc` 在完整 BigSmart 接线或启用 `apps` 时编译。
- `components/rodakos_cloud/phone_os/voice_assistant_transport.cc` 在完整 BigSmart 接线或启用 `voice` 时编译。
- `components/rodakos_cloud/phone_os/mqtt_stream_peer_commands.cc`（`RODAKOS_CLOUD_STREAM_PEERS=1`）在完整 BigSmart 接线或启用 `rtc` 时编译；未编译该单元时，`components/rodakos_cloud/phone_os/mqtt_stream_handler.cc` 仍执行作用域、账本与重放检查，并返回 `camera_stream_unavailable` 或 `display_stream_unavailable`。

设备侧输出能力（`rodakos_modules/rodakos_audio` 中的 `AudioOutputService`、`components/rodakos_core` 中的 `LightService`，以及 `rodakos_modules/rodakos_voice` 中的 `VoiceIdentity`）全部经注入回调接入，保证 `rodakos_cloud` 不直接包含任何界面或媒体模块头文件。

<a id="volume-configuration-and-evidence"></a>
## 音量配置与证据边界

期望影子接受根级 `desired` 或 `state.desired` 中的 `volume` 字段并截断到 0–100。`AudioOutputService` 上报当前已接受的运行时配置，`AudioService`、播放链路与界面统一读取这份共享状态。若已打开的音频编解码器在设置音量时返回接口错误，固件保留原先的共享配置，常规 MQTT 影子上报也继续携带原保留值；编解码器处于关闭态时，设置音量只更新已接受配置而不打开硬件，待下次播放打开硬件时再应用该配置。若打开硬件时的初始音量调用失败，固件立即关闭本次打开尝试并清空格式状态以便后续重试。

这一机制提供软件接口错误边界，不等同于完整硬件核验。RodakOS 为 `esp_codec_dev` 1.5.7 构建经过源码校验的补丁覆盖层，使 `esp_codec_dev_set_out_vol` 原样向上传递底层硬件编解码器或软件音量驱动的错误码，且仅在成功时更新内部缓存，受管组件原始源码保持不变，详见[依赖维护](dependency-maintenance.md)。软件接口返回成功或影子上报新音量，仍不证明 I2C 寄存器已写入或扬声器实际发声。

带版本号的期望音量报文以根级 `version` 或 `shadowVersion` 作为顺序水位线，该水位线独立于输出本地的 `configurationRevision`。普通影子上报不携带音量 `effectId`、已应用的期望版本或单次操作结果，建连及无关状态变更同样会触发普通影子上报。上报数值恰巧相等、服务端影子版本号推进或 MQTT 发布完成，都不能证明某次 Agent Runtime 调音操作已在设备上执行；服务端的本地期望状态补偿同样不证明物理硬件已恢复。

单次期望状态发布可在顶层携带 `_meta['rodak/deviceEffect']`（`rodak.mqtt-volume-effect.v1` 关联元数据），执行结果单独发布至 `devices/{deviceKey}/effects/receipt`，绝不混入上报影子；校验、作用域与重放规则见 [MQTT 音量操作](mqtt-volume-effects.md)。内层回执采用带输出本地配置版本号的 `rodakos.volume-receipt.v1`，不会把普通影子上报抬升为执行证据。早期会话级语音 MCP 调音路径已于 2026-10-21 移除（[历史归档](archive/2026-10-21-voice-volume-mcp.md)）。下文的 `voice_identity` 拥有独立的版本号与状态规则，不得泛化当作音量回执使用。

## 灯光配置与证据边界

期望影子中的 `light` 补丁作用于启动期由 Board Manager 发现的板载 RGB 灯。不带 ID 的旧版消息默认选中第一盏灯；带关联元数据的 `light.patch` 要求指定真实已上报的灯 ID 及合法非空的 `enabled`、`brightness` 或完整三通道 `color`。`LightService` 在同一把锁内合并字段并调用驱动，仅在驱动成功后才提交已接受配置与版本号。驱动失败时保留原值，上报 `available=false`、数值 `last_error` 与 `application: unverified`，不承诺在灯带局部写入失败后恢复物理灯珠状态。每个上报灯光对象均包含 `id`、`available`、`last_error`、`configurationRevision`、`application`、`enabled`、`brightness` 与 `color`；自 2026-11-05 起，`rymcu-bigsmart` 物模型已完整声明这八个属性，服务端不再将其报为未知属性。

`rodak.mqtt-light-effect.v1` 请求元数据与 `rodakos.mqtt-light-result.v1` 回执复用音量路径的期望主题与独立 `effects/receipt` 主题。由于元数据 schema 每次只选定单一操作域，期望影子快照中残留的旧字段不会触发跨能力误写。灯光回执包含完整的 `previous` / `current` 配置快照与实际 `id`；普通影子上报仍为状态快照，绝不靠数值比对将关联操作结单。64 条结果缓存支持淘汰最早记录以允许持续写入，同时利用内嵌版本号的 `effectId` 与同授权域单调水位线阻止淘汰后的旧请求重放；完整线路与取消规则见 [MQTT 灯光补丁](mqtt-light-effects.md)。

该能力专管板载原生 RGB 灯，不控制 LCD 屏幕背光，也不提供亮度 MCP 工具。语音身份、本地音乐播放、WebRTC 推流与 OTA 各自维持独立的执行与核验契约。

## 语音身份持久化

持久语音身份不携带有效过期时间，临时语音身份必须提供正整数 Unix 毫秒时间戳 `expiresAtMs`。RodakOS 校验身份字段并在上报影子中输出 `status`、`runtime`、`model`、`revisionWatermark`、`activeConfirmed` 与可选 `error`。固件将已接受的最高版本水位线与当前生效身份分开保存，因此临时身份到期回退不会拉低水位线，也不会让旧版本请求重新激活；同版本号但内容不同的冲突请求会被直接拒绝。单条有界 schema-1 NVS 记录完整保存持久身份、生效身份与已接受水位快照；一旦 NVS 写入状态不确定或运行时恢复失败，固件立即停止由身份驱动的本地唤醒监听。`pending`、`pending_clock` 与 `recovery_failed` 状态绝不上报 `activeConfirmed=true`，每次状态迁移都会主动触发影子上报。真实声学唤醒率与 NVS 物理掉电恢复属于独立验收门禁，详见[语音身份持久化与恢复](voice-identity-wake-word.md)。

<a id="verification-evidence"></a>
## 验证证据

<a id="command-host-fixture"></a>
### 命令主机夹具

独立的[命令主机夹具](../tests/mqtt_volume_service/README.md#independent-command-fixture-and-tests)直接链接生产环境中注册的 MQTT 回调、分片重组器、有界队列、工作线程、命令处理器及发布捕获层。主机用例与 21 个跨仓一致性用例覆盖真实 `ping` 形态、不支持或畸形命令、相机/屏幕推流不可用分支、终态重放行为及设备身份隔离，同时模拟待发队列与线路发送阶段、挂起的 SDK 自定义事件、断线重连、迟到流回调及直接 QoS 0 发送期间的同步断连。网络 SDK 本身仍为测试桩；直接 QoS 0 发送语义另行对照锁定的 ESP-MQTT 源码哈希核验，独立的跨仓命令一致性运行器负责记录冻结的源码与二进制摘要。上述用例计数不替代音量、灯光、真实 WebRTC 或硬件实机验收。

### 当前测试覆盖范围

以下为 2026-11-20 文档拆分及 Architecture V2/V2.1 模块化后的测试快照（发版引用前请重新核对最新计数）：

- `tests/mqtt_volume_service/mqtt_command_service_test.cc` 与命令夹具 CLI：55 个命令用例加 31 个关联操作用例，在 Debug 与 ASan/UBSan/泄漏检查构建下全部通过。
- 远端输入控制器校验在 `tests/remote_input` 中编译生产代码并链接真实主机端 LVGL。
- Architecture V2/V2.1 新增主机测试覆盖无推流对端裁剪构建应答（`tests/mqtt_volume_service/mqtt_stream_trimmed_test.cc`）、`rodakos_cloud` 叶子单元裁剪（`tests/mqtt_cloud_integration/test_cloud_leaf_selection.py`）与 `UserAppRuntime` 命令/影子桥接（`tests/user_app_actor`）。
- 上述主机套件不包含串口通信、烧录、设备 NVS 或物理开发板实机运行。

具体发版候选的精确源码与产物摘要请结合冻结输入运行器与 [OTA 发版就绪记录](ota-release-readiness.md) 核查。
