# 基于 WAMR 内存记账与指令计量的签名 MiniApp 沙箱设计

[English](en/miniapp-sandbox-design.md)

本架构决策记录定义 RodakOS 可选签名小程序（MiniApp）沙箱运行时的安全边界、包格式、PSRAM 配额账本、指令步进熔断机制与桌面外壳集成契约。该方案在不违反静态固件信任模型的前提下，为具备 PSRAM 的触控设备提供有界字节码执行环境，详见 [系统架构](architecture.md)、[Architecture V2 蓝图](architecture-v2-blueprint.md) 与 [OpenOS 对比](openos-comparison.md)。

```mermaid
flowchart TD
  RMINI[".rmini Signed Bundle (Manifest + .wasm + Icon)"] --> SIG["RSA-2048 + SHA-256 Signature Gate"]
  SIG --> VAL["Pre-Metering WASM Binary Validator"]
  VAL --> WAMR["Pure-Interpreter WAMR (>= 2.4.5, No AOT/JIT)"]
  WAMR --> BROKER["api.json Capability Broker (rodak_miniapp)"]
  BROKER --> UI["Scoped LVGL Container (Opaque Widget IDs 1..128)"]
  BROKER --> SENSOR["Read-Only Sensor Snapshot"]
  BROKER --> STORE["Path-Leased Storage (/miniapps/data/<app_id>/)"]
  WAMR --> LEDGER["Unified PSRAM Quota Ledger (WASM + LVGL + Strings)"]
  UI --> LEDGER
  SHELL["PhoneShell (lv_layer_top) + IO10 Hardware Preemption"] --> HOST["PhoneAppHost / MiniAppPhoneApp"]
  HOST --> WAMR
```

## 1. 背景与安全非目标边界

RodakOS 内置的 16 款 `PhoneApp` 均为编译期静态链接的受信任 C++ 应用，直接访问系统服务容器。ESP32-S3 缺少进程级内存管理单元（MMU）。因此，仓库将两类机制明确列为非目标：

- **禁止运行期加载原生机器码插件**：固件**不得**加载 `.ko` 或 ELF 动态机器码模块，也**不得**开启 WebAssembly AOT 或 JIT 机器码生成。
- **禁止从 SD 卡直接执行未验签应用镜像**：外部可写存储介质中的任何负载在进入解释器前**必须**通过离线公钥签名校验。

为支持轻量桌面工具、只读传感器卡片与定时器等可扩展场景，`MiniApp` 沙箱采用 WebAssembly Micro Runtime（WAMR `2.4.6`，Apache-2.0 WITH LLVM-exception）**纯字节码解释器模式**。所有字节码访存均经过软件边界检查，所有宿主能力调用均由经 `api.json` 契约校验的静态代理层拦截。

## 2. Stage A 按需装配与零增量基线

沙箱代码收纳于可选模块目录 `rodakos_modules/rodakos_miniapp/*`，对应新增的可选 Stage A 特性 `miniapp`。根 `CMakeLists.txt`、`tools/generate_product_compose.py` 与 `.github/workflows/scripts/firmware_ci.py` 在配置期强制执行三项前置约束：

- **模块依赖**：勾选 `miniapp` 时**必须**同时勾选 `ui` 与 `apps`，缺失任一项均在 `project()` 前报错中止。
- **芯片硬件门槛**：`miniapp` 仅允许在硬件支持 PSRAM 的目标芯片（如 `esp32`、`esp32s3`）上启用，在 `esp32c3` 等无 PSRAM 芯片上立即失败关闭。
- **既有目标零增量**：仓库现有的 4 款 `board.json` 与 3 款 `products/*/product.json` 默认均不勾选 `miniapp`。未勾选 `miniapp` 时，构建系统不扫描该目录、不改动 `dependencies.lock`，且不向 `rodakos_ui` 编译 `RODAKOS_MINIAPP_ENABLED` 抢占钩子，全部既有固件镜像保持 **0 字节体积变化**。

