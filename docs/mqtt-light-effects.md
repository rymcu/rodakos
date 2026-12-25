# MQTT 灯光补丁与软件回执

> [English](en/mqtt-light-effects.md)

源码基线：`4a72e8c` 加本集成（现行实现位于 `components/rodakos_core/phone_os/light_service.h`、`components/rodakos_core/phone_os/light_service.cc`、`components/rodakos_core/rodakos_adapters/board_device_adapter.h`、`components/rodakos_core/rodakos_adapters/board_device_adapter.cc`、`components/rodakos_cloud/phone_os/mqtt_light_effect.h` 与 `components/rodakos_cloud/phone_os/mqtt_light_effect.cc`）。本契约控制 Board Manager 发现的板载 RGB 灯（含 BigSmart `board_rgb`），不控制 LCD 背光，也不新增亮度 MCP 工具或通用灯光命令。

## 原生应用路径

`LightService::ApplyLightPatch` 在单一服务锁内解析真实灯 ID、读取上一份配置、合并传入字段并调用生产路径 `ApplyBoardLight`，仅在驱动返回成功后才提交配置与版本号。本地智能家居界面的设置项、开关切换与应用操作共用同一条路径。`SetColor` 会点亮灯，仅调整亮度不会自动开灯。旧版局部 RGB 通道写操作在同一把锁内合并；带关联元数据的补丁必须同时提供完整的三个 RGB 通道。

板级适配器按亮度缩放 RGB 值，依次调用 `led_strip_set_pixel` 与 `led_strip_refresh`。驱动调用失败时保留上一次已接受的软件配置与版本号，将 `available` 置为 `false`，保留真实驱动错误码 `last_error`，并将 `application` 标为 `unverified`。此时驱动缓冲区或物理灯珠可能已发生局部变化，固件不宣称具备硬件回滚或寄存器回读能力。后续一次成功写入即可恢复 `available` 状态。

## 期望状态帧

每次向 `devices/{deviceKey}/shadow/desired` 单次发布一帧。关联元数据仅属于当次发布，不得混入持久化的期望状态。`shadowVersion` 与可选 `version` 必须相等。

```json
{
  "deviceKey": "device-1",
  "shadowVersion": 12,
  "desired": {"light": {"id": "board_rgb", "brightness": 30}},
  "_meta": {
    "rodak/deviceEffect": {
      "schema": "rodak.mqtt-light-effect.v1",
      "effectId": "light:12:12345678-1234-1234-1234-123456789abc",
      "parametersHash": "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa",
      "dispatchId": "dispatch-12",
      "shadowVersion": 12,
      "operation": "light.patch",
      "requested": {"lightId": "board_rgb", "patch": {"brightness": 30}}
    }
  }
}
```

- `patch` 必须非空，仅接受 `enabled`（布尔值）、`brightness`（0–100 整数）与 `color`（含完整 0–255 整数 `r/g/b`）。固件拒绝未知键或重复键。
- `lightId` 与 `dispatchId` 为 1–128 位 `[A-Za-z0-9:_-]` ASCII 字符。`lightId` 必须匹配已发现的真实 `LightState.id`，界面默认名称不构成发现结果或授权依据。
- `effectId` 格式为 `light:<shadowVersion>:<标准 UUID>`，十进制版本号无前导零，UUID 为 `8-4-4-4-12` 十六进制格式，版本号为正安全整数。
- `parametersHash` 为 64 位小写十六进制字符。设备原样回显该宿主关联摘要，不在设备端重新计算宿主侧规范哈希。
- 根级 `desired` 与 `state.desired`（出现时）必须包含同一 `lightId` 及每个补丁字段且取值完全一致。未请求的旧期望字段可以保留在快照中，但本次仅执行 `patch` 指定的修改。
- 整帧元数据 schema 只选择一个关联域：灯光帧绝不触发旧的期望音量，音量帧也绝不触发旧的期望灯光。带有关联元数据但校验失败的帧绝不回退到旧版直接写路径。

不带关联元数据时，固件仍支持旧版期望灯光补丁：缺省 ID 默认选择第一盏已发现的灯，显式指定的 ID 必须真实存在；数值亮度与颜色通道沿用旧版截断规则。带版本号的旧版写入共用灯光版本水位线；无版本号的旧版或本地操作不进入关联去重账本，也不发送软件回执。

## 回执与状态上报

