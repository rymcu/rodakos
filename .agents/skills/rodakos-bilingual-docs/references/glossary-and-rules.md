# RodakOS 双语受控词表、禁用结构与固件术语对照表

## 1. 中文禁用直译词与空洞黑话替换表（0 容忍硬门禁）

| 禁用写法 | 来源病因 | 标准替代写法 |
| --- | --- | --- |
| `产品北极星` / `核心验收北极星` / `北极星指标` | 直译 *Product North Star / North Star Metric* | `核心目标` / `核心验收标准` / `核心衡量指标` |
| `脉搏条` | 直译 *pulse bar* | `状态栏` / `状态摘要栏` |
| `逃生舱` | 直译 *escape hatch* | `源码编辑入口` / `应急兜底入口` / `自定义扩展入口` |
| `单一事实来源` / `唯一事实来源` / `单一事实源` / `唯一事实源` | 直译 *single source of truth* | `唯一权威配置` / `唯一数据源` / `唯一权威清单` |
| `护栏`（如回归护栏、编译护栏、内存护栏） | 直译 *guardrail* | `回归门禁` / `编译期校验门禁` / `内存安全上限` |
| `一等公民` | 直译 *first-class citizen* | `原生支持能力` / `内置核心能力` |
| `心智负担` | 直译 *mental load* | `理解成本` / `配置复杂度` |
| `黄金路径` / `快乐路径` | 直译 *golden path / happy path* | `推荐主流程` / `正常执行路径` |
| `物理正交` / `物理槽位` / `物理屏蔽` / `物理隔离槽` | 用硬件词包装软件内存结构或代码条件 | `结构独立` / `独立槽位` / `代码层过滤`（真实硬件按键、I2C、Flash 分区与断电实验可正常用「物理」） |
| `无缝切换` / `无缝衔接` / `无缝融合` / `无缝并入` / `无缝集成` / `无缝对接` | 直译营销词 *seamlessly*（注：音频播放 `无缝播放 / 无缝预取` 对应 *gapless*，允许保留） | `直接切换` / `平滑切换` / `自动衔接`（直接写出具体状态迁移机制） |
| `鲁棒` / `鲁棒性` | 音译 *robust / robustness* | `稳定` / `抗干扰能力` / `容错能力` |
| `赋能` / `抓手` / `颗粒度` | 空洞互联网黑话 | 直接写执行模块、具体动词与作用对象；`粒度` |

## 2. 中文虚化动词替换表（`zh-nominalized-verb` 全仓 0 基线）

| 禁止写法 | 合规改写 |
| --- | --- |
| `对 X 进行修改 / 校验 / 裁剪 / 归一化 / 仲裁` | `修改 / 校验 / 裁剪 / 归一化 / 仲裁 X` |
| `基于 X 进行 Y 检查` | `按 X 检查 Y` / `依据 X 校验 Y` |
| `通过 X 的方式` | `用 X` / `经由 X` |
| `实现 X 功能` | `支持 X` 或直接写出具体固件行为 |
| `作出 X 决定` | `决定 X` |

## 3. 英文禁用结构清单（`ASD-STE100` 硬门禁）

| 规则 ID | 禁止项 | 合规改写 |
| --- | --- | --- |
| `en-semicolon` | 正文、表格单元格或列表项使用分号 `;` | 拆分为以 `.` 结尾的独立短句 |
| `en-phrasal-verb` | `spin up`, `dive into`, `kick off`, `wire up`, `hook up`, `reach out`, `circle back`, `touch base` | `start`, `inspect` / `read`, `begin`, `connect`, `register`, `contact`, `review` |
| `en-marketing-adjective` | `seamless(ly)`, `robust(ly)`, `cutting-edge`, `effortless(ly)`, `blazing-fast`, `world-class`, `state-of-the-art`, `game-changing`, `out-of-the-box`, `first-class` | 删除形容词，或改写为可验证的技术指标（如 `built-in`, `preconfigured`, `compile-time`, `offline`） |
| `en-nominalization` | `perform/conduct/carry out a(n)/the *tion/*sion/*ment/*ance/*ence/*ysis` | 直接用行为动词（如 `analyze`, `validate`, `verify`, `measure`, `calibrate`） |
| `en-dangling-conjunction` | 列表项末尾残留悬垂 `and` / `or` | 删除句尾连词，由列表结构表达并列关系 |
| `en-long-sentence` | `en-strict` > 25 词；`en-flavored` > 30 词 | 拆分为两句独立陈述句，每句只表达一个技术事实或步骤 |
| `en-synonym-rotation`（`en-strict` 硬门禁） | 同一篇 `contracts/` 文档混用 `check/verify/confirm/validate`、`start/launch/begin/initiate`、`delete/remove/erase`、`send/transmit`、`get/retrieve/fetch/obtain`、`change/modify/alter` | 单篇契约文档内每个动作只选定一个动词并贯彻全文 |
| `en-cjk-leak` | 英文文档出现未加引号的中文字符，或引用非唤醒词中文字面量 | 统一译为英文；仅唤醒词/身份字面量允许加引号写作 `"你好，小容"`、`"小容"`、`"你好达克"`、`"罗达克"` |

