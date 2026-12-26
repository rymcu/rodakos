# 030 Video Task Retirement and Deferred Navigation Contract

> Language: [简体中文](../task-retirement.md) | **English**

Updated: 2026-10-09. Candidate 030 (`34c9e645`) passed independent artifact review and deployed to hardware via NVS-preserving package `20261008-055334`. Bounded video runs, a four-cell start/stop ordering matrix, and remote-pointer Home navigation evidence appear below. Historical 028 Home `queued:false` rejections, 027 stalls, and open resource, concurrency, image-quality, and soak gates remain separate records.

Candidate 048 refined app-replacement ordering on top of this queue. Once a candidate app factory succeeds, the host pauses the current app (`OnPause`) before calling candidate `OnCreate`. If candidate creation fails, the host resumes the current app (`OnResume`). Only after candidate creation succeeds does the host destroy the paused old app. Candidate 049 updated Camera `OnPause` to acquire LVGL ownership, delete Camera widgets and timers, and free preview pixel buffers. Next, Camera stops preview capture and releases audio focus, rebuilding Camera UI if the target app fails to create. Candidate 050 confirmed a 16,384 B largest free internal/DMA block across all three Camera teardown stages. Home rebuild subsequently lowered that largest free block to 6,144 B. Candidates 051–055 shrank first-page Home internal allocations from ~14.8 KiB to ~6.2 KiB. Candidate 056 held an 8,192 B Camera runtime reserve released on preview stop. Camera → Home thus kept an 8,192 B largest internal/DMA block across rebuild and a 65 s health window. Candidate 057 raised the `voice_wake` supervisor PSRAM stack from 4,096 B to 6,144 B, and Wave 7 raised it to 8,192 B. Minimum free stack headroom rose above 4,432 B. Optical image quality, arbitrary OOM, concurrency, production signing, and qualification soak remain **NO_GO**.

Candidate [031 voice task retirement](voice-task-retirement.md) later migrated three voice `WithCaps` tasks onto the same retiree. This page records 030's five video task paths, deferred navigation queue, and bounded hardware evidence.

## Service Stop vs. Task Retirement

Under ESP-IDF 6.0.2, self-deleting via `vTaskDeleteWithCaps(nullptr)` spawns a temporary `prvTaskDeleteWithCapsTask` to free the caller's TCB and PSRAM stack. If low internal RAM prevents spawning that helper task, ESP-IDF calls `abort()`. Releasing a camera or WebRTC peer in application code therefore neither eliminates exit-time RAM allocation nor proves stack reclamation.

Pre-030 services also cleared their active task handle or published stop completion before local callback objects inside the worker frame ran their destructors. Dropping the last reference to a callback can re-enter the service and start a replacement stream. Waiting only until the member handle turns null misses old local destructors, whereas re-reading the member handle can wait on a newer replacement stream by mistake.

Candidate 030 introduces a generation-ticket retiree in `components/rodakos_core/phone_os/task-retirement.h` and `components/rodakos_core/phone_os/task-retirement.cc`:

```mermaid
stateDiagram-v2
    [*] --> Reserved: Reserve slot before spawn
    Reserved --> Published: Spawn succeeds and publishes handle
    Reserved --> Reaped: Spawn fails and cancels slot
    Published --> Finished: Task body and local destructors return
    Finished --> Reaping: Claimed once by external caller
    Reaping --> Reaped: External IDF WithCaps delete returns
    Reaped --> [*]: Last ticket released
```

Application-level `stopped` logs precede `Finished` in the state diagram above. The shared task wrapper marks a slot `Finished` only after the full worker body and all local C++ destructors return.

## Task Ownership and Stop Rules

- First admission allocates a fixed 16-slot PSRAM record pool with zero internal-heap fallback. Pool allocation failure, slot exhaustion, closed owners, or generation wrap-around reject new spawns cleanly. The resident pool consumes PSRAM and must not count as zero-cost RAM savings.
- Slots store numeric owner IDs and generation numbers rather than raw owner pointers. Service mutexes guard ticket copies and replacements, while the retiree lock guards slot entries alone.
- Callers reserve a slot before calling `xTaskCreateWithCaps`, and the entry wrapper waits until the handle publishes before entering the worker body. Failed task creation cancels the new slot and restores the previous ticket so later `Stop` calls still join any prior retiring task.
- Logical service cleanup may admit the next stream generation while retaining the retiree ticket. External `Stop` copies the exact ticket under the service mutex, requests stop, releases the mutex, and joins that ticket without chasing newer generations.
- Calling `Stop` from the worker's own thread requests logical stop without self-joining or self-deleting. Once the worker body and local callback destructors return, the wrapper publishes `Finished` and suspends without touching service state again.
- Either external `Stop` or `PumpTaskRetirements()` in the `app_main` loop claims `Finished` slots once and calls `vTaskDeleteWithCaps(saved_handle)`. ESP-IDF suspends the target task, waits until neither CPU core runs it, and frees its TCB and stack without duplicate deletion.
- Service destructors close new admissions, request stop, `Drain` all historical generations for that owner, and only then destroy mutexes and member state. Destroying an owner from inside its own worker thread is an invalid lifecycle.

