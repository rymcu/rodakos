# 030 视频任务回收与延后导航合同

> 语言：**简体中文** | [English](en/task-retirement.md)

更新：2026-10-09。030 源码 `34c9e645` 已完成制品独立复审，并以包 `20261008-055334` 保留 NVS 增量部署；有限正常视频会话、四格启停顺序矩阵与远程指针返回桌面证据见下文。028 的桌面 `queued:false`、027 的停滞记录以及资源、并发、画质与长稳门禁按原身份保留，不回溯改写历史结论。

048 在本导航合同之上补齐应用替换次序：候选应用的工厂函数成功后，宿主先暂停当前应用（`OnPause`），再调用候选应用的 `OnCreate`；若候选创建失败则恢复当前应用（`OnResume`），仅当候选创建成功后才销毁已暂停的旧应用。049 进一步让相机应用在 `OnPause` 时等待 LVGL 所有权，先行销毁相机 UI 与全部定时器、释放预览像素缓冲，再停止底层预览并释放音频焦点；若新应用创建失败则重建相机 UI 并重新调度预览（销毁阶段仍保留一次幂等停止供底层待重试释放继续收敛）。050 真机快照确认上述三个释放阶段的最大连续内部/DMA 块均为 16,384 B，直至桌面重建后才降至 6,144 B。051–055 将首屏桌面内部 RAM 分配从约 14.8 KiB 压缩至约 6.2 KiB；056 在相机运行期预留并在预览停止后释放一块 8,192 B 连续块，使相机返回桌面的全部重建阶段及随后 65 秒健康窗口均维持 8,192 B 最大连续内部/DMA 块（关闭该短窗口连续块门禁）。057 将语音唤醒监管线程的 PSRAM 栈由 4,096 B 提升至 6,144 B（Wave 7 进一步提升至 8,192 B），使同一路径最低剩余栈提升至 4,432 B 以上，并固化 4,096 B 余量门禁。真实光学成像画质、任意 OOM/并发、量产签发与长时资格浸泡仍保持资源与量产 **NO_GO**。

后续 [031 语音任务回收](voice-task-retirement.md) 在该回收器之上继续迁移了三条语音 `WithCaps` 任务。本文聚焦 030 的软件计数、五条视频任务范围与有界设备证据。

## 业务结束与任务回收

ESP-IDF 6.0.2 的 `vTaskDeleteWithCaps(nullptr)` 自删除路径会动态创建临时清理任务 `prvTaskDeleteWithCapsTask` 来释放原任务的 TCB 与 PSRAM 栈；一旦低内存下创建清理任务失败即直接触发 `abort()`。因此，业务层已关闭相机或 WebRTC Peer 并不代表任务退出过程不再申请内部 RAM，也不代表任务栈已完成归还。

此外，迁移前的服务会先清空活跃任务句柄或广播业务停止状态，随后才在任务函数返回途中析构局部回调对象。当某个回调对象的最后一个引用析构时可能重入服务并拉起替代流：若外部仅等待活跃句柄变空会漏等旧代局部对象析构；若反复重读当前成员句柄又可能误等新启动的替代流。

030 通过共享模块 `components/rodakos_core/phone_os/task-retirement.h` 与 `components/rodakos_core/phone_os/task-retirement.cc` 为每一代任务分配独立生命周期票据：

```mermaid
stateDiagram-v2
    [*] --> Reserved: 启动前预留槽位
    Reserved --> Published: 创建成功并发布句柄
    Reserved --> Reaped: 创建失败，撤销槽位
    Published --> Finished: 任务函数体与全部局部析构返回
    Finished --> Reaping: 外部调用者唯一认领
    Reaping --> Reaped: IDF 外部 WithCaps 删除返回
    Reaped --> [*]: 最后一个票据释放
```

业务层的“已停止”日志早于上图中的 `Finished` 状态；共享任务入口必须等业务函数体及全部 C++ 局部对象析构返回后，才将槽位标为可回收。

## 任务归属与停止规则

