# Camera 关闭阶段诊断

> 语言：**简体中文** | [English](en/camera-teardown-diagnostics.md)

021 在 Camera → Photos 时最后输出 `CloseStream: STREAMOFF begin`，之后串口静默
127.583 秒。仅凭这条日志，不能确定 `ioctl` 尚未返回：实际使用的
`esp_cam_sensor` 2.3.0 extended DVP 驱动会直接删除 worker，后续普通日志也可能阻塞。
022 增加独立于日志的阶段记录，用于下一次故障取证；没有改变关闭顺序或修复任务生命周期。
028 在同一受校验 overlay 中加入合作式 worker 退出；后续加入失败后可重试的 DVP
分阶段 owner 释放。046 保留受 IDF 范围约束的 8192 配置上限，将非 JPEG ring 改为
6144 首选、4096 回退；JPEG 仍先使用配置值。
027 故障与调试干预证据保留。

## 记录合同

`rodak_camera_teardown_diagnostics` 是启动内的固定 536 字节内部 DRAM 对象，包含
6 个 32 位头字段和 32 条记录。每条为 `phase / core / int32 status / commit_seq`。
一次成功关闭最多经过 24 个标记：服务层 ioctl 与完成日志前后、sensor 停流、controller
stop/disable/del，以及 DVP worker 删除、GPIO、capture stop 和 GDMA 清理边界。
完整 ABI 与阶段表见 [记录模块测试](../tests/camera_teardown_diagnostics/README.md)。

写入只尝试一次 strong CAS，不分配、不等待、不调用日志。竞争或容量耗尽时保留已有记录，
设置粘性 drop 标志；不重试、不循环覆盖、不提供在线 reset。每条 payload 写完后 release
发布 `commit_seq`，认领后被停止的 writer 可留下 pending 槽。DVP 每个失败阶段只记录首次
尝试，后续 owner release 仅重试未完成阶段；上层多次 ioctl 仍会追加服务层记录。在线读者
必须使用 bounded snapshot；调试器读取则须先确认两核停止。记录不跨设备复位保留。

序号表示认领顺序，不是跨核绝对时间；core 是调用点采样，不是 IRQ 注册核。状态保留被调用
函数的原返回值，`ioctl=-1` 不包含 errno，也不是底层 `esp_err_t`。enter/void returned 为 0。
pending/drop 或开始之前的失败会造成缺标记，不能将缺失直接解释成没有执行到该点。
普通 begin 日志仍在 ioctl enter 标记之前，可能在第一个标记前阻塞。

## 构建与依赖

`cmake/camera_teardown_patch.cmake` 只替换构建中的两份源文件：`esp_video` 的 common stop 与
实际 extended DVP 后端。生成前校验组件、源码/头、项目 manifest、完整依赖图和相关
ESP-IDF 6.0.2 输入；依赖图只忽略平台生成的顶层 `manifest_hash`。managed 源文件保持原样。
升级须重新审查这些调用边界，不能仅更新哈希。详见
[overlay 合同](../patches/camera_teardown/2.3.0/README.md)。

ESP-IDF 为 PSRAM 原子操作启用 `CONFIG_STDATOMIC_S32C1I_SPIRAM_WORKAROUND`，全局仍
保持该设置。IDF 自身对内部 RAM 使用原生 S32C1I。本项目只给诊断模块这一个翻译单元
追加 `-mno-disable-hardware-atomics`；它的原子访问目标仅为上述 DRAM 对象，不能复制
此选项到包含外部 RAM 原子状态的代码。编译期 lock-free 断言与最终 ELF 门禁同时保留。

`cmake/camera_teardown_diagnostics.cmake` 强制核验同次最终 ELF：初始化对象大小/布局、内部
DRAM、IRAM recorder、真实指令字节、一次 CAS、无调用/循环/回跳，以及 literal 的实际
RAM 地址。输出 `build/camera-teardown-linked.json`；对象文件或 host 通过不能替代它。
该门禁范围限于记录器，不证明驱动关闭、IRQ 生命周期、cache 或硬件可读性。

构建证据须保留四个实际编译入口、展开后的 response 参数、两个生成 C 文件及源码摘要，
并关联到同次 ELF/sdkconfig 和链接报告。历史 CI 制品可在其原范围内复核；当前交付通过
本地构建与包核验保存这些证据，不依赖或修复 GitHub Actions。

## 028 worker 生命周期修正

实际 extended DVP 保留受 IDF 范围约束的 8,192 B 配置上限。046 之前先尝试配置值，
连续块不足时再尝试 6,144 B 和 4,096 B；046 起，非 JPEG 模式直接首选 6,144 B，失败后
回退 4,096 B，JPEG 模式仍按 8,192→6,144→4,096 B。320×240 RGB565 下三档实际 ring /
half / 每帧接收事件分别为 7,680/3,840/40、6,144/3,072/50、4,096/2,048/75 B；首选档
相对旧档增加 25% 接收事件，但非 JPEG 每半区仍只需一个 DMA descriptor。同时保留
3,072 B worker 栈、优先级 23 和长度 3 的队列。旧长稳碎片化窗口曾出现总 DMA 空闲
20–27 KiB 而最大连续块只有 5–7 KiB 的分配失败。
构造仅将 worker stack 改为
`xTaskCreateWithCaps(..., MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)`，不回退内部栈；TCB、
controller、ring、descriptor 和 queue 保持原内部内存要求。目标 ELF DWARF 的 controller
从 144 B 增至 148 B；3,072 B 栈迁移与 4 B 结构增量不是实机 free/largest 净收益。
最终 ELF 中 IRAM text 增加 72 B、末尾对齐增加 184 B，合计使内部 SRAM 边界后移 256 B；
DRAM dummy 增加 256 B、data/bss 地址及 heap start 同步增加 256 B，data/bss 大小和每任务对齐 TLS 大小
均未变。不能仅凭 BSS 大小不变声称静态内部占用不变，也不能把 IRAM 与映射的 DRAM
区域当成两份独立占用相加。028 的记录表地址为 `0x3fca85e8`，必须按对应 ELF 取证。

owner 在原 spinlock 内发布 shutdown，再非阻塞地向队列前端写 STOP；队列已满时已有事件
能够唤醒 worker。worker 在接收前后复查请求，等待已进入的回调、日志或处理分支结束，
然后在同一锁内发布 quiesced。最后解锁后不再访问 controller、queue、ring、回调或日志，
只进入 suspend。owner 用同一锁观察到确认后，调用 `vTaskDeleteWithCaps(saved_handle)`，
再执行原 GPIO/capture/GDMA/内存清理。不能只读一个未同步的标志后提前释放。

worker 回调尝试删除自身时，在获取锁和输出日志之前拒绝，避免等待自己的退出。
不使用 WithCaps 自删，因为当前 IDF 的该路径会再创建内部清理任务，低内存下可能失败。
构造失败保持配套清理，managed 源文件不修改；输入源码、IDF WithCaps 实现及生成 C 都受
provenance 约束。

等待 quiesced 没有“超时即成功”分支。若第三方回调或日志本身一直不返回，owner 仍可能
等待；本修正不承诺任意外部死锁可恢复。host 的受控日志锁、队列空/满、最后解锁、任务
handle 发布前运行及处理中关闭回归，与实际 GPIO ISR drain、cache-off/NVS/OTA 并发、
无线调度和资源回收仍是不同证据。最终记录器 ELF 门禁及 ioctl/日志区别回归继续保留。

本地 Windows Debug 已通过 Camera teardown overlay 33 个 CTest（含分阶段失败重试和
self-delete 拒绝），生成器 Python 11/11；Camera deinit source contract 11/11；worker
13 个正向案例仍可由既有 host 产物复核。本轮 ESP-IDF 6.0.2 隔离构建、Camera teardown
ELF audit 和 JPEG allocator audit 均通过；构建只保留既有 Recovery 分区容量警告。这些
离线结果不等于硬件首帧、吞吐或八小时长稳 GO。
旧 027 的真实生成 worker 在持有日志锁时直接进入删除，明确触发指定断言；不以超时或
sanitizer 崩溃冒充红例。028 的 ESP-IDF 6.0.2 编译及 recorder/JPEG 最终 ELF 门禁通过；
实机结果须以相应已刷具名包的独立记录为准。

## 取证与当前边界

先冻结已刷写包、源码、ELF、map 和校验 JSON 的 SHA-256，再从该 ELF 取得记录表地址。
正常复现期间不连接调试器；发生静默后记录串口/网络时间窗，再进行有界双核暂停和读取。
ESP32-S3 OpenOCD halt 会改变 watchdog 状态，普通 resume 不保证恢复它；调试干预后的
窗口不能用于证明 watchdog 或长稳健康。恢复与后续观测必须另开窗口。

Windows MI02 缺少 DeviceInterfaceGUID 的接入问题已通过管理员安装官方驱动修复，
MI00/COM3 保留原 usbser。OpenOCD 需精确匹配大写 serial `44:1B:F6:C3:B4:30`；
双核与固定 DRAM 读取能力检查已通过。历史 `/kp` 校验仍为 exit 1，驱动安装成功不代表
WHQL 或 kernel-policy 校验通过。

