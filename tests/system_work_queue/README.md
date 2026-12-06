# SystemWorkQueue host 验证

编译完整生产 `main/phone_os/system_work_queue.cc`，并通过 `add_subdirectory` 复用
`tests/task_retirement` 的宿主库：生产 `task-retirement.cc` 与已 pin 的 ESP-IDF 6.0.2
`idf_additions.c` 真实 WithCaps 创建/删除函数链一起参与链接。`-Wl,--wrap` 只记录
`xTaskCreatePinnedToCoreWithCaps` 的请求（名称、栈字节、caps、优先级、核心）并注入失败，
随后调用真实 IDF 实现；栈/TCB 分配与释放仍由 retirement 账本核对。

```sh
cmake -S tests/system_work_queue -B /tmp/rodakos-swq -G Ninja -DCMAKE_BUILD_TYPE=Debug \
  -DRODAKOS_IDF_PATH=/path/to/esp-idf \
  '-DCMAKE_C_FLAGS=-fsanitize=address,undefined -fno-omit-frame-pointer' \
  '-DCMAKE_CXX_FLAGS=-fsanitize=address,undefined -fno-omit-frame-pointer'
cmake --build /tmp/rodakos-swq -j 4
ASAN_OPTIONS=detect_leaks=1:halt_on_error=1 ctest --test-dir /tmp/rodakos-swq --output-on-failure
```

`tools/run_release_host_checks.sh` runs this suite with ASan/UBSan and leak detection. The
runner passes its pinned `RODAKOS_IDF_PATH` to this suite, because the `task_retirement`
subdirectory needs the ESP-IDF 6.0.2 source. The CTest run includes the
`system_work_queue_negative_controls` test.

## Production status

The default firmware does not compile `system_work_queue.cc`. `main/CMakeLists.txt` leaves it
out of its sources, no production code includes the header, and `main.cc` creates no queue. This
suite compiles the source on its own. The queue never started a lane in production, so the
removal frees no task stack. Restoring the production registration requires a new ESP-IDF build
and the internal SRAM gate. This suite verifies the foundation only. It provides no evidence about a service migration, device stack use or
internal SRAM.

## LwIP 边界

`Start` 成功只表示 lane 任务已创建，不表示网络就绪。队列不预取 LwIP 线程信号量。
lane 上第一次真实 netconn/socket 调用才从内部 SRAM 分配信号量，可能遇到 OOM。
ESP-IDF 6.0.2 `components/lwip/port/freertos/sys_arch.c:541` 忽略 `pthread_setspecific()`
的失败，信号量可能未注册并由 LwIP 泄漏。本队列不修复该 SDK 行为。lane 退出时在本任务调用
`LWIP_NETCONN_THREAD_SEM_FREE()`（即 `sys_thread_sem_deinit()`）：只释放已注册的信号量，
不分配。不调用 `netconn_thread_cleanup()`，因为它先调用会分配的 getter。

## 场景

- `start_config`：内部 lane 栈为 `MALLOC_CAP_INTERNAL`，普通 lane 栈为 `MALLOC_CAP_SPIRAM`；
  Start 与未用网络的 lane 不调用 LwIP 分配；首次 LwIP 使用在该 lane 分配一次，Stop 时由同一
  lane 释放且不再分配；Post/运行/Stop 零分配；Stop 后不可重启。
- `lanes`：同 lane FIFO；内部 lane 忙时普通 lane 独立运行；未配置普通 lane 时回落到内部 lane。
- `capacity`：16 槽固定容量，满时 `kFull` 且不阻塞、不分配、不调用被拒条目。
- `admission`：未启动、非法参数、超界延迟、停止后均拒绝。
- `start_failure`：第一/第二个 lane 创建失败（拒绝或真实 IDF TCB OOM）时回滚全部任务、
  栈与 TCB，回滚不触发 LwIP 分配，之后可重试。
- `lwip_tls`：按 6.0.2 语义注入 LwIP 信号量 OOM 与被忽略的 TLS 注册失败；lane 退出不分配。
  两个 lane 各自注册的信号量由各自 lane 释放一次。
- `stop_drain` / `stop_cancel`：Stop 先关闭准入，等待运行中条目；Drain 运行已到期条目，
  Cancel 丢弃；未到期的延迟条目一律丢弃；每个已接受条目恰好 run 或 discard 一次。
