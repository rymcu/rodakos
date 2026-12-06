# 信任建立模式 SRP6a 测试向量

[无 USB 局域网首次接入设计](../../docs/lan-onboarding-design.md) 第 1 步。直接编译 ESP-IDF
v6.0.2 的 `esp_srp`（设备端实际运行的 SRP 服务器），配合一份按同样哈希与填充规则写的主机
参考客户端，两者互相验证后生成 `srp6a-esp-vectors.json`。Rodak 端的 TypeScript 客户端用
这份文件逐字节对齐。

`CMakeLists.txt` 锁定 4 个 `esp_srp` 源文件的 SHA-256；IDF 升级导致源码变化时配置失败，
需重新审阅填充与长度处理后再更新哈希。`esp_fill_random` 由确定性队列代替，私钥 `b` 经
该队列注入，因此向量可复现。

向量覆盖的边界：

| 名称 | 边界 |
| --- | --- |
| `typical` | 常规值 |
| `salt-leading-zero` | salt 首字节为 0，仍按 16 字节原样参与 `x` 与 `M1` |
| `short-B` | `B` 不足 384 字节：`u` 用 `PAD(B)`，`M1` 用原样 `B` |
| `A-leading-zero` | `A` 首字节为 0，仍固定 384 字节 |
| `S-leading-zero` | `S` 不足 384 字节，`K = H(S)` 不填充 |

测试同时记录了 `esp_srp` 的两个限制，设备端实现必须绕开：

- `esp_srp_gen_salt_verifier` / `esp_srp_srv_pubkey` 自行生成的 salt 若首字节为 0，返回的
  salt 只有 15 字节，verifier 也按 15 字节计算。设备应自行生成 16 字节 salt、计算 verifier，
  再用 `esp_srp_set_salt_verifier` + `esp_srp_srv_pubkey_from_salt_verifier`；
- `esp_srp_get_session_key` 拒绝 `A mod N == 0` 时，错误路径会对未初始化的哈希对象调用
  `psa_hash_abort`。设备在调用前须先检查 `A` 为 384 字节且 `A mod N != 0`。

```sh
cmake -S tests/lan_trust_setup -B build/lan-trust -G Ninja -DCMAKE_BUILD_TYPE=Debug \
  -DRODAKOS_IDF_PATH=/path/to/esp-idf-v6.0.2
cmake --build build/lan-trust
ctest --test-dir build/lan-trust --output-on-failure
```

`trust-setup-protocol-vectors.json` 是 SRP 之上的协议层向量（HKDF-SHA256 派生、证书绑定
HMAC-SHA256、AES-256-GCM），由 Rodak `scripts/generate-trust-setup-protocol-vectors.ts` 生成；
`protocol_vectors_test.cc` 用固件同一套 mbedTLS PSA API 独立重算并比对。两份文件在两个
仓库中保持同一副本。

## LAN 与扫码的内部工作交接

`lan_qr_internal_work_tests` 编译生产 `LanOnboardingService`、`SetupQrScanService`、
`InternalWorkSlot`、`SingleSubmitterWorkSlot` 与 `ApplySetupQrProvisioning`，并通过 `add_subdirectory` 复用
`tests/task_retirement` 宿主库（生产 `task-retirement.cc` 与锁定的 ESP-IDF 6.0.2 WithCaps
创建/删除链）。以 `MALLOC_CAP_SPIRAM` 创建的任务视为 PSRAM 栈。`app_main` 是一个普通任务，
按 `main.cc` 的 OTA → LAN → QR 顺序泵三个槽。存储、HTTPS、SRP、相机与解码是记录调用任务的
fake（SRP 与协议由上面的向量测试覆盖）。每个场景单独进程运行，失败时以标记 abort。

| 场景 | 覆盖 |
| --- | --- |
| `lan_unbound` / `qr_unbound` | 未绑定时交接失败、给用户可见提示，PSRAM 栈上不读写存储；LAN 拒绝不计入连续失败锁定 |
| `lan_bound` / `qr_bound` | 身份、保存、扫码时的配置读取与保存事务都在 `app_main` 执行；失败照常显示 |
| `lan_cancel` / `qr_cancel` | 交接进行中取消：旧代完成交接但不改快照，新代独立完成 |
| `lan_cancel_queued` | 交接已通知、`app_main` 未泵时取消，连续三次：旧代不准备身份、不探测、不计入锁定；之后三次当代真实失败仍锁定入口 |
| `lan_save_cancel_queued` | Rodak 已确认 `/trust` 并轮换令牌后、保存未泵时取消：保存与完成回调照常执行一次，快照不变 |
| `qr_preview_cancel_queued` | RODAK 预览读取已通知、未泵时取消并立即重开：旧代跳过 `Load`；被拒的重开在旧代退场后显示通用失败与“重新扫码”，重扫读取并到确认；无重开的取消保持空闲 |
| `qr_save_cancel_queued` | 已确认保存未泵时取消：事务完整写入，结果不发布 |
| `qr_changed` | 引导地址变化预告重启；保存完成后取消仍只调用一次重启回调 |
| `interleave_fair` | OTA、LAN、QR 同时提交时一轮各执行一项且按 OTA → LAN → QR 顺序；空轮不执行 |
| `slot_unbound` | 单锁槽未绑定时 PSRAM 栈提交被拒且不执行；空工作被拒；内部栈调用原地执行 |
| `slot_busy` | 已有请求排队或正在执行时，新提交被拒：不执行、不通知目标、不影响在途请求 |
| `slot_spurious` | 泵前与执行中的无关通知不会让提交者提前返回 |
| `slot_waiter_exit` | 等待者看到完成即删除任务；完成与通知同锁，等待者不能在通知前返回（100 轮） |
| `slot_next_request` | 上一请求已完成但唤醒延迟时，下一请求进入空槽：旧等待者仍认出自己的完成，新等待者不被旧完成唤醒 |
| `pump_source` / `pump_source_crlf` | `main.cc` 只有一个 `PumpInternalWork`，两个唤醒点都调用它，等待在 1 秒预算内；按 LF 比较，CRLF 检出与 CRLF 改写的同一源码都通过 |

负控：单锁槽变异（未绑定原地执行、不查忙、只查排队不查执行中、按槽空判定完成、任意唤醒即返回、
执行前置完成、解锁后通知）分别由 `slot_*` 场景以预期断言 abort。对服务源码逐项变异（未绑定时
原地执行、扫码配置读取或保存不交接、LAN 忽略交接失败或计入锁定、取消后仍发布、泵顺序颠倒、等待唤醒不泵、一轮泵空整个槽）后，对应场景
都以预期断言 abort。去掉排队取消的代际检查（QR 预览仍 `Load`、LAN 仍准备身份、
`RecordFailure` 不核对代际）或不发布重开重试时，`*_cancel_queued` 场景同样 abort。

验证边界：调度、通知与栈位置是主机模型，不证明真实双核抢占、cache 关闭期间行为、
NVS 写入或内部 SRAM 余量。

只有规则或边界有意变更时才重新生成向量：设置 `LAN_TRUST_SETUP_WRITE_VECTORS=1` 运行一次，
提交更新后的 JSON，并同步 Rodak 仓库中的副本。