- 任务回收表固定有 16 个槽位。启用外部 BSS 的 PSRAM 目标在静态区保留这张表。BigSmart 的表占 448 B。其他目标首次接纳任务时才申请记录池。分配失败、槽位用尽、所有者已关闭或代次计数耗尽时，系统拒绝新任务。
- 每条记录仅保存数值型所有者 ID 与代次号（generation），不保存服务对象裸指针；票据的拷贝与替换由各服务自身互斥锁保护，共享注册表锁仅保护槽位表本身。
- 创建任务前必须先预留记录槽，再调用 `xTaskCreateWithCaps`；共享入口在任务句柄正式发布前保持等待，禁止提前进入业务函数；若任务创建失败则立即撤销新槽位并保留上一代票据，防止后续 `Stop` 漏等尚未退出的旧代任务。
- 业务停止后允许下一代流立即启动，但服务仍持有票据；外部 `Stop` 在服务锁内拷贝精确票据并发出停止信号，释放服务锁后再按票据汇合（Join），绝不追读或阻塞等待其后新启动的代次。
- 工作线程在自身上下文内调用 `Stop` 时仅置位停止请求，不自等待也不自删除；待业务函数体与局部回调析构完整返回后，共享入口发布 `Finished` 并挂起任务，此后绝不再触碰服务成员或持有待析构对象。
- 外部 `Stop` 调用者或 `app_main` 主循环中的 `PumpTaskRetirements()` 唯一认领已完成槽位，从外部调用 `vTaskDeleteWithCaps(saved_handle)`：由 ESP-IDF 先挂起目标任务、等待双核均不再运行该任务后再销毁 TCB 与栈；并发 `Stop` 与常驻泵不会重复删除同一句柄。
- 服务对象析构严格遵循“封口新准入 → 请求业务停止 → `Drain` 排空名下全部历史代次 → 销毁互斥锁与成员资源”的次序；从工作线程内部直接析构所属服务对象属于非法生命周期。

外部回收消除了任务退出瞬间的动态记录分配与临时清理任务创建。该保证仅覆盖任务退役基础设施；Peer 关闭、串口日志、业务回调及回调触发的新流启动仍受各自内存分配边界约束。外部回收需等待业务循环合作退出与跨核收敛，不设硬实时完成期限。

## 已迁移范围

| 服务 | 030 迁移任务路径 | 保留的业务边界 |
| --- | --- | --- |
| `CameraService`（`rodakos_modules/rodakos_camera`） | 预览（Preview）与 JPEG 两个工作线程 | 本地/远端预览租约；最后一个持有者释放时才停流；末帧与回调生命周期不变 |
| `DisplayService`（`rodakos_modules/rodakos_ui`） | 屏幕 JPEG 工作线程 | 逐帧共享回调；回调析构可拉起替代流；旧 `Stop` 仅等待旧代票据 |
| `WebRtcCameraService`（`rodakos_modules/rodakos_rtc`） | Peer 工作线程 | SDK `main_loop` 与发送/关闭串行；保留既有终态回调 |
| `WebRtcDisplayService`（`rodakos_modules/rodakos_rtc`） | Peer 工作线程 | 保留流租约、控制回执（ACK）、远控撤销与 JPEG 所有权；清理阶段移动而非拷贝控制回调 |

两类 WebRTC Peer 在 SDK 内部报错或远端断连自主退出后，即使上层不再调用下一次 `Start` 或 `Stop`，主循环常驻泵也会自动回收已结束的任务栈。串口 `stopped` 日志仍在任务函数彻底返回前打印，不能单凭该日志断言任务栈已释放。

030 精确覆盖上述 **5 条视频任务路径**（语音三条 `WithCaps` 任务随后在 [031 语音回收合同](voice-task-retirement.md) 中完成迁移）。028 的底层 DVP 驱动工作线程合作退出补丁保持既有边界；030 不改动视频像素格式、栈容量、任务优先级、核绑定或常规信令协议。

## 串口与 Camera 的预建导航队列

