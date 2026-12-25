# 语音任务回收合同与分层验证

> 语言：**简体中文** | [English](en/voice-task-retirement.md)

更新：2026-10-09。031 将语音助手 I/O、前端采集与唤醒监管线程这三个 `WithCaps` 任务接入 [030 共享回收器](task-retirement.md)。032 保持这三条服务与回收器源码不变，新增测试专用 USB `voice_cycle` 诊断命令，分别验证宿主软件、测试包与常规 OFF 包。独立复审确认了测试镜像下 1 次空闲（idle）与 3 次聆听（Listening）的有限任务退出与恢复观察；随后刷回常规 OFF 包，完成受保护刷写、Recovery/main/OTA/桌面启动及一次会话停止与重武装（stop/rearm）；完整硬件资源与量产门禁仍保持开放。

031 源码提交：[`7ad01b7452102fd1a6a2f64d4102ae42031509b2`](https://github.com/rymcu/rodakos/commit/7ad01b7452102fd1a6a2f64d4102ae42031509b2)。

032 源码提交：[`514ebb8c47b0409e4bc1ac6dff95e57af6cc615e`](https://github.com/rymcu/rodakos/commit/514ebb8c47b0409e4bc1ac6dff95e57af6cc615e)。测试包 `20261008-080207` 与常规 OFF 包 `20261008-081054` 共享同一源码树，具备不同的主镜像/ELF 与构建开关。制品、刷写与硬件结果见 [032 准备度记录](ota-release-readiness.md#2026-10-08-voice-lifecycle-diagnostic-and-restoration-032)。030 的五条视频路径、7 条关联停止、359 B 同启动周期内部 RAM 最低值与 `NO_GO` 结论保持原记录，不混写为 032 的资源观测。

033 源码 `78917fae1b9acb02010cef026facefc96a008c5c` 在保留外部回收机制的基础上修正模型清理、AFE 取消分类并缩减凭据刷新栈帧。033 结束时已恢复常规 OFF 包 `20261008-092316`，有限任务/自然刷新与常规 stop/rearm 已归档复审，见 [033 证据](ota-release-readiness.md#2026-10-08-voice-health-and-credential-refresh-033)。

034 实现了完整 AFE 输出帧门控、预热/停滞诊断、有界自动恢复与阶段快照，宿主软件与 TEST `112651` 制品均通过独立复审；TEST 下 1 轮空闲、3 轮聆听及第 3 场会话内的自然 TTL 600 秒刷新均已闭合；常规 OFF 包 `20261008-113338` 已恢复并完成独立冷启动与 stop/rearm。TEST 第 15 代仍有一次运行期停滞（running stall）待定位。033 及更早记录保持原结论，资源与量产 `NO_GO` 不变。

040 完成了 TEST 固件四点准备阶段优先级观察与一次真实 USB 唤醒取证，随后恢复常规 OFF 包。实测记录为 `prepare_begin → open_acquired → cloud_returned → open_released`，四点有效优先级均为 4、`flags=0`、同一任务句柄，串口零丢行完整采集。该观察仅覆盖四个时间端点，不证明整个等待区间内的优先级继承、锁归属、CPU 占用或停滞根因；根因保持 **INCONCLUSIVE**，资源与量产保持 **NO_GO**。

040 恢复常规 OFF 包后，又依次完成了四组有界合成语音硬件观察：

- **六轮同会话合成语音观察**：设备端单一会话、6 次 `input.start`、5 次追问与 6 组非零播放统计全部闭合；服务端 VAD 分段在末尾额外留下一段短 `listen-stop` 片段，完整记录见 [OTA 准备度的六轮记录](ota-release-readiness.md#2026-10-09-六轮同-session-合成语音观察)。
- **延迟追问与 30 秒静默超时观察**：静默 28 秒后注入音频成功进入第二轮回复，随后静默超时、停止、清理与唤醒重武装全部闭合（合成输入，不覆盖音乐续播、录音机抢占、AEC/打断或长稳），记录见 [OTA 准备度的追问记录](ota-release-readiness.md#2026-10-09-follow-up-silence-与超时观察)。
- **播放期间恢复实体麦克风的有界观察**：未出现误打断或传输/运行时故障，播放结束后停止、清理与重武装均闭合（不替代真人声学验收），记录见 [OTA 准备度的麦克风记录](ota-release-readiness.md#2026-10-09-播放期间恢复实体麦克风的有界观察)。
- **合成打断与播放中断观察**：播放期触发 `playback.abort(vad_detected)`，AFE VAD 确认、`vad:end`、停止、清理与重武装均闭合（不覆盖真人声学场景），记录见 [OTA 准备度的打断记录](ota-release-readiness.md#2026-10-09-合成-barge-in-与播放中断观察)。

057 源码 `7400ed5` 将常驻 `voice_wake` 监管线程的 PSRAM 栈由 4,096 B 提高到 6,144 B，健康日志同步输出配置容量与历史最低栈余量（包 `20261009-231940` 启动样本为 4,736 B，Camera → 桌面返回后为 4,432 B，同一窗口仍保留 8,192 B 最大连续内部/DMA 块；工具提交 `49e09f0` 固化了 4,096 B 余量门禁）。Wave 7 进一步将该栈提升至 8,192 B（`COM6` 实测冷启动余量 6,592 B、语音测试后 6,000 B）。该结果仅关闭有界监管线程栈门槛，不代表全部语音任务或任意并发场景的完整栈安全证明。

## 修复的退出边界

迁移前，三个语音任务函数先清空活动任务句柄，再调用 `vTaskDeleteWithCaps(nullptr)` 自删除。在 ESP-IDF 6.0.2 中，PSRAM 栈任务自删除仍需动态创建内部清理任务；低内存时可能因创建失败直接触发 `abort`。此外，清空业务句柄并不代表任务栈已释放，也不保证函数体内 C++ 局部对象已完成析构，导致 `CaptureTask` 中的 `std::vector<int16_t> afe_feed_buffer` 无法安全依赖自删除回收内存。

| 服务 | 受管回收任务 | 栈容量与调度配置 |
| --- | --- | --- |
| `VoiceAssistantService` | `assistant_io` | 49,152 B PSRAM，优先级 4，双核下绑 core 1（独立播放任务 `assistant_play` 为 6,144 B PSRAM、优先级 5、core 1） |
| `VoiceAudioFrontend` | `voice_frontend` | 8,192 B PSRAM，优先级 4，双核下绑 core 0 |
| `VoiceWakeService` | `voice_wake` | 8,192 B PSRAM，优先级 2，双核下绑 core 0（经 6,144 B 升级至 8,192 B，`COM6` 冷启余量 6,592 B / 语音后 6,000 B） |

当前代码树中，共享任务回收器位于 `components/rodakos_core/phone_os/task-retirement.h` 与 `components/rodakos_core/phone_os/task-retirement.cc`，上述三条语音服务位于 `rodakos_modules/rodakos_voice/phone_os/`，仅在 `RODAKOS_RELEASE_TESTS=ON` 下编译的诊断观察器与命令（`voice_lifecycle_diagnostic`、`voice_tick_observer`、`voice_feed_progress_observer`、`voice_prepare_priority_observer`）位于 `rodakos_modules/rodakos_release_diag/phone_os/`。

每个服务持有独立的回收所有者（owner）与最近一代票据（ticket）：创建任务前先预留槽位并保存票据，再经共享入口拉起任务并发布句柄；若创建失败则撤销新槽位并恢复上一张票据。业务句柄仅表达当前活动状态，保留票据不代表任务仍在运行。

停止路径在服务互斥锁内捕获精确票据，释放锁后再阻塞等待。共享任务入口确保业务函数体及全部局部对象析构返回后才置位 `finished`，随后由外部 `Stop` 调用者或常驻回收泵（Pump）从外部执行 ESP-IDF `vTaskDeleteWithCaps`。外部删除等待跨核运行态收敛后再销毁 TCB 与 PSRAM 栈，退出瞬间无需申请新记录，也不会创建临时清理任务。

常规 `Deinit` 保留重新 `Init` 的能力；仅对象析构函数执行 `Close → Deinit → Drain`，待名下所有历史代次全部回收后才销毁互斥锁与成员状态（严禁在常规 `Deinit` 中调用永久封口 owner 的 `Drain`）。任务在自身上下文中调用 `Stop` 时不等待自身，而在任务自身上下文中析构所属服务对象属于非法生命周期。

## 服务特有顺序

`VoiceAssistantService` 先停止录音输入、关闭传输层并等待音频通道关闭，随后汇合（Join）原代 `assistant_io` 任务；先关传输层可唤醒正阻塞在重连 `OpenAudioChannel` 上的 I/O 线程。并发 `Stop` 的早退分支同样等待已捕获的票据，清理与 `Deinit` 严格绑定各自操作代次，绝不追等随后新启动的会话（业务会话代次与任务回收代次分属两套独立编号）。

`VoiceAudioFrontend` 的常规 `Stop` / `StopListening` 仅切换录音或监听模式，常驻采集线程直到 `Deinit` 才退出。`CaptureTask` 通过正常函数返回使局部 `afe_feed_buffer` 自然析构；`Deinit` 必须等这次底层任务回收完毕后才卸载语音模型。等待通知回调结束仍在生命周期锁之外执行，允许回调安全重入 `Stop` 或 `Deinit`。

AFE 内部清理维持既有严格次序：先停止新 feed，等待正在执行的 feed 返回并让 fetch 继续排空，随后停止 fetch、从外部删除 `afe_fetch` 任务，最后销毁 AFE 实例（`afe_fetch` 原本即采用外部 `WithCaps` 删除，不在本次三条自删除迁移之列）。`wake_notify` 因回调可能访问 NVS 仍保持常规内部 SRAM 栈，不迁入 PSRAM。

`VoiceWakeService::SetEnabled(false)` 保留监管线程常驻，以便在唤醒关闭期间继续处理临时身份自然到期；仅 `Stop` / `Deinit` 请求监管线程退出。并发到达的 `Stop` / `Deinit` 可接管正在执行的禁用流程，在同一个停止代次（stop epoch）内完成清理并发布完成序号，外部等待者先汇合原票据再等待该停止代次。同一清理线程上的同步回调不自等待，且旧任务彻底退出前禁止被新的 `Start` 提前复活。

上述合同不承诺任意用户回调全路径可重入（`VoiceWakeService` 仍在普通互斥锁内调用部分运行时、时钟与状态读取接口，语音助手同线程递归 `Deinit` 亦不在支持范围内）。

## 软件证据

| 验证目标 | 已记录结果 | 主要边界 |
| --- | --- | --- |
| [语音助手真实服务](../tests/voice_volume_service/README.md) | Debug 24 项、ASan/UBSan/leak 24 项；6 个完整编译单元变异负控及冻结旧源码红例 | 覆盖 I/O 尾部窗口、并发停止、原代等待、`Deinit` 重启与代次替换；传输层与编解码器为宿主替身 |
| [音频前端真实服务](../tests/voice_audio_frontend_identity/README.md) | Debug 13 项、ASan/UBSan/leak 13 项；冻结旧源码与跳过 `vector` 析构两项负控 | 真实 `CaptureTask` 至少执行一次双通道 feed，拦截 `operator delete` 验证缓冲区在任务删除前释放，覆盖回调重入与锁顺序 |
| [唤醒监管真实服务](../tests/voice_wake_service/README.md) | Debug 35 项、ASan/UBSan/leak 35 项；冻结旧源码红例 | 覆盖 `Stop`/`Disable`/`Deinit` 合并、旧代等待、自身停止、创建失败回滚与身份到期 |
| [身份与唤醒集成](../tests/voice_identity_integration/README.md) | Debug 4 项、ASan/UBSan/leak 4 项 | MQTT/身份状态机驱动真实唤醒服务；音频硬件与 NVS 为替身 |
| [共享任务回收器](../tests/task_retirement/README.md) | Debug 14 项 CTest、ASan/UBSan/leak 13 项 CTest | 新增普通任务通知与外部删除宿主仿真 |
| 共享夹具兼容回归 | Camera 7 项、Display 1 项、Peer 1 项、MQTT 默认分支 5 项 CTest | 确认既有视频与 MQTT 回收套保持全绿 |

宿主测试直接编译完整生产编译单元（TU）与固定 ESP-IDF 6.0.2 的 `WithCaps` 调用链，仅替换底层调度器、核状态查询、内存分配与外设替身。宿主外部删除必须在 `join` 工作线程退出后才允许摘除并释放模拟 TCB 与栈；通知任务同样运行真实宿主线程。

前端负控在 AFE feed 阶段记录局部 `std::vector` 缓冲区真实地址，并通过链接器包装 C++ `delete` 跟踪释放时机：冻结到 `34c9e645` 的旧源码红例必须在真实 feed 后精确触发清理任务创建拒绝双标记与 `SIGABRT`（且未提前释放 `vector`）；跳过 `vector` 析构的变异体则必须精确触发“任务删除前缓冲区未释放”断言。

031 本地 ESP-IDF 6.0.2 主镜像构建体积为 **7,148,928 B**（SHA-256 `cd3942e01f201569534a0deab7ed0b86680ce1094894986fa0903dd832fd5c07`），仅作编译产物核验。

## 032 诊断与普通固件的边界

`RODAK_RELEASE_TEST_V1 voice_cycle <id>` 仅在 `RODAKOS_RELEASE_TESTS=ON` 时编译。单槽状态机维护 `accepting/pending/executing`，请求 ID 在单次启动周期内严格递增且仅在受理时消耗；复用现有内部栈主线程依次执行一次 `Wake.Deinit` 与一次恢复 `Wake.Start`，不新建工作线程，也不改动持久化的 `enabled` 偏好。`after` 快照仅检查三个任务名及免初始化的语音助手快照，不调用 `Wake.GetState`。

三任务完整验收要求：`before` 处于已启用、聆听中、非停止态，且 `assistant_io`、`voice_frontend`、`voice_wake` 三者均存活；`after` 三者全部缺席；恢复后 `assistant_io` 缺席、`voice_frontend` 与 `voice_wake` 重建、监听恢复且 `enabled` 前后一致。空闲或禁用态单独归类，不得冒充三任务同时回收验收。

[生命周期诊断宿主测试](../tests/voice_lifecycle_diagnostic/README.md) 共 14 项用例全部通过 Debug 与 ASan/UBSan/leak，并校验了 JSON 输出格式与常规 OFF 编译单元零诊断符号。常规 OFF 包最终 ELF、二进制与映射表中不含任何诊断钩子或故障注入标记。

真机矩阵请求 `3201`（idle）与 `3202–3204`（Listening）均采集到完整闭环记录，完成后至下一次发送前的连续串口接收跨度分别为 73.625、92.265、199.890 与 85.828 s（测试包期间记录到 4 条 MultiNet 清理错误、2 条 MQTT 分片、3 条 AFE 空读与 2 条 fetch 拒绝警告，`wake_notify` 历史最低栈余量采样为 508 B，因此不宣称资源余量充裕）。刷回常规 OFF 包后独立记录 151.125 s 冷启动接收跨度与一次合成静音会话（停止后观察 73.203 s、重武装后观察 72.656 s），详见 [032 准备度记录](ota-release-readiness.md#2026-10-08-voice-lifecycle-diagnostic-and-restoration-032)。

## 033 模型所有权、取消分类与栈边界

ESP-SR 2.2.2 的 `mn5q8_cn` 创建与销毁内部直接持有全局命令表，因此 `VoiceAudioFrontend` 移除了重复的外层分配/释放并在创建前拦截未审计模型（由真实 SDK 注册表宿主用例与静态库反汇编共同锁定，详见[前端身份测试说明](../tests/voice_audio_frontend_identity/README.md)）。

AFE `fetch` 返回后在互斥锁内复核当前模式、代次与 `stopping` 标志：属于当前活跃会话的失败保留告警并标记 PCM/AEC 不连续；属于已取消会话的返回不计入当前失败计数，但在既有 `feed` 尚未排空前继续拉取，仅在 `stopping` 置位后退出。有效帧向下游投递前保留二次代次校验。退出摘要将当前失败与取消排空分列展示，不掩盖 SDK 原始告警，也不放大 100 ms 参数（详见[五项真实编译单元用例与三类负控](../tests/voice_audio_frontend_identity/afe-lifecycle.md)）。

`RefreshAiot` 改为按阶段顺序收窄临时 NVS 键字符串生命周期，缩减应用层调用链栈帧，同时保留 TLS、代次门控与事务回滚；6,144 B 内部 `wake_notify` 栈配置保持不变，真机栈水位需按独立会话实测记录。

## 034 输出就绪与恢复边界

034 源码 `66ab25cd7d1b2af8aa0fa1de8d4012fbc3d51781` 按 ESP-SR 成功写入的输出字节累计可用额度（credit），凑满完整 1,024 B 帧后才发起当前 `fetch`，同时保留 100 ms 调度上限与停滞告警。单次瞬态异常后按保守下界自动恢复额度；仅当不确定库存累计达 4 帧、存在不确定库存时 `feed` 返回 0、或出现非零非法返回及额度溢出时，才在旧租约排空后重置环形缓冲与 VAD 状态，并递增代次隔离旧读取尾部。未写入原始缓冲的被拒读取单列为 `raw gap`，已保存原始帧仅丢弃 `feed` 尾部则计为 `AFE gap`；连续三次可观察重置均失败时才终止运行态。

35 项前端与 30/36 项助手/唤醒宿主用例、TEST 与常规双包以及有限真机窗口均完成独立复审，详见 [034 证据](ota-release-readiness.md#2026-10-08-afe-output-readiness-and-voice-recovery-034)。

## 035 AFE 停滞观测边界

035 源码 `b5c17a9e5d35e07714b8f3b07e9160be0a319512` 在常规与 TEST 构建中共用同一个 64 B 诊断对象：`CaptureTask` 单写者经独立 `portMUX` 自旋锁发布 56 B 状态元组，计时器读取放在临界区外，临界区内仅执行定长字段拷贝，不含 SDK 调用、业务互斥锁、日志输出或动态分配。SDK 返回状态在重新获取前端互斥锁前发布，从而区分原始采集、准入准备、SDK API 调用边界与返回后取锁等待。

同一代次与播报代次内的缺口（gap）保留首次告警的 `gap_id` 与累计次数；仅成功拉取完整有效帧才记为 `recovered`，取消与重置分别独立闭合；打印时先在锁内拷贝冻结元组，出锁后再输出日志。完整编译单元 49 项 Debug 与 49 项 ASan/UBSan/leak 用例及 14 个精确负控全部通过（见[域测试合同](../tests/voice_audio_frontend_identity/README.md#035-afe-阶段与输出等待观测)）。TEST 包 4 个运行期缺口与常规 OFF 包 1 个预热缺口均自动恢复完整输出，详见 [035 证据](ota-release-readiness.md#2026-10-08-afe-stall-observability-035)。

## 036 TEST 调度与 Cache 观察边界

独立模块 `voice_tick_observer` 仅在 `RODAKOS_RELEASE_TESTS=ON` 下编译，占用内部 DRAM 共 320 B（双核各 128 B 加控制块 64 B），不改变 `VoiceAudioFrontend` 640 B 对象布局，也不新增任务。每代固定观察窗口为 20 秒（轮次推进、重同步与代次切换均不续期）。ISR 采用单次非阻塞 `try-lock` 更新采样，摘要保留真实相邻 ISR 入口间隔、查询时间包络、异常计数与未覆盖首尾区间，绝不把 tick 次数简单乘以 10 ms 冒充精确时长。常规 OFF 制品经静态核验确认零观察器符号残留。

完整 OFF AFE 49 项与独立观察器 11 组用例均通过 Debug 与 ASan/UBSan/leak（含 18 个精确负控），详见 [tick 观察器测试说明](../tests/voice_tick_observer/README.md) 与 [036 证据](ota-release-readiness.md#2026-10-08-bounded-tick-and-cache-observation-036)。

## 037 TEST 逐 Feed 身份与进度观察边界

`voice_feed_progress_observer` 同样仅在 `RODAKOS_RELEASE_TESTS=ON` 下编译（占用 144 B 静态存储，与 tick 观察器合计 464 B）。`CaptureTask` 在调用 SDK `feed` 前挂载（arm）槽位，在返回后、等待业务互斥锁前关闭（close）槽位，以完整的 `generation / epoch / feed_seq / ticket / opaque_owner` 五元组锁定当前槽位；`Fetch` 仅在当前 `api_boundary` 域关联该槽位，绝不混用读取序号。每代固定 20 秒截止窗口，`open` 与 `complete` 共享 8 条日志配额，`flow_stop` 单独输出汇总并在外部回收 `CaptureTask` 之前先行退役当前代次。

`strict_counts_known` 仅表示被接受的查询端点落在 API 入口至返回时间包络之内，不据此反推 Ready/Blocked 队列状态、连续运行或 SDK 内部指令进度。宿主验证按 49 项完整 OFF、23 组观察器模块与 7 项真实 TEST 前端分层执行（含 30 个负控），双包闭合硬件复审后已恢复常规包 `20261008-202609`。

## 038 TEST 快照先于日志

038 源码 `6c807b87d164c38794b48a97b1632c8c1788ee4c` 仅调整 TEST 观察快照冻结次序：在输出首条关联告警日志前、释放业务互斥锁后先行冻结 tick 与未完成 feed 快照，避免日志格式化与串口输出本身的耗时污染观察窗口。常规 OFF 代码路径完全未动。13 项完整 TEST 与 49 项 OFF 用例全部通过 Debug 与 ASan/UBSan/leak（含 6 个旧次序负控），详见 [038 证据](ota-release-readiness.md#2026-10-08-snapshot-before-log-software-correction-038)。

## 039 PC-status 消息流对照

039 在同一启动周期的常规 OFF 包 `20261008-202609`（源码 `d852d9fdb6b16a0a34a49eb7555ddd5a9b944396`）上执行了一次 `normal → quiet → normal` 三段对照：静默段在 110.10 s 内100% 抑制了 36 次桌面端状态发布（转发 0 次），但三段窗口内仍各出现两次自动恢复的 AFE 缺口，证明该桌面状态消息流并非触发缺口的必要条件（其余 MQTT/TLS、串口日志与优先级继承候选仍待继续排查）。16 条测试命令全部收到成功回执，原绑定与凭据保持完好，详见 [039 证据](ota-release-readiness.md#2026-10-09-pc-status-causal-comparison-039)。

## 040 准备阶段自身优先级观察

040（提交 `d2de3d3392d2f7f21e355911746dbf49bb2f27fb`）在 TEST 固件中新增单槽 200 B DRAM 观察器，仅在当前调用任务的四个时间端点（`prepare_begin`、`open_acquired`、`cloud_returned`、`open_released`）查询自身有效优先级，完成后经 `RODAK_RELEASE_TEST_V1 voice_prepare_take` 读取并消费；常规 OFF 固件不编译该模块。

observer、diagnostic 与真实传输层三组宿主测试均通过 Debug 与 ASan/UBSan/leak（覆盖 9 条返回路径与锁持有布尔序列 `false/true/true/false`）。TEST 包 `20261009-014715` 经官方验包与不可变 Recovery 校验后增量刷入 `otadata` 与 `ota_0`，在设备 `44:1b:f6:c3:b4:30` 上完成一次真实 USB 唤醒并完整取回四点记录（`scope=1`、同一任务句柄、优先级 `4/4/4/4`、`flags=0`、串口原始输出 16,608 B 零丢行；当次 WSS 因目标内存不足未建连，不能据此推断是否发生过优先级继承），随后已恢复常规 OFF 包 `20261009-014905`。

## 仍未关闭的门禁

上述分层验证不宣称实体麦克风输入或全部硬件资源已 100% 归还，也不宣称净内存节省、任意 OOM 恢复、DMA/IRQ/禁 Cache 安全、音频/SD/TLS 重负载并发、远场声学识别率或长时浸泡已全部通过。外部任务回收需要等待业务循环返回与跨核状态收敛，不提供硬实时完成上限。

整机资源与量产放行继续保持 **NO_GO**：039 排除了单一桌面状态流作为必要条件，038 快照顺序修正保持软件证据定位，034–037 的缺口自动恢复与端点观察边界按原记录保留，031 语音回收软件记录与 [030 已部署视频任务回收证据](task-retirement.md#030-制品与有限设备证据)继续分开归档。