模块内部直接内置裁剪后的 WAMR `2.4.6` 纯解释器 C 源码树并保留完整的 `LICENSE` 与 `NOTICE` 声明。编译配置固定开启 `WASM_ENABLE_INTERP=1`、`WASM_ENABLE_INSTRUCTION_METERING=1`、`WASM_MEM_ALLOC_WITH_USER_DATA=1`、`WASM_MEM_ALLOC_WITH_USAGE=1` 与 `WASM_DISABLE_HW_BOUND_CHECK=1`，同时显式关闭 `WASM_ENABLE_AOT=0`、`WASM_ENABLE_JIT=0`、`WASM_ENABLE_FAST_JIT=0` 与 `WASM_ENABLE_LIBC_WASI=0`，使 ESP-IDF 6.0.2（`ci_miniapp_sandbox_probe`）与 WSL 宿主机消毒器共享一致的软件越界检查与内存记账路径。

## 3. 签名 .rmini 包格式与发布者信任链

小程序分发单元采用单一二进制归档文件 `.rmini`（总大小上限 `512 KiB`），复用与 [外观定制](appearance-customization.md) 及 OTA 清单一致的 **RSA-2048 PKCS#1 v1.5 + SHA-256** 发布者公钥信任链。发布者公钥指纹 `keyId` 定义为公钥 SubjectPublicKeyInfo DER 编码的小写十六进制 SHA-256 摘要。

```text
Offset  Size    Field
0       6       Magic: "RMINI1"
6       2       Format version (uint16_le = 1)
8       4       Manifest UTF-8 JSON length M (uint32_le, 1..16384)
12      2       Signature byte length S (uint16_le = 256)
14      2       Reserved flags (uint16_le = 0)
16      M       Canonical UTF-8 Manifest JSON (no NUL bytes, no duplicate keys)
16+M    256     RSA-2048 signature over ("rodak-miniapp-v1\n" || Manifest JSON)
272+M   W       WebAssembly bytecode payload (.wasm, W == manifest.wasmSize)
272+M+W I       Optional RGB565 icon payload (I == manifest.iconSize, 0 if omitted)
```

签名清单 JSON 包含以下必填与受限字段：

- `schema`：固定字面量 `"rodak-miniapp-v1"`。
- `appId`：匹配 `^[a-z][a-z0-9_]{1,30}$` 的稳定标识符，同时决定隔离存储子目录名。
- `title` 与 `version`：非空 UTF-8 标题（`<= 32` 字节）与版本号（`1 .. 0xffffffff`）。
- `keyId`：64 位小写十六进制公钥摘要，**必须**匹配宿主当前锁定的发布者公钥。
- `psramQuotaBytes`：单实例全口径 PSRAM 配额上限，取值范围 `98,304 .. 1,572,864 B`（默认 `1,048,576 B`）。
- `maxMemoryPages`：WASM 线性内存最大页数（每页 `64 KiB`），取值范围 `1 .. 16`，且总字节数**不得**超过 `psramQuotaBytes` 的四分之三。
- `instructionBudget`：单次生命周期或事件回调允许执行的最大字节码指令数，取值范围 `1,000 .. 4,000,000`（默认 `4,000,000`）。
- `permissions`：申请的能力组列表，仅可取 `ui`、`sensor_readonly`、`storage_sandbox` 的子集。
- `wasmSize`、`wasmSha256` 及可选图标的 `iconWidth`、`iconHeight`、`iconSize`、`iconSha256`。

准入校验按严格顺序执行：先校验包头长度与偏移边界，再用已锁定的 RSA-2048 公钥验证 `256` 字节清单签名，再解析无重复键 JSON 并校验字段约束，最后逐段核对 `.wasm` 与图标字节流的精确长度和 SHA-256 摘要。任何字段不符或字节篡改均在字节码解析器运行前直接拒绝加载。

## 4. 全口径 PSRAM 配额账本与片内 DMA 水位门禁

BigSmart 等 ESP32-S3 整机的真实内存瓶颈在于**片内最大连续 DMA 空闲块**（`internal_largest`），而非外部 PSRAM 总量。为防止小程序挤占语音唤醒、TLS 握手或摄像头 DVP 接收环所需的片内连续内存，沙箱实施两级内存门禁：