022 保 NVS 刷写后，两轮 Camera 分别运行 28.300 秒 / 380 帧和 88.744 秒 / 1,171 帧，
均正常退出。首轮关闭后才进行 JTAG，读到 24 committed / 0 pending / 0 drop；读取后
的新 halt 却落在 cache-error panic 与 semihosting panic 断点，随后串口静默、屏幕断开。
最终两核 running 与离线 decoder 成功均不证明健康恢复，首次 panic 的具体触发原因仍未确定。
后续独立复位窗口未连接 JTAG，Camera 正常退出后回 Home，串口继续输出 147.311 秒。
两轮正常退出不能覆盖 021 的 127.583 秒 STREAMOFF 停滞，也未取得该原始故障的阶段记录。

同版 OpenOCD 的一次 SMP resume 会恢复其他已停核心；poll 还可能处理 semihosting 并
自动恢复。后续 observer 应避免额外逐核 resume，并将采集后的任何新 halt 视为恢复未成立；
仅删掉一次 resume 不能承诺无扰动。原 observer/raw 保留不变，详见
[022 取证记录](ota-release-readiness.md#2026-10-07-camera-teardown-diagnostics-022)。
023 的[静态首帧定向通过](ota-release-readiness.md#2026-10-07-static-screen-first-frame-validation-023)
没有修改 Camera 释放生命周期。后续 027 的故障阶段记录见下，原始窗口仍分别保留。

### 027：ioctl 返回后的日志边界

源码 `3ff55ab7ec3d46cd7a1e2c41fca5d700505c0a06`、包 `20261008-004814` 的正常 Camera
窗口没有远端画面。在 native preview 后、peer open 前 DMA free/largest 已降至
1,907/1,792 B，open 后为 943/832 B；900 设备毫秒后 AES 分配失败、TLS 写 `-0x0084`，
MQTT 断开。最后一条 STREAMOFF begin 后至请求关闭原始串口采集共 492.499 秒无新字节。
此时桌面 Stop 为 unknown；内部首帧 87 ms 不表示远端视频成功。

关闭上述未干预窗口后，独立 JTAG 从该包 ELF 的 `0x3fca84e8` 读取 134 words：
23 committed、0 pending、0 drop，所有记录 core/status 为 0。最后阶段为
`... 24, 12, 2, 3`，其中 2 明确证明 ioctl 返回 0，3 为完成日志前，4 缺失。
冻结 ELF 机器码确认 3 与 4 之间调用 `esp_log_timestamp/esp_log`，因此本次不能继续判为
ioctl 未返回；这仍未直接证明具体锁持有者。旧 worker 在回调或日志内被直接删除的源码风险
与这一边界相符，须通过受控回归和后续实机修复分别验证。

暂停时双核 PC 均为 `esp_cpu_wait_for_intr`，采集后仅一次 SMP resume 仍进入
semihosting/cache-error panic 路径。原故障与调试干预后的 panic 分开记录，OpenOCD exit 0
不代表恢复。随后直接 RTS 尝试留下 90 秒空日志、MQTT 仍离线；官方 esptool USB reset
则恢复同一已安装 027 的 main/Home/OTA/MQTT，没有重新刷写或擦除。首启脚本 exit 5 只因
缺少 Recovery 标记，不适用于已确认镜像直接 main 启动；新快照确认原 ID、bound、token4。

证据位于本地验证目录 `.codex-temp/candidate-capacity-027/`：`normal-camera/`、
`camera-post-debug/`、`usb-reset-recovery/` 和 `independent-review/fault-dram/analysis.json`
（SHA-256 `e685929a360c7629132afec2306c85a7f93137515782e070943c0968401c106c`），包摘要见
[OTA 发布准备度](ota-release-readiness.md)。

软件验证分别覆盖记录发布协议、真实 C 驱动函数的原语义与漂移拒绝，以及生产
CameraService 在 ioctl 内和返回后日志处受控阻塞的区别。它们不关闭 Camera 退出、
媒体并发、资源归还或八小时 soak 门禁；发布仍为 **NO_GO**。

## 044：最新修复包实机窗口

源码 `a9c68bd454d697df6bc2120bd884fb44daebcf29` 已打包为
`20261009-174828` / `camera-dvp-release-044`。ESP-IDF 6.0.2 构建、签名包校验、
设备 VerifyOnly 和保留 NVS 的增量刷新均通过；设备 ID、绑定和 token version 保持。

三个独立 Camera 启动均提交了软件预览首帧。每次返回 Home 时都按顺序出现 STREAMOFF、
fd close、device release、preview stop、preview destroy、audio release 六个关闭阶段，
随后至少 65 秒的 MQTT/Main/Voice 健康样本保持新鲜且 Voice 恢复 listening。

该结果仍为 **NO_GO**。三次停止均在 STREAMOFF 期间输出 raw partial-frame `E:RX`；严格
应用样本的最大连续内部块低于 4.5 KiB。Camera 启动前 DMA largest 仍为 16 KiB，因此
没有实际触发 6144/4096 ring fallback，也没有取得降级吞吐证据。软件首帧和关闭日志不能
替代物理画质、任意 OOM、完整资源归还或八小时新包长稳。

## 045：主动停流半帧隔离

源码 `85538b0` 将 controller stop 置于 sensor STREAMOFF 之前，并在同一 spinlock 下发布
`stream_stop_requested` 与 DVP FSM。worker 对已排队或正在处理的停流事件跳过回调、错误日志、
采集重启和 VSYNC 重开；正常流中的真实半帧仍保留 `E:RX`。源码负控覆盖删除 stop 检查、
恢复 sensor-first 顺序和非停流半帧错误语义。Camera capture 7/7、teardown 33/33、worker
17/17 加 7 组负变异均在 Debug 与 ASan/UBSan 下通过；ESP-IDF 6.0.2 构建及最终 ELF/JPEG
审计通过。

开发签名普通包 `20261009-193618` / `camera-stream-stop-045` 通过签名验包、COM3 VerifyOnly
及保留 NVS 的 `otadata + ota_0` 刷写。Recovery → Main → OTA confirmation → Home 通过，
原设备 ID、`bound`、`tokenVersion=4` 和 MQTT 在线状态保持。

三个独立 Camera → Home 窗口均取得软件首帧、六个关闭阶段和 65.000–65.094 秒新鲜
MQTT/Main/Voice 健康样本，Voice 均为 listening，三份原始串口日志的 `E:RX` 总数为 0。
该局部故障已关闭，但结果仍为 **NO_GO**：三个应用窗口的最大连续内部块均为 4,096 B，
健康期 DMA largest 均为 7,680 B，尚未证明 6,144/4,096 ring fallback、资源余量、物理画质、
任意 OOM 或长期稳定性，因此没有启动新的八小时资格长稳。

## 046：非 JPEG DMA headroom 候选

045 三次启动前的 `internal_dma_largest` 均为 15–16 KiB，因此旧顺序总会选择 7,680 B
实际 ring，无法覆盖 6,144/4,096 分支。046 将非 JPEG 选择顺序改为 6,144→4,096，保留
`CONFIG_CAM_CTRL_DVP_DMA_BUFFER_SIZE=8192` 作为合法上限；JPEG 路径保持配置值优先。每次
成功选择都会记录 configured、selected、actual ring、half 和每半 descriptor 数，供实机
日志直接核对。

真实生成函数的 host 回归覆盖 6,144 首选、JPEG 保留 8,192、ring 分配失败回退、descriptor
分配失败释放 ring 后回退，以及全部失败无泄漏。Camera teardown 38/38、worker 17/17 加
7 组源码负控均在 Debug 与 ASan/UBSan 下通过；Camera capture 7/7、device lifecycle 4/4、
DVP deinit 13/13、DVP RCC 6/6 通过。ESP-IDF 6.0.2 构建、Camera teardown 最终 ELF 审计和
JPEG allocator 审计通过。主镜像为 7,158,464 B，SHA-256
`fe29de1ef0410876bccdb34dfcc4584cf791f7a4facf3758bea407dcdfcccd9d`。

源码 `0e29b14` 已打包为开发签名普通包 `20261009-202156` / `camera-dma-headroom-046`。
签名验包、COM3 VerifyOnly、保留 NVS 的 `otadata + ota_0` 刷写及 Recovery → Main → OTA
confirmation → Home 均通过；原设备 ID、`44:1b:f6:c3:b4:30`、`bound`、tokenVersion 4 和
MQTT 在线状态保持。

一个独立 Camera → Home 窗口明确记录 `selected=6144 actual=6144 half=3072 desc_half=1`，
取得软件首帧、六阶段关闭和 65.093 秒新鲜 MQTT/Main/Voice 健康样本；随后一个单串口
5 次循环每次都选择 6,144 B、取得首帧和六阶段关闭。六次合计 `E:RX`、overflow、DQBUF
和 error 均为 0，5 次循环的内部 heap median drop 为 0。

发布状态仍为 **NO_GO**。单次应用窗口最低连续内部块为 4,352 B，5 次循环为 5,120 B；
健康期 DMA largest 仍只有 6,144 B。当前结果证明 6,144 B 实际路径可重复运行，但没有证明
4,096 B fallback、充足连续内存余量、物理画质、任意 OOM、完整资源释放或长期稳定性，
因此没有启动新的八小时资格长稳。证据位于 `.codex-temp/camera-dma-046/`，首次启动日志为
`build/logs/first-boot-20261009-202314.log`。

## 047：受控 4,096 B fallback 实机覆盖

源码 `4bf341f` 增加默认关闭的 `RODAKOS_CAMERA_DMA_FORCE_4096`，只给 Camera sensor 组件
注入编译定义。开启时，非 JPEG 分配器跳过 6,144 B 候选并输出明确的 release fault marker；
JPEG 和普通 OFF 构建不改变。打包、验包和刷写均要求显式 fault allow 开关，避免测试镜像
进入普通发布流。host 回归新增独立 fault executable，验证仅尝试 4,096 B ring、half 为
2,048 B、每半一个 descriptor 且 marker 存在；Camera teardown 39/39 在 Debug 与
ASan/UBSan 下通过，generator 13/13，worker 17/17 与 7 组源码负控通过。

fault 包 `20261009-205201` / `camera-dma-fallback-047` 通过签名验包、COM3 VerifyOnly 与保留
NVS 的 `otadata + ota_0` 刷写。单串口窗口记录
`RODAKOS_RELEASE_FAULT_INJECTION_ACTIVE` 和
`selected=4096 actual=4096 half=2048 desc_half=1`，随后取得软件首帧、六阶段关闭和
65.000 秒 MQTT/Main/Voice 健康观察。`E:RX`、overflow、DQBUF、ESP error 均为 0，内部
heap median drop 为 0。

这只关闭“4,096 B 分支从未在实机执行”的覆盖缺口。应用最大连续内部块最低 6,400 B，
健康期 DMA largest 最低 6,656 B，Voice supervisor 最低剩余栈 2,388 B，内部历史最低
2,123 B；资源采集仍为 **NO_GO**。物理成像、充足连续余量、任意 OOM、完整资源释放和长稳
均未证明。测试后已恢复普通 046，确认 Home、原 ID、`bound`、tokenVersion 4、MQTT 在线，
并把工作区开关恢复 OFF、重建普通固件；fault 包不得用于生产。证据位于
`.codex-temp/camera-dma-047/`。

## 059/060：GC0308 test pattern 定位与普通恢复

`5972684` 增加默认关闭的 `RODAKOS_CAMERA_TEST_PATTERN`。059 诊断包在 Camera 打开后通过
`V4L2_CID_TEST_PATTERN` 请求 GC0308 彩条，并输出受控 fault marker。实机 Remote Camera
取得 320×240 彩条 JPEG，RGB 标准差约为 102.38/111.83/106.62；串口记录 6,144 B ring、
125 ms 首帧、258 帧和完整 STREAMOFF/fd/device release，停止后 internal/DMA largest 恢复
6,144 B。该结果证明 SCCB test-pattern 控制和 DVP/RGB565/JPEG/WebRTC 链路能传输动态像素，
普通单色暗帧不应继续归因于 JPEG 或 WebRTC 数据通路。

诊断后已恢复 `RODAKOS_CAMERA_TEST_PATTERN=OFF`，普通 060 包
`20261010-003215` / `camera-test-pattern-off-060` 通过验签、VerifyOnly、保留 NVS 刷写及
Recovery → Main → OTA confirmation → Home。普通二进制不含 fault marker；一次 Remote
Camera 在 91 ms 取得首帧、完整释放且无 Camera/DVP 错误，但 JPEG 仍与 058 的单色暗帧
逐字节一致。后续诊断应比较普通模式 GC0308 初始化后的关键寄存器和 test-pattern 切换前后
状态，并检查曝光/增益、XCLK/供电及镜头/遮挡。该证据不关闭物理画质、失败 STREAMON、
任意 OOM、完整并发或八小时资格门禁，状态仍为 **NO_GO**。

## 062/063：GC0308 寄存器收敛与普通恢复

提交 `c73c08f` 增加默认关闭的 `RODAKOS_CAMERA_SENSOR_DIAGNOSTICS`。诊断包
`20261010-011055` / `camera-register-settled-062` 在配置、STREAMON、首帧和第 60 帧
分别读取 GC0308 page 0/1，所有 SCCB 读取 `failures=0`，每次读取后恢复 page 0。实机首帧
94 ms、运行 328 帧，关闭阶段完成 `STREAMOFF`、fd close 和 Board Manager device release。

关键快照如下：

| 阶段 | page 0 暴光候选 | page 1 动态寄存器 |
| --- | --- | --- |
| configured | `03=00 04=96` | `62=81 63=21 64=69 65=69` |
| streaming | `03=00 04=96` | `62=81 63=21 64=69 65=69` |
| first-frame | `03=00 04=96` | `62=69 63=1f 64=56 65=5f` |
| settled（第 60 帧） | `03=01 04=e0` | `62=1c 63=1c 64=1c 65=1c` |

因此 AEC/AGC 已经在运行并改变了曝光相关寄存器；但 Remote Camera JPEG 仍与 058/060/061
完全同哈希 `7b68a3de4667b8288ebd434177f0344b58e198e53c67bef7fc51dfb5851b5f46`。这将问题
进一步收窄到模拟前端、镜头/遮挡、供电或普通 RGB 输出配置，不能据此声称物理画质通过。

诊断结束后已恢复普通 063：包 `20261010-064533` / `camera-register-off-063`，
`RODAKOS_CAMERA_SENSOR_DIAGNOSTICS=OFF`、`RODAKOS_CAMERA_TEST_PATTERN=OFF`，主镜像
7,161,264 B，SHA-256 `846b585769b96b6c6e77cc996d5442fabd19435bb30ab93d2f278d0b58b52ec3`。
本地验签、COM3 VerifyOnly、保留 NVS 的 `otadata + ota_0` 刷写、Recovery → Main → OTA
confirmation → Home、WiFi/MQTT 恢复均通过，未使用 `-Erase`；普通设备无 fault marker。
062 原始串口在 RodakOS `.codex-temp/camera-register-062/serial-062.log`，Remote Camera
证据在 Rodak `.codex-temp/camera-physical-058/camera-stream-*-062-settled.*`。物理画质、
任意 OOM、异常并发和八小时资格门禁继续 **NO_GO**，未启动新的长稳。

## 062 后的软件输入审计

为避免把已核对的 managed source 当成新的修复方向，补做了构建输入审计：

- `managed_components/espressif__esp_cam_sensor/sensors/gc0308/gc0308.c` SHA-256 为
  `36f221ef43559c9fc222a1dc23b91a5eb64fb899d521a8fbb11a08b305c2052a`，与
  `patches/dvp_deinit/2.3.0/provenance.json` 中受审查版本完全一致。
- BigSmart Board Manager 配置固定为 GC0308 DVP、20 MHz XCLK（GPIO5）、VSYNC GPIO44、
  DE GPIO46、PCLK GPIO7，8-bit data mapping 为 `16/18/8/17/15/6/4/9`；sensor 没有独立
  reset/pwdn GPIO。
- PCA9557 的 DVP_EN 为低有效，默认输出 `[1, 1, 0]` 保持摄像头供电；063 构建的
  `RODAKOS_CAMERA_DMA_FORCE_4096`、`RODAKOS_CAMERA_SENSOR_DIAGNOSTICS` 和
  `RODAKOS_CAMERA_TEST_PATTERN` 均为 OFF。

因此目前没有证据支持继续改 managed GC0308 寄存器表或 DVP 引脚映射。下一次硬件窗口应记录
摄像头模组镜头/遮挡状态、DVP_EN 电平、GPIO5 XCLK、PCLK/VSYNC 活动和摄像头供电；若电气
信号正常而普通帧仍为同一暗值，再考虑更换模组或针对模拟前端做板级维修。软件首帧、SCCB
读取和 test pattern 仍不能替代这些物理证据。

## 2026-10-10 Camera OOM 首次失败后重试 073d 与普通恢复 074

073d 在保持 8,192 B Camera 启动余量的前提下，加入一次性首次非 JPEG DVP ring 分配失败注入；失败后下一次启动跳过 6,144 B，优先使用按帧对齐的 3,840 B recovery ring（半环 1,920 B），常规路径仍优先 6,144 B、再回退 4,096 B。Host teardown Debug 41/41、camera_deinit_lifecycle 13/13、camera_serial_tool 13/13 和生成器回归通过，ESP-IDF 6.0.2 fault 构建/最终 ELF 审计通过。

故障包 `20261010-120147` / `camera-dma-fail-retry-073d` 通过签名验包、COM3 增量刷写（保留 NVS，未使用 `-Erase`）和启动确认。首轮恰好一个 fault marker、一个 `Not enough space`、无首帧并完整释放；重试选择 `configured=8192 selected=3840 actual=3840 half=1920 desc_half=1`，取得首帧（串口 uptime 84,558 ms）、六阶段关闭完整，并完成 65.047 秒 MQTT/Main/Voice 健康观察。健康期 internal/DMA largest 均为 8,192 B，Voice supervisor 最低剩余栈 4,432 B，internal 历史最低 3,395 B，无错误、panic、abort、E:RX 或 Camera OOM。串口 SHA-256：`815eaa1c51a6f3884ec73ca3764fd820e169b454ad1c668c820b3e93ad111493`；证据位于 `.codex-temp/camera-dma-fail-retry-073c/`。

故障验证结束后已恢复普通 OFF 包 `20261010-121519` / `camera-dma-recovery-normal-074`，复用设备当前 immutable Recovery，保留 NVS、绑定和 OTA 状态；Recovery 校验、Recovery → Main、OTA confirmation、Home、WiFi/MQTT 均通过，主镜像 SHA-256：`73964f7763169bc4f9e476a91602e74d272a7afef16a64a8845f135686c9ae43`。普通 Camera 首帧和六阶段关闭通过，但第 1 轮 65 秒健康观察的最大连续 internal/DMA 仅 6,656 B，门禁判定 `NO_GO`，因此未把普通循环写成通过，也未启动长稳。设备当前保持普通 OFF 固件。发布状态继续 **NO_GO**：物理画质、任意 OOM 矩阵、异常并发、生产 readback/power-cut 和八小时资格仍未完成。

## 2026-10-10 Camera 同请求自动 OOM 重试 075 与普通恢复 076

074 的普通回归表明，将启动前 reserve 释放阈值全局提高到 8,192 B 会使首轮过早释放 Home return reserve，关闭后失去 reserve 释放带来的连续块合并，健康期 internal/DMA largest 降到 6,656 B。076 将普通启动阈值恢复为 4,096 B；若 Camera 启动实际返回 `Camera OOM` 或 `Not enough space` 且 reserve 仍存在，则在同一次 Camera 请求中释放 reserve 并自动重试一次。

故障包 `20261010-130731` / `camera-dma-auto-retry-075` 在同一次 Camera 请求内记录恰好一个首次 ring fault、一个 `Not enough space` 和一个自动重试 marker；重试选择 `selected=3840 actual=3840 half=1920 desc_half=1`，取得首帧、六阶段关闭并完成 65.094 秒健康观察。健康期 internal/DMA largest 为 8,192 B，internal 历史最低 3,283 B，Voice supervisor 最低剩余栈 4,432 B，无 error、panic、abort 或 `E:RX`。串口 SHA-256 为 `f0feb6818e9c2620cfb90089cb9e2bd1c036c82cf4b2ab1bd230941d598c068c`。

验证后已恢复普通 OFF 包 `20261010-131648` / `camera-dma-auto-retry-normal-076`，主镜像 SHA-256 `f0c39cdc47c7052190abc5b4193bead896bea7c13503e64f32ee6726d4940dd1`。包复用设备匹配的 immutable Recovery，保留 NVS、绑定与 OTA 状态，Recovery → Main → OTA confirmation → Home、WiFi/MQTT 通过。两轮普通 Camera → Home 均选择 6,144 B ring、取得首帧和六阶段关闭，并分别完成 65.078/65.031 秒健康观察；第二轮在 `largest=3968 required=4096` 时释放 reserve。全窗最低健康期 internal/DMA largest 为 8,192 B，internal 历史最低 3,307 B，Voice supervisor 最低剩余栈 4,432 B，无 fault marker、Camera OOM、error、panic、abort 或 `E:RX`。串口 SHA-256 为 `cca7f77ea32090090196488238ffd107d24be2c6cca8ad8c22d38570328c0cc2`。

075/076 关闭“用户必须退出再进 Camera 才能从首次 ring OOM 恢复”和 074 的普通路径余量回归，但不替代任意 OOM 矩阵、物理颜色/清晰度/电源轨、混合媒体/网络/音频并发、生产 readback/power-cut 或八小时资格。发布状态继续 **NO_GO**，当前不启动长稳。

## 2026-10-10 Camera + Photos 内部堆压力窗口

普通 OFF 076 上的 Camera + Photos/SD 严格重叠窗口成功扫描并初始化 41 张照片，Camera 保持
软件预览可见并完成 161 帧和六阶段关闭，但在 Photos 返回 Home 附近记录 2 次
`CameraService: Camera OOM`、6 次 `esp-aes: Failed to allocate memory`、6 次
`PEER_DEF: Write fail -84`，Voice `internal_min=127 B`。因此该窗口不是通过证据；它只说明
Camera 生命周期最终能关闭，不能推导任意 OOM 或媒体并发健康。原始串口 SHA-256 为
`48b61e1895103193797068af09f846c52d828829c127f0d90e1222013bddd0d3`，证据在 Rodak
`.codex-temp/resource-concurrency-029/current076-camera-photos-overlap/`。

Photos 原先为图库全部条目立即创建 LVGL tile，现已改成每页最多 6 个 tile，并在翻页时清理
旧控件、缩略图和 timer；原始照片索引保留。Host Debug 与 ASan/UBSan Photos 回归均 25/25
通过。修复后的 Camera + Photos 实机复测、视频期连续堆余量、任意 OOM 矩阵和八小时资格
门禁仍未完成，发布继续 **NO_GO**。

## 2026-10-10 Camera + Photos 后续 077–079

077 只加入 Photos 6 项分页，实机仍出现 3 次 Camera OOM、6 次 AES 分配失败和 6 次
`Write fail -84`，说明 LVGL tile 数量不是充分根因。078 进一步收敛 JPEG 峰值：worker 不再为
sequence 预复制完整帧；编码直接从锁内最新 strided RGB565 转入单个 RGB888 PSRAM 缓冲；输出
改为 96 KiB heap-caps scratch，再复制为实际 JPEG 长度。Camera capture 46/46 和 8 个附加
probe、Photos 25/25 均在 Debug 与 ASan/UBSan 通过。

078 同窗口中 Camera OOM 降为 0，Photos 初始化、Camera 持续可见、182 帧及六阶段关闭均完成；
但仍有 2 次 AES 分配失败、2 次 `Write fail -84`，Voice `internal_min=83 B`，停止后
internal/DMA largest 仅 6,144 B。串口 SHA-256 为
`a02c0865cb1d65175445a905bb7ff3d3505cbc414ebd927b85ebaf23eb2fbdfa`。

079 的“Photos 期间暂停 JPEG、Home 后延迟恢复”导致 WebRTC 会话关闭和 Camera 提前停止，且仍
有 1 次 AES 分配失败，已从源码撤销。设备最终恢复为与当前源码一致的 078 普通 OFF 镜像
`c2d8acfd1b556b13dd2527bd147a9ba21ad3b5fe99de7082cefd0ca6b3142c9e`，保留 NVS、绑定和
immutable Recovery。当前只关闭该窗口的 Camera OOM，AES/peer write、8,192 B 恢复和长稳仍
为 **NO_GO**。

## 2026-10-10 Camera + Photos AES 分配失败根因 080–082

080（`20261010-191429` / `camera-photos-jpeg-chunk-080`，main SHA-256
`f86e0ad84b4116d8ab76b0b347d94f80a9a7c95fcb70df7b2703c6c77f99b5d8`）把 Camera DataChannel
分片从 10,000 B 降到 2,048 B；同一 41-photo 窗口反而出现 18 次 `esp-aes: Failed to allocate memory`、
17 次 `Write fail -84`，随后 MQTT TLS read `-0x0084` 断线并提前关闭 WebRTC/Camera。081
（`20261010-204623` / `camera-photos-jpeg-chunk-081`，main SHA-256
`640509db7105ba040aa81035fba29a595c3fcc8f1ec471e2207657187bafbf7c`）降到 1,024 B，仍有 6 次 AES
失败、5 次 `-84` 和 MQTT 断线；peer 停止时 sampled internal/DMA largest 最低只有 248 B。两次
Camera 均完整 STREAMOFF/fd close/device release。串口 SHA-256 分别为
`7e1af400ebc2dd30001e456b5b144e2650aff8c011f6dce172d19fe6a4ee3446` 与
`5246d2cea7f863ee5aa88a07958f72e9f6d0a0afc39ec4b55e1dbb3387b39d42`。分片大小因此不是根因，
080/081 的分片修改未提交。

ESP-IDF 6.0.2 `esp_aes_dma_core.c` 在输入或输出不具备 DMA 能力时，为每次 AES-DMA 申请最多
1,600 B 的 internal DMA bounce buffer 和描述符；内部堆碎片化时 DTLS 与 MQTT TLS 同时失败。
内部堆的确定性消耗者是 `esp_new_jpeg` 0.6.1：其 `jpeg_calloc_inner` / `jpeg_calloc_align_inner`
优先 INTERNAL，编码器与解码器各约 10 KiB 状态。Camera JPEG worker 每帧 open/close 编码器，
Photos 缩略图每张图 open 解码器两次（每 tick 两张），两者在同一窗口内反复争抢内部堆。

082 把已审阅的 `ScreenJpegAllocationScope` 扩展到 `CameraService::CaptureJpeg` 和
`ImageLibrary::LoadMemoryImage` 的 JPEG 解码段：codec 状态和输出改走 PSRAM，PSRAM 不足时
返回失败、不回退 INTERNAL。两个函数标为 `noinline`，`tools/check_screen_jpeg_allocator.py`
的最终 ELF 门禁只接受 DisplayService/Camera/ImageLibrary 三个调用者，并要求每个都有进入与退出；
新增 partial-name、extra-caller、missing-caller 负例（检查器 26 项）。Camera capture 47/47、
Photos 25/25、DisplayService、Home、allocator 均在 Debug 与 ASan/UBSan 通过；Camera 与 Photos
新用例在修复前源码上失败，`run_negative.py` 新增 `missing-camera-scope` 变异并被检出（5/5）。
ESP-IDF 6.0.2 构建、最终 ELF 分配门禁（Camera 5、DisplayService 3、ImageLibrary 3 个 scope
调用点，native TLS 仍 32 B/任务）与 Camera teardown 审计通过。

开发签名包 `20261010-230340` / `camera-photos-jpeg-psram-082`，main 7,165,360 B，SHA-256
`7cb2eb4c69bd452166876653eb9dbce7d288187d63f6c9a93b3c25f25832c796`，manifest SHA-256
`92d08354846a03993fd0588ae3c2269d2a6c7ddf1ed5b53bd5d1ae172e56f70a`，ZIP SHA-256
`c269e438428350b8a64584dca2e78cc42190d2fc4551fc1e9974ac0d763da053`。COM3 VerifyOnly 通过，
保留 NVS 仅写 `otadata + ota_0`，未使用 `-Erase`；Recovery → Main → OTA confirmation → Home
通过。仅串口的 Photos → Home 冒烟（无 Camera）初始化 41 张照片，AES/`-84`/panic/abort 为 0，
健康期 internal/DMA largest 8,192 B、Voice `internal_min` 4,107 B；串口 SHA-256
`cd1cf8cba89837797f6e1d2fc92ccccbd27ff7b8039e50dd264ebc8cde57e198`。

Camera + Photos 严格重叠窗口尚未在 082 上复测：该窗口由 Rodak 桌面端通过 CDP 4021 驱动，
当前运行的 Rodak dev 实例未开启远程调试端口。因此 AES/peer write 门禁仍未关闭，发布保持
**NO_GO**。

## 2026-10-11 082 Camera + Photos 同窗复测

在 082 普通开发签名固件上，用 Rodak（CDP 4021）复跑与 076–081 相同的 Camera + Photos 严格重叠窗口：

- **长时间运行设备（uptime 约 8.2 小时，未复位）**：窗口在 Photos 前就失败。peer `connected` 时
  internal/DMA largest 为 3,328/400 B（新启动时为 3,840/3,840 B），DTLS 握手后立即出现 13 次
  `esp-aes: Failed to allocate memory`、12 次 `Write fail -84` 和 1 次 MQTT transport error，
  Camera 在 7.3 秒/113 帧后由断线收尾（完整 STREAMOFF/fd close/device release），Rodak UI 未取得首帧。
  串口 SHA-256 `47a2391f03a5a42c0f184f5e507ca0c6cbcf9b3c84cac397ef6798b5df5b2034`。
- **RTS 复位后（未擦除 Flash，uptime 约 8 分钟）**：同一窗口通过。7.0 秒首帧，41 张照片初始化，
  Camera 在 Photos 期间与返回 Home 后均可见，UI Stop 49 ms 移除画面；143 帧、六阶段关闭完整。
  **Camera OOM、AES 分配失败、`Write fail -84`、MQTT 断线、panic/abort 均为 0**。peer 采样最低
  internal/DMA largest 3,840 B（081 为 248 B），Voice `internal_min` 799 B（081 为 127 B），
  supervisor 最低余量 4,432 B。串口 SHA-256
  `e412e05014adce646d62075e713641e65fc289073a99edbbe26e9f8d6bdd07ce`。

结论：082 消除了 Photos 缩略图解码与 Camera 编码造成的 AES 失败（同窗 076–081 均失败，082 首次
全零），但未消除长时运行后的内部堆碎片：8 小时 uptime 设备在 Camera 启动前 internal/DMA largest
已从 8,192 B 降到 7,936 B，peer 建立后只剩 400 B DMA largest，DTLS 首批写入即失败。停止后健康期
largest 为 6,656 B（新启动后同窗为 6,144 B），均未恢复 8,192 B。因此 Camera + Photos 局部门禁
仅在启动后短窗口内关闭；长时运行后的 WebRTC/TLS 内部堆余量、8,192 B 停止后恢复与八小时资格
继续 **NO_GO**。

## 2026-10-11 长时内部堆碎片根因：mDNS 任务栈 083

broker 中断实验（082，单次中断后重连）表明 MQTT/TLS 重连本身不消耗内部堆：中断前 internal
free 24,347 B，TLS 重连失败的前 25 秒仍为 24,547 B；第三次 TCP 失败触发 bootstrap 刷新、刷新失败后
`DiscoverServerTrustRoutes` 首次 `mdns_init()`，串口记录 `mDNS task will be created from internal RAM`，
internal free 立即降到 19,583 B，恢复连接后 18 分钟保持约 19.8 KB 不回升。mDNS 组件默认从内部 RAM
分配 4 KiB 任务栈和记录内存，`mdns_init()` 只调用一次且不释放，因此任一次服务器不可达即永久占用约
5 KB 内部堆，与 8 小时设备空闲 internal free 约 19.7–22 KB 一致。串口 SHA-256
`53be9b1df60ba308abd444563be0d5120c305b9bafadd4dba3dcad470c312a0b`。

**082 复现**：复位后 MQTT 连接（internal free 27,119 B），中断 Rodak 触发 mDNS（22,203 B），恢复后
21,783 B，随后 Camera + Photos 同窗失败：peer `open-before` internal/DMA largest 4,608/3,328 B，DTLS
server handshake 首次返回 `-0x008d`（`MBEDTLS_ERR_SSL_ALLOC_FAILED`），随后 `-0x7700`、AES 分配失败与
MQTT 断线，UI 未取得首帧；Camera 会话在握手失败后未关闭，停止后 internal free 仅 6,735 B、DMA largest
480 B。同一序列在复位后不中断时通过，唯一差异是一次触发 mDNS 的中断。串口 SHA-256
`2ae8761dab4eb74ec507139a4157b6494393e71ac9f2dec9db7e836f463c68db`。

**083 修复**：`sdkconfig` / `sdkconfig.defaults` 设置 `CONFIG_MDNS_TASK_CREATE_FROM_SPIRAM=y` 与
`CONFIG_MDNS_MEMORY_ALLOC_SPIRAM=y`（`CONFIG_FREERTOS_TASK_CREATE_ALLOW_EXT_MEM=y`、`SPIRAM_USE_MALLOC=y`
已启用）。ESP-IDF 6.0.2 构建、最终 ELF JPEG 分配门禁与 Camera teardown 审计通过。开发签名包
`20261011-085035` / `camera-mdns-psram-083`，main 7,165,344 B，SHA-256
`f699e0ea557233c8f7303d6a1f5657f7b513fc9cc51ab89eab97319f587182db`；COM3 VerifyOnly、保留 NVS 仅写
`otadata + ota_0`、Recovery → Main → OTA confirmation → Home 通过。

**083 同序列 A/B**：复位后 MQTT 连接 27,095 B；中断后串口记录 `mDNS task will be created from SPIRAM`，
恢复连接 26,459 B（082 为 21,783 B），同窗前 26,343 B。Camera + Photos 同窗通过：7.0 s 首帧、41 张照片、
Photos 与返回 Home 期间均可见、Stop 49 ms，144 帧、六阶段关闭完整；**AES 分配失败、`Write fail -84`、
DTLS 握手错误、Camera OOM、panic/abort 均为 0**，6 次 MQTT transport error 全部位于有意中断期间、
Camera 启动前。peer 采样最低 internal/DMA largest 3,200 B，Voice `internal_min` 623 B，supervisor 最低
余量 4,432 B。串口 SHA-256 `e9de2f003e3a69247eb947c7ef12dbf92edc3db8b4f4f2ef5ffa27c6a22c335e`。

仍未关闭：停止后健康期 internal/DMA largest 为 6,144 B，未恢复 8,192 B；Camera peer 没有连接/握手
截止时间，DTLS 握手失败但 esp_peer 未报告 CONNECT_FAILED 时会话保持打开并占用内部堆（082 复现）；
长时运行除 mDNS 外的其他累积来源需要更长 soak 验证；发布继续 **NO_GO**。

## 2026-10-11 Camera WebRTC 连接截止时间 084

082 复现中 DTLS server handshake 返回 `-0x008d`（`MBEDTLS_ERR_SSL_ALLOC_FAILED`）后以 `-0x7700` 重试，
esp_peer 的 `main_loop` 保持正常且未报告终止状态，Camera 会话因此一直占用 peer、预览与 JPEG
资源（停止后 internal free 6,735 B、DMA largest 480 B）。`WebRtcCameraService` 原先只在 esp_peer
回调终止状态或 `main_loop` 返回错误时停止，没有连接/握手截止时间。

084 在 `WebRtcCameraService::Config` 增加 `connect_timeout_ms`（默认 20,000 ms，0 被拒绝）。Start
在 `esp_peer_new_connection` 前设置截止时间，JPEG 通道打开时清零；peer task 每轮检查，到期后
记录 `connect-timeout`、按 `CONNECT_FAILED` 走与 SDK 失败相同的 RequestStop/FinishStop 路径：
关闭 peer、停止 JPEG 与远端预览、发布终止状态（MQTT 撤销 stream lease 并回报 failed），任务由
既有退役机制回收。20 秒大于 Rodak 渲染端 15 秒首帧超时，避免设备先于 UI 中止仍在协商的会话。

Host：display_control_ack_service 64/64 在 Debug 与 ASan/UBSan 通过，新增 3 项截止时间用例；
移除截止判断的负对照使到期用例在回收断言处失败；mqtt_volume_service 8/8（同步 fake Config）。
ESP-IDF 6.0.2 构建、最终 ELF JPEG 分配门禁与 Camera teardown 审计通过。

开发签名包 `20261011-100244` / `camera-connect-deadline-084`，main 7,165,520 B，SHA-256
`6270df4608e8624f57e9a4f42b288e5762af89ca3ab6b20f9b82097aeaee1ef0`，manifest SHA-256
`c8065656056accd361d6663ea1609e535df211e9b953967b772194c7072fb994`；COM3 VerifyOnly、保留 NVS 仅写
`otadata + ota_0`、Recovery → Main → OTA confirmation → Home 通过（包含 083 的 mDNS PSRAM 配置）。

实机无应答验证：Rodak 启动 Camera 会话但不应答设备 SDP，使 ICE/DTLS 无法完成。设备在预览启动后
20.8 秒记录 `Camera channel did not open within 20000 ms; closing session`，随后 STREAMOFF、fd close、
device release 完整，`phase=stopped`；Rodak 在 21.6 秒收到 `failed`（“设备视频连接失败”）。停止后
internal free 25,487 B、largest 6,144 B，AES/panic/abort 为 0。串口 SHA-256
`b7fd72e9a744da61a9511ae72bc79e310c18a712fffc90a0d443abb899762c2f`。

该截止时间同时覆盖 DTLS ALLOC_FAILED 后 SDK 不报告失败的场景，但未在实机重新制造该内存失败；
截止前 20 秒内会话仍占用资源。停止后 8,192 B 恢复、任意 OOM 与八小时资格继续 **NO_GO**。

## 2026-10-11 DTLS 失败复现与停止后连续块归因（084diag / 085）

**DTLS 内存失败复现（084diag，未提交）**：在 084 上临时将 mDNS 改回内部 RAM，复位后单次中断触发
mDNS，再跑 Camera + Photos。peer 打开前 internal/DMA largest 5,120/3,968 B，候选阶段 DMA largest 降至
80 B；本次 DTLS 握手成功，随后首个 `mbedtls_ssl_read` 返回 `-141`（`PSA_ERROR_INSUFFICIENT_MEMORY`），
伴随 AES 分配失败与 MQTT 断线。esp_peer 自行检测到 DTLS 关闭（`-30848`）并报告 `Peer disconnected`，
Camera 由既有终止路径在 0.5 秒内完整关闭。内存失败可复现，但本次 SDK 报告了失败，082 的“不报告、
会话不关闭”路径未再出现，因此 084 的 20 秒截止时间没有在真实内存失败中触发；截止时间仍由宿主
测试与实机无应答会话覆盖。复现结束后已恢复 mDNS PSRAM 的 `sdkconfig`。串口 SHA-256
`b88ef8f15d3a9557ca224bc5b6d5f03266f005d7cc895e38b7bbdd00db40f5ba`。

**停止后连续块归因（085 release-test 诊断）**：新增仅在 `RODAKOS_RELEASE_TESTS` 构建中编译的串口命令
`RODAK_RELEASE_TEST_V1 heap_map`，用 `heap_caps_walk` 列出内部堆所有 ≥512 B 空闲段及两侧已用块大小
（捕获结构放在 PSRAM，回调在堆锁内只写固定存储）。

- 本地 Camera → Home 两轮：Camera 前 8,296 B 空闲段（0x3fcc780c）在停止后为 8,192 B，健康期 largest
  恢复 8,192 B；本地预览与 Home return reserve 路径不残留碎片。串口 SHA-256
  `1940926234d2dd09e5d5b91da3768ace9bc6d4e61ad4435748c0463f73994099`。
- Rodak 远端（WebRTC）Camera 六轮：第一轮后同一 8 KiB 段被一块 84 B 常驻分配切成 6,804 B + 1,296 B，
  另有两段约 6.1 KiB 空闲段被小块常驻分配占满；之后五轮停止后 largest 始终为 6,656 B、internal free
  在 13.6–14.4 KB 之间波动，不再逐轮下降。因此停止后 6,144–6,656 B 来自**首个远端会话**一次性留下的
  小块常驻内部分配（推测为 WebRTC/DTLS/lwIP 首次使用时初始化且不释放的对象），不是每次会话的泄漏，
  也不是本地 Camera 或 Home 重建造成。串口 SHA-256
  `a773b9e57e101cb99ea25c4fd47802df3e4fb04517791bfd54db31ec4db41ad2`、
  `f2aa9059189da57f6ea44b10141c482b19e85ad42cff3391594ecd99019929f3`。

下一步需定位这块 84 B 及其他首次远端会话常驻块的分配者（heap tracing standalone + 调用栈，或在首个
远端会话前预热/预留），以决定把它们移到 PSRAM 还是在启动阶段预先分配；在此之前停止后 8,192 B
门禁继续 **NO_GO**。设备已恢复已发布的普通 084 包 `20261011-100244`（main SHA-256 `6270df46…`）。

## 2026-10-11 远端 Camera 停止后 8,192 B 恢复 087–094

085 的结论（首个远端会话留下常驻小块，导致停止后 largest 6,144–6,656 B）已逐块定位，共三个
分配者，均为“首次使用时分配、之后不释放”，且恰好落在当时唯一的 8,296 B 空闲段内：

1. **84 B：DTLS CTR_DRBG 互斥量泄漏（087，esp_peer 缺陷）**。12 帧 heap trace 调用栈为
   `xQueueCreateMutex` ← `pthread_mutex_init` ← `mbedtls_mutex_init` ← `mbedtls_ctr_drbg_seed` ←
   `dtls_srtp_try_gen_cert` ← `peer_open` ← `esp_peer_open` ← `WebRtcCameraService::Start`。
   `dtls_srtp_try_gen_cert` 先 seed 一次 `ctr_drbg`，首次连接无缓存证书时 `dtls_srtp_selfsign_cert`
   又对同一上下文 seed；`mbedtls_ctr_drbg_seed` 无条件初始化互斥量，第一个 84 B 队列被覆盖而泄漏
   （每次开机一次，后续连接复用缓存证书）。Mbed TLS 文档明确禁止未 free+init 就再次 seed。修复：
   `rodakos_modules/esp_peer/src/dtls_srtp_v6.c`（已移除）在自签名路径前 `mbedtls_ctr_drbg_free` +
   `mbedtls_ctr_drbg_init`。上游仓库 `espressif/esp-webrtc-solution` 中的对应源文件 `src/dtls_srtp_v6.c`
   也存在同一问题，应在该仓库报告（尚未报告）。
2. **392 B：GPIO ISR 服务表（091）**。开机时无驱动安装 GPIO ISR 服务（按键轮询、触摸中断脚未接），
   DVP 驱动在首次 `VIDIOC_STREAMON` 的 `esp_cam_new_dvp_ctlr_ext` 中调用
   `gpio_install_isr_service`，`GPIO_NUM_MAX × 8 = 392 B` 表从内部 RAM 分配且永不释放。完整 heap
   tracing 因包装分配器改变了布局而看不到它；改用不改变布局的 `CONFIG_HEAP_USE_HOOKS` 分配钩子按
   388–400 B 范围采样，唯一落在旧 8 KiB 段内的记录即此表。修复：`app_main` 在
   `esp_board_manager_init` 前以与 DVP 相同的 `ESP_INTR_FLAG_LOWMED | ESP_INTR_FLAG_IRAM` 预先安装，
   DVP 自身调用返回 `ESP_ERR_INVALID_STATE` 并沿用该服务（BigSmart 未启用按键 power-save，不冲突）。
3. **16 B：中断向量描述符（094）**。ESP-IDF `intr_alloc` 首次使用某 CPU 中断线时创建 16 B
   `vector_desc_t`，`esp_intr_free` 只清标志不释放。DVP 在首次 STREAMON 时于调用者 CPU 分配 GDMA RX
   中断，该线尚无描述符，于是描述符落入最大空闲段。通过 USB-JTAG 遍历 `vector_desc_head` 确认：
   阻塞块 `0x3fcc91d8` 为 CPU1 中断 11 的描述符（停止后 source 为 `ETS_INTERNAL_UNUSED_INTR_SOURCE`）。
   093 先尝试每 CPU 预分配一个禁用的共享中断作为锚点，无效：ESP32-S3 GDMA 中断不共享，不会复用共享线
   （停止后仍 6,144 B）。094 修复：`app_main` 在
   board manager 初始化前经 `esp_ipc_call_blocking` 在每个 CPU 上用固件不使用的中断源（蓝牙已关闭、
   SDIO slave、UHCI、MCPWM、TWAI、eFuse）分配禁用的低/中优先级中断直到无空闲线，再全部释放；描述符
   留在低地址，之后的驱动直接复用。启动日志：CPU0 10 条、CPU1 15 条；JTAG 复核所有描述符均位于
   0x3fce9xxx。

调试命令：release-test 构建保留 `heap_trace_start` / `heap_trace_dump`（仅在
`CONFIG_HEAP_TRACING_STANDALONE=y` 时编译）；提交的 `sdkconfig` 保持 `CONFIG_HEAP_TRACING_OFF=y`、
`CONFIG_HEAP_USE_HOOKS` 关闭。尺寸探针与 heap_peek 仅用于本次定位，未提交。

**release-test 验证（Rodak UI 远端会话 ×3，每轮运行中、停止后 15 s、停止后 60 s 各一次 heap_map）**：

| 候选 | 修复 | 三轮停止后 largest | 串口 SHA-256 |
|---|---|---|---|
| 087 | DTLS | 6,144 / 6,144 / 6,144 | `c108c543a5bce6b056658dfb39697437ef1f74f45f083818623777ef8b504261` |
| 090 | DTLS | 6,144 / 6,144 / 6,144 | `760257ba8cfaa130bda69ef60a9587206ce7253a05e358c1c290c875a3080a3d` |
| 092 | DTLS + GPIO ISR | 6,144 / 6,144 / 6,144 | `8f071ebfa59e7a95434832ca52caa6dc0a276cf6069d4d5055cd948f09e05844` |
| 093 | + 共享中断锚点（无效） | 6,144 / 6,144 / 6,144 | `643b5ebd40b2ab1181ae4ca003b3269306aba124ded38c1785df98a31e5690eb` |
| 094 | DTLS + GPIO ISR + 中断线预热 | **8,192 / 8,192 / 8,192** | `cf1915c92b56edf030440d5909e874ffe1cf9aee593d7994efe842dabfda68a8` |

094 release-test 包 `20261011-231805` / `fix-094rt`（main SHA-256
`f4e603a50d0164eace89c2f68f666c8114f0474aae3e8379f513ad95798bfaed`）：开机前 8,296 B 空闲段
（0x3fcc7a3c）在三轮停止后均保持完整；三轮首帧 7.1–8.2 s（UI 侧）、设备首帧 63–94 ms，三次
`CloseStream: device release complete`；Write fail、transport error、AES 分配失败、panic、abort 均为 0。
停止后 internal free 在 12.9–18.6 KB 之间，不逐轮下降。

普通包 `20261011-235020` / `camera-heap-fixes-094`（`RODAKOS_RELEASE_TESTS=OFF`，main 7,166,176 B，
SHA-256 `daae64bf69f02a685a8c8bbf6efbe6850d7ceae3c419cf213fa345a7cdbdf093`，manifest SHA-256
`b3525458622e40c047c2e314f7f91a600ffe0762862da3dce12bbf9c38b1f9a1`）：COM3 VerifyOnly、保留 NVS 仅写
`otadata + ota_0`、Recovery → Main → OTA confirmation → Home 通过，启动日志记录 CPU0/CPU1 预热 10/15
条中断线。Rodak 远端 Camera 一轮：会话前 Main health internal/DMA largest 8,192/8,192 B；设备首帧
70 ms，停止后 `device release complete`、`phase=stopped`；停止后 0.2 s 起 Main health 即为
internal/DMA largest 8,192/8,192 B，随后 90 秒保持（internal free 19,951 B）。Write fail、transport
error、AES 分配失败、panic、abort 为 0。串口 SHA-256
`18e5a54e7e4d9bd9c180d9854493660a8d5eef3e7613532554b700ab5e4a74ce`。

Host：display_control_ack_service 4/4、mqtt_volume_service 8/8、camera_capture 9/9 在 Debug 与
ASan/UBSan 下通过；ESP-IDF 6.0.2 构建、最终 ELF JPEG 分配门禁与 Camera teardown 审计通过。

结论：远端 Camera 停止后 8,192 B 恢复门禁转为 **GO**（本地 Camera → Home 已于 085 验证）。任意 OOM、
混合失败矩阵与八小时资格窗口继续 **NO_GO**。设备停留在普通 094 包。

## 2026-10-12 release-test 单点资源失败矩阵 095

在 094 源码的 release-test 构建上（包 `20261012-005343` / `fault-matrix-095`，main SHA-256
`f4e603a50d0164eace89c2f68f666c8114f0474aae3e8379f513ad95798bfaed`，与 `fix-094rt` 同一镜像）依次武装
`RODAK_RELEASE_TEST_V1 fail_alloc` 的全部 5 个目标，每个目标只触发一次，随后立即重复同一路径验证恢复：

| 目标 | 触发路径 | 失败处理 | 恢复 |
|---|---|---|---|
| `camera_task` | 串口启动 Camera，STREAMON 后 `camera_preview` 任务创建失败 | 记录 `Failed to start camera preview task`，STREAMOFF、fd close、device release 完整 | 再次进入 Camera：DMA largest 8,192 B，64 ms 首帧 |
| `image` | Photos 首页缩略图读缓冲分配失败（41 张） | 单个 tile 标记 Preview failed，应用继续 | 再次进入 Photos 正常初始化 |
| `home_page` | Clock → Home 时首页网格创建失败 | `HomeApp OnCreate failed; keeping current app`，停留在 Clock，`RODAK_APP_LAUNCH_COMPLETE ok=false` | 下一次 Home 请求完整渲染 2/2 页，largest 8,192 B |
| `voice_task` | `RODAK_VOICE_TEST_V1 wake`，`assistant_io` 任务创建失败 | 交互以错误结束，内存回到 internal largest 8,192 B | 下一次 wake：I/O 任务就绪、首帧音频发出、stop 后回到 8,192 B |
| `mqtt_config` | 停止 Rodak（broker）触发凭据刷新/重连，快照分配失败 | 记录 `Cannot allocate MQTT credential refresh snapshot` 并结束本次刷新；传输错误由 ESP-MQTT 重连 | 重启 Rodak 后 `Unified MQTT connected: generation=1` |

6 次 heap_map（基线与每个目标之后）internal largest 均为 8,192 B，free 23.0–24.1 KB；五个故障
marker 各恰好 1 次；panic、abort、Backtrace、assert、Write fail、AES 分配失败均为 0。串口 SHA-256
`3830be1acc71b083db28c8133e3cf8ec59d4a6a8de72e79e3f7b1bd99ff2b304`；脚本与证据位于 Rodak
`.codex-temp/resource-concurrency-029/fault-matrix-095.sh`、`current095-fault-matrix/`。验证后设备已恢复普通
094 包 `20261011-235020`（main SHA-256 `daae64bf…`），VerifyOnly 与保留 NVS 刷写、启动确认通过。

该矩阵关闭“已命名的单点分配/任务创建失败可恢复”这一局部门禁，但只覆盖 5 个预设边界：任意
LVGL/CLIB 内部分配、DMA/IRQ/cache-off、异常 SD/媒体、TLS/OTA/NVS 并发失败与多点同时失败仍未
覆盖，发布继续 **NO_GO**。

## 2026-10-12 真实 STREAMON 内存失败与重试 096

#28 剩余门禁要求“在硬件上实际触发失败 STREAMON，确认 fd/mmap/device 完整释放，并在压力解除后第二次
Camera 成功”。之前的 073d/075 依赖 `RODAKOS_CAMERA_DMA_FAIL_FIRST_RING` 注入。096 在 release-test 构建
新增 `RODAK_RELEASE_TEST_V1 hold_dma <limit>` / `release_dma`：逐块持有内部 DMA 可用内存（每块 ≤4 KiB，
句柄表在 PSRAM）直到最大连续块低于 limit，**不武装任何 fail_alloc 或 ring 故障**，让驱动的真实分配失败。

包 `20261012-011908` / `streamon-oom-096`（main SHA-256
`9c9d71fe9bdfd17c7dec944616111c2507446f8143b7404684b58a121a73fda8`，源码 `14dccd6`），两轮，每轮在 Clock
中持有内存（Home 退出会释放约 7 KiB LVGL 内存，第一次尝试因此 Camera 仍以 6,144 B ring 成功，
记录为 attempt1）：

| 轮次 | 持有后 internal DMA largest | 打开 Camera | 释放后 | 重试 |
|---|---|---|---|---|
| 1 | 992 B（STREAMON 前 1,536 B） | `no mem for CAM DVP DMA ring` → `Not enough space`；fd close、device release 完整，未进入 STREAMOFF；Camera 应用 Pause 释放 UI/预览/音频 | 8,192 B | 选择 3,840 B recovery ring，86 ms 首帧 |
| 2 | 736 B | 同上 | 8,192 B | 3,840 B recovery ring，89 ms 首帧 |

每轮之后 70 s 健康窗口：MQTT/Main health internal/DMA largest 8,192 B，MQTT connected；5 次 heap_map
largest 均为 8,192 B；fail_alloc marker 0、panic/abort/Backtrace/assert/STREAMOFF failed/`E:RX` 均为 0。
串口 SHA-256 `a3aa419ef9eb0616af30cc6b0aa80ed2ea0017f71911a5822d98d9ba188aca8c`；脚本与证据位于 Rodak
`.codex-temp/resource-concurrency-029/streamon-oom-096.sh`、`current096-streamon-oom/`（另存 attempt1 与
两份脚本并发写入的 attempt2-mixed，不计入结论）。验证后设备已恢复普通 094 包 `20261011-235020`。

该结果关闭“真实 STREAMON 内存失败后完整释放并在压力解除后重试成功”门禁；内存压力在 release-test
构建内制造，普通构建不含 hold_dma。物理画质、任意分配矩阵、生产签名/power-cut 与八小时资格继续 **NO_GO**。

## 2026-10-12 LVGL 任意分配失败 097

新增 release-test 命令 `RODAK_RELEASE_TEST_V1 lvgl_alloc_fail <skip> <count>`（`e41878e`）：链接期包装
`heap_caps_malloc_default` / `heap_caps_realloc_default`，仅对 `taskLVGL` 生效，先放行 skip 次再失败 count 次。
扫描脚本对 Home→Clock/Settings/Photos、Clock→Home 在 skip 0/3/10/30/80 各注入一次，随后无故障重复同一切换。

**发现并修复两个缺陷：**

1. **触摸读取回调每帧堆分配（`f0ed644`）**：`TouchReadCallback` 把捕获多个引用的 lambda 交给
   `std::function`，超出本地缓冲，每次 LVGL 输入读取都在 LVGL 任务内 `operator new`。第一次注入（size=20）即
   抛出 `std::bad_alloc` → `std::terminate` → abort 重启。回调改为只捕获一个指向栈帧结构的指针，不再分配。
   串口 SHA-256 `a1fcd2b903c04e2ea00f1eb9300ccb5a7fb0f5c304e1f291edaeb46b25bd522c`。
2. **LVGL 断言默认 `while(1);` 冻结界面（`7dd12f6`）**：`LV_USE_ASSERT_MALLOC=y` 且未配置处理器，Home 时钟
   `lv_label_set_text` 单次分配失败（size=6）后 `taskLVGL` 永久空转，任务看门狗每 5 s 告警，设备不重启、屏幕
   不再刷新。关闭 `CONFIG_LV_USE_ASSERT_MALLOC`，并经 `LV_ASSERT_HANDLER_INCLUDE` 让其余 LVGL 断言
   `__builtin_trap()`。串口 SHA-256 `5dde9df2130a316c158fd88951872ca868e23e6d29711a374e41f9c425447158`。

**修复后扫描（包 `20261012-091002` / `lvgl-oom-097c`，main SHA-256
`2ec866c5a7cfe5120c6a340942759da0eb4ce8f185ad62804a7641e879f22969`）**：skip 0 的 Clock 切换注入后完成并重试成功；
skip 3/10/30 分别在 LVGL 9.3.0 核心缺 NULL 检查的分配点 StoreProhibited panic：`lv_draw_add_task`（size 204）、
图像解码 `lv_draw_buf_from_image`（size 68）、`lv_obj_class_create_obj` 子对象数组 `lv_realloc`（size 4）。三次均
重启后约 2 s 回到 Home、MQTT 重连，Recovery 未介入。串口 SHA-256
`6a1d6ee3acbd09749abda2ca4d0605c55dbe870726ae5dd9f31f5646a80b2ce4`。

**决定**：LVGL 核心内部 OOM 采用 panic 重启兜底（不向 LVGL 打补丁），作为已定义恢复方式记录；它不是
优雅恢复，用户会看到一次重启。界面冻结与应用代码自身的 `bad_alloc` 中止已消除。

**普通包** `20261012-095037` / `lvgl-oom-fixes-097`（main 7,164,288 B，SHA-256
`b8b7545b9c3a91d5a16fa98187ecc859c940be29701c0102604c4b9e01838966`，manifest SHA-256
`f2c265f53e8343d6a844d1e1dbcb99c4eb543cbda42ea58f6512211487bd925f`；不含注入包装）：VerifyOnly、保留 NVS 刷写、
Recovery → Main → OTA confirmation → Home 通过；远端 Camera 一轮 49 ms 首帧，停止后 Main health internal/DMA
largest 8,192 B 并保持 90 s，无错误。串口 SHA-256 `ea504836ef4526e20b9dbe774101da77e68e45ad70801fb3d75a4e9bc461d1bf`。
Host remote_input、home_ui、serial_provisioning、camera_ui 在 Debug 与 ASan/UBSan 通过。设备停留在普通 097 包。

SD 异常：当前所有 SD 调用方先 `IsMounted()`/`Init()`，缺卡时各自进入错误路径；**挂载状态下物理拔卡与慢卡需要
现场操作**，软件无法模拟，仍开放。DMA/IRQ/cache-off、TLS/OTA/NVS 并发失败尚未覆盖，发布继续 **NO_GO**。

## Architecture V2 / V2.1 与 PR #97–#98 源码同步

上述 021–097 历史测量和发布边界保持原记录不变；以下仅同步当前 `main` 上的源码位置与软件实现变更，不替代新的实机硬件验证或八小时长稳。

- **模块位置**：Camera 诊断与服务代码现位于 `rodakos_modules/rodakos_camera/phone_os/`（`camera-teardown-diagnostics.h`、`camera-teardown-diagnostics.cc`、`camera_service.h`、`camera_service.cc`），共享 JPEG 门禁与作用域分配器位于 `rodakos_modules/rodakos_jpeg_alloc/phone_os/`（`jpeg_encode_gate.h`、`screen_jpeg_allocation.h`、`screen_jpeg_allocation.cc`），WebRTC 传输与配置位于 `rodakos_modules/rodakos_rtc/phone_os/` 与 `rodakos_modules/esp_peer/`，Display 编码位于 `rodakos_modules/rodakos_ui/phone_os/display_service.cc`。
- **PR #97（远程屏幕控制期间相机抓拍 PSRAM 峰值与碎片收敛）**：
  - `rodakos_modules/rodakos_rtc/phone_os/webrtc-peer-config.h` 将 WebRTC DataChannel 的 SCTP 收发缓存配置由 `800 KiB`（`400 KiB / 400 KiB`）降至 `224 KiB`（`160 KiB` 发送 / `64 KiB` 接收）；最大连续 PSRAM 块的实际变化待 COM6 实测。
  - `rodakos_modules/rodakos_camera/phone_os/camera_service.cc` 在 `CameraService::PreviewTask` 中复用 `latest_frame_.rgb565` 并原地执行 180 度旋转，消除每帧 150 KiB 的临时分配与峰值叠加。
  - `rodakos_modules/rodakos_jpeg_alloc/phone_os/jpeg_encode_gate.h` 在 `ScratchLease` 生命周期内同时复用 16 字节对齐的 PSRAM 输入与输出缓冲，`DisplayService::EncodeJpeg` 与 `CameraService::CaptureJpeg` 共享同一输出缓冲，避免每帧 100 KiB 分配抖动及快门时重新申请。宿主回归覆盖于 `tests/camera_capture/`、`tests/display_service/` 与 `tests/display_control_ack_service/`。
- **PR #98（Architecture V2.1 JPEG 分配器审计作用域与 Stage A 门禁）**：
  - `cmake/screen_jpeg_allocator.cmake` 与 `tools/check_screen_jpeg_allocator.py` 支持显式 `full` 与 `display-encoder` 两种审计上下文。所有产品构建默认执行 `full` 审计，强制校验 `DisplayService::EncodeJpeg`、`CameraService::CaptureJpeg` 与 `ImageLibrary::LoadMemoryImage` 三个带 `noinline` 边界的调用者。
  - `display-encoder` 上下文仅审计 `DisplayService::EncodeJpeg`，且仅允许用于 CI 规范探针 `tests/product_compose/fixtures/rtc_display_probe/product.json`（目标板 `rymcu_esp32s3_devkitc_1`、配方 `ui+rtc+jpeg_alloc`），在 CMake 配置和最终 ELF 校验阶段对规范路径、符号链接和闭合组件图执行 fail-closed 检查。
  - `rodakos_modules/rodakos_apps/apps/app_features.h` 按 Stage A 特性与 Stage B Kconfig 叶子裁剪内置应用：Camera 应用在 Architecture V2.3 下需要 `camera + storage + jpeg_alloc` 与 `CONFIG_RODAKOS_APP_CAMERA`（`audio` 焦点为可选），Settings 的扫码配网页需要 `camera` 与 `CONFIG_RODAKOS_CAMERA_SETUP_QR`。
