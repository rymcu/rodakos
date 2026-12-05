# Assistant / Device Cloud LVGL host regression

This target runs production `AssistantApp`, the Settings lifecycle, the Settings main page, the
USB disk dialog, the Device Cloud page, shared UI components and the soft keyboard against real
LVGL at 320 × 240 with the production
fonts (Montserrat → Ionicons → PuHui). Cloud service, WiFi, wake, the voice status light and
the assistant runtime are controlled host dependencies; Device Cloud uses its production
class/DTO declarations. Unrelated Settings pages are link stubs. Both test sources use
`-fno-access-control` to reach page state; production declarations and access control are
unchanged.

The 12 Assistant cases cover the ready card with the confirmed wake word from `voice_identity`;
every session phase and turn progress step (已收到, 正在思考, 正在处理, 正在组织回答, a server
label, 正在回复/正在播报); an active turn outranking a stale cloud failure; every cloud diagnosis in
the shared Chinese text, with no raw service text and the fix button only where there is
something to fix; the fix routing (no Wi-Fi → Settings Wi-Fi page, server/credential/trust/voice
→ 连接服务, `LaunchFrom("settings", "assistant", page)`); the 连接服务 row; cancelling a queued
navigation at destruction; the wake row with off versus music-paused text, while a cloud problem
still outranks it; a missing wake runtime; the status light row saving through its service; the
info page and back; and cloud/voice revision ordering, including counter rollover.

The 10 Settings cases cover retry and unbind hit regions, failed-refresh recovery without raw
backend text, late refresh completion after Settings destruction, stale-generation rejection,
worker allocation failure, a lost completion after the worker cannot take the UI lock or queue
its LVGL completion, and a page requested by another app: Settings opens on that page, back
returns to the caller, a normal launch still returns to the Settings list, and destruction
cancels the deferred return. A host-only linker wrapper rejects one `lv_async_call` without
changing the production LVGL implementation. The suite writes `assistant-*.ppm` screenshots.

The 14 Settings main page and USB disk cases cover the 连接服务 row summary and the SD card probe.
For the summary, they check four things:
- The worker frees its `DeviceCloudConfig` before the task deletes itself.
- A redraw of the cached value never ends the read in flight.
- After a failed task start, payload or config allocation, lost UI lock or rejected
  `lv_async_call`, the row can refresh again.
- A late result from a destroyed Settings neither paints nor ends the next session's read.

For the SD card probe, the cases hold `FileService::Init()` open on a real thread. They check these
things:
- Cancel A then open B, and leaving and re-entering Settings, both reuse the one worker. Only one
  mount runs at a time, and the worker samples again for the newest dialog.
- A result for a closed dialog or an old generation is dropped.
- After a failed task start, rejected delivery or lost UI lock, the enter button stays disabled
  and the next dialog can retry.
- A's queued LVGL callback runs after B has sampled but before B's delivery, and B's
  `lv_async_call` is then rejected. B stays checking with entry disabled: each callback carries
  its own generation and sample, and only that generation may take the dialog's owner.
- The same A/B interleaving with B's `lv_async_call` accepted: A's callback runs between B's
  sample and B's delivery without painting or taking B's owner, and B then shows 「SD 卡：已插入」.
- The worker parks itself instead of self-deleting. While a parked task is still current on a
  core, a new dialog (cancel/reopen, or leaving and re-entering Settings) waits. Only after the
  LVGL-side reaper deletes the off-core task does the newest waiting generation get one new
  worker. No point has two live `usb_sd_probe` stacks, and a failed restart reports no card.
- The worker is pinned to the LVGL core. When the scheduler has replaced the worker's TCB but its
  old SP is still live, a reaper period off that core reads `eSuspended`, yet deletes nothing and
  starts no second 4 KiB stack; a delete in that window hits the fake's guard. The next period on
  the worker's core proves the old SP is gone, deletes the task and starts the newest waiter.
- The slot holds the dialog's owner in place, so it has no destructor and no exit registration.
  When the slot gives up its owner after a cancel, a delivery or a rejected `lv_async_call`, that
  last reference drops while the slot lock is free. Afterwards the slot keeps no owner.

The host `vTaskDelete(nullptr)` and `vTaskSuspend(nullptr)` leave through `longjmp` without
unwinding, so an object left in a task function's frame leaks under LSan as it would on the device.
The task fake keeps each created stack live until it is reclaimed. A self-deleted task waits for
`RunIdle()`, as for IDF Idle. An external `vTaskDelete` of a task that is not suspended off-core
aborts, because IDF would defer that free to Idle. A joined host thread is not treated as a freed
stack.

The fake splits a self-suspension into the two steps of IDF 6.0.2 `_frxt_dispatch`. First,
`vTaskSwitchContext` runs on the old SP, replaces the current TCB and releases the kernel lock.
Then the hardware SP moves. A suspended task can be held current on its core until
`SwitchParkedTcbs()`. After that, `eTaskGetState` reports `eSuspended` on every core, but the old SP
stays live until code runs on the task's own core. Any task body, `xPortGetCoreID`,
`eTaskGetState` or `vTaskDelete` on that core counts. An external delete while the old SP is live
aborts as a premature delete. That case runs in a forked child after the worker thread has been
joined. Each thread runs on the LVGL core (CPU1) by default; `ScopedCore` moves it to another core.
A task runs on its pinned core, and an unpinned task runs on CPU0.
The model checks the order of the Settings code only. It does not prove FreeRTOS scheduling or
a real internal-heap layout.

```sh
cmake -S tests/assistant_ui -B ~/.cache/rodakos-assistant-ui -G Ninja -DCMAKE_BUILD_TYPE=Debug
cmake --build ~/.cache/rodakos-assistant-ui -j2
ctest --test-dir ~/.cache/rodakos-assistant-ui --output-on-failure
```

For sanitizers, configure a separate directory with
`-DCMAKE_C_FLAGS="-fsanitize=address,undefined -fno-omit-frame-pointer"` and
`-DCMAKE_CXX_FLAGS="-fsanitize=address,undefined -fno-omit-frame-pointer"`, then run CTest with
`ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1`. For ThreadSanitizer use
`-fsanitize=thread -fno-omit-frame-pointer` and run CTest under `setarch $(uname -m) -R`.

`tools/run_release_host_checks.sh` includes this target. Actual NVS/network preparation is
covered by `tests/server_trust`; voice task/queue/Stop behavior by `tests/voice_volume_service`.
These host runs do not open a real network connection, mutate device bindings, flash firmware,
or prove physical screen, touch, DNS/HTTP cancellation latency or audio behavior.
