# Signed MiniApp Sandbox Design with WAMR Memory Accounting and Instruction Metering

[简体中文](../miniapp-sandbox-design.md)

This Architecture Decision Record defines the security boundaries, bundle format, PSRAM quota ledger, instruction cutoff, and shell integration for the optional RodakOS MiniApp sandbox. It provides a bounded bytecode runtime on PSRAM-equipped touch targets while preserving the static firmware trust model. See [System Architecture](architecture.md), [Architecture V2 Blueprint](architecture-v2-blueprint.md), and [OpenOS Comparison](openos-comparison.md).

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

## 1. Context and Security Non-Goals

RodakOS links all 16 built-in `PhoneApp` targets statically as trusted C++ applications with direct access to system services. The ESP32-S3 lacks a process memory management unit (MMU). Therefore, RodakOS keeps two permanent non-goals:

- **No runtime native machine-code loading**: the firmware must not load `.ko` or ELF native modules, and must not enable WebAssembly AOT or JIT code generation.
- **No direct execution of unsigned SD images**: every payload on removable writable storage must pass offline public-key signature verification before entering the interpreter.

To support lightweight desktop tools, read-only sensor cards, and timers without recompiling firmware, the `MiniApp` sandbox embeds WebAssembly Micro Runtime (WAMR `2.4.6`, Apache-2.0 WITH LLVM-exception) in **pure interpreter mode**. Every linear-memory access passes software bounds rules, and every host call goes through a static capability broker verified against `api.json`.

## 2. Stage A Opt-in Wiring and Zero-Delta Baseline

The sandbox lives in the optional module directory `rodakos_modules/rodakos_miniapp/*` behind the optional Stage A feature `miniapp`. Root `CMakeLists.txt`, `tools/generate_product_compose.py`, and `.github/workflows/scripts/firmware_ci.py` enforce three configuration rules:

- **Feature prerequisites**: selecting `miniapp` requires both `ui` and `apps`, failing before `project()` if either prerequisite is absent.
- **Chip hardware gate**: `miniapp` requires targets with hardware PSRAM support (`esp32` and `esp32s3`) and fails closed on non-PSRAM targets such as `esp32c3`.
- **Zero baseline impact**: none of the four existing `board.json` manifests or three `products/*/product.json` manifests enables `miniapp`. When a target omits `miniapp`, the build skips the module, omits `RODAKOS_MINIAPP_ENABLED` from `rodakos_ui`, leaves `dependencies.lock` unchanged, and keeps a **0-byte binary delta**.

The module vendors a minimal pure-interpreter WAMR `2.4.6` C source subset and retains the upstream `LICENSE` and `NOTICE` files. Both ESP-IDF 6.0.2 (`ci_miniapp_sandbox_probe`) and WSL host sanitizers compile WAMR with `WASM_ENABLE_INTERP=1`, `WASM_ENABLE_INSTRUCTION_METERING=1`, `WASM_MEM_ALLOC_WITH_USER_DATA=1`, `WASM_MEM_ALLOC_WITH_USAGE=1`, and `WASM_DISABLE_HW_BOUND_CHECK=1`. The build sets `WASM_ENABLE_AOT=0`, `WASM_ENABLE_JIT=0`, `WASM_ENABLE_FAST_JIT=0`, and `WASM_ENABLE_LIBC_WASI=0` to keep software bounds rules and allocator accounting identical across targets.

## 3. Signed .rmini Bundle Format and Publisher Trust Chain

Each MiniApp ships as a single `.rmini` binary bundle (`<= 512 KiB`) verified with **RSA-2048 PKCS#1 v1.5 + SHA-256** against a pinned publisher public key. This trust model matches [Appearance Customization](appearance-customization.md) and OTA manifest verification. The publisher `keyId` equals the lowercase hexadecimal SHA-256 digest of the SubjectPublicKeyInfo DER bytes.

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

The signed manifest JSON enforces the following fields and bounds:

- `schema`: fixed string `"rodak-miniapp-v1"`.
- `appId`: stable identifier matching `^[a-z][a-z0-9_]{1,30}$`, which also names the isolated data directory.
- `title` and `version`: non-empty UTF-8 title (`<= 32` bytes) and integer revision (`1 .. 0xffffffff`).
- `keyId`: 64-character lowercase hexadecimal key digest that must match the pinned publisher public key.
- `psramQuotaBytes`: per-instance total PSRAM quota cap in the range `98,304 .. 1,572,864 B` (default `1,048,576 B`).
- `maxMemoryPages`: maximum WASM linear-memory pages (`64 KiB` per page) from `1` to `16`, capped at three quarters of `psramQuotaBytes`.
- `instructionBudget`: maximum bytecode instructions per callback from `1,000` to `4,000,000` (default `4,000,000`).
- `permissions`: requested capability list chosen from `ui`, `sensor_readonly`, and `storage_sandbox`.
- `wasmSize`, `wasmSha256`, and optional icon fields `iconWidth`, `iconHeight`, `iconSize`, and `iconSha256`.