1. **启动前准入水位检查**：宿主在实例化任何 MiniApp 前读取系统堆快照，强制要求 `internal_largest >= 8,192 B`，且外部空闲空间 `psram_free >= psramQuotaBytes + 1,048,576 B`（预留至少 `1 MiB` 系统 PSRAM 余量）。任一条件不满足时立即拒绝启动并提示内存不足。
2. **全口径统一 PSRAM 配额账本（`MiniAppQuotaLedger`）**：单个活跃 MiniApp 的所有动态开销统一记入同一本配额账本：
   - **WAMR 运行时与线性内存**：启用 `Alloc_With_Allocator`、`WASM_MEM_ALLOC_WITH_USER_DATA=1` 与 `WASM_MEM_ALLOC_WITH_USAGE=1`，将 `Alloc_For_Runtime`（模块元数据、操作数栈、调用帧）与 `Alloc_For_LinearMemory`（初始页与 `memory.grow` 扩容页，强制清零初始化）全部路由至账本分配器，按 16 字节对齐从 PSRAM 申请，并同步计入每块 `BlockHeader` 元数据字节，杜绝微小块绕过配额。
   - **宿主代理 LVGL 控件与字符串副本**：小程序每请求创建一个宿主 LVGL 控件（上限 `128` 个），账本同步扣除控件对象开销预算与句柄槽位；每次调用 `ui_set_text` 或存储读写产生的宿主侧字符串与键值缓冲副本，同样逐字节（含块头）计入该账本。

账本以侵入式双向链表登记每一笔活跃块。无论是小程序正常关闭、触发配额耗尽、指令超时熔断还是越界异常，宿主销毁沙箱时都会先批量删除全部托管 LVGL 子控件，再回收 WAMR 实例并核验账本活跃字节归零，确保连续多次启停 **0 字节泄漏**。

## 5. 计量前校验器与指令步进熔断

WAMR 在 `wasm_runtime_instantiate` 阶段会自动查找并调用模块的初始化钩子，而此时宿主尚未绑定带指令限额的 `wasm_exec_env_t`。若放行此类钩子，恶意模块可在计量生效前陷入死循环。因此，沙箱在验签通过后、调用 `wasm_runtime_load` 前先运行**计量前 WASM 二进制静态校验器**：

- 仅接受标准 WebAssembly 字节码魔数 `\0asm` 与版本 `1`，拒绝 `\0aot` 等任何预编译格式。
- 严格解析 LEB128 段头与边界，直接拒绝包含 **Section 8（`start` 段）** 的模块。
- 解析导出表（Section 7），直接拒绝导出 `__wasm_call_ctors`、`__post_instantiate` 或 `_initialize` 的模块，并要求导出 `on_start() -> i32`。
- 解析导入表（Section 2）与内存表（Section 5），拒绝模块名不为 `"rodak_miniapp"` 的外部导入、未在 `api.json` 定义的符号、超出清单 `permissions` 授权范围的导入，以及超出 `maxMemoryPages` 的线性内存声明。

进入运行期后，沙箱仅向字节码暴露三个受控回调入口：`on_start()`、`on_event(widget_id, event_code)` 与 `on_tick(now_ms)`。每次进入回调前，宿主调用 `wasm_runtime_set_instruction_count_limit(exec_env, instructionBudget)` 将单次预算重置为不高于 `4,000,000` 条字节码指令。对于 `memory.init`、`memory.copy` 与 `memory.fill` 批量内存指令，解释器按 `4 KiB` 分片执行并按每 `4` 字节计 `1` 条指令同步扣减预算与轮询终止标志，同时保持重叠区间 `memmove` 语义，避免单条批量指令绕过计量预算。

一旦回调触发 `instruction limit exceeded`、`out of bounds memory access`、`unreachable`、除零或宿主配额耗尽错误，沙箱立即停止定时器、释放 WAMR 实例与全部托管控件，并在应用工作区内渲染宿主自有的 **LVGL 沙箱异常提示卡片**（展示具体拦截原因与返回桌面按钮），绝不阻塞 LVGL 线程或引发整机复位。