执行结果与音量回执共用 `devices/{deviceKey}/effects/receipt` 主题。外层信封使用 `rodakos.mqtt-light-result.v1`，携带原 `effectId`、`parametersHash`、`dispatchId` 与 `shadowVersion`。进入原生驱动执行的尝试在内层返回：

```json
{
  "schema": "rodakos.light-receipt.v1",
  "effectId": "light:12:12345678-1234-1234-1234-123456789abc",
  "parametersHash": "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa",
  "operation": "light.patch",
  "requested": {"lightId": "board_rgb", "patch": {"brightness": 30}},
  "previous": {"id": "board_rgb", "enabled": false, "brightness": 60, "color": {"r": 32, "g": 160, "b": 255}},
  "current": {"id": "board_rgb", "enabled": false, "brightness": 30, "color": {"r": 32, "g": 160, "b": 255}},
  "configurationRevision": 1,
  "status": "configured",
  "application": "driver-applied",
  "persistence": "volatile",
  "physicalVerified": false
}
```

原生驱动执行失败时返回 `status: rejected`、`application: unverified`、`errorCode: light-driver-rejected`，并保持原先已接受的配置与版本号不变。执行前校验拒绝时只返回外层 `errorCode`（`invalid-request`、`effect-conflict`、`stale-shadow` 或 `outcome-unknown`），不携带内层 `receipt`。关联标识损坏而无法安全关联时直接丢弃。上述任何字段都不证明物理灯珠实际发光或配置已写入非易失存储。

普通 `shadow/report.light` 包含真实 `id`、`enabled`、`brightness`、`color`、`available`、数值 `last_error`、`configurationRevision` 与 `application`。它只是不带 `effectId` 的状态快照，不能仅凭数值相等就判定某次关联操作已完成。

## 顺序、取消与淘汰边界

灯光去重账本保存最近 64 次独立原生尝试的结果（含驱动拒绝）。语义完全一致的重试先于水位线检查直接回放原结果；同一 `effectId` 但请求内容变化时返回 `effect-conflict`。命中缓存不刷新保留顺序；超过 64 次操作后淘汰最早记录以允许持续写入。

单调递增的同授权域（Authority）全局灯光版本水位线与单灯水位线共同保护所有已发现的灯。未命中缓存且版本号不高于水位线的请求直接返回 `stale-shadow`，不触碰驱动。将版本号嵌入 `effectId` 可防止记录被淘汰后篡改版本号重放；全局水位线同时阻止将已淘汰的 ID 改指到水位线更低的另一盏灯。由于设备影子版本号全局递增，乱序到达的低版本请求即使针对另一盏灯也会被保守拒绝。

账本与水位线均保存在内存中，作用域限于当前启动周期与当前认证绑定。普通重连、服务启停与令牌刷新会保留它们；更换绑定或解绑会清空它们。固件不承诺跨重启或跨授权域变更的恰好一次执行。

生产 `UnifiedMqttService` 在同一把 MQTT 锁内完成连接纪元（epoch）校验与原生灯光应用（含旧版补丁），服务停止、断连与凭据切换共用这一边界。分片重组与入队任务同时携带客户端代次（generation）与连接纪元。回执经既有 SDK 自定义事件通道发送，服务会丢弃队列中属于旧纪元的回执；已进入 SDK 发送箱的报文无法撤回，服务端仍须核对发起下发时的原始认证连接。

## 验证边界

`tests/light_service` 直接编译真实的 `LightService` 与 `board_device_adapter.cc`，仅将 Board Manager、LED 与按键 SDK 接口替换为测试桩。共 23 个用例覆盖真实 RGB 亮度缩放、逻辑取值范围、本地设置语义、非法补丁、首像素/中间像素失败、刷新失败与恢复、清零失败、缺失句柄、原子结果快照及并发切换。

`tests/mqtt_volume_service` 同样编译真实灯光服务与板级适配器。其中 20 个灯光用例覆盖分片路由、旧期望字段隔离、畸形元数据、状态上报、连续 70 次写入、淘汰与改指拦截、失败重放、服务停止、连接纪元、令牌刷新与绑定替换；同一目标还保留 21 个音量用例，其余无关设备服务使用测试桩。

`rodakos_mqtt_light_fixture` 命令行工具直接输出生产代码的回执发布报文与原始影子上报正文，供跨仓契约核验调用。运行方式见[主机夹具流程](../tests/mqtt_volume_service/README.md)与[原生驱动测试流程](../tests/light_service/README.md)。这些主机测试不涉及真实硬件、串口或 NVS 操作，发版与物理实机验收仍属独立门禁。
