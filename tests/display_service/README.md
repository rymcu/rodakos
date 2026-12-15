# DisplayService 分配失败与恢复

本目标直接、完整地编译生产 `main/phone_os/display_service.cc` 和原始公开头文件，
不替换 RGB565 → RGB888 转换、`EncodeJpeg`、worker 或 Stop 路径。
配置时将生产源码 SHA-256 写入构建目录 `production-sources.json`。

35 个用例覆盖：

- StartCapture 第一／第二份帧缓冲分配失败、初始刷新排队失败；失败后能取得锁并重新启动。
- GetLatestFrame 复制失败清除调用方旧数据、释放锁并允许重试；没有新帧时不返回旧 JPEG。
- RGB888 两级 heap-caps 分配、encoder 打开后的 100 KiB scratch 两级分配、紧凑 JPEG 的
  C++ 分配失败；encoder 与每个 heap-caps 缓冲都有独立的打开／关闭和分配／释放计数。
- JPEG worker 在同一块 230400 字节缓冲中先复制 RGB565 快照，再反向原地扩展 RGB888；
  首／中／末像素验证快照完整，服务缓冲为 230400 + 102400 字节，不再分配
  153600 字节 `DisplayFrame` 深拷贝。100 KiB 输出越界会丢弃该帧并在新帧恢复。
- codec 打开／处理失败；恢复后输出内容来自真实 RGB565 → RGB888 转换，交付 vector 的
  size/capacity 为 codec 实际输出 4096 字节，不保留 230400 字节 scratch。
- callback 存储／task 创建失败；worker 的 codec、紧凑输出失败按 5 FPS 验证节流，
  以独立 producer 每 10 ms 持续发布 flush 唤醒，验证失败尝试仍间隔至少 190 ms，
  避免将 semaphore 自身等待误算为节流。RGB888 持续分配失败验证 Stop 有界；这些失败
  共用同一尝试节流路径。恢复后只发送最新帧，没有新帧时不分配 153600 字节副本。
- 快门持有 JPEG 编码许可时，Display 按 20 ms 间隔重试，单独统计 `skipped`，且不分配
  RGB888 缓冲。许可解除后可以继续交付同一待处理帧。回调能立即取得快门许可，并观察到
  encoder 与临时缓冲已释放。RGB888 分配失败也会释放许可。
- callback 抛出 `bad_alloc` 后不重放同一序号、下一新帧可用；callback 自停、外部 Stop
  等待已进入 callback、持续分配失败时及时停止、callback 所有权及异步刷新注销。
- callback 最后一个共享引用在 service mutex 外析构，析构重入 service 不会死锁；旧流 Stop
  仅等待其捕获的 generation，callback 析构同步启动替代流时不会错误等待新 task。
- 030 将业务完成与完整任务返回分开：最后 callback 析构被阻塞时，晚到 Stop 和周期回收
  均不得提前释放任务；两个外部 Stop 与回收并发只删除一次旧任务。拒绝 IDF 临时 cleanup
  task 分配时，正常退出仍通过，且没有进入该申请路径。
- 并发 StartCapture 只注册一次 LVGL event callback，注册与析构注销都持有 LVGL lock；
  `GetLatestFrame` 仍保留调用方深拷贝语义，`CaptureJpeg` 不再依赖该临时副本。
- 真实 `EncodeJpeg` 通过生产 `screen_jpeg_allocation.cc` 包装四个 allocator 入口。
  codec 替身在独立 allocator TU 上申请 6436/128/1024/2048 B 工作区，逐点 OOM 清理，
  关闭时用零大小 allocator 探针验证 scope 尚未退出。测试峰值额外包括 9636 B 的模拟工作区。
  外部堆耗尽不回退内部堆；process 抛出 `bad_alloc` 时 encoder RAII 仍先于 scope 析构。
  scratch/紧凑输出失败、正常完成及 worker callback 都验证原策略已恢复。

主机边界：LVGL 使用最小的 flush 事件、display buffer 和异步排队替身；初始异步刷新仅
检查排队与注销，不运行真实绘制树。FreeRTOS 使用真实 C++ 线程、条件变量和互斥语义，
信号量保留二值通知行为。030 复用 `tests/task_retirement` 的完整生产回收 TU 与 SHA 锁定的
ESP-IDF 6.0.2 WithCaps 函数链；只有调度、跨核查询和底层分配为替身。外部删除在模拟所有核
退出后 join 宿主 worker，才允许取出并释放 TCB/stack；不再使用空的 task-delete fake。
`portMAX_DELAY` 在测试中以 3 秒硬失败检测未释放锁，CTest
另设 30 秒进程时限。host runtime 还记录 event callback 注册／注销是否持有 LVGL lock。
codec 替身接受实际转换输入，产生带输入标记的固定长度字节；这不是
有效 JPEG，不证明 ESP 编码器的图像质量或内部工作区行为。

Linux 链接器包装四个 JPEG allocator 及全局 `operator new/new[]` 的入口，选中 size／次序／worker 线程后
抛出真实 `std::bad_alloc`；其他分配仍交给原始 libstdc++／ASan 分配器。记录故障时间使用
预分配数组，heap-caps 计数使用固定记录，不为故障采样再分配内存。失败重试的真实时间
间隔容许 10 ms 调度误差；没有新帧时观察两个以上 FPS 周期。