`PhoneSystem::Start()` 在开放媒体导航前预先建立 `DeferredNavigation`：包含 4 个待执行槽位的 PSRAM 环形队列，以及一个周期 30 ms 的常驻 LVGL 定时器。当一条导航请求出队进入执行态时，其队列槽位即可接纳新请求（最多 4 条排队加 1 条执行中）。串口应用启动回调仅在系统完成初始化后才注册，避免与注册表构建及首次桌面创建并发重叠。

`RequestLaunch` 通过零临时字符串分配的比对逻辑解析已冻结应用注册表中的规范 ID、标题与别名，并将规范 ID 拷入定长队列槽，不借用串口输入缓冲指针。空串、未知应用、长度超过 63 字节、内含 `NUL`、队列未初始化/已关闭或队列已满时均直接拒绝准入；满队列绝不覆盖旧请求，也不在后台隐式重试。串口线程不再为触发导航去阻塞等待 `lvgl_port_lock(1000)` 或逐次调用动态分配的 `lv_async_call`。

常驻 LVGL 定时器在 LVGL 线程上每次最多消费一条导航请求，确保当前输入事件或生命周期回调完全返回后才切入下一次页面切换。相机应用的返回与桌面按钮共用同一预建队列入口；入队被拒时提示“返回桌面失败，请重试”，后续点击作为全新请求处理。

应用切换遵循“先暂停旧页、后创建新页”：候选应用的工厂函数在暂停前运行（工厂失败或返回空指针不扰动当前活跃应用）；工厂成功后先执行当前应用的 `OnPause`，再执行候选应用的 `OnCreate`。若候选 `OnCreate` 失败且清理完成，宿主调用旧应用的 `OnResume` 并重置输入状态；若候选创建成功，则直接销毁已暂停的旧应用并恢复新应用。因此，相机返回桌面时会在桌面 `OnCreate` 之前先行销毁相机 UI 与定时器、释放预览像素缓冲并停止底层预览；倘若桌面创建失败，相机也会自动重建 UI 并恢复预览。

串口协议区分入队回执 `RODAK_APP_LAUNCH_RESULT {"queued":true}` 与执行完成行 `RODAK_APP_LAUNCH_COMPLETE {"ok":...}`：获准入队不代表已完成切换，也不设 30 ms 完成上限（LVGL 重绘、相机启停或前序导航均会顺延执行）。关闭队列会撤销尚未执行的排队请求并逐一触发失败完成回调，已执行的导航不会被 `Close` 回滚。

仅当工厂预分配失败，或 `OnCreate` 失败后顺利完成 `OnDestroy` 清理时，才输出失败完成行。`PhoneAppHost` 用 RAII 守卫恢复切换标志；若生命周期分发抛出未知异常或清理阶段二次失败，则直接中止进程，防止悬挂的定时器 `userdata` 留给后续导航。预建定时器只是将分配前移至启动期，LVGL 内部分配失败边界由后续 [相机关闭阶段诊断](camera-teardown-diagnostics.md) 中的 097 节单独定义。

## 软件证据与未关闭门禁

| 验证目标 | 已记录结果 | 证据边界 |
| --- | --- | --- |
| [共享任务回收器](../tests/task_retirement/README.md) | Debug 13/13 CTest（含 6 个完整编译单元负变体）；ASan/UBSan 12/12 CTest | 编译真实 IDF `WithCaps` 调用链；调度器、核查询与分配器为宿主替身 |
| [相机服务](../tests/camera_capture/README.md) | Debug、Release、ASan/UBSan/leak 各 7 组 CTest（含 45 项相机用例） | 覆盖两条冻结旧源码红例与创建失败丢票据负控；V4L2 设备与编码器为替身 |
| [屏幕显示服务](../tests/display_service/README.md) | Debug 与 ASan/UBSan/leak：33 项正向、2 项退役负控 | 编译完整生产单元；冻结旧源码精确命中预期清理任务分配失败 |
| [两类 WebRTC Peer 与 ACK](../tests/display_control_ack_service/README.md) | Debug 与 ASan/UBSan/leak：61 项正向、既有 5+4 项负控、新增 4 项退役负控 | 编译真实服务与 SDK 头文件，传输层为替身；两份冻结旧源码各自独立触发红例 |
| [真实 LVGL 导航队列](../tests/navigation_ui/README.md) | Debug 与 ASan/UBSan/leak 各 13 项通过 | 驱动真实 `System/Navigation/Registry/Host/CameraApp/PhoneUi`，覆盖先暂停旧应用、失败恢复及 3 项子进程 `SIGABRT` 负控 |
| [相机界面](../tests/camera_ui/README.md) 与 `app_model` | 相机 UI Debug 与 ASan/UBSan/leak 各 13 项；`app_model` Debug 278 项通过 | 与独立导航测试目标及真机回归分开记账 |