## 6. api.json 能力代理与路径租约存储隔离

沙箱严格遵守零服务指针暴露原则：`MiniApp` 既不能获取系统服务容器指针，也不能触碰原始 LVGL 对象指针、NVS 凭据命名空间或套接字句柄。所有宿主导入函数均由 `rodakos_modules/rodakos_miniapp/*` 下的机器可读清单 `api.json` 统一声明，并与 C 侧 `NativeSymbol` 注册表逐项校验签名和权限标签：

```json
{
  "schema": "rodak-miniapp-api-v1",
  "module": "rodak_miniapp",
  "functions": [
    { "name": "ui_clear", "signature": "()i", "capability": "ui" },
    { "name": "ui_create_label", "signature": "(*~)i", "capability": "ui" },
    { "name": "ui_create_button", "signature": "(*~)i", "capability": "ui" },
    { "name": "ui_set_text", "signature": "(i*~)i", "capability": "ui" },
    { "name": "ui_set_pos", "signature": "(iii)i", "capability": "ui" },
    { "name": "ui_set_size", "signature": "(iii)i", "capability": "ui" },
    { "name": "sensor_get_temp_centi_c", "signature": "()i", "capability": "sensor_readonly" },
    { "name": "sensor_get_humidity_centi_pct", "signature": "()i", "capability": "sensor_readonly" },
    { "name": "system_get_uptime_ms", "signature": "()i", "capability": "sensor_readonly" },
    { "name": "storage_write", "signature": "(*~*~)i", "capability": "storage_sandbox" },
    { "name": "storage_read", "signature": "(*~*~)i", "capability": "storage_sandbox" },
    { "name": "storage_delete", "signature": "(*~)i", "capability": "storage_sandbox" }
  ]
}
```

三类能力代理各自维持严格的隔离边界：

- **受限 UI 容器（`ui`）**：仅返回 `1 .. 128` 的不透明整数句柄，所有控件强制挂载在沙箱专属正文容器内部；小程序无法遍历父节点、无法覆盖顶栏或触达 `lv_layer_top()`。WAMR 原生签名中的 `*~` 在进入 C 函数前自动完成线性内存长度与边界校验，宿主再将文本拷贝至计入配额的独立缓冲区；点击回调在调用事件前先复制回调对象，防止事件内熔断销毁代理导致悬空访问。
- **只读传感器快照（`sensor_readonly`）**：仅读取宿主注入的只读数值快照回调（摄氏度百分之一、相对湿度百分之一与毫秒运行时间），不发起任何同步 I2C 传输。
- **路径租约存储隔离（`storage_sandbox`）**：每个小程序仅可传入相对键名（`<= 64` 字节，路径深度 `<= 4` 段），由宿主拼接并锁定在 `/miniapps/data/<app_id>/` 根目录下。`rodakos_modules/rodakos_miniapp/miniapp/miniapp_capability_broker.h` 独立实现 `ResolveMiniAppStoragePath` 与 `MiniAppStorageLeaseSet`，复刻 `rodakos_modules/rodakos_storage/rodakos_adapters/file_path_lease.h` 的路径归一化与前缀互斥语义且不依赖 `rodakos_storage` 模块，硬性拒绝空字符（`\0`）、`..` 父目录穿越、绝对路径以及指向 `/rodakos` 的越权路径，并限制单文件 `<= 16 KiB`、单应用总存储 `<= 64 KiB` 且文件总数 `<= 64`。

## 7. PhoneAppHost 外壳边界与不可劫持的 IO10 退出

宿主包装类 `MiniAppPhoneApp` 继承 `rodakos_modules/rodakos_ui/phone_os/phone_app.h` 中的 `PhoneApp`，作为普通应用槽位交由 `rodakos_modules/rodakos_ui/phone_os/phone_app_host.h` 托管生命周期，绝不创建平行窗口管理器：

