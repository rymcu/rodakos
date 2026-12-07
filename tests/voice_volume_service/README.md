# Voice volume service host tests

This target compiles the production `VoiceAssistantService`, its real inbound queue / I/O loop,
reconnect coordinator and output/codec adapter. It drives `StartInteraction`,
`StopInteraction` and the transport's installed inbound callback. It does not copy lifecycle
guards or add a test-only production friend.

## 034 phase snapshot and terminal capture failure

The added cases exercise the real service's Idle (before Init and after Deinit), Connecting,
Listening, Speaking and Error phases. A thread-local host `operator new` linker wrapper observes
zero allocation requests from `GetPhaseSnapshot`, including a 1024-byte diagnostic message;
the complete `GetState` remains a positive allocation control using the real transport/recorder
name lengths. These are host allocation requests, not ESP32 internal-heap measurements.

The actual I/O loop distinguishes an empty queue with a running recorder from terminal capture
failure in Listening/Speaking, releases focus and transport, permits restart and preserves a
concurrent normal Stop. AFE warmup and resynchronization must keep `IsRunning()` true. The terminal
failure uses a fixed message and never reads a mutable recorder error pointer.

Only `delayed_recording_failure.cc` uses `-fno-access-control`, to deliver an old captured failure
to the real private cleanup endpoint after public Start/reconnect/restart operations. It never
reads or writes private state, and the production TU retains normal access checks. This tests the
final interaction/transport guard; it does not claim public I/O and reconnect run in parallel.

`run_capture_controls.py --idf-path <idf> --output <new-directory>` requires precise assertion
failures from five complete-TU mutations: allocating phase getter, missing terminal handling,
missing transport guard, wake copying a full snapshot, and missing wake-generation recheck.
Compiler failures, timeouts and unrelated crashes are not detection. The explicit historical
self-delete control uses `RODAK_ASSISTANT_LEGACY_BASELINE=ON` to exclude tests for APIs absent
from that unchanged old header; current tests and mutation controls keep it OFF.

Both control scripts accept a variant only when the selected test is the sole failure and its one
`check failed:` line ends with the named assertion. `tools/run_release_host_checks.sh` runs the
default six retirement and five capture variants under a fresh `voice-negative-controls/run.*`
directory and fails unless all 11 are detected. Set `RODAKOS_VOICE_BASELINE_ROOT` to add the
historical self-delete baseline. Mutation anchors include their surrounding lines so the wake
variant keeps the announce branch and the join variant hits only the non-stopping Stop path. The
destructor variant removes both owner `Close()` calls because the playback owner alone also keeps
`StartInteraction` from being admitted.

The task runtime links `tests/task_retirement`: the complete pinned ESP-IDF 6.0.2 WithCaps
creation/deletion chain and production retirement registry, with host scheduler/allocator/core fakes.
The old no-op self-delete headers have been removed. Other host fakes supply mutexes, a silent recorder,
transport callbacks and response capture, audio focus, Opus and board/codec APIs. Tests can park
the worker at a fake scheduler delay to place a request in the real queue before Stop.

## Wave 4 inbound queue and status light values

`VoiceInboundEventQueue` and `VoiceStatusLightTracker` are header-only values the service keeps
under its one `mutex_`; they take no lock, read no clock and start no task. Eight cases drive them
directly: the byte ledger over every payload field, the 64-event limit evicting the oldest droppable
event, a queue full of control events refusing audio/MCP and evicting the oldest for a control
event, the inclusive 128 KiB byte limit, the speech (300 ms) and playback (200 ms) holds
expiring exactly at their boundary, and one reused snapshot losing its playback level at the
200 ms boundary and on leaving speaking. The queue is neither copyable nor movable, checked at
compile time, so a moved-from deque can never keep an old byte ledger. `ArmAllocationFailure` in
`allocation_probe.cc` makes the next host `operator new` on the calling thread throw, which checks
that a failed deque block allocation leaves the queue and its ledger unchanged. One service case
arms that failure in front of the real inbound handler: another thread must then take `mutex_`
with a zero wait, the ledger must still match the admitted events, and Stop and Deinit must
finish. `delayed_recording_failure.cc` supplies the zero-wait take and ledger read. The
service-level cases above still run the same queue through the real I/O loop, reconnect and Stop
paths.

## 2026-10-21 MCP removal

The firmware no longer ships MCP tools. One case wraps `initialize` and `tools/call` in canonical
`{event, sessionId, payload}` messages, decodes them with production `ParseRealtimeVoiceMcpInbound`
and a real session gate, delivers them through the installed callback during channel opening and
while listening, then ends the session. It asserts no MCP response, unchanged volume and no codec
write. Replacing the discard branch with a reply makes the case fail. The ten former dispatcher
cases (handshake, ledger, reconnect scope, queue pressure, envelope roundtrips) were removed with
the dispatcher; their contract is in the
[historical volume MCP page](../../docs/archive/2026-10-21-voice-volume-mcp.md).