宿主外部删除替身模拟了 ESP-IDF 跨核收敛检查，并在真实 `join` 宿主工作线程返回后才允许释放模拟 TCB 与栈；冻结旧源码红例必须精确输出双拒绝标记并以 `SIGABRT` 结束，编译报错、超时或无关崩溃均不计为有效检出。

本地封存校验摘要（构建工作区产物，不随代码库提交）：

- 候选 `34c9e645` 总软件复审清单：`software-verification.json`（SHA-256 `4a229beba08f8c708ebe3805c9461cd9ed4e2b1553cc679943fcd14db3cace51`）。
- 仓内汇总验证清单：`verification.json`（SHA-256 `baa66a666bd29d984cb6063ec350b4db6be618ad39623b52e6c56f982bc52257`）。
- 相机专项复审清单：`camera/software-verification.json`（SHA-256 `f4ef12af69d0e74f3c749106b39ff52f70866a57e88695e41b8950b6b0081a49`）。
- Peer/ACK 专项证据包：`ack/software-evidence.json`（SHA-256 `8935eb2c4c988bb6fb7aef08ae49a450011b5e78298ff4a086d4d5ebf8af3bf6`，含 321 个封存文件）。
- 相机 UI ASan 追加核验：`camera-ui-asan-resource-20261008/verification.json`（SHA-256 `f7f5b86f703fe1fa3a77bde479989f361fb4402e915a227d8460a8c9799a93a7`）。

本地 ESP-IDF 6.0.2 构建通过，主镜像按 `ota_0` 分区容量校验并采用保留 NVS 的增量刷写流程部署。

## 030 制品与有限设备证据

开发签名包 `20261008-055334`（`task-retirement-030`，`0.1.2-dev.1`）已保留 NVS 部署至目标板 `44:1b:f6:c3:b4:30`。制品独立复审完整核对了源码、目标文件、链接映射表、ELF、签名、ZIP 包与分区布局；回收记录池占用 448 B PSRAM，导航环形队列占用 304 B PSRAM，内部静态控制符号占用 21 B（对齐后 24 B）。

正常与四格矩阵窗口合计采集到 **7 条配对的 `stopped` 记录**，每次停止后的连续原始串口观察均超过 60 秒。矩阵按 `m2 → m1 → m3 → m4` 顺序走完四种本地相机与远端屏幕同传启停组合，随后 `b1` 通过远程控制指针点击相机界面的返回桌面按钮；全部 9 条串口启动请求均记录 `queued:true` 与 `complete ok:true`（`b1` 属远程指针输入，不等同于 GT911 实体触摸）。

冷启动 68.831 秒数据跨度以及正常/矩阵窗口全程零致命崩溃、零意外重启、零 MQTT 断连，但该启动周期在迁移后续 JPEG/mDNS/ISR 之前的内部堆历史最低点曾触及 359 B（后续 8,192 B 连续块恢复见 [相机关闭阶段诊断](camera-teardown-diagnostics.md) 082–094 节）。结束时设备保持原绑定、`tokenVersion=4`、MQTT 在线、语音空闲、采集与远控关闭。

包哈希、制品清单与首末内存采样见 [030 发布准备度记录](ota-release-readiness.md#2026-10-08-video-task-retirement-and-navigation-030)。单次暗画面截图不充当光学成像画质通过；软件任务回收亦不单独构成任意 OOM、DMA/IRQ/禁 Cache、音频/SD/TLS 重负载并发或八小时浸泡放行证明，030 本身保持资源与量产 **NO_GO**。