## Linux / WSL

```bash
cmake -S tests/display_service -B "$HOME/.cache/rodakos-display-service-debug" \
  -G Ninja -DCMAKE_BUILD_TYPE=Debug -DRODAKOS_IDF_PATH=/mnt/c/esp/v6.0.2/esp-idf
cmake --build "$HOME/.cache/rodakos-display-service-debug" -j 2
ctest --test-dir "$HOME/.cache/rodakos-display-service-debug" --output-on-failure

cmake -S tests/display_service -B "$HOME/.cache/rodakos-display-service-asan" \
  -G Ninja -DCMAKE_BUILD_TYPE=Debug -DRODAKOS_IDF_PATH=/mnt/c/esp/v6.0.2/esp-idf \
  '-DCMAKE_C_FLAGS=-fsanitize=address,undefined -fno-omit-frame-pointer' \
  '-DCMAKE_CXX_FLAGS=-fsanitize=address,undefined -fno-omit-frame-pointer'
cmake --build "$HOME/.cache/rodakos-display-service-asan" -j 2
ASAN_OPTIONS=detect_leaks=1:halt_on_error=1 \
UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 \
ctest --test-dir "$HOME/.cache/rodakos-display-service-asan" --output-on-failure
```

第二个 CTest 编译完整服务负变体，分别移除精确 Join、错误追等 replacement，要求命中
特定断言；编译失败、超时及 sanitizer 错误均不算检出。独立旧源对照可用
`tests/display_control_ack_service/run_retirement_negative.py --suite display --baseline-only`
及已封存的 `--baseline-root` 运行：目录必须含原始完整 TU/头文件及逐文件 SHA/字节数 manifest，
脚本核对后才编译，预期失败仅接受真实 IDF cleanup-task 申请被拒的双标记和 SIGABRT。
该故意失败对照与正常正向验收分开记录。

这些测试不读取串口、NVS、真实 SD 或生产密钥，不证明 Photos/PNG 与屏幕并发时的
实机容量、持续帧率或物理设备恢复。真实 LVGL partial-flush 镜像一致性仍由已有
`tests/home_ui/display_capture_test.cc` 覆盖；设备和资源门禁保持独立。

## Stage A 选择门禁（`rodakos_display_stage_a_gate`）

`run_stage_a_gate.py` 以 CMake 脚本模式执行未改动的根 `CMakeLists.txt`、`rodakos_ui` 与
`rodakos_rtc` 组件文件（仅 ESP-IDF `project.cmake`/注册函数为最小替身），检查：

- 禁入表逐项负控：对每个禁用 feature 的每一个禁入组件单独注入 `BUILD_COMPONENTS`，要求
  根配置同一检查以该组件名 `FATAL_ERROR`；同一 feature 集不注入时通过（正控）。
- 五个变异对照：禁入表退回 `;` 连接时被格式守卫拒绝；门禁只查首个组件时，逐项负控恰好
  漏检每条规则第 2 个及之后的组件；兼容补齐放宽到任意板配方、`appearance` 不再加入
  `rodak_appearance` 目录、motion 的 I2C 边回到公开 REQUIRES，均被对应断言检出。
- 仅原 BigSmart 默认非产品配方规范化为 `…,ui,appearance,motion,…`；含 `ui` 的非 BigSmart 默认
  配方、BigSmart 配方克隆、BigSmart 显式 `RODAKOS_FEATURES` 与产品 `features`（含真实 Env 清单）
  都按原样保留，并逐项断言根配置实际交给 `project()` 的 `EXTRA_COMPONENT_DIRS`。
- `rodakos_ui` 源与拆分前完全一致；公开 REQUIRES 加 PRIV_REQUIRES 的并集与拆分前一致，其中
  QMI8658 的 `esp_driver_i2c` 只在 `motion` 下作为 PRIV_REQUIRES（早期展开与正式两遍均断言）。
  另以 ESP-IDF 6.0.2 自带 `component_get_requirements.cmake` 直接展开 `rodakos_ui`，核对写出的
  REQUIRES/PRIV_REQUIRES。仅 `ui` 时不编 appearance、QMI8658/motion、PhoneShell、JPEG 源，也不依赖
  `rodak_appearance`、`esp_driver_i2c`，并保留 `-u lv_mem_init` 与自定义 LVGL allocator 守卫。
- Env 产品源码引用的 `rodakos_ui` 头文件实现及 `PhoneFontsInit`、`BacklightAdapter` 定义均在轻层。
- RTC：`camera+rtc` 只编摄像 peer，`ui+rtc+jpeg_alloc` 只编显示 peer（无相机正控）；
  `ui+rtc` 缺 `jpeg_alloc`、`rtc` 无传输路径、`appearance/motion/apps` 缺 `ui` 均明确失败；
  无 UI、无相机的有效状态（无头 `iot_kit`、`storage,audio`）通过。

```bash
RODAKOS_IDF_PATH=/path/to/esp-idf-v6.0.2 python3 tests/display_service/run_stage_a_gate.py --output /tmp/stage-a-gate
```

它只证明 CMake 选择与禁入逻辑，不替代 ESP-IDF 全目标构建或裁剪 ELF 链接审计。
