# Display Control ACK 服务验证

此目标直接编译完整生产 `main/phone_os/webrtc_display_service.cc` 与 `webrtc_camera_service.cc`，使用生产 ACK tracker、
`components/esp_peer/include` 头文件与托管 cJSON。没有复制或重写 sender，也没有提取函数。
配置时生成的 `production-sources.json` 记录服务源码、服务头与 tracker 的 SHA-256；源码变化
会触发 CMake 重新配置。`peer-config-sources.json` 另记录 Camera 源码、共享配置/资源观察器及
真实 `esp_peer` ABI 头文件。测试不会修改生产文件。

既有 45 项 ACK、计时、首帧与 lease 用例覆盖：正常 ACK 的真实 JSON、peer 与 stream ID；显式和默认拒绝原因；Stop/Start
期间的旧 reply、旧排队结果和已经 `Take()` 的旧批次；新实例复用序号；等待发送锁时失效；
已通过最终检查的发送与 Stop 并发；五种终止状态和通道关闭；解析/序号拒绝；临时发送压力的
FIFO 重试、1 秒 / 50 次耗尽与致命错误终止、32 项队列溢出及分配失败；不完整 JSON 不发送、
队首 reason 拷贝失败保留预算；压力下生产 peer loop 继续泵浦并暂停 JPEG；六个启动资源失败
入口；服务析构后保留 reply 的弱引用失效。

020 新增的 7 项回归通过实际占用 service mutex / peer API mutex、模拟 SDK 与发送耗时，
验证锁等待与执行耗时分离；从真实 `OnPeerData` 入口捕获时间并绑定已解析的 seq；运行生产
peer task 测量 start-to-start gap；验证 JPEG 内嵌泵浦、ACK 阶段与实例替换隔离。诊断使用
16 项固定缓冲，正常 move 不逐条记录，溢出只累计丢弃数，批次快照在禁止 C++ 分配时仍可输出。

`peer timing` / `peer phases` 每 5 秒汇总，慢事件也按 5 秒限频；停止前额外输出最终窗口。
`control timing` 的时间是设备阶段捕获值，不是延后输出时刻，也不是网络数据包到达时刻。
JPEG 内含 SDK / ACK 阶段，不能将它们相加。输出发生在 service / peer API 锁外，但仍占用
peer task；`prior_log_us` 给出上一批诊断输出的实测耗时，下一轮 gap 可能包含这部分开销。
这些测试不证明原设备延迟的根因，也不替代设备计时和屏幕验收。

027 增加 10 项完整 TU 回归，总计 55 项。`esp_peer_open` fake 在实际调用处依据真实
`esp_peer_default_cfg_t` 复制 `extra_cfg`，分别确认 Camera/Display 显式设置 32、extra_size
匹配真实头，以及原 50 ms、400 KiB 双缓存、不开 IPv6/TCP 和原连接选项保持。覆盖 open
NO_MEM、new_connection/task/JPEG 失败的资源清理与后续重试、原生命周期的同步 close
callback 与重启、SDP 内候选及 34 次含重复 trickle 调用保持字节/顺序/NUL/SDK 返回值。
候选调用 33 次不等于 SDK 容量溢出；fake 不模拟 SDK candidate 去重或实际接纳。

资源回归从真实入口采集日志，验证 internal/DMA/PSRAM 的 free/largest、信令采样最低值和
重启清零。观察器是无动态分配的 32 B（Xtensa ABI）；Camera/Display 静态对象各增加 32 B。
诊断日志本身仍有运行成本，`stopped` 在 peer task 完整返回与外部回收前，不能单凭此日志
证明任务存储已归还。
旧 SDK 在 close 返回后的任意虚构回调不属于本测试保证；原异步 ACK/lease 隔离由既有用例覆盖。

084 为 Camera peer 增加连接截止时间回归（task_retirement_test.cc，共 64 项）：未打开 JPEG
通道的会话在 `connect_timeout_ms` 到期前保持运行，到期后以 `CONNECT_FAILED` 结束、关闭 peer、
停止预览与 JPEG、无 cleanup 任务地回收 peer task，并允许重新 Start；已打开通道的会话在
60 秒后仍不受截止时间影响；`connect_timeout_ms=0` 在触碰媒体前被拒绝。宿主时钟为真实时间加
偏移，测试使用 10 秒截止时间与秒级推进以留出运行余量。移除截止判断的源码负对照使到期用例
在回收断言处失败。