Admission runs in strict order. The gate verifies header bounds first, verifies the 256-byte RSA-2048 manifest signature, parses duplicate-free JSON, and verifies exact `.wasm` and icon SHA-256 digests before bytecode parsing.

## 4. Full-Scope PSRAM Quota Ledger and Internal DMA Floor

On ESP32-S3 targets such as BigSmart, the tightest memory resource is the **largest contiguous internal DMA block** (`internal_largest`), not total external PSRAM. To keep internal DMA memory available for wake audio, TLS handshakes, and Camera DVP rings, the sandbox enforces two memory gates:

1. **Pre-launch admission floor**: before instantiating any MiniApp, the host samples heap health and requires `internal_largest >= 8,192 B` plus `psram_free >= psramQuotaBytes + 1,048,576 B` (`1 MiB` system PSRAM reserve). Launch fails closed when either threshold is unmet.
2. **Full-scope PSRAM quota ledger (`MiniAppQuotaLedger`)**: one per-instance ledger charges every dynamic byte owned by the active MiniApp:
   - **WAMR runtime and linear memory**: `Alloc_With_Allocator` enables `WASM_MEM_ALLOC_WITH_USER_DATA=1` and `WASM_MEM_ALLOC_WITH_USAGE=1` on the 16-byte-aligned PSRAM ledger allocator. It charges both `Alloc_For_Runtime` metadata and zero-initialized `Alloc_For_LinearMemory` pages, including `BlockHeader` overhead on every block.
   - **Host LVGL widgets and string copies**: every guest-created LVGL widget (capped at `128` widgets) charges a fixed widget footprint and handle slot to the same ledger. Every host UTF-8 text copy for `ui_set_text` or sandbox storage I/O also charges its byte length plus block header.

The ledger tracks active allocations in an intrusive doubly-linked block list. On normal exit, quota exhaustion, instruction cutoff, or memory trap, teardown destroys all guest LVGL widgets first, unloads the WAMR instance, and verifies zero live bytes in the ledger.

## 5. Pre-Metering Validator and Instruction Step Cutoff

During `wasm_runtime_instantiate`, WAMR automatically invokes post-instantiation hooks before the host can attach a metered `wasm_exec_env_t`. Allowing those hooks would let untrusted modules loop before metering takes effect. Therefore, after signature verification and before `wasm_runtime_load`, the sandbox runs a **pre-metering WASM binary validator**:

- Accept only the standard WebAssembly bytecode header `\0asm` version `1` and reject `\0aot` or precompiled binaries.
- Parse LEB128 section headers with strict bounds and reject any module containing **Section 8 (`start` section)**.
- Inspect Export Section 7, reject exports named `__wasm_call_ctors`, `__post_instantiate`, or `_initialize`, and require an `on_start() -> i32` export.
- Inspect Import Section 2 and Memory Section 5, rejecting imports outside module `"rodak_miniapp"`, symbols absent from `api.json`, capabilities omitted from manifest `permissions`, or page limits above `maxMemoryPages`.

At runtime, the host dispatches only three entry points: `on_start()`, `on_event(widget_id, event_code)`, and `on_tick(now_ms)`. Before each call, the host resets `wasm_runtime_set_instruction_count_limit(exec_env, instructionBudget)` to at most `4,000,000` instructions. For bulk-memory operations (`memory.init`, `memory.copy`, and `memory.fill`), the interpreter processes `4 KiB` slices, charges `1` instruction per `4` bytes, polls termination flags per slice, and preserves overlapping `memmove` semantics.

Callbacks trap on `instruction limit exceeded`, `out of bounds memory access`, `unreachable`, integer divide-by-zero, or host quota exhaustion. On any trap, the sandbox stops the tick timer, destroys the instance and guest widgets, and renders a host **LVGL Sandbox Error Card**. No guest trap freezes the LVGL thread or triggers an MCU panic.

## 6. Capability Broker and Path-Leased Storage Isolation

The sandbox exposes zero `PhoneServices` pointers, zero raw `lv_obj_t*` pointers, zero NVS credential namespaces, and zero raw sockets to guest bytecode. Under `rodakos_modules/rodakos_miniapp/*`, the machine-readable schema `api.json` defines every allowed host import for `"rodak_miniapp"` and verifies C `NativeSymbol` signatures:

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

Each capability group enforces strict isolation:

