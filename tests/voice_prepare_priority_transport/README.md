# PrepareInteraction 的任务自身优先级接线测试

本目标编译完整生产 `realtime_voice_transport.cc`、真实 Cloud TU 和真实 TEST observer。
复用 `server_trust` 的 HTTP、Settings/NVS fixture；FreeRTOS mutex/event 使用同步 host
替身，WSS、线程创建和物理 heap/stack 接口是 fail-fast 哨兵，不建立网络模型。

9 个用例覆盖 Start/take 失败、取得锁后的两类提前取消、fresh 成功及重复调用、Cloud
未配置/TLS-open 失败、无 voice 配置及 Cloud 返回后的取消。链接器 wrap **真实**
`PrepareVoiceConfig` 并调用原实现，精确核验每次调用为 0 或 1，避免只数 HTTP 时漏掉
fresh 重复调用。priority getter 只接受 `nullptr`、禁止 observer 锁内查询，并记录当前
open mutex 持有状态：完整四点为 `false/true/true/false`。通过真实 observer 快照验证
阶段、次数与终点；OFF 完整 transport 对象另外检查 observer 符号/引用缺席。
该 OFF 对象禁用 sanitizer 注册信息，检查字符串前去掉 DWARF，避免测试目录名误判。

## 入站分片帧重组

同一可执行文件还编译生产 `realtime_voice_frame_assembler.cc`。纯单元用例覆盖单帧 FIN、
SDK 分块 offset、多 continuation、控制帧（`op_code >= 0x08`）交错、断续/重复/回退 offset、
帧中途重启的 continuation、分块声明的帧长不一致、`INT_MAX`/`INT_MIN` 极限 int（原有带符号
加法在 UBSan 下溢出）、文本与音频各自 64 KiB 边界与多一字节，以及 reset 后不串帧；首个分块
按 FIN 帧总长尝试一次预留，完成帧 `std::move` 交付，不复制整帧。该预留只是可失败的优化：失败时
回落到以本消息剩余上限为界的分块增长，增长再失败则丢弃整条消息，异常不越过 SDK 回调。

socket 模式把 WSS 哨兵换成单线程同步模型：连接与 `session.ready` 在 transport 自身的事件等待
里分发，默认清理任务创建失败而走内联回退。真实 transport 用例覆盖分块与跨 continuation 的
`session.ready`、64 KiB 控制文本与音频边界、断开/错误/重连清空且释放部分缓冲、被抢占的旧代
分块不串入新代消息，以及另一线程持续推送分片时反复重连（TSan）。定点分配失败用例经真实事件回调
注入：4096/60000 首块的整帧预留失败后仍逐块组装并只交付一次；禁止 32 KiB 以上分配时，FIN 帧与
continuation 的后续追加失败都丢弃整条消息、不残缺投递、不串接，小消息与内存恢复后的整帧照常组装。
该并发重连用例仅在测试里串行化
cJSON 的进程级解析错误静态量；设备上同一 transport 只有一个 WebSocket 任务。

## voice_ws_gc 生命周期与 LwIP 线程信号量

socket 模式可选 `Worker::kThread`：`xTaskCreateWithCaps` 把 `voice_ws_gc` 跑在带任务身份的 host
线程上，`vTaskSuspend(nullptr)` 阻塞到被删除，`vTaskDeleteWithCaps` 只接受已挂起且未删过的
worker 并 join（对齐 IDF 先确认任务离核再释放栈），worker 自调 `vTaskDelay` 或自删直接判失败。
`fakes/lwip/api.h` 按 IDF 6.0.2 `lwipopts.h`/`sys_arch.c` 建模：`esp_websocket_client_stop()` 在
调用任务上走可分配的 GET 注册信号量，FREE 只释放本任务已注册的那一份并清空、不分配；删除时仍
残留的信号量按 TLS 删除回调计数。

10 个用例覆盖：异步完成后外部删除且 worker 本线程释放一次、早于 finished 发布与挂起；无注册
时不分配不释放；建任务失败由 waiter 内联回退且不触及其 TLS；运行中/内联回退各两个并发 waiter
只删一次、只清理一次；析构等待运行中 worker 与删除已挂起 worker；worker 内自调
`WaitForAudioChannelClosed()` 立即返回；释放时刻 waiter 仍观察到未完成；16 轮开关全部回收。
源码变异负控（无释放、延后到 finished 之后、移入共用 `CleanupDetachedClient()`、去掉自等保护、
waiter 不认领句柄）均被上述用例判失败。

## 3 把信号量与叶子锁

transport 只创建 3 把信号量，创建序固定为 `mutex_`、`client_mutex_`、`open_mutex_`（替身按序号识别）；
入站重组缓冲与其所属代改由叶子锁 `mutex_` 保护。锁序为 `open_mutex_` → `client_mutex_` →
SDK `client->lock` → 事件循环 → `mutex_`：`mutex_` 下不调用任何 SDK 接口、事件等待或入站回调。
替身为每个客户端建一把递归 SDK 锁，事件分发全程持有；`FailNextSend()` 让下一次 `send_*` 按
esp_websocket_client 1.8.0（未开 `CONFIG_ESP_WS_CLIENT_SEPARATE_TX_LOCK`）在持该锁时同步分发
ERROR 与 DISCONNECTED。`before_frame_lock` 在 DATA 分发内第 2 次取 `mutex_`（`HandleDataFrame`
的独立获取）之前执行一次，执行期间释放 SDK 锁，模拟另一任务抢占。

新增用例覆盖：恰好 3 把信号量且全部删除；入站输出态只取自 `session_gate_`（不再有镜像字段）；
`SendAudio` 每连接从 1 编号 RAV1；`SendText`/`SendAudio` 写失败在发送者持 `client_mutex_` 与 SDK 锁
时分发 ERROR/DISCONNECTED、只报一次且无死锁；SDK 回调线程与发送线程并发时锁序一致（TSan）。
`transport_state_test.cc` 单测 header-only 的 `realtime_voice_transport_state.h`：清理态各字段、
出站序号到 `UINT32_MAX` 拒绝回绕、RAV1 头编码、`playbackEpoch` 解析、握手头、由配置生成描述符与
`session.ready` 解析的全部拒绝分支。

在 WSL 使用 CMake/Ninja 配置本目录并运行本目标的两个 CTest。可使用常规
`-fsanitize=address,undefined -fno-omit-frame-pointer` 与 leak 检查；不运行旧矩阵。

这里证明 host 替身下的实际接线/返回顺序，不证明目标 FreeRTOS PI、锁等待时长、TLS、
调度、物理资源或目标栈余量。OFF 对象检查也不替代最终固件 ELF/链接/布局审查。