3C1 为 Display peer 增加 `screen-jpeg` 建连截止时间回归（display_control_ack_service_test.cc，
新增 7 项，共 75 项）。期限是实现常量 20000 ms，`Config` 不暴露该值。`FreezeClock()` 冻结宿主
时钟的实时分量，之后只有 `AdvanceTimeUs` 推进，因此可以精确命中 20000 ms 边沿：无任何通道时
第 19999999 µs 仍运行、第 20000000 µs 以 `CONNECT_FAILED` 结束；仅 `screen-control` 打开不清除
截止时间；最后 1 µs 打开 `screen-jpeg` 后再推进 60 秒仍运行，且下一次 Start 重新受限；有序
Stop/重启后，旧 Start 的期限不作用于新 Start。晚到用例先让 fake 接纳一帧 JPEG 并在进入
`HandleJpeg` 前暂停，`FinishStop` 因此停在 `StopJpegStream` 等待处、close 之前；超时认领后
晚到的 `screen-jpeg` 打开不能复活旧代，放行后该帧实际进入 `HandleJpeg` 并被拒绝（接收与丢弃
计数各加 1，旧 pending 序号与字节数不变），终态回调内的快速重启被拒绝，替换会话只向新 peer
发送。终态回调用例在回调内暂停 peer task，另一线程此时完成 `IsRunning`、`HandleRemoteMessage`
（取 peer API 锁与服务锁）和被拒绝的 `Start`，`ObserveLifecycle` 为 unsettled，并发 `Stop` 直到
回调返回、旧代退役后才返回。撤销用例先撤销 lease 再进入真实 `OnChannelOpen`，旧会话不设置
`channel_open_`、stream id，不清期限，而以 `DATA_CHANNEL_CLOSED` 请求停止；随后有效同代的
替换会话仍能正常开通。每个结束用例都核对 peer 关闭、采集与 JPEG 停止（隐私遮蔽随采集停止
解除）、lease 撤销、`pending_jpeg_` 容量归零、无 cleanup 任务且仅由常驻回收泵回收 peer task。
终态回调持有 `DeadlineSession` 的共享所有权，断言抛出后 Fixture 析构触发的回调仍访问有效状态。
`run_negative.py` 在原 5 个变体后追加 6 个变体（移除到期判断、边沿改为 `>`、control 打开清除
期限、video 打开不清除期限、video 打开忽略已撤销 lease、终态回调回到服务锁内），共 11 个，
每个必须在指定断言失败。

3C1 收口为启动代占位再加 4 项，共 79 项。锁定的 ESP32-S3 `libpeer_default.a` 在
`esp_peer_new_connection()` 内同步发出 `NEW_CONNECTION`，回调返回后仍写 native peer。
`SetNewConnectionState(true)` 让宿主 fake 按同样顺序调用 `on_state`，并记录 SDK 返回前 peer
是否已被关闭。首次 Start 无票据；第二次 Start 前上一代已经 Stop、删除并回收，`peer_retirement_`
仍存旧票据。两例都在 `NEW_CONNECTION` 回调内调用 `Stop()`，要求：该 Stop 立即返回、peer 未关闭、
无终态、观测为 unsettled；Start 返回 false，且 SDK 返回后才关闭 peer 并在锁外发布一次 `CLOSED`。
终态回调在启动线程内暂停，回调内自身 Stop 正常返回、自身重启被拒；另一线程此时完成
`IsRunning`、`HandleRemoteMessage` 和被拒绝的替代 `Start`，并发外部 `Stop` 直到回调返回才返回，
Start 也尚未返回。结束后观测为 idle，未创建 peer task，第二例的已删除计数不变，采集、JPEG、
lease、期限与 pending 缓冲全部释放，随后普通会话能正常开通和停止。第三例让 SDK 在记录取消后
返回失败，走同一清理与终态路径。第四例无取消时 `NEW_CONNECTION` 只透传，会话正常运行与停止。
`run_negative.py` 再追加 7 个变体，共 18 个：重入 Stop 忽略启动占位（首次与第二次各一）、
SDK 返回后不处理取消、在服务锁内执行延后清理、SDK 失败时丢失取消、外部 Stop 不等待启动代、
替代 Start 忽略启动占位。