External retirement requires zero exit-time slot allocations or helper cleanup tasks. Peer teardown, UART logging, user callbacks, and replacement-stream launches keep their own allocation boundaries, and cooperative cross-core retirement carries no hard real-time latency bound.

## Migrated Scope

| Service | 030 task paths | Preserved service boundaries |
| --- | --- | --- |
| `CameraService` (`rodakos_modules/rodakos_camera`) | Preview and JPEG workers | Local and remote preview leases, stop on last owner release, final-frame and callback lifetimes |
| `DisplayService` (`rodakos_modules/rodakos_ui`) | Screen JPEG worker | Shared per-frame callback, replacement launch from callback dtor, exact-generation join on old `Stop` |
| `WebRtcCameraService` (`rodakos_modules/rodakos_rtc`) | Peer worker | Serialized SDK `main_loop` and send/close calls, unchanged terminal state callback |
| `WebRtcDisplayService` (`rodakos_modules/rodakos_rtc`) | Peer worker | Existing stream lease, control ACKs, remote-control revocation, and move-cleared control callback |

When either WebRTC peer exits autonomously on an SDK error or disconnect, the resident `app_main` pump reclaims the finished worker even if no later `Start` or `Stop` runs. Serial `stopped` lines still print before worker scope exit and do not by themselves prove stack reclamation.

Candidate 030 covers these **five video worker paths** (the three voice `WithCaps` tasks migrated in [031 voice task retirement](voice-task-retirement.md)). Candidate 028's DVP driver worker patch keeps its existing scope, and 030 leaves pixel formats, stack sizes, task priorities, core affinity, and signaling payloads unchanged.

## Pre-Allocated Serial and Camera Navigation Queue

`PhoneSystem::Start()` initializes `DeferredNavigation` before admitting media navigation: a four-slot PSRAM ring buffer paired with a resident 30 ms LVGL timer. Dequeuing a request frees its ring slot for new admissions, supporting up to four queued requests plus one active transition. Serial app-launch hooks register only after system startup finishes, avoiding overlap with registry construction and initial Home creation.

`RequestLaunch` resolves frozen registry IDs, titles, and aliases with zero temporary heap strings and copies the canonical ID into the ring slot without borrowing caller buffers. Empty strings, unknown IDs, names over 63 bytes, embedded `NUL` bytes, uninitialized or closed queues, and full queues fail admission immediately without overwriting queued entries or scheduling hidden retries. Serial callers no longer block on `lvgl_port_lock(1000)` or allocate per-request `lv_async_call` nodes.

The 30 ms timer executes at most one transition per tick on the LVGL thread after active input or lifecycle callbacks return. Camera's Back and Home buttons route through this same queue, showing a retry toast if the queue is full.

App replacement pauses the outgoing app before creating the incoming app. The candidate factory runs first so factory failures leave the active app untouched. Once the factory succeeds, outgoing `OnPause` completes before incoming `OnCreate` starts. If `OnCreate` fails and cleans up cleanly, the host calls outgoing `OnResume` and resets input state. If `OnCreate` succeeds, the host destroys the already paused outgoing app and resumes the new app. Leaving Camera for Home therefore deletes Camera widgets and timers, frees preview buffers, and stops preview capture before Home `OnCreate` allocates widgets—rebuilding Camera UI if Home creation fails.

Serial output separates `RODAK_APP_LAUNCH_RESULT {"queued":true}` from `RODAK_APP_LAUNCH_COMPLETE {"ok":...}`. Admission carries no 30 ms completion deadline because LVGL redraws, Camera start/stop, and earlier transitions run sequentially. Closing the queue cancels pending entries and fires failure completion callbacks once without rolling back completed transitions.

Failure completion fires only on factory failure or clean `OnDestroy` rollback after `OnCreate` failure. `PhoneAppHost` restores transition flags via RAII, and uncaught lifecycle exceptions or teardown failures abort deliberately rather than leaving dangling timer `userdata` pointers. Pre-allocating the navigation timer moves timer creation to boot, while internal LVGL core allocation behavior is documented in [Camera Teardown Stage Diagnostics](camera-teardown-diagnostics.md) (candidate 097).

## Host Software Evidence and Open Gates