```powershell
wsl -d Debian -- bash -lc '
  cmake -S /mnt/d/workspace/rodakos/tests/voice_volume_service \
        -B ~/.cache/rodakos-voice-volume-service -G Ninja -DCMAKE_BUILD_TYPE=Debug \
        -DRODAKOS_IDF_PATH=/mnt/c/esp/v6.0.2/esp-idf &&
  cmake --build ~/.cache/rodakos-voice-volume-service &&
  ctest --test-dir ~/.cache/rodakos-voice-volume-service --output-on-failure
'
```

For ASan/UBSan, use a separate build directory and add these configure arguments:

```text
-DCMAKE_C_FLAGS="-fsanitize=address,undefined -fno-omit-frame-pointer"
-DCMAKE_CXX_FLAGS="-fsanitize=address,undefined -fno-omit-frame-pointer"
-DCMAKE_EXE_LINKER_FLAGS="-fsanitize=address,undefined"
```

Run its test executable with `ASAN_OPTIONS=detect_leaks=1`. CTest has a 30-second timeout so a
lifecycle deadlock fails the run. Cloud diagnosis cases additionally verify fixed credential/network/capability messages, no
WebSocket on failed preparation, recorder cleanup, successful later wake, and Stop during a
preparation without publishing its late failure into the next interaction.

Passing this target establishes software lifecycle behavior with controlled host dependencies.
It does not validate real FreeRTOS scheduling, WebSocket close latency, I2C, ADC/DAC, or audible
speaker output. Volume wire details are in [MQTT volume effects](../../docs/mqtt-volume-effects.md).

## 031 assistant I/O retirement

The retirement work added 12 cases (the 12 service/envelope regressions it kept were later
reduced by the 2026-10-21 MCP removal):
no IDF exit cleanup-task allocation; task scheduling before publication; Stop after the native
handle clears but before the complete body returns; failed replacement preserving the prior
ticket; autonomous session-end reaping; concurrent Stops/Pump; Deinit then Init/Start;
old cleanup and Deinit waiters not following a later generation; destructor admission closure;
an outdated interaction Stop leaving the new session running; and a stopping-branch waiter joining
only its old ticket after a replacement is active.

The semaphore-release hook delays the real worker after native state becomes idle. It does not
set private service fields or emulate retirement. Resource assertions occur before fixture sweep.
Host stack watermarks and heap samples are fixed placeholders, not device measurements.
Same-task recursive `Deinit` through recorder/transport/focus callbacks remains unsupported;
generation-bound external waiters do not establish arbitrary service re-entrancy.

`run_retirement_controls.py` compiles six complete-TU mutations and, with `--baseline-root`,
one unchanged old `.cc/.h` pair. It requires identified assertions or the real IDF cleanup-create
failure markers plus SIGABRT. Build failure, timeout or unrelated sanitizer errors are failures.
No C++ exception is used to simulate task deletion or unwind the old body.

```sh
python3 tests/voice_volume_service/run_retirement_controls.py \
  --idf-path /mnt/c/esp/v6.0.2/esp-idf \
  --output /path/to/new-controls-directory \
  --baseline-root /path/to/frozen-old-source
```

The optional baseline directory must contain `manifest.json` with its fixed `sourceCommit` and
`files` entries (`bytes`/`sha256`) for `phone_os/voice_assistant_service.cc` and `.h`.
Debug, independent ASan/UBSan/leak and the explicit negative subprocesses are recorded separately;
this target does not exercise real WebSocket timing, DMA/audio, hardware OOM or production release.

## Wave 5 assistant playback, display and codec values

`VoiceAssistantAudioCodec`, `VoicePlaybackBuffer` and `VoiceDisplayState` are header-only values
split out of the assistant TU without a new lock, task, allocation site or CMake source. The
codec stays owned by the I/O task and is reached only through the service `.cc`, so the Opus
wrappers stay out of `voice_assistant_service.h`. The playback buffer (queue, clear-generation
fence, drain deadline, per-reply stats) and the display state (turn stage/label, caption
timeline, awaiting-reply edge and revision) are neither copyable nor movable, checked at compile
time, and stay under the service's one `mutex_`; only `write_failures` of the playback stats is
touched under it, as before.

Fourteen cases drive them directly. Codec: every negotiated downlink rate decodes at 16 kHz with
a 60 ms buffer floor, rebuilt only for a longer frame; invalid metadata builds nothing; the
encoder is rebuilt lazily on any rate/channel/duration change at complexity 0; `Reset` drops both
directions and `ResetDecoder` keeps the encoder. The Opus fakes count constructions, and the
encoder emits a one-byte packet only when a case sets `fake_opus_encoder::emit_payload`, so the
service cases still send no uplink audio. Playback buffer: a full queue keeps its audio and
counts a write failure; a frame written across a clear does not count; a failed write flags the
I/O task once; `RemainingDrainUs` keeps the 20 ms margin and clamps to 0..2 s; the deadline
extends from the later of now and the last frame; a drain completes only while running, empty and
with no interrupt waiting. Display state: the revision only increases and follows the
awaiting-reply edge on poll; stage and label are reported only while a reply is awaited; captions
switch with written frames and clear on drain, interrupt and any non-speaking phase. All of them
sit inside `#ifndef RODAK_ASSISTANT_LEGACY_BASELINE`. The nine anchors of the eleven negative
controls in `voice_assistant_service.cc` are outside the moved code and unchanged.
