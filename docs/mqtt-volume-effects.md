# MQTT 音量操作与软件回执

> [English](en/mqtt-volume-effects.md)

MQTT `volume.set` 路径在常规期望/上报影子状态之外提供带版本号与关联标识的软件执行回执。自会话级语音 MCP 音量工具于 2026-10-21 下线（[历史归档](archive/2026-10-21-voice-volume-mcp.md)）后，它是 Rodak 模型控制固件音量的唯一路径。`components/rodakos_cloud` 在必选核心中保留协议编解码器（`components/rodakos_cloud/phone_os/mqtt_volume_effect.h` 与 `components/rodakos_cloud/phone_os/mqtt_volume_effect.cc`）及 `UnifiedMqttService`，并在启用 `audio` 特性时经注入绑定调用原子的 `AudioOutputService::ApplyVolume`（`rodakos_modules/rodakos_audio`）。本协议不在 `commands/+` 上新增 `volume.set` 命令，也不在影子中定义相对音量增减；相对调音由 Rodak 按上报音量换算为绝对值后下发 `volume.set`。

## 单次下发请求

Rodak 在单条非保留（non-retained）期望状态发布报文中附加关联元数据。元数据不写入持久化的 `desired` 状态，普通订阅或重连同步不得重放该元数据：

```json
{
  "deviceKey": "device-1",
  "shadowVersion": 42,
  "version": 42,
  "desired": {"volume": 30},
  "state": {"desired": {"volume": 30}},
  "_meta": {
    "rodak/deviceEffect": {
      "schema": "rodak.mqtt-volume-effect.v1",
      "effectId": "effect-1",
      "parametersHash": "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa",
      "dispatchId": "dispatch-1",
      "shadowVersion": 42,
      "operation": "volume.set",
      "requested": {"volume": 30}
    }
  }
}
```

实际接收主题必须匹配已配置的期望影子主题。关联校验要求外层 `deviceKey` 与当前活跃 MQTT 身份一致、影子版本号为正安全整数、音量为 0–100 的整数。外层提供 `shadowVersion` 或 `version` 之一即可，同时出现时必须相等；`desired.volume` 与 `state.desired.volume` 遵循相同一致性规则。元数据内的版本号和请求音量必须与外层字段完全一致。固件拒绝关联对象或 `requested` 内的未知字段、重复关键键、畸形 ID 与畸形哈希。`effectId` 与 `dispatchId` 接受 1–128 位 `[A-Za-z0-9:_-]` ASCII 字符，哈希为 64 位小写十六进制字符。报文中不得携带任何令牌、密码或设备密钥。

带有关联元数据但校验失败的报文绝不回退到旧版音量设置器；当身份或关联字段残缺而无法安全关联错误时，请求直接丢弃且不发回执。不带关联元数据时，旧版期望音量仍按数值 `valueint` 截断到 0–100 执行；合法的带版本号普通音量更新同样推进音量顺序水位线，不高于水位线的版本不生效，无版本号的旧版写入保持原有行为。

## 独立回执主题

设备仅在 `devices/{deviceKey}/effects/receipt` 主题上以 QoS 0、非保留方式发布回执。普通影子上报仍为常规状态快照，绝不内嵌或暗示关联操作回执：

```json
{
  "schema": "rodakos.mqtt-volume-result.v1",
  "effectId": "effect-1",
  "parametersHash": "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa",
  "dispatchId": "dispatch-1",
  "shadowVersion": 42,
  "receipt": {
    "schema": "rodakos.volume-receipt.v1",
    "effectId": "effect-1",
    "parametersHash": "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa",
    "operation": "volume.set",
    "requested": {"volume": 30},
    "previousVolume": 60,
    "volume": 30,
    "configurationRevision": 1,
    "status": "configured",
    "application": "deferred",
    "persistence": "volatile",
    "physicalVerified": false
  }
}
```