- `cancel_tag`：按 tag 丢弃，等待入口时同 tag 运行中条目，不影响其他 tag。
- `worker_calls`：lane 内互相 Cancel 不死锁；lane 内 Stop 被拒；lane 可向另一 lane Post。
- `delayed`：按到期 tick 排序、不提前；tick 跨 `UINT32_MAX` 回绕仍正确。
- `poster_race`：Post 在登记后、通知前被挂起时，Stop 不得让 lane 退出被回收。
- `concurrent_drain` / `concurrent_cancel`：4 线程混合 Post/延迟/Cancel 与 Stop 竞争，
  核对恰好一次与统计一致。
- `discard_inflight`：discard 回调期间条目仍占槽；同 tag Cancel 等待 Stop 中的 discard，
  外部 Stop 等待 Cancel 中的 discard；各条目恰好 discard 一次。
- `stop_reentry`：discard 回调内同线程 Stop/Cancel 立即拒绝；discard 等待的另一任务调用
  Stop（有实际因果的重入）被拒而不自等；Cancel 的 discard 内 Stop 被拒且无副作用；外部 Stop
  等待的运行中条目让另一任务调用 Stop 时同样被拒。
- `drain_tick`：Drain tick 在关闭准入的同一临界区内采样；若在临界区外采样后被抢占到条目
  到期，旧实现会误丢已到期条目。
- `cancel_later_run`：Cancel 在入口的一个临界区内取得同 tag 的 pending/running/discarding
  条目集合（cohort）。入口后才开始运行的 cohort 条目被等待且不被 discard；入口后才准入的
  同 tag 条目，无论正在运行还是仍 pending，都不被 claim，也不被等待。
- `cancel_later_discard`：入口后准入、由另一个 Cancel 正在 discard 的同 tag 条目不延长
  第一个 Cancel。
- `cancel_slot_reuse`：Cancel 等待期间某个 cohort 条目运行结束，其槽位保持 `kDone` 直到
  Cancel 释放；后到的同 tag 条目不得复用该槽位而被误认为 cohort 成员（ABA）。
- `long_lived`：一个 pending 条目跨越其他槽位 2000 次复用，仍保持同 lane FIFO 位置并可被
  Cancel 找到；不存在会回绕的全局序号。

## 身份与生命周期

Cancel 不再用全局准入序号判断“入口前”。每个槽位有阶段 `kFree → kPending →
kRunning/kDiscarding → kDone → kFree`，运行中条目保留其槽位（槽位数为 `kCapacity +
kLaneCount`，pending 上限仍为 `kCapacity`）。Cancel 入口为每个 cohort 槽位加一个
watcher 计数；有 watcher 的槽位结束后停在 `kDone`，Post 不会复用，直到最后一个 watcher
释放。因此 cohort 可以只用槽位索引命名，不依赖任何计数器的回绕区间。watcher 计数在
递增前检查上限，实际上限是同时处于 Cancel 内的任务数。同 lane FIFO 使用 0..n-1 的
pending 排名，取走或丢弃时压缩。若所有槽位都被运行、discard 与仍被 Cancel 追踪的
`kDone` 条目占用，Post 返回 `kFull`。

销毁前须外部静止：先禁止新的公共调用，再等待已在进行的 Start/Post/Cancel/Stop 等调用
全部返回。`Stop` 返回 true 只隔离 lane 与 run/discard 回调，不隔离其他任务仍在对象内的
调用帧；析构在 Stop 后要求所有槽位都已 `kFree`，否则 abort。

`run_negative.py` 对完整生产 TU 做 25 个变异，每个必须以指定断言 SIGABRT；编译失败、超时
或其他信号不算通过。其中 7 个复现 d1f3a9b 的旧行为：Start 预取信号量、退出走
`netconn_thread_cleanup()`、discard 前释放槽、Cancel 不等待他人 discard、Stop 不等待
Cancel 的 discard、嵌套 Stop 自等、在临界区外采样 Drain tick。另有 discard 回调内 Stop/Cancel
等待的两个变异。5 个针对 729313f 的 Cancel 身份缺陷：等待入口后的同 tag 运行、等待入口后
的同 tag discard、claim 入口后的同 tag 准入、cohort 槽位结束后立即复用（ABA）、FIFO 排名
不压缩。

验证边界：调度、临界区、通知与 tick 均为 host 模型；LwIP 信号量为按 ESP-IDF 6.0.2
`sys_arch.c` 语义编写的账本 fake，不是真实 `sys_arch.c`。`uxTaskGetStackHighWaterMark`
返回固定占位值，不能作为设备栈余量证据。不证明真实双核抢占、cache-off 期间行为、
Flash/NVS 写入、Socket 行为、内部 SRAM 碎片或固件发布通过。