| Verification target | Recorded result | Scope boundary |
| --- | --- | --- |
| [Shared task retiree](../../tests/task_retirement/README.md) | Debug 13/13 CTest (6 full-TU mutants), ASan/UBSan 12/12 CTest | Compiles real IDF `WithCaps` chain against host scheduler, core-state, and allocator fakes |
| [Camera service](../../tests/camera_capture/README.md) | Debug, Release, ASan/UBSan/leak: 7 CTest groups (45 Camera cases) | Two frozen legacy red cases and failed-spawn ticket-retention negative over fake V4L2/encoder |
| [Display service](../../tests/display_service/README.md) | Debug and ASan/UBSan/leak: 33 positive, 2 retirement negatives | Full production TU, frozen legacy source trips expected cleanup-task allocation failure |
| [WebRTC peers and ACKs](../../tests/display_control_ack_service/README.md) | Debug and ASan/UBSan/leak: 61 positive, 5+4 existing negatives, 4 retirement negatives | Real peer services and SDK headers over transport fakes, independent legacy red cases |
| [Real LVGL navigation](../../tests/navigation_ui/README.md) | Debug and ASan/UBSan/leak: 13/13 each | Real `System/Navigation/Registry/Host/CameraApp/PhoneUi`, pause-before-create rollback, 3 `SIGABRT` negatives |
| [Camera UI](../../tests/camera_ui/README.md) and `app_model` | Camera UI Debug and ASan/UBSan/leak 13/13, `app_model` Debug 278/278 | Tracked separately from navigation and on-device gates |

Host external-delete fakes verify simulated cross-core convergence and join the host worker thread before freeing simulated TCB and stack blocks. Legacy red cases must emit both cleanup-allocation rejection markers and terminate with `SIGABRT`.

Local verification manifest digests (build-workspace artifacts, not committed to git):

- Candidate `34c9e645` master software review (`software-verification.json`): SHA-256 `4a229beba08f8c708ebe3805c9461cd9ed4e2b1553cc679943fcd14db3cace51`.
- Repository verification summary (`verification.json`): SHA-256 `baa66a666bd29d984cb6063ec350b4db6be618ad39623b52e6c56f982bc52257`.
- Camera verification summary (`camera/software-verification.json`): SHA-256 `f4ef12af69d0e74f3c749106b39ff52f70866a57e88695e41b8950b6b0081a49`.
- Peer/ACK evidence bundle (`ack/software-evidence.json`, 321 sealed files): SHA-256 `8935eb2c4c988bb6fb7aef08ae49a450011b5e78298ff4a086d4d5ebf8af3bf6`.
- Camera UI ASan review (`camera-ui-asan-resource-20261008/verification.json`): SHA-256 `f7f5b86f703fe1fa3a77bde479989f361fb4402e915a227d8460a8c9799a93a7`.

Local ESP-IDF 6.0.2 builds fit `ota_0` and deploy solely through NVS-preserving incremental flashing.

## 030 Artifacts and Bounded Device Evidence

Development-signed package `20261008-055334` (`task-retirement-030`, `0.1.2-dev.1`) deployed to `44:1b:f6:c3:b4:30` without erasing NVS. Artifact review verified sources, object files, linker maps, ELFs, signatures, ZIP contents, and partitions. On target, the retiree pool uses 448 B of PSRAM, the navigation ring uses 304 B of PSRAM, and internal control symbols occupy 21 B (24 B aligned).

Normal and four-cell matrix runs recorded **seven correlated `stopped` events**, each followed by over 60 s of live UART capture. The matrix stepped through `m2 → m1 → m3 → m4` local-Camera and remote-Display orderings, followed by `b1` clicking Camera's Home button over remote pointer control. All nine serial launch requests logged `queued:true` and `complete ok:true` (`b1` exercised remote pointer input rather than physical GT911 touch).

The 68.831 s cold-boot window and all normal and matrix windows completed with zero panics, reboots, or MQTT drops. Prior to the later JPEG, mDNS, and ISR fixes, internal free heap hit a 359 B historical low. See [Camera Teardown Stage Diagnostics](camera-teardown-diagnostics.md) (candidates 082–094) for 8,192 B recovery. At completion, the board preserved its binding, `tokenVersion=4`, online MQTT, idle voice state, and closed streams.

Exact digests and heap samples live in [030 release readiness](../ota-release-readiness.md#2026-10-08-video-task-retirement-and-navigation-030). Dark test frames do not qualify optical image quality. Software retirement alone does not close arbitrary OOM, DMA/IRQ/cache-off, heavy audio/SD/TLS concurrency, or eight-hour soak gates, keeping 030 at **NO_GO**.