4B 将同一启动代占位与终态锁外发布用于 Camera peer（camera_lifecycle_test.cc，新增 8 项，共 87 项）。
`Start` 自准入起由 `start_owner_` 与 `start_generation_` 占位，直到发布 peer task 或取消后的
终态回调返回；首次无票据与第二次持已回收旧票据两例中，`NEW_CONNECTION` 内的自身 Stop 立即
返回且不关闭 peer，SDK 返回后才关闭并在锁外发布一次 `CLOSED`；SDK 记录取消后返回失败走同一
路径；无取消时透传。`FinishStop` 在两把锁外发布终态，回调与信令目标、stream lease 都在锁外
析构；六个启动失败入口（预览、无实现、open NO_MEM、new_connection、任务 OOM、JPEG）同样锁外
释放并清除占位，随后可重试。`Config::stream_lease` 可选：MQTT 传入时 `OnChannelOpen` 在同一
`mutex_` 内以 lease 准入 open 与清期限，已撤销则以 `DATA_CHANNEL_CLOSED` 请求停止。Camera
对象位于内部 .bss，成员重排后 ESP32-S3 布局仍为 144 B，由生产源码 `static_assert` 锁定。
既有 lifecycle 用例中 Camera 的终态回调现与 Display 一致不再持服务锁。
`run_camera_negative.py` 为第五个 CTest，13 个完整 Camera TU 变体：终态回调回到锁内、信令目标
锁内析构、首次/第二次重入 Stop 忽略占位、SDK 返回后不处理取消、延后清理在锁内、SDK 失败丢失
取消、外部 Stop 不等待启动代、替代 Start 忽略占位、open 忽略撤销 lease、失败 Start 锁内析构
回调、open NO_MEM 保留 lease、任务 OOM 保留占位。每个必须在指定断言失败；TSan 下两个锁内
关闭变体（首次重入 Stop、延后清理在锁内）另须只报告 Camera 两把锁之间的锁序反转，其余变体不得有任何 sanitizer 输出。

4B 首轮返修补齐 Camera 代际收尾（新增 3 项，当时共 90 项）。取消的 Start 与任何启动失败都在两把锁外
析构回调目标与 lease，且析构完成后才清除 `start_owner_` 并发布；其间外部 Stop 等待、替代 Start
被拒、观测为 kUnsettled，回调内重入 Stop 仍立即返回。JPEG 启动失败只记录本代取消并 Join 本代
票据，不再调用会作用于当前会话的 `Stop()`，旧代失败不能关闭已提交的新代 peer。共享取消场景里
误准入的替代 Start 在暂停释放前即被停止，使“替代 Start 忽略占位”变体确定地在原断言失败而非挂死。
负控增至 16 个：取消代先结算后析构、失败 Start 析构前清占位、JPEG 失败停止当前会话。

4B 第二轮再补两项用例（共 92 项）：终态回调抛出异常时仍先解绑目标并清除 Start 占位；已发布任务
的 JPEG 失败同样在回调目标析构完成后才结算本代。负控增至 18 个，新增“已发布任务先结算后析构”与
“终态回调抛出时跳过结算”两个变体，每个仍须在指定断言失败。

5B 对 Display 共享取消场景（`RunCancelledStart`）做同样的测试侧收尾，不改生产源码、负控变体或
其 15 秒超时。终态回调内若误准入自身重启，先 `Stop()` 再进入暂停；`entries` 线程若误准入替代
`Start`，先 `Stop()` 再设置 `replaced`，从而在暂停释放前回收误准入代。否则取消代的 `FinishStop`
会清除 `peer_task_ready_`，误准入代的 `PeerTask` 永远停在就绪等待处，“替代 Start 忽略启动占位”
变体就会偶发 15 秒超时，而不是在 `check failed: probe.self_restart.load() == 0` 失败。未变异
生产源码不会准入这两次 Start，新增的 Stop 不执行，正向与其余负控语义不变。

除原 5 个显示源码负变体（3C1 后为 18 个）外，`run_peer_config_negative.py` 为两个真实 TU 分别移除显式容量、
移除信令采样，共 4 个负变体；每个必须完整编译并在指定断言失败。构建失败、超时、崩溃及
sanitizer 报错均不算检出。每种构建的 3 CTest 分开记录 55 个正向、5 个既有负控、4 个新负控。

