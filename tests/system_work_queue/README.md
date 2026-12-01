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

场景：

- `start_config`：内部 lane 栈为 `MALLOC_CAP_INTERNAL`，普通 lane 栈为 `MALLOC_CAP_SPIRAM`；
  只有内部 lane 在 Start 返回前取得 LwIP 线程信号量，Stop 时在同一任务释放一次；
  Post/运行/Stop 零分配；Stop 后不可重启。
- `lanes`：同 lane FIFO；内部 lane 忙时普通 lane 独立运行；未配置普通 lane 时回落到内部 lane。
- `capacity`：16 槽固定容量，满时 `kFull` 且不阻塞、不分配、不调用被拒条目。
- `admission`：未启动、非法参数、超界延迟、停止后均拒绝。
- `start_failure`：第一/第二个 lane 创建失败（拒绝或真实 IDF TCB OOM）时回滚全部任务、
  栈、TCB 与信号量，之后可重试。
- `semaphore_failure`：LwIP 信号量 OOM 使 Start 失败；不会为未取得的信号量再次分配。
- `stop_drain` / `stop_cancel`：Stop 先关闭准入，等待运行中条目；Drain 运行已到期条目，
  Cancel 丢弃；未到期的延迟条目一律丢弃；每个已接受条目恰好 run 或 discard 一次。
- `cancel_tag`：按 tag 丢弃，等待同 tag 运行中条目，不影响其他 tag。
- `worker_calls`：lane 内互相 Cancel 不死锁；lane 内 Stop 被拒；lane 可向另一 lane Post。
- `delayed`：按到期 tick 排序、不提前；tick 跨 `UINT32_MAX` 回绕仍正确。
- `poster_race`：Post 在登记后、通知前被挂起时，Stop 不得让 lane 退出被回收。
- `concurrent_drain` / `concurrent_cancel`：4 线程混合 Post/延迟/Cancel 与 Stop 竞争，
  核对恰好一次与统计一致。

`run_negative.py` 对完整生产 TU 做 12 个变异（内部栈改 PSRAM、不释放信号量、忽略信号量
OOM、失败 Start 不回滚、LIFO、无容量检查、Drain 丢弃到期条目、Cancel 模式运行条目、
Cancel 不等待、lane 内允许 Stop、忽略延迟、lane 先于 poster 退出），每个必须以指定断言
SIGABRT；编译失败、超时或其他信号不算通过。

验证边界：调度、临界区、通知与 tick 均为 host 模型；LwIP 信号量为按 ESP-IDF 6.0.2
`LWIP_NETCONN_SEM_PER_THREAD=1` 语义编写的账本 fake，不是真实 `sys_arch.c`。
`uxTaskGetStackHighWaterMark` 返回固定占位值，不能作为设备栈余量证据。不证明真实双核抢占、
cache-off 期间行为、Flash/NVS 写入、Socket 行为、内部 SRAM 碎片或固件发布通过。
