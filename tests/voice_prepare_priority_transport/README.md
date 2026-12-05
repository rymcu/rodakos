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
里分发，清理任务创建失败而走内联回退。真实 transport 用例覆盖分块与跨 continuation 的
`session.ready`、64 KiB 控制文本与音频边界、断开/错误/重连清空且释放部分缓冲、被抢占的旧代
分块不串入新代消息，以及另一线程持续推送分片时反复重连（TSan）。定点分配失败用例经真实事件回调
注入：4096/60000 首块的整帧预留失败后仍逐块组装并只交付一次；禁止 32 KiB 以上分配时，FIN 帧与
continuation 的后续追加失败都丢弃整条消息、不残缺投递、不串接，小消息与内存恢复后的整帧照常组装。
该并发重连用例仅在测试里串行化
cJSON 的进程级解析错误静态量；设备上同一 transport 只有一个 WebSocket 任务。

在 WSL 使用 CMake/Ninja 配置本目录并运行本目标的两个 CTest。可使用常规
`-fsanitize=address,undefined -fno-omit-frame-pointer` 与 leak 检查；不运行旧矩阵。

这里证明 host 替身下的实际接线/返回顺序，不证明目标 FreeRTOS PI、锁等待时长、TLS、
调度、物理资源或目标栈余量。OFF 对象检查也不替代最终固件 ELF/链接/布局审查。