- **顶层外壳永不让位**：`rodakos_modules/rodakos_ui/phone_os/phone_shell.h` 将锁屏、控制中心、远程控制指示条与底部语音状态条挂载在 `lv_layer_top()` 上，始终覆盖在小程序正文容器上方。当外壳进入锁屏态或应用进入 `OnPause` 时，沙箱立即暂停 `on_tick` 与 `on_event` 分发；外壳解锁后自动恢复执行，不永久卡死在暂停态。
- **IO10 物理按键与返回桌面不可屏蔽**：物理 IO10 按键由独立的 `ButtonBindingService` 工作线程采集并投递异步导航动作（单击切换控制中心、长按锁屏，或自定义返回主屏）；`PhoneSystem::ReturnHome()` 在当前应用非 `Home` 时不征求活跃应用同意，直接销毁当前 `MiniAppPhoneApp` 并切回桌面，`OnBackRequested()` 同样固定返回 `false` 交由系统退回主屏。
- **锁前跨线程异步终止协同**：当 `miniapp` 特性启用时（`RODAKOS_MINIAPP_ENABLED=1`），`ButtonBindingService` 在申请 LVGL 互斥锁之前先调用 `PhoneNavigation::RequestAsyncEscape()`，经 `PhoneAppHost` 安全路由至活跃 `MiniAppPhoneApp::OnAsyncEscapeRequested()` 与 `RequestEscapeTerminate()`。底层经互斥锁同步保护执行环境句柄并调用原子化 `wasm_runtime_terminate_exec_env()`，在字节码执行中途即时打断当前实例并完成全量回收，避免按钮线程等待 LVGL 锁超时。

## 8. 宿主机攻防验证矩阵与固件编译探针

宿主机测试套件 `tests/miniapp_sandbox/*` 接入 `tools/run_release_host_checks.sh`，在 WSL Linux 下联合编译真实 WAMR `2.4.6` 纯解释器、完整 `rodakos_miniapp` 生产源码与 LVGL 9.3 内存帧缓冲，并在 ASan、UBSan、LSan 与 TSan 下验证以下攻防用例；同时 `.github/workflows/scripts/firmware_ci.py` 在 ESP-IDF 6.0.2 中编译带 Octal PSRAM 的探针 `ci_miniapp_sandbox_probe`（`tests/miniapp_sandbox/idf_probe/`），核验纯解释器符号存在且零 AOT/JIT 符号编入：

| 攻防场景 | 预期拦截点 | 验收判据 |
| --- | --- | --- |
| `while(1)` 与 `memory.fill`/`memory.copy` 循环 | 指令步进与分片计量器 | 在 `instructionBudget` 上限内返回超时错误并切换至异常卡片，线程不挂死 |
| WASM 线性内存越界读写与 `memory.grow` 超配额 | 软件边界检查 + `MiniAppQuotaLedger` | 越界捕获 `out of bounds memory access`；超额 `memory.grow` 返回 `-1` 且不崩溃 |
| 循环创建 LVGL 控件、大文本或微小块耗尽配额 | `MiniAppQuotaLedger`（含 `BlockHeader` 记账） | 触及 `psramQuotaBytes`（最低 `96 KiB`）或 `128` 控件上限时拒绝分配，已建资源完整回收 |
| `../rodakos`、空字节、绝对路径、深目录与文件泛滥 | `storage_sandbox` 路径代理 | 越权与超限（`> 4` 层或 `> 64` 文件）全部拒绝且 `/rodakos` 零触碰 |
| 篡改清单、签名或 `.wasm` 字节的 `.rmini` | 验签优先的 RSA-2048 + SHA-256 门禁 | 字节码进入加载器前失败关闭，返回明确验签错误码 |
| 含 `start` 段或 `__wasm_call_ctors` 的模块 | 计量前二进制静态校验器 | 实例化前直接拒绝，杜绝零计量代码执行 |
| 按钮事件内熔断、外壳锁屏解锁与 IO10 异步打断 | `ButtonClickedCallback` / `PhoneShell` / `RequestAsyncEscape` | 零悬空访问、零数据竞争（TSan 通过），锁屏解锁恢复正常且 IO10 100% 强制终止 |
| 连续 50 次完整安装、启动、交互与销毁循环 | 账本批量清零 + LSan | 账本活跃字节每次归零，ASan/UBSan/LSan 报告 0 错误、0 字节泄漏 |
