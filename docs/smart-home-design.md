# Smart 应用接入「我的家」全设备展示与控制设计

> 语言：**简体中文** | [English](en/smart-home-design.md)

状态：提案（RFC），尚未实现（跟踪条目：[#84](https://github.com/rymcu/rodakos/issues/84)）。本文定义 RodakOS `Smart` 应用展示与控制 Rodak「我的家」全品类设备的跨仓架构、内存与线程预算、安全门禁及分阶段验收边界。

> 规范边界声明：本文是架构设计提案，不是现行线上协议规范。现行设备协议以 [Rodak AIoT v1 契约](rodak-aiot-contract-v1.md) 为准；待 Phase 0 契约评审通过后，再在契约文档新增 §7.7（草案）及对应 `contracts/rodak-aiot/v1/` 机器可读 Schema。在功能合入前，不修改 `README.md` 与 `docs/architecture.md` 的现状描述。

## 目标

在不新增常驻内部 SRAM 任务栈、不在固件内维护第三方厂商私有协议、不破坏 Camera 与语音会话 `internal_largest >= 8,192 B` 连续内存门禁的前提下，将 `Smart` 应用（`rodakos_modules/rodakos_apps/apps/smart/`，双击 `IO10` 默认入口）从「仅控制本机板载彩灯」扩展为：

1. 按「我的家」空间与房间展示家庭内全部可见设备（同时覆盖 Rodak 原生 AIoT 设备与米家、小佩、鸟语花香等第三方接入设备）。
2. 通过服务端归一化的 **6 类有限 UI 能力原语**完成状态查看与控制，后续 Rodak 新增第三方厂商扩展无需升级固件。
3. 在未配网、未固定服务器信任（Legacy 模式）、未授予家庭权限（`homeTrusted: false`）或断网离线时，无感降级为本机硬件直控，并对已入家的本机条目去重合并。

## 非目标

- 在 ESP32-S3 固件内集成米家、小佩等厂商局域网/云端协议或保管第三方账号凭据。
- 运行时动态下发脚本或二进制插件（见 `AGENTS.md` Non-Goals）。
- 在 `320×240` 小屏上执行第三方设备账号扫码登录、房间创建/归档或设备配对管理（此类低频管理留在 Rodak 桌面端）。
- 从一台 BigSmart 向家庭内其他 BigSmart 发起跨设备语音播报（`voice.announce`）或音视频同传流。
- 在无固定服务器证书的 Legacy 模式（明文 `http://` 或未固定身份连接）下开放跨设备家庭查看与控制。

## 现状基线

| 领域 | 当前实现 | 源码与文档 |
| --- | --- | --- |
| `SmartApp` | 仅绑定本地 `LightService`，硬编码 `kMaxTiles = 4` 非滚动网格与单灯 RGB 控制页（开关 + 亮度 + 6 色预设） | `rodakos_modules/rodakos_apps/apps/smart/smart_app.h`, `rodakos_modules/rodakos_apps/apps/smart/smart_app.cc`, `components/rodakos_core/phone_os/light_service.h` |
| 云端配置预留 | 已解析并持久化 `mqtt_home_enabled` 与 `mqtt_topic_home_prefix`（默认 `rymcu/home/v1`），但固件未使用 | `components/rodakos_cloud/phone_os/device_cloud_config.h`, `docs/rodak-aiot-contract-v1.md` §7.1 |
| 消息中心同步 | `inbox/changed` 脏信号 + `inbox_sync`（`7 KiB` 内部栈）拉取快照与提交幂等 `opId` 动作 | `components/rodakos_cloud/phone_os/inbox_service.h`, `components/rodakos_cloud/phone_os/inbox_service.cc`, `docs/rodak-aiot-contract-v1.md` §7.6 |
| MQTT 路由表 | `MqttDispatchTable` 容量为 `kMaxTopicRoutes = 2`、`kMaxConnectedHooks = 2`，`InboxService` 已各占 1 槽 | `components/rodakos_cloud/phone_os/mqtt_dispatch_handler.h`, `main/main.cc` |
| 后台避让门禁 | `ResourceArbiter` 定义 `kAppearanceUpdate` 与 `kInboxSync`，后者让行于全部前台流/语音/OTA 及 Appearance 下载 | `components/rodakos_core/phone_os/resource_arbiter.h`, `components/rodakos_core/phone_os/busy_gate_policy.h` |
| 堆分配阈值 | `CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL=512`，默认 `malloc`/`new` 中 `<= 512 B` 的小块一律落入内部 SRAM；LVGL 自有堆经 `lvgl_psram_alloc.c` 优先走 PSRAM | `sdkconfig`, `rodakos_modules/rodakos_ui/phone_ui/lvgl_psram_alloc.c`, `TROUBLESHOOTING.md` |
| 远程输入路由 | `InputRouter` 将远程控制指针合并注入主 LVGL 输入设备，UI 控件回调无法区分手指触摸与远控点击 | `rodakos_modules/rodakos_ui/phone_os/input_router.cc`, `rodakos_modules/rodakos_ui/phone_os/phone_services.h` |
| 字体与图标 | `font_puhui_16_4.c`（5.0 MB 常用汉字集）支持中文房间/设备名；Ionicons 图标由 `icons.json` 生成 | `rodakos_modules/rodakos_fonts/icons.json`, `rodakos_modules/rodakos_ui/phone_ui/phone_fonts.cc` |

## 核心设计决策

### 1. 传输与信任门禁：统一要求 Pin 模式与 `homeTrusted`

远端家庭列表包含全屋房间结构与物理电器控制权，风险高于普通状态上报，信任边界与 [主题商店设计](theme-store-design.md) 保持一致：

- **设备端准入谓词**：仅当 `!cloud.server_trust.empty() && !cloud.server_trust_error`、存在有效 `aiot_access_token` 且 `mqtt_http_base_url` 匹配固定证书 HTTPS 源（`https://rodak-<16 hex>.local:<port>`）时，才启用远端「我的家」同步与 `home_changed` 订阅。Legacy 模式下直接退化为「仅显示本机」。
- **服务端双重强制**：Rodak 仅对完成可信证书固定（USB `server_trust:1` 或局域网 SRP6a）且家庭信任已开启的设备下发 `home_enabled = 1` 与 `topics.home_changed`；`/api/v1/aiot/devices/home*` 每个请求独立校验凭据、固定传输及当前设备的 `homeTrusted` 状态，不满足时返回业务码 `403`。
- **已知存量差异说明**：现有 `InboxService` 在 Legacy 模式下仍允许明文 HTTP 请求，该一致性收敛作为独立后续事项跟踪，不在本设计中改动消息中心。

### 2. 存量 MQTT 字段处置与设备私有脏信号

- **`unifiedMqtt.home_enabled`（`0` / `1`）**：复用为令牌签发时刻的准入提示。`0` 时设备不发起周期轮询；`1` 时允许拉取快照。由于家庭授权可能在令牌有效期内被户主撤销，每次 HTTP 响应中的 `homeTrusted` 与服务端实时鉴权才是权威判定。
- **`unifiedMqtt.topics.home_prefix`（`rymcu/home/v1`）**：在契约中标为 **保留（Reserved）**，RodakOS 严禁订阅或发布 `rymcu/home/v1/#`。共享前缀无法隔离家庭内非受信设备的读写边界，Rodak 侧单独跟踪收紧或废弃该前缀 Broker ACL。
- **`unifiedMqtt.topics.home_changed`**：新增可选设备私有主题 `devices/{deviceKey}/home/changed`。订阅规则与 `inbox_changed` 严格一致：仅当服务端在令牌响应中显式列出且匹配本机 `deviceKey` 时才订阅（通过 `MqttDispatchTable::SubscriptionTopic`），保证连接旧版 Rodak 时不会因 ACL 拒绝而断开整条 MQTT 连接。
- **路由表小幅扩容**：将 `MqttDispatchTable` 的 `kMaxTopicRoutes` 与 `kMaxConnectedHooks` 从 `2` 扩至 `4`（位于 `EXT_RAM_BSS_ATTR` 的 `UnifiedMqttService` 内，不占内部 SRAM），避免接入 Home 后槽位耗尽。

### 3. 两级接口拆分：摘要列表快照 + 按需单设备详情

在 `CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL=512` 下，若单次拉取 64 台设备 × 6 项完整能力的嵌套 JSON（约 40–60 KiB），`cJSON` 解析树会产生上千个 40 B 节点并全部落入内部 SRAM。为此拆分为两级接口，且**不修改进程全局非线程安全的 `cJSON_InitHooks`**：

```mermaid
flowchart LR
  MQ["MQTT devices/{k}/home/changed"] --> W["Shared CloudSyncWorker (7 KiB 内部栈)"]
  W -- "1. 列表摘要 (<= 16 KiB)" --> LIST["GET /api/v1/aiot/devices/home"]
  W -- "2. 按需详情 (<= 4 KiB)" --> DET["GET /api/v1/aiot/devices/home/devices/{uid}"]
  W -- "3. 控制与动作" --> ACT["POST /api/v1/aiot/devices/home/actions"]
  LIST --> SLAB["HomeDeviceModel (PSRAM Slab + 4槽详情LRU)"]
  DET --> SLAB
  ACT --> SLAB
  SLAB -- "栈上定长 POD 拷贝 (零 std::string)" --> UI["SmartApp (LVGL)"]
```

1. **家庭摘要列表 `GET /api/v1/aiot/devices/home`**（响应上限 `16 KiB`，JSON 嵌套深度 `<= 6`）：
   - 返回 `homeRevision`、`homeName`、`homeTrusted`、`truncated`、`rooms[]`（上限 16 个）以及精简 `devices[]`（上限 64 台）。
   - 每台设备仅含列表渲染所需字段：`uid`、`source`（`rodak-device` / `home-device`）、`deviceKey`、`isSelf`、`name`、`roomId`、`category`、`online`、`accountState`（`ok` / `reauth_required`）、`revision`、`summary`（服务端格式化短摘要，如 `"已开启 · 26°C"`）及可选 `primaryToggle`（`{id, value, writable}`，供列表右侧快捷开关直接操作）。
2. **单设备详情 `GET /api/v1/aiot/devices/home/devices/{uid}?supportedKinds=...`**（响应上限 `4 KiB`，JSON 嵌套深度 `<= 8`）：
   - 仅在用户点击进入某台远端设备详情页且本地 4 槽详情 LRU 未命中最新 `revision` 时拉取，返回该设备的完整 `capabilities[]`（上限 8 项）。
   - 设备通过查询参数声明本固件构建支持的原语集合（如 `metric,toggle,range,enum,color_rgb,action`），服务端对不支持的能力下发 `writable: false` 并提供可读 `summary`。
3. **控制与动作提交 `POST /api/v1/aiot/devices/home/actions`**：
   - 请求体：`{opId, uid, capabilityId, kind, value}`。
   - **服务端异步收口承诺**：Rodak 服务端不得在 HTTP 请求内同步长等慢速第三方云端响应；若底层执行超过约 `2 s` 仍未落定，服务端立即返回 `outcome: "accepted"`，待最终完成后通过 `home/changed` 通知设备刷新。
   - 响应体返回 `{outcome: "applied" | "accepted" | "offline" | "reauth_required" | "rejected", homeRevision, device}`，其中 `device` 直接携带更新后的单设备详情对象，使设备端就地更新详情缓存而无需追加一次 `GET`。

### 4. 6 类能力原语与分级幂等语义

| 原语 `kind` | 典型场景 | 小屏渲染控件 | 写入与对账语义 |
| --- | --- | --- | --- |
| `toggle` | 电源、插座、童锁 | 列表右侧 `56×40` 快捷热区开关；详情页整行开关卡 | 发送目标布尔值 `true/false`（禁止发 `toggle` 取反语义）+ `opId`，后写者胜 |
| `range` | 亮度(`%`)、色温(`K`)、音量(`%`)、目标温度(`°C`)、窗帘开合度(`%`) | 带扩展触控区滑杆 + 两侧 `-/+` 单步微调按钮 | 拖动仅本地预览，绑定 `(uid, capabilityId)`，**仅在 `LV_EVENT_RELEASED` 或点按步进时提交绝对数值** |
| `enum` | 空调模式、风速档位、窗帘开/停/关 | `<= 4` 项用分段胶囊；`> 4` 项弹出单选面板 | 点选非当前项时提交目标枚举键 |
| `color_rgb` | 板载彩灯、RGB 氛围灯 | 6 色预设色板 | 点选色块提交 `{r, g, b}` |
| `action` | 喂食器「立即出粮」、猫砂盆「立即清理」 | 动作按钮（支持 `confirmRequired: true`） | **强制 7 天绑定级 `opId` 幂等账本**；`confirmRequired` 必须经全屏二次确认；结果未明时进入「待核对」，仅允许用户手动以原 `opId` 重试，严禁后台自动重发 |
| `metric` | 温度、湿度、电量、余粮、滤芯余量 | 双列紧凑只读指标卡 | 纯只读；未知原语一律降级为此类或显示设备级 `summary` |

- **摒弃整机 `expectedRevision` 乐观锁**：桌面端调色温与设备端调亮度互不冲突。状态覆写类（`toggle` / `range` / `enum` / `color_rgb`）不携带 `expectedRevision`，同一能力上后写者胜，`opId` 仅用于网络重传去重与本地在途状态对账；一次性动作 `action` 依靠服务端 `opId` 幂等账本保证最多执行一次。
- **跨 BigSmart 设备首期能力范围**：家庭内**其他** BigSmart 设备仅投影在线/电量/温湿度 `metric`、板载彩灯（`toggle` + `range` + `color_rgb`）与扬声器音量（`range`），不暴露语音播报与音视频流。

### 5. 零常驻内部 SRAM 碎片的 PSRAM Slab 与定长视图边界

针对 `CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL=512`，从存储到 UI 读取全链路杜绝 `<= 512 B` 的默认堆分配：

1. **PSRAM 预分配 Slab 存储**：`HomeDeviceModel` 在初始化时通过 `heap_caps_malloc(..., MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)` 分配两块固定大小的 PSRAM Slab（活跃块 + 解析暂存块，每块含 16 个房间槽、64 个设备摘要槽、4 个单设备详情 LRU 槽及紧凑字符串池，单块约 `24 KiB`）。常驻模型内禁止持有默认分配器的 `std::string` 或 `std::vector`。
2. **解析与原子交换**：Worker 线程在暂存块内完成 JSON 写入，随后在服务互斥锁内校验 `binding_epoch` 并与活跃块指针交换（或按修订号合并详情槽），递增 `view_revision`。
3. **无堆分配跨线程读取**：`HomeDeviceService` 向 `SmartApp` 暴露按页/按筛选读取接口，调用方传入栈上或 App 自身 PSRAM 缓冲区中的**定长 POD 结构体**（如 `char uid[40]`、`char name[49]`、`char summary[65]`），锁内完成 `memcpy` 后立即释放锁。**严禁跨 Service 边界按值返回含 `std::string` 的结构体**，防止每次 UI 刷新在 LVGL 线程产生内部 SRAM 小块分配。
4. **单调修订号与在途覆盖表**：
   - 列表快照、单设备详情与动作响应三处数据合并到同一 `uid` 时，仅当 `incoming.revision > cached.revision` 时更新；若 `homeRevision` 回退（如服务端重建），清空全部详情 LRU 并重新全量同步；列表中消失或 `revision` 变化的 `uid` 自动失效其 LRU 槽。
   - 在途写操作保存在独立的定长 `PendingOp` 表中，不直接篡改底层快照槽；UI 读取时动态叠加 `PendingOp` 的乐观值。若同一 `(uid, capabilityId)` 在途请求后面还排有更新的合并值，前序响应返回时不回滚最新乐观值。
5. **超限确定性截断**：当家庭设备超过 64 台、房间超过 16 个或字符串池写满时，按服务端排序保留前序记录并置 `truncated = true`（UI 底部提示 `"更多设备请在电脑端查看"`），不因单条超长名称拒绝整包；仅 JSON 语法/类型错误或嵌套超深才拒绝整包。

### 6. 共享 `CloudSyncWorker`、双级 BusyGate 与防饿死调度

为实现**零新增内部 SRAM 任务栈**，将现有 `InboxService` 的 `inbox_sync`（`7 KiB` 内部栈）重构为共享 `CloudSyncWorker`，统一调度 `HomeDeviceService` 与 `InboxService`：

1. **新增两类 `ResourceConsumer`（`components/rodakos_core/phone_os/resource_arbiter.h`）**：
   - `kHomeSync`（后台列表同步）：与 `kInboxSync` 相同，让行于 `kForegroundResources | kAppearanceUpdate`。
   - `kHomeInteractive`（前台控制动作与当前详情页拉取）：仅让行于真正争抢内部 DMA / TLS 堆的占用者，即 `kOtaUpdate | kVoiceTransport | kVoiceRecorder | kRemoteCameraStream`；**不让行于 `kAppearanceUpdate`、`kRemoteDisplayStream` 或空闲唤醒监听态 `kVoiceFocus`**。两者均不被 `AppearanceService` 反向读取，保持单向无环。
2. **按类别独立过门禁与老化防饿死**：
   - 优先级顺序：`kHomeInteractive`（动作） > `kHomeInteractive`（当前打开的详情拉取） > `kHomeSync`（脏标志位） > `kInboxSync`（Inbox 动作） > `kInboxSync`（Inbox 脏标志位）。
   - Worker 每轮扫描并选取「**当前自身 `ResourceConsumer` 门禁放行的最高优先级项**」执行，避免队首被门禁拦截时整轮空转。
   - **防饿死老化**：高优先级连续出队 `4` 次后，若低优先级（Inbox）有就绪且门禁放行的工作，强制让渡 `1` 次执行机会。
   - **前台忙时快速失败**：当 `kHomeInteractive` 被自身门禁拦截（如正在 OTA 或实时语音通话中），入队或出队时**立即失败并返回 `busy`**（UI 弹 Toast `"语音或系统升级占用中，请稍后再试"`），绝不静默留队延迟十余秒后再突然开关物理电器。
3. **合并、过期（TTL）与墙钟截止时间**：
   - 排队中的状态覆写按 `(uid, capabilityId)` 就地合并为最新目标值；排队超过 `10 s` 仍未发出的状态覆写自动丢弃并回滚乐观值。
   - `action` 原语不合并（同设备同动作在途时拒绝重复入队），排队超过 `5 s` 仍未发出则自动丢弃并提示 `"设备忙，未执行"`。
   - 详情拉取按 `uid` 去重；出队时若用户已离开该 `uid` 详情页则直接丢弃。
   - HTTP 读循环强制检查**单次尝试墙钟截止时间**（而非仅依赖单次 `recv` 的 `timeout_ms`）：交互与详情请求 `3500 ms`、后台家庭同步 `6000 ms`、Inbox 同步 `8000 ms`，超时主动关闭连接。

### 7. 本机去重、屏幕同传遮罩与远控写拦截

1. **本机去重与离线降级**：
   - 快照中匹配 `isSelf: true` 或 `deviceKey == config.mqtt_device_key` 的条目识别为本机：保留服务端下发的房间归属与设备名称，但实时状态（含 `lights_->HasOverlay()` 语音状态灯占用提示）直接读取本地 `LightService` / `AudioOutputService`，写操作直调本地服务（`0 ms` 生效，不被尚未上报的旧云端 Shadow 倒灌覆盖），且不再额外渲染重复的「板载彩灯」卡片。
   - 当未进入远端家庭模式（未绑定、非 Pin 模式或 `homeTrusted: false`）时，沿用现有逻辑：1 个本机灯直入单灯控制页，多灯进总览页。远端与单机视图模式仅在下次进入 `SmartApp` 时切换，不在用户停留页面期间跳变。
2. **屏幕同传隐私遮罩（`IsScreenShareActive()`）**：
   - 与 `MessagesApp` 一致，屏幕同传激活期间整页切换为脱敏遮罩（隐藏家庭名、房间名与设备名），防止屏幕画面外发时泄露家庭空间隐私。
3. **远程控制写拦截（`IsRemoteControlActive()`）**：
   - 由于 `InputRouter` 合并了远控指针，门禁设在 `HomeDeviceService` 提交入口而非 UI 回调：**在入队时与 Worker 实际发送前各检查一次 `IsRemoteControlActive()`**；一旦远控激活，拒绝全部远端家庭设备的写操作与 `action`（桌面端本身具备完整「我的家」控制面，无需经小屏远控绕行），并立即关闭任何已打开的二次确认弹窗。

### 8. `320×240` LVGL 交互、对象池与字形安全

- **三段式布局**：`40 px` 顶栏（标题 + 同步状态 + 刷新键）+ `28 px` 横向房间胶囊栏（`全部` / `本机` / 各房间 / `未分配`，禁止横向滚动冒泡）+ `172 px` 列表区。
- **固定行对象池与安全刷新**：列表采用约 `8` 行的固定 LVGL 对象池按 `uid` 绑定复用，严禁每次刷新 `lv_obj_clean` 重建全量设备行。按 `view_revision` 驱动刷新；**当手指按下、滑杆拖动、列表滚动或二次确认弹窗打开时延后结构刷新**，防止 GT911 缓存轮询的释放事件落到已销毁对象上。
- **防误触细节**：列表右侧快捷开关仅响应 `LV_EVENT_CLICKED` 且在 `lv_indev_get_scroll_obj() != nullptr` 时丢弃；滑杆释放后 `300 ms` 内抑制同区域点击穿透；二次确认弹窗在 `OnPause`、`OnThemeChanged`、换绑、设备消失或远控开启时强制关闭。
- **返回键与主题重建**：`OnBackRequested` 顺序为「关闭确认弹窗 → 取消拖动 → 详情页返回列表并恢复房间筛选与滚动位置 → 列表页返回 `false` 退出应用」；`OnThemeChanged` 从 `SmartApp` 成员恢复当前房间筛选、选中 `uid` 与滚动偏移。
- **字形清洗与图标增补**：服务端按 UTF-8 码点截断名称，固件端二次兜底并通过 `lv_font_get_glyph_dsc` 将缺字及 Emoji 替换为安全占位符；在 `rodakos_modules/rodakos_fonts/icons.json` 增补插座、空调/温控、水/加湿、宠物、传感器、窗帘等 20 px Ionicons 图标（预计 Flash 增量 `< 6 KiB`）。

## 实施阶段与验证门禁

| 阶段 | 范围 | 核心交付 | 必过验证门禁 |
| --- | --- | --- | --- |
| **Phase 0：契约与 Schema** | `rodakos` (`contracts/`, `docs/`) | 新增 AIoT 契约 §7.7（草案）、`home-changed` / `home-snapshot` / `home-device-detail` / `home-action` JSON Schema，将 `home_prefix` 标为保留 | Python 契约 Schema 正反例校验与 `site` 协议测试通过 |
| **Phase 1：服务端设备聚合** | 服务端 | 「我的家」原生设备与第三方接入设备统一投影、慢动作 `2 s` 转 `accepted`、7 天 `opId` 幂等账本、Pin + `homeTrusted` 强制鉴权、`home_prefix` ACL 收紧 | 服务端单元与集成测试（覆盖本机标识、离线、第三方重登提示、并发写与幂等重放） |
| **Phase 2：系统服务与调度底座** | `rodakos` (`components/rodakos_core/phone_os/`, `components/rodakos_cloud/phone_os/`) | `ResourceArbiter` 新增两类消费者、`MqttDispatchTable` 扩至 4 槽、抽离共享 `CloudSyncWorker`、实现 `HomeDeviceModel`（PSRAM Slab）与 `HomeDeviceService` | 新增计划宿主套件 `home_device_service`（Debug + ASan/UBSan + 泄漏检测），回归 `tests/resource_arbiter`、`tests/mqtt_dispatch`、`tests/messages_ui` |
| **Phase 3A：列表与基础原语 UI** | `rodakos` (`rodakos_modules/rodakos_apps/apps/smart/`, `rodakos_modules/rodakos_fonts/`) | 品类图标增补、房间筛选、行对象池、`metric` + `toggle`、本机合并与离线/单灯降级、同传遮罩与远控门禁 | 扩展 `tests/smart_ui` 截图与交互回归，ESP-IDF 6.0.2 构建通过 |
| **Phase 3B：连续与枚举原语 UI** | `rodakos` (`rodakos_modules/rodakos_apps/apps/smart/`) | 详情页按需拉取与 4 槽 LRU、`range`（滑杆 + 步进）、`enum`、`color_rgb` 控件及在途乐观覆盖 | `tests/smart_ui` 覆盖拖动中外部刷新、并发合并与超时回滚 |
| **Phase 3C：动作原语与实机门禁** | 设备与服务端联调 | `action` 原语 + 全屏二次确认弹窗 + 「待核对」手动重试；BigSmart 实机全链路联调 | 实机验证列表/控制/断网恢复，且在 Camera 启停、语音多轮及连续 50 次家庭同步前后核验 `internal_largest >= 8,192 B` |