030 再加 6 项退役回归，共 61 项正向：两个 peer 拒绝 IDF 临时 cleanup-task 申请时仍能退出；
终态 callback 自 Stop 与局部 callback 析构阻塞；晚到 Stop 仍等待完整旧代；析构启动 replacement
后旧 Stop 只等原实例；自主 SDK main-loop 失败只靠常驻 Pump 回收；双 Stop 与 Pump 并发只删除一次。
新增第四个 CTest 为两个完整服务分别移除精确 Join、错误追等 replacement，共 4 个负变体。
原有 ACK、lease、首帧和 SDK 串行边界保持独立验证。

重试仅发送同一 peer instance 的 ACK，不重复设备动作，也不转移到重建的 peer。队首只有在
SCTP 接受后出队；WOULD_BLOCK / NO_MEM 在后续主循环重试，其余错误或资源预算耗尽使用原
终止路径撤销控制。宿主 fake 区分发送尝试与成功，分配故障覆盖 cJSON 的 12 个分配位置和
C++ reason 拷贝 / 入队；另将生产 RemoteInputController 的取消入口连接到真实 MakeReply，
验证末端入队 OOM 只关闭原 peer，不从输入回调抛异常。这些软件证据不能直接归因 017 的实机 UI 超时。

测试从真实注册的 peer 回调进入 `HandleControlData`，调用它交付的真实 `MakeReply` closure，
然后调用生产 `FlushControlAcks` / `SendControlAck`。`esp_peer_send_data` fake 只记录实际调用
传入的 peer、stream、类型和编码字节，可阻塞这次调用以稳定重现 Stop 竞态。已经获准的
发送允许完成，但只属于旧 peer，`esp_peer_close` 不得与它重叠；Stop 完成之前新 Start 必须失败。

为确定性控制 flush 时点，任务 fake 分配真实非空 task handle 和 host thread，先暂停线程，
在 Stop 第一次 `vTaskDelay` 时放行，让生产 `PeerTask` 观察停止请求并执行真实 `FinishStop`。
除专门的泵浦回归外，正常运行中的 peer 主循环由此不自行消费 ACK；测试文件仅开放 private 可见性来调度真实
flush、取出批次、占用发送锁和观测 Stop admission。生产翻译单元使用原始头文件单独编译。
030 的 task API 复用 `tests/task_retirement`，实际编译生产回收 TU 与锁定 SHA 的 IDF WithCaps
函数链。底层模拟外部 suspend、所有核收敛与 kernel delete；worker 宿主线程 join 后才允许
取出、释放 TCB/stack。业务 logical cleanup、完整 body 返回和任务存储归还分别观测。
所有线程在每个 fixture 结束时 join；显示捕获、JPEG、时钟、FreeRTOS 调度和 peer transport
仍为 host 替身。此目标不证明 SCTP/WebRTC 出线、设备屏幕、LVGL 或物理输入行为。

```sh
cmake -S tests/display_control_ack_service \
  -B ~/.cache/rodakos-display-control-ack-service -G Ninja -DCMAKE_BUILD_TYPE=Debug \
  -DRODAKOS_IDF_PATH=/mnt/c/esp/v6.0.2/esp-idf
cmake --build ~/.cache/rodakos-display-control-ack-service
ctest --test-dir ~/.cache/rodakos-display-control-ack-service --output-on-failure
```

ASan/UBSan 检查可另设 build 目录并传入：

```sh
-DCMAKE_C_FLAGS='-fsanitize=address,undefined -fno-omit-frame-pointer' \
-DCMAKE_CXX_FLAGS='-fsanitize=address,undefined -fno-omit-frame-pointer' \
-DCMAKE_EXE_LINKER_FLAGS='-fsanitize=address,undefined'
```

运行时使用 `ASAN_OPTIONS=detect_leaks=1`。项目根目录含空格时请给路径加引号；Windows 可通过
WSL Debian 执行上述命令，源码路径使用 `/mnt/d/workspace/rodakos/tests/display_control_ack_service`。

已封存原始完整 peer TU/头文件的独立红例可运行
`run_retirement_negative.py --suite peers --baseline-only --baseline-root <snapshot> --output <evidence>`。
脚本先核对 manifest 的全部 SHA/字节数，原 self-delete 必须经真实 IDF 进入被拒的 cleanup-task
申请，并以两个指定标记和 SIGABRT 结束；此故意失败不算正常 CTest 通过或硬件验证。
