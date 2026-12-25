# Rodak 语音身份与唤醒词

> 语言：**简体中文** | [English](en/voice-identity-wake-word.md)

`voice_identity` 的期望值（desired）与上报值（reported）影子字段归属 [Rodak AIoT 协议契约 v1](rodak-aiot-contract-v1.md)。本文说明 `rodakos_modules/rodakos_voice/phone_os/`（`voice_identity.h`、`voice_identity.cc`、`voice_identity_record.cc`、`voice_wake_service.h`、`voice_wake_service.cc`、`voice_wake_settings.h`、`voice_wake_settings.cc`）中的本地 ESP-SR 命令图、身份持久化、到期回退与唤醒词策略。

Rodak 在桌面端 Agent Runtime 与 RodakOS 固件之间共享统一的产品身份。初始身份为 `罗达克（Rodak）`；在设备收到新的身份配置前，默认展示与生效的唤醒短语保持为 `你好达克`。

## ESP-SR 边界

RodakOS 当前加载 `espressif/esp-sr` 2.2.2 与中文 `mn5q8_cn` MultiNet 模型。MultiNet 属于语音命令词识别器，支持在运行期依次调用 `esp_mn_commands_add()` 与 `esp_mn_commands_update()` 动态更新命令图，因此注入 `luo da ke` 无需重新训练或重新打包模型镜像。中文 MultiNet5 命令采用不带声调的空格分隔拼音单元，界面展示短语（如 `罗达克`）与识别器拼音命令（如 `luo da ke`）分属两个独立字段。

动态拼音命令适用于持久化与临时用户自定义配置，但不承诺任意读音都能稳定唤醒。`rodak` 属于短促类英文发音，不得原样塞入中文拼音命令图。要支持量产级英文 `Rodak` 唤醒词，需切换英文 MultiNet 模型或专门针对该读音训练定制 WakeNet 模型；定制 WakeNet 模型同样必须通过多距离、多说话人、环境噪声、麦克风阵列与误唤醒测试后，方可列为正式支持的产品模型。

固件将识别阈值收敛为可配置的产品策略常量。当前基线将 MultiNet 阈值从 `0.20` 下调至 `0.14` 以提升远场语音召回率。这是基于实测选定的工程起点而非识别率承诺，下调阈值可能增加误唤醒；短语选型、模型对比与检测窗重对齐实测数据见[唤醒词评测](voice-wake-evaluation.md)（含弃用 `hai da ke` 的原因）。

## Shadow 契约

Rodak 向设备期望影子（desired shadow）写入如下补丁：

```json
{
  "voice_identity": {
    "name": "罗达克",
    "wakeWord": "罗达克",
    "wakeCommand": "luo da ke",
    "mode": "persistent",
    "revision": 2
  }
}
```

临时身份请求必须指定 `mode: "temporary"` 并携带绝对 Unix 毫秒时间戳 `expiresAtMs`。`revision` 为正 `uint32` 整数，`expiresAtMs` 为正的 JavaScript 安全整数。解析器将 `name` 与展示用 `wakeWord` 各限制在 32 个 UTF-8 字节以内，将识别器拼音命令 `wakeCommand` 限制在 128 字节以内，并拒绝一切控制字符。上述校验均在写入 NVS 或应用到 MultiNet 之前完成。

唤醒服务串行执行身份准入、修订号比对、状态上报与故障恢复，并独立于当前活跃身份保存已受理的完整最高修订请求。临时身份到期后可恢复较早的持久化身份，但绝不回退已受理的最高修订水位（`revisionWatermark`）。重复下发相同修订号与相同内容的已过期临时请求不会重新激活该过期身份；相同修订号但内容不同的请求会被直接拒绝。

