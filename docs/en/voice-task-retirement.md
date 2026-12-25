# Voice Task Retirement Contract and Layered Verification

> Language: [简体中文](../voice-task-retirement.md) | **English**

Updated: 2026-10-09. Candidate 031 migrated three `WithCaps` tasks—assistant I/O, audio frontend capture, and the wake supervisor—onto the [030 shared task retiree](task-retirement.md). Candidate 032 kept all three production services and the retiree unchanged while adding a test-only USB `voice_cycle` command. Host suites, the TEST package, and the standard OFF package ran separate verification passes. Independent review verified finite task exits and recovery across one idle run and three Listening runs on the TEST image. Flashing back restored the standard OFF package with guarded writes, Recovery/main/OTA/Home boot checks, and one session stop/re-arm cycle. Full hardware-resource and production qualification gates remain open.

031 source commit: [`7ad01b7452102fd1a6a2f64d4102ae42031509b2`](https://github.com/rymcu/rodakos/commit/7ad01b7452102fd1a6a2f64d4102ae42031509b2).

032 source commit: [`514ebb8c47b0409e4bc1ac6dff95e57af6cc615e`](https://github.com/rymcu/rodakos/commit/514ebb8c47b0409e4bc1ac6dff95e57af6cc615e). TEST package `20261008-080207` and standard OFF package `20261008-081054` built from that exact commit with separate main binaries, ELFs, and build flags. Artifact hashes, deployment steps, and serial logs live in [032 readiness](../ota-release-readiness.md#2026-10-08-voice-lifecycle-diagnostic-and-restoration-032). Candidate 030's five video paths, seven correlated stops, 359 B same-boot internal-RAM low watermark, and `NO_GO` status remain separate records.

033 source commit `78917fae1b9acb02010cef026facefc96a008c5c` preserved external task retirement while fixing MultiNet command-table cleanup, AFE cancellation classification, and credential-refresh stack frame size. Standard OFF package `20261008-092316` restored clean boot, natural credential refresh, and stop/re-arm verification under [033 readiness](../ota-release-readiness.md#2026-10-08-voice-health-and-credential-refresh-033).

034 added full-frame AFE output credit gating, warm-up and stall diagnostics, bounded resynchronization, and phase snapshots across host suites and TEST package `112651`. One idle cycle, three Listening cycles, and a natural 600 s TTL refresh inside session 3 closed review, and standard OFF package `20261008-113338` restored clean cold boot and stop/re-arm. One generation-15 running stall in TEST remained open, keeping resource and production gates at `NO_GO`.

040 added four-endpoint prepare-stage priority observation in TEST firmware and captured one live USB wake trace (`prepare_begin → open_acquired → cloud_returned → open_released`). All four endpoints recorded effective priority `4`, `flags=0`, identical task handles, and zero lost UART lines before restoring standard OFF firmware. Endpoint sampling cannot prove priority inheritance, lock ownership, CPU load, or stall root causes between endpoints, leaving root cause **INCONCLUSIVE** and production **NO_GO**.

After restoring standard OFF firmware in 040, four bounded synthetic-voice hardware checks passed (detailed in [OTA Release Readiness](../ota-release-readiness.md)):

- **Six-turn same-session synthetic voice run**: one WebSocket session, six `input.start` events, five follow-ups, and six non-zero playback stat lines completed on device. Server VAD segmentation left one short trailing `listen-stop` slice.
- **Delayed follow-up and 30 s silence timeout**: replaying speech after 28 s of silence completed a second reply, followed by clean 30 s silence timeout, stop, cleanup, and wake re-arm.
- **Live hardware microphone restoration during TTS playback**: zero false VAD interruptions and zero transport errors, followed by clean stop, cleanup, and wake re-arm.
- **Synthetic barge-in interruption**: active playback emitted `playback.abort` (`reason: "vad_detected"`), AFE VAD confirmation, `vad:end`, stop, cleanup, and wake re-arm.

057 commit `7400ed5` raised the resident `voice_wake` supervisor PSRAM stack from 4,096 B to 6,144 B and logged both configured size and minimum free watermark. Package `20261009-231940` measured 4,736 B at boot and 4,432 B after Camera → Home while keeping an 8,192 B largest internal/DMA block (`49e09f0` enforces 4,096 B). Wave 7 raised `voice_wake` further to 8,192 B (`COM6` measured 6,592 B cold-boot free and 6,000 B post-voice free). That gate covers the wake supervisor stack only, not all voice tasks or arbitrary concurrent workloads.

## Fixed Exit Boundaries

Previously, all three task bodies cleared their active member handle and called `vTaskDeleteWithCaps(nullptr)` on themselves. Under ESP-IDF 6.0.2, self-deleting a PSRAM-stacked task allocates an internal cleanup task dynamically, which aborts under low internal RAM. Clearing a member handle early also fails to prove stack reclamation and skips C++ local destructors—leaving `std::vector<int16_t> afe_feed_buffer` inside `CaptureTask` leaked if self-delete runs before scope exit.

| Service | Retired task | Stack and scheduling configuration |
| --- | --- | --- |
| `VoiceAssistantService` | `assistant_io` | 49,152 B PSRAM, priority 4, core 1 on dual-core targets (separate `assistant_play` task uses 6,144 B PSRAM, priority 5, core 1) |
| `VoiceAudioFrontend` | `voice_frontend` | 8,192 B PSRAM, priority 4, core 0 on dual-core targets |
| `VoiceWakeService` | `voice_wake` | 8,192 B PSRAM, priority 2, core 0 on dual-core targets (raised from 6,144 B, `COM6` measured 6,592 B cold / 6,000 B post-voice) |

On current `main`, the shared task retiree lives in `components/rodakos_core/phone_os/task-retirement.h` and `components/rodakos_core/phone_os/task-retirement.cc`. The three voice services live in `rodakos_modules/rodakos_voice/phone_os/`, and the `RODAKOS_RELEASE_TESTS=ON` diagnostic observers (`voice_lifecycle_diagnostic`, `voice_tick_observer`, `voice_feed_progress_observer`, and `voice_prepare_priority_observer`) live in `rodakos_modules/rodakos_release_diag/phone_os/`.

Each service owns a dedicated retiree owner ID and its latest generation ticket. Task launch reserves a slot first, stores the ticket, spawns the task via the shared wrapper, and publishes the handle. If task creation fails, the caller cancels the reservation and restores the previous ticket. Member handles reflect active logical state only, whereas tickets track underlying task-stack lifetime.

Stopping captures the exact ticket under the service mutex and waits outside the lock. The shared task wrapper marks a slot `finished` only after the full task body and all C++ local destructors return. Either the external `Stop` caller or the resident retiree pump then calls `vTaskDeleteWithCaps` externally after cross-core execution converges. Reclaiming the TCB and PSRAM stack requires zero exit-time heap allocations or temporary cleanup tasks.

Ordinary `Deinit` preserves re-initialization (`Init`). Only the C++ destructor runs `Close → Deinit → Drain` to reclaim every historical generation before destroying mutexes and member state (never place `Drain` inside ordinary `Deinit`). Self-calls to `Stop` from the retiring task return without self-deadlock, while destroying an owner from inside its own task remains invalid.

## Service-Specific Ordering

`VoiceAssistantService` stops recorder input first, closes the transport, waits for audio-channel closure, and then joins the target-generation `assistant_io` ticket. Closing the transport first unblocks `assistant_io` if a reconnect attempt is waiting inside `OpenAudioChannel`. Concurrent `Stop` calls also join the captured ticket on early-out paths. Cleanup and `Deinit` wait strictly on their captured generation without chasing newer sessions (session generations and retiree tickets use separate counters).

In `VoiceAudioFrontend`, ordinary `Stop` and `StopListening` leave the resident capture task alive. `Deinit` exits `CaptureTask` via normal function return so `afe_feed_buffer` runs its C++ destructor before external stack deletion and MultiNet teardown. Waiting for notification callbacks stays outside the lifecycle mutex so callbacks can safely re-enter `Stop` or `Deinit`.

AFE teardown keeps its strict sequence: block new `feed` calls, let any in-flight `feed` return while `fetch` drains, and then stop `fetch`. Next, it deletes `afe_fetch` externally (`afe_fetch` already used external `WithCaps` deletion prior to 031) and destroys the AFE handle. `wake_notify` keeps an internal SRAM stack because wake callbacks may read NVS.

`VoiceWakeService::SetEnabled(false)` keeps the supervisor task running so temporary identities can still expire while wake listening is off. Only `Stop` and `Deinit` request supervisor exit. Concurrent `Stop` or `Deinit` upgrades an in-flight disable under one shared stop epoch, allowing external waiters to join the task ticket and await epoch completion. Synchronous callbacks on the cleanup thread never wait on themselves, and `Start` cannot revive a retiring generation early.

These rules do not make arbitrary callbacks re-entrant across every internal lock. `VoiceWakeService` still queries runtime, clock, and state helpers under its mutex, and recursive same-task `Deinit` in `VoiceAssistantService` is unsupported.

## Host Software Evidence

| Verification target | Recorded result | Scope boundary |
| --- | --- | --- |
| [Production Assistant service](../../tests/voice_volume_service/README.md) | 24 Debug, 24 ASan/UBSan/leak, 6 full-TU mutation negatives, frozen legacy red case | Covers I/O tail windows, concurrent stop, exact-generation join, `Deinit` restart, and ticket replacement with fake transport/codec |
| [Production Audio Frontend](../../tests/voice_audio_frontend_identity/README.md) | 13 Debug, 13 ASan/UBSan/leak, frozen legacy red case, skipped-`vector`-dtor negative | Real `CaptureTask` runs dual-channel `M/R` feed and linker-wrapped `operator delete` verifies buffer release prior to task deletion |
| [Production Wake service](../../tests/voice_wake_service/README.md) | 35 Debug, 35 ASan/UBSan/leak, frozen legacy red case | Covers `Stop`/`Disable`/`Deinit` coalescing, old-generation join, self-stop, failed spawn rollback, and identity expiry |
| [Identity integration](../../tests/voice_identity_integration/README.md) | 4 Debug, 4 ASan/UBSan/leak | Connects MQTT/identity state machine to real `VoiceWakeService` over hardware/NVS fakes |
| [Shared task retiree](../../tests/task_retirement/README.md) | 14 Debug CTest, 13 ASan/UBSan/leak CTest | Adds host simulation for standard task notifications and external deletion |
| Cross-domain fixture regression | Camera 7, Display 1, Peer 1, MQTT default 5 CTest | Verifies zero regressions across video and MQTT retiree users |

Host suites compile full production translation units against pinned ESP-IDF 6.0.2 `WithCaps` signatures while faking the scheduler, core queries, allocator, and peripherals. Simulated external deletion joins the host worker thread before freeing simulated TCB and stack blocks, and notification workers execute on real host threads.

Frontend negative controls capture the live `std::vector` heap address during AFE `feed` and intercept C++ `delete` at link time. Frozen pre-031 source (`34c9e645`) must reproduce both cleanup-task allocation rejection markers plus `SIGABRT` without freeing the vector, while the destructor-skip mutant must trip the pre-delete buffer-release assertion.

Candidate 031's local ESP-IDF 6.0.2 build produced a **7,148,928 B** `rodakos.bin` (SHA-256 `cd3942e01f201569534a0deab7ed0b86680ce1094894986fa0903dd832fd5c07`) as a local build verification artifact.

## 032 Diagnostic vs. Standard Firmware Boundary

`RODAK_RELEASE_TEST_V1 voice_cycle <id>` compiles only when `RODAKOS_RELEASE_TESTS=ON`. Its single-slot state machine (`accepting`, `pending`, `executing`) requires strictly increasing per-boot IDs. It runs one `Wake.Deinit` plus one `Wake.Start` on the existing internal-stack main task without spawning workers or mutating persisted `enabled` state. Its `after` check inspects the three task names and a non-initializing assistant snapshot without calling `Wake.GetState`.

Passing the three-task gate requires `before` to observe wake enabled, `Listening`, not stopping, and all three tasks (`assistant_io`, `voice_frontend`, `voice_wake`) alive. Next, `after` must observe all three absent, and recovery must observe `assistant_io` absent while `voice_frontend` and `voice_wake` resume listening with `enabled` preserved. Idle or disabled runs classify separately.

[Lifecycle diagnostic host tests](../../tests/voice_lifecycle_diagnostic/README.md) passed all 14 cases under Debug and ASan/UBSan/leak. They verified JSON output and confirmed zero diagnostic symbols or hooks in standard OFF ELFs, binaries, and linker maps.

Hardware matrix runs `3201` (idle) and `3202–3204` (Listening) completed with post-complete continuous UART RX spans of 73.625, 92.265, 199.890, and 85.828 s. Those TEST logs retained four MultiNet cleanup errors, two MQTT fragments, three AFE empty reads, two rejected fetches, and a 508 B `wake_notify` stack watermark. Restoring the standard OFF package recorded a 151.125 s cold RX span plus one synthetic silence session (73.203 s post-stop, 72.656 s post-rearm). Full evidence lives in [032 readiness](../ota-release-readiness.md#2026-10-08-voice-lifecycle-diagnostic-and-restoration-032).

## 033 Model Ownership, Cancellation Classification, and Stack Boundary

In ESP-SR 2.2.2, `mn5q8_cn` `create`/`destroy` owns the global command table internally. `VoiceAudioFrontend` therefore dropped duplicate outer `alloc`/`free` calls and rejects unaudited model IDs prior to creation. SDK registry host tests and archive disassembly enforce this contract in [frontend identity tests](../../tests/voice_audio_frontend_identity/README.md).

After `fetch` returns, `VoiceAudioFrontend` re-checks mode, generation, and `stopping` under its mutex. Active-session errors keep their warning and flag PCM/AEC discontinuity. Cancelled-generation results skip active failure counters while continuing to drain in-flight `feed` data until `stopping` is set. Valid PCM frames undergo a second downstream generation check, and exit summaries report active failures separately from cancelled drains ([five full-TU cases and three negative controls](../../tests/voice_audio_frontend_identity/afe-lifecycle.md)).

`RefreshAiot` shortened temporary NVS key lifetimes across sequential stages to shrink application call-stack frames while keeping TLS, generation gates, and rollback semantics intact. The 6,144 B internal `wake_notify` stack size stayed unchanged.

## 034 Output Readiness and Recovery Boundary

034 commit `66ab25cd7d1b2af8aa0fa1de8d4012fbc3d51781` tracks output byte credit from successful ESP-SR `feed` calls. It starts active `fetch` only once a full 1,024 B frame is credited, preserving the 100 ms schedule and stall logs. Single transient anomalies recover credit conservatively. Resync triggers when uncertain inventory hits four frames, `feed` returns 0 under uncertain inventory, or an invalid return or credit overflow occurs. The frontend then drains old leases, resets its ring buffer and VAD state, and advances the epoch to isolate trailing reads. Rejected reads before `AppendRaw` count as `raw gap`, whereas saved raw reads that lose `feed` tails count as `AFE gap`. Three consecutive failed resets terminate running capture.

All 35 frontend cases, 30/36 assistant and wake host cases, both build flavors, and bounded hardware windows passed independent review under [034 readiness](../ota-release-readiness.md#2026-10-08-afe-output-readiness-and-voice-recovery-034).

## 035 AFE Stall Observation Boundary

035 commit `b5c17a9e5d35e07714b8f3b07e9160be0a319512` uses one 64 B diagnostic struct across both standard OFF and TEST builds. The single-writer `CaptureTask` publishes a 56 B tuple under a dedicated `portMUX` spinlock with timer reads kept outside the critical section. No SDK calls, mutex locks, logging, or heap allocations run inside the spinlock. SDK return states publish before re-acquiring the frontend mutex, separating raw read, admission, SDK API boundary, and post-return mutex wait intervals.

Gaps within one generation and epoch keep their initial `gap_id` and repeat counts. They close as `recovered` on a valid full `fetch` (or separately on cancel or reset) by copying a frozen tuple under lock before logging. All 49 Debug and 49 ASan/UBSan/leak full-TU tests plus 14 negative controls passed ([frontend test contract](../../tests/voice_audio_frontend_identity/README.md)). Four TEST running gaps and one standard OFF warm-up gap recovered full output on hardware ([035 readiness](../ota-release-readiness.md#2026-10-08-afe-stall-observability-035)).

## 036 TEST Scheduler and Cache Observation Boundary

`voice_tick_observer` compiles only under `RODAKOS_RELEASE_TESTS=ON`, adding 320 B of internal DRAM (128 B per core plus 64 B control state) while keeping `VoiceAudioFrontend` at 640 B and spawning zero tasks. Each generation enforces a fixed 20 s observation deadline without renewal on turn, resync, or epoch shifts. The tick ISR uses a single non-blocking `try-lock` and records actual inter-ISR intervals, query envelopes, anomaly counts, and uncovered head/tail spans without multiplying tick counts by 10 ms. Standard OFF binaries contain zero observer symbols.

All 49 OFF AFE cases and 11 standalone observer suites passed Debug and ASan/UBSan/leak with 18 negative controls ([tick observer tests](../../tests/voice_tick_observer/README.md) and [036 readiness](../ota-release-readiness.md#2026-10-08-bounded-tick-and-cache-observation-036)).

## 037 TEST Per-Feed Identity and Progress Observation Boundary

`voice_feed_progress_observer` is likewise TEST-only (144 B static DRAM, 464 B combined with `voice_tick_observer`). `CaptureTask` arms the active slot before SDK `feed` and closes it after `feed` returns—prior to reacquiring the frontend mutex—keyed by full `generation / epoch / feed_seq / ticket / opaque_owner` identity. `Fetch` correlates slots strictly inside `api_boundary` without aliasing raw read sequences. Each generation enforces a 20 s window and an 8-line shared log quota across `open` and `complete`, plus a `flow_stop` summary that retires the generation before external `CaptureTask` retirement.

`strict_counts_known` indicates only that accepted getter samples fell inside the API entry-to-return envelope without implying continuous Running state, Ready/Blocked causes, or internal DSP progress. Layered host suites (49 full OFF, 23 observer module, 7 TEST frontend, and 30 negative controls) passed, and hardware restored standard OFF package `20261008-202609`.

## 038 TEST Snapshot-Before-Log Ordering

038 commit `6c807b87d164c38794b48a97b1632c8c1788ee4c` reordered TEST-only freeze calls across stall, recovery, cancellation, and resync paths. Snapshots now freeze right after releasing the frontend mutex and before formatting the first warning log, keeping UART latency out of observer envelopes. Standard OFF code did not change. All 13 TEST and 49 OFF cases passed Debug and ASan/UBSan/leak with 6 ordering negatives ([038 readiness](../ota-release-readiness.md#2026-10-08-snapshot-before-log-software-correction-038)).

## 039 PC-Status Message-Flow Comparison

039 ran a same-boot `normal → quiet → normal` comparison on standard OFF package `20261008-202609` (`d852d9fdb6b16a0a34a49eb7555ddd5a9b944396`). Suppressing all 36 desktop PC-status publishes across a 110.10 s quiet window still produced two recovered AFE gaps, matching the normal windows. That result ruled out the PC-status stream as a necessary stall trigger while leaving MQTT/TLS, UART logging, and priority-inheritance candidates open. All 16 commands returned valid ACKs with existing bindings preserved ([039 readiness](../ota-release-readiness.md#2026-10-09-pc-status-causal-comparison-039)).

## 040 Prepare-Stage Self-Priority Observation

040 (`d2de3d3392d2f7f21e355911746dbf49bb2f27fb`) added a single-slot 200 B DRAM observer in TEST firmware. It samples the calling task's effective priority at `prepare_begin`, `open_acquired`, `cloud_returned`, and `open_released`. Serial callers read and consume snapshots via `RODAK_RELEASE_TEST_V1 voice_prepare_take`, and standard OFF builds omit the module completely.

Observer, diagnostic, and transport host suites passed Debug and ASan/UBSan/leak across all 9 return paths (`false/true/true/false` lock states). Incremental flashing of TEST package `20261009-014715` (`otadata` and `ota_0` only after Recovery hash verification) ran one live USB wake on `44:1b:f6:c3:b4:30`. Readout captured all four points (`scope=1`, identical handle, priorities `4/4/4/4`, `flags=0`, 16,608 B lossless UART output, WSS skipped under low RAM). Flashing back restored standard OFF package `20261009-014905`.

## Remaining Open Gates

These layered checks do not prove complete hardware resource return, net RAM savings, arbitrary OOM survival, or DMA/IRQ/cache-disabled safety. Heavy audio/SD/TLS concurrency, far-field acoustic accuracy, and multi-hour soak qualification also remain open. External task retirement awaits cooperative loop exit and cross-core convergence without a hard real-time latency bound.

Resource and production qualification remain **NO_GO**. Candidate 039 ruled out one desktop status stream as a necessary stall trigger, and 038 remains a software snapshot-ordering fix. Gap recoveries in 034–037 retain their bounded diagnostic scope, while 031 voice evidence stays separate from [030 deployed video task-retirement evidence](task-retirement.md#030-artifacts-and-bounded-device-evidence).