- **Scoped UI container (`ui`)**: returns opaque integer handles (`1 .. 128`) whose widgets live strictly inside the sandbox content container. Guest code cannot walk parent pointers, cover the status bar, or touch `lv_layer_top()`. WAMR verifies `*~` buffer bounds before entering C, the broker copies strings into quota-charged host buffers, and button dispatch copies its callback before invocation to avoid use-after-free on traps.
- **Read-only sensor snapshot (`sensor_readonly`)**: reads immutable host value snapshots (centi-degrees Celsius, centi-percent relative humidity, and millisecond uptime) without synchronous I2C transfers.
- **Path-leased storage (`storage_sandbox`)**: accepts only relative keys (`<= 64` bytes, path depth `<= 4` segments) confined under `/miniapps/data/<app_id>/`. `ResolveMiniAppStoragePath` and `MiniAppStorageLeaseSet` in `rodakos_modules/rodakos_miniapp/miniapp/miniapp_capability_broker.h` enforce path normalization and prefix leases without requiring `rodakos_storage`. They reject NUL bytes, `..` traversal, absolute paths, and `/rodakos` targets while capping single files at `16 KiB`, per-app storage at `64 KiB`, and file count at `64`.

## 7. PhoneAppHost Shell Boundaries and Unhijackable IO10 Escape

`MiniAppPhoneApp` subclasses `PhoneApp` (`rodakos_modules/rodakos_ui/phone_os/phone_app.h`) and runs inside `PhoneAppHost` (`rodakos_modules/rodakos_ui/phone_os/phone_app_host.h`) as a standard foreground app slot without introducing a parallel window manager:

- **Top-layer shell priority**: `PhoneShell` (`rodakos_modules/rodakos_ui/phone_os/phone_shell.h`) mounts the Lock Screen, Control Center, remote-control banner, and bottom voice bar on `lv_layer_top()` above the MiniApp container. Locking the shell or entering `OnPause` suspends `on_tick` and `on_event` dispatch, and unlocking resumes execution cleanly.
- **Unhijackable IO10 and Home escape**: `ButtonBindingService` processes physical IO10 events on an independent worker task and queues asynchronous navigation actions (Control Center toggle, Lock Screen, or Home return). `PhoneSystem::ReturnHome()` destroys any non-Home foreground app directly without asking guest consent, and `OnBackRequested()` always returns `false` to yield back to Home.
- **Pre-lock asynchronous termination hook**: when a target enables `miniapp` (`RODAKOS_MINIAPP_ENABLED=1`), `ButtonBindingService` calls `PhoneNavigation::RequestAsyncEscape()` before locking LVGL. `PhoneAppHost` routes that hook to `MiniAppPhoneApp::OnAsyncEscapeRequested()` and `RequestEscapeTerminate()`, which locks the handle mutex and calls atomic `wasm_runtime_terminate_exec_env()` to abort an in-flight callback immediately.

## 8. Host Adversarial Verification Matrix and Firmware Probe

The host suite `tests/miniapp_sandbox/*` runs inside `tools/run_release_host_checks.sh` on WSL Linux, compiling the real WAMR `2.4.6` interpreter, production `rodakos_miniapp` sources, and LVGL 9.3 memory framebuffers under ASan, UBSan, LSan, and TSan. In addition, `.github/workflows/scripts/firmware_ci.py` builds the Octal-PSRAM ESP-IDF 6.0.2 probe `ci_miniapp_sandbox_probe` (`tests/miniapp_sandbox/idf_probe/`) and verifies interpreter symbols with zero AOT or JIT symbols linked:

| Adversarial Case | Enforcement Gate | Pass Criterion |
| --- | --- | --- |
| Infinite `while(1)` and bulk-memory fill or copy loops | Instruction step and chunk metering | Traps within `instructionBudget` and renders the error card without freezing |
| Out-of-bounds linear-memory access and over-quota `memory.grow` | Software bounds rules + `MiniAppQuotaLedger` | Traps on out-of-bounds access and returns `-1` cleanly on quota-bounded `memory.grow` |
| Runaway LVGL widgets, strings, or tiny allocations | `MiniAppQuotaLedger` with `BlockHeader` charging | Denies allocation at `psramQuotaBytes` (`>= 96 KiB`) or `128` widgets and frees all objects |
| `../rodakos`, NUL bytes, absolute paths, deep paths, and file floods | `storage_sandbox` path broker | Rejects escapes, depth `> 4`, and file count `> 64` while keeping valid relative storage isolated |
| Tampered manifest, signature, or `.wasm` bytes | Signature-first RSA-2048 + SHA-256 gate | Fails closed before bytecode loading with an explicit verification error |
| Module with `start` section or `__wasm_call_ctors` | Pre-metering binary validator | Rejects the binary before instantiation so zero un-metered instructions run |
| Button-event traps, shell lock or unlock, and IO10 async escape | `ButtonClickedCallback` / `PhoneShell` / `RequestAsyncEscape` | Zero UAF or TSan races, clean unlock resume, and guaranteed IO10 preemption |
| 50 consecutive launch, event, and destroy cycles | Bulk ledger teardown + LSan | Ledger returns to 0 live bytes every cycle with 0 ASan, UBSan, or LSan leaks |