`receipt`（`rodakos.volume-receipt.v1`）记录原始原子执行结果：编解码器关闭时写入记为 `deferred`，编解码器已打开且接口调用成功记为 `codec-applied`，编解码器接口报错记为 `rejected` / `unverified` 并附内层 `errorCode: "codec-volume-rejected"`。失败调用保留原先已接受的音量与版本号，不宣称物理硬件已恢复原状。每次被接受的写入（含相同数值写入）都会递增输出本地的 `configurationRevision`；该版本号仅驻留内存，与 MQTT 影子版本无关。所有回执固定标注 `persistence: "volatile"` 与 `physicalVerified: false`：`codec-applied` 仅代表编解码器软件接口接受了写入，不代表 I2C 寄存器回读或扬声器实测响度。

协议或生命周期层面的拒绝改用单一外层 `errorCode`（`stale-shadow`、`effect-conflict`、`effect-capacity`、`invalid-request` 或 `outcome-unknown`），不携带 `receipt`；外层信封绝不同时包含两者。Rodak 先核验受信任的设备连接身份、`effectId`、`parametersHash`、`dispatchId`、`shadowVersion` 及回执字段，再采纳白名单内的软件结果。`dispatchId` 仅作关联标识而非认证凭据，固件不额外增加会话随机数握手；Rodak 负责将每次下发绑定到单一已认证连接，并拒绝来自旧连接的迟到回执。

## 顺序与生命周期

固件在内存中最多保留 64 条关联记录且不淘汰。完全相同的重复请求先于当前水位线检查直接回放原序列化结果（即使其间已发生过更新的合法调音）。复用同一 `effectId` 但哈希、`dispatchId`、音量或版本号不同时返回 `effect-conflict`；账本满 64 条后拒绝新关联操作并返回 `effect-capacity`；版本号不高于当前音量水位线的新关联操作返回 `stale-shadow`。服务在修改状态前预留结果存储空间，防止因内存分配失败导致重试请求重复执行编解码器调用。

账本与水位线在同一启动周期内的服务启停、同授权域网络重连与常规令牌刷新后继续保留；设备、绑定、授权域、路由变更或显式解绑会清空隔离它们。固件重启后两者一并清空，本机制不承诺跨重启的恰好一次执行。

传输层取消与账本独立运作。每次 MQTT `CONNECT`/`DISCONNECT`、服务 `Stop` 与凭据替换都会推进连接纪元，并清空残缺分片与待发结果。工作线程队列将收包时的客户端代次与连接纪元一并传入执行锁；该锁覆盖当前作用域核对、账本判定与原子调音调用，`Stop` 无法在作用域检查通过后与接口提交之间插入取消。

待发回执在容量为 8 条的有界队列中保留原始预期作用域。工作线程在保护客户端指针不被销毁的前提下投递 ESP-MQTT 自定义事件；SDK 任务在 `MQTT_USER_EVENT` 中复核作用域并入队发送，绝不替换为新客户端或新纪元。由于 ESP-MQTT 在持有递归 API 锁期间触发回调，若其他线程先持服务锁再调用 `enqueue` 会造成锁序反转，上述事件投递路径专门避免这一死锁。发送丢失或失败时设备端结果仍留在账本缓存中，服务端状态保持未确认，固件不会自动重跑调音。纪元取消会移除服务队列中尚未发出的回执；已进入 SDK 发送箱的报文无法撤回，重连后若仍到达网络，由 Rodak 按原始认证连接绑定规则拒绝。

## 验证边界

`tests/app_model/mqtt_volume_effect_test.cc` 覆盖生产解析、版本顺序、有界去重、原子结果与错误信封。`tests/mqtt_volume_service` 编译真实 `UnifiedMqttService`，驱动其注册的 MQTT 回调、分片输入、工作队列、期望影子处理与 SDK 任务输出，其测试桩 SDK 在回调及启停销毁交错期间持有相同的递归 API 锁；详见[主机与跨仓夹具流程](../tests/mqtt_volume_service/README.md)。

跨仓一致性测试启动真实 Rodak Broker，将完整期望状态信封转发给 C++ 服务夹具，再把未经修改的生产回执送回 Broker。SDK 网络传输、硬件与板级接口仍为测试桩；这些检查不证明物理扬声器响度、I2C 回读、非易失持久化、断电恢复或签名发版就绪度。