上报对象（reported）在 `status`、`runtime`、`model` 与可选 `error` 之外附带 `revisionWatermark` 与 `activeConfirmed`。仅当运行期配置与持久化存储均核验通过时才允许上报 `applied` 或 `expired`；`rejected` 可保留已确认恢复成功的旧身份；`pending`、`pending_clock` 与 `recovery_failed` 均不宣称存在已核验的活跃身份，服务端不得将未核验候选身份注入基础系统提示词。MQTT 工作线程在身份状态变化（含自然到期）时主动上报，无需等待下一次期望补丁或断线重连。

## 持久化与恢复

NVS 命名空间 `voice_wake` 在单键 `identity` 下存储有界（最大 4,096 字节）的 schema-1 JSON 记录，内含 `persistent`、`active` 与 `lastAccepted` 三个槽位，`enabled` 开关保持独立键存储。每次保存都会显式提交（commit）并通过全新 NVS 句柄重读校验。存储层将错误严格区分为“确认未改动”与“状态不确定”：一旦新写入动作之后返回错误，绝不假定底层存储仍保持原样。出现“状态不确定”结果时，服务立即停止由身份驱动的唤醒监听并冻结常规身份更新，直至服务显式重建并完成存储与运行期联合恢复。

仅当 `identity` 键完全不存在时，才允许从旧版分散的 `p_*` / `a_*` 字段迁移：要求两组旧字段均完整合法，或两组完全缺席以初始化默认值。遇到读取错误、类型不匹配、字段残缺、JSON 损坏或未知 schema 版本时绝不静默回退默认值。新键一旦落盘即为唯一权威配置，存储层不更新也不删除遗留旧键；降级到仅读取旧键的历史固件可能读出陈旧配置，不属于本迁移合同的保障范围。

单键完整记录可消除跨字段混合快照，但本身不等同于真实掉电恢复证明。运行期命令图更新、NVS 持久化与监听重启具有各自独立的故障点；变更失败时，必须先核验旧运行期状态、存储记录与监听状态均已恢复，才上报 `rejected`；若恢复失败则显式保持 `recovery_failed`，绝不伪装为 `applied` 或 `expired`。

## 时钟与禁用监听状态

Unix 毫秒到期判定采用系统时钟快照并沿用 2020 年产品有效时间下限。该下限仅作合理性校验，不构成精确网络授时的独立证明。系统单调运行时间（uptime）仅用于扣减已流逝时长：一旦可信时钟确立了剩余有效期，系统墙钟向后回拨不会延长临时身份寿命，墙钟向前跳变则可能提前触发到期。身份到期不会重置已受理修订水位。设备重启后若系统时钟尚未同步，无法安全恢复存储中的临时身份，服务会先启用持久化兜底身份并上报 `pending_clock`，待时间有效后再完成对账收敛。

当本地唤醒监听处于关闭状态时，读取身份状态不得加载语音模型或打开麦克风输入。已写入存储的身份可保持 `pending` 且未核验状态，直至显式应用或重新开启唤醒运行时。监听关闭期间到期逻辑仍可更新存储记录，但仅凭存储更新不构成运行期模型已应用的证据，任何影子状态值本身也不证明真机声学唤醒识别率。

## 验证门禁

每个候选唤醒短语在目标 BigSmart 硬件上必须通过以下评估：

- 至少覆盖 3 名不同说话人与至少 3 档麦克风距离。
- 覆盖安静房间、外放音乐、人声重叠、风扇/环境底噪与混响房间样本。
- 测量设备空闲静置期间的每小时误唤醒次数（FA/h）。
- 测量各距离下重复呼叫的拒识率（FRR）。
- 覆盖一次整机重启、一次临时身份自然到期回退与一次非法命令拒绝回滚。
- 在本地唤醒置信度不足的场景下提供实体按键或界面手动唤醒兜底路径。

验收报告必须公开实测召回率与误唤醒数据；无论是 MultiNet 运行期命令更新还是定制 WakeNet 模型训练，均不得在文档或界面中表述为“保证每次呼叫必中”。