## 4. RodakOS 固件领域术语固定双语对照表

| 中文标准词 | 英文标准词 | 代码/协议锚点与说明 |
| --- | --- | --- |
| 两级编译期裁剪 | two-stage compile-time trimming | Stage A（`EXTRA_COMPONENT_DIRS` 12 项特性开关）+ Stage B（Kconfig 叶子驱动与字库开关） |
| 板级管理器 | Board Manager | `esp_board_manager` + `components/rodakos_hal_boards/boards/<vendor>/<board>/`（禁止手写 `main/board/`） |
| 板卡覆盖补丁 | board amend (`board_amend.yaml`) | 产品目录 `amend/` 下对基础开发板外设的增量声明 |
| 触控桌面应用 | `PhoneApp` | `rodakos_modules/rodakos_apps/apps/<app>/`，运行于 BigSmart `PhoneSystem` 并通过 `PhoneUiLock` 访问 LVGL |
| 声明式产品应用 | declarative product (`UserApp`) | `products/<product>/product.json` + `rodak::UserAppDescriptor`，由 `rodak::RunStandardProduct` 在 `app_main` 串行驱动 |
| 紧凑屏会话 | `CompactDisplaySession` | `main/standard_product_runtime.h` 单色 OLED / 小彩屏轻量显示抽象 |
| 不可变出厂恢复固件 | immutable factory Recovery | `partitions_16m.csv` 2.5 MiB `factory` 分区 + 独立 `ota_state` 日志分区 + 13.3125 MiB `ota_0` 主槽位 |
| 直刷双槽分区方案 | Direct A/B partition layout | `partitions_4m_ab.csv` / `partitions_8m_ab.csv` / `partitions_16m_ab.csv` |
| 设备影子 | Device Shadow (`desired` / `reported`) | `rodak-aiot/v1` MQTT `shadow/desired` 与 `shadow/report` 状态同步模型 |
| 关联效果回执 | correlated device-effect receipt | `_meta["rodak/deviceEffect"]` 携带 `shadowVersion` 与 `effectId` 的灯光/音量执行回执 |
| 可信服务端发现与配网 | trusted server discovery & provisioning | mDNS / 局域网信任建立、二维码配网（`qr-provisioning`）与 USB 串口可信配网（`serial-provisioning`） |
| 实时语音传输帧 | RAV1 audio frame | `rodak-realtime-voice/v1` WebSocket 二进制音频帧封装（12 字节帧头 + 负载） |
| 服务端发起播报会话 | server-initiated announce session | 只放音不开麦的实时语音播报会话（`StartAnnounce`，可被本地唤醒词打断） |
| 双频段唤醒回声消除 | dual-band wake AEC | `rodakos_voice` 播放期本地唤醒回声消除、余量归一化与音量上限仲裁 |
| 任务退役机制 | task retirement (`task_retirement`) | 带显式退出条件与外部静默前提的 FreeRTOS / PSRAM 栈任务受控回收机制 |
| 签名外观包 | signed appearance pack | `rodak_appearance` 主题配色、图标与壁纸签名资源包 |
| 保留原拼写不强译 | `RodakOS`, `Rodak`, `BigSmart`, `RodakOS Studio`, `ESP-IDF`, `LVGL`, `FreeRTOS`, `NVS`, `PSRAM`, `DMA`, `MQTT`, `WebRTC`, `OTA`, `RAV1`, `VAD`, `AEC`, `ASR`, `TTS` | 中英文正文统一保留准确大小写与原拼写 |
