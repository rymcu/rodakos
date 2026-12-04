# ResourceArbiter and busy-gate host target

This suite builds two executables. Both use the shared `tests/app_model` test framework.

- `resource_arbiter_tests` compiles the production `main/phone_os/resource_arbiter.{h,cc}`. It
  checks the yield policy and the probe registry.
- `busy_gate_wiring_tests` compiles the `BUSY_GATE_OBSERVATION` block that ships in
  `main/main.cc`. CMake copies the text between `// BUSY_GATE_OBSERVATION_BEGIN` and
  `// BUSY_GATE_OBSERVATION_END` into the build tree. The test then compiles that copy against
  fake OTA, Voice, Display, Camera and Appearance owners. The suite therefore tests the gate
  mapping that the firmware compiles. Configuration fails if the markers are missing.

```sh
cmake -S tests/resource_arbiter -B ~/.cache/rodakos-resource-arbiter -G Ninja \
  -DCMAKE_BUILD_TYPE=Debug \
  '-DCMAKE_C_FLAGS=-fsanitize=address,undefined -fno-omit-frame-pointer' \
  '-DCMAKE_CXX_FLAGS=-fsanitize=address,undefined -fno-omit-frame-pointer'
cmake --build ~/.cache/rodakos-resource-arbiter -j 4
ASAN_OPTIONS=detect_leaks=1:halt_on_error=1 \
  ctest --test-dir ~/.cache/rodakos-resource-arbiter --output-on-failure
```

The suite needs no ESP-IDF path. `tools/run_release_host_checks.sh` runs it with
ASan/UBSan and leak detection.

## Policy cases (`resource_arbiter_policy`)

- The Appearance and Inbox gates match the earlier hand-written gates in every owner state.
- The yield is one-way: Inbox yields to an Appearance update, and Appearance never yields to
  Inbox or to itself.
- Busy reasons are reported per resource. Voice focus, transport and recorder flags map to
  their own bits.
- The registry refuses empty, overlapping and excess probes, including a second claim that
  races a claim still in progress. A probe answer is masked to the bits that the probe owns.
- A resource that no probe reports fails open, and `UnprobedResources` names it.
- A query probes only owners in its mask and stops at the first busy owner.
- Concurrent owner changes, probes that re-enter every query and registration, and readers of
  a partly published registration never see a resource missing from the registration view.
- Registration and polling allocate nothing.
- The public API exposes observations only. It has no stop, join or transport entry point. A
  source scan checks that the arbiter sources hold no lock or thread and make no join or
  effectful callback.

## Wiring cases (`busy_gate_wiring`)

- Settled observations match both earlier gates in every combination.
- An unsettled Voice or stream owner defers both consumers without claiming a resource bit.
- An unknown observation value never reads as idle.
- Appearance never yields to itself. Inbox yields to Appearance.
- Each owner is sampled once per poll, and its resource and transition bits come from that one
  sample.
- Polling allocates nothing.
- A gate polled across owner transitions never reports a busy owner as idle.
- `main.cc` installs the observation gates in place of the earlier getters.

## Negative controls

Set `RESOURCE_ARBITER_MAIN_DIR` to an extracted older `main/` tree, such as the rejected
`9dd3cd5` tree, to run the same policy assertions against it. Set `BUSY_GATE_MAIN_CC` to another
`main.cc` to run the wiring assertions against it. Each regression must fail on its own
assertion. CTest does not run these controls automatically.

## Validation boundary

The owners are fakes. The suite does not prove the atomicity of the real Voice, Camera and
Display snapshots. Their own suites cover that: `voice_volume_service` and
`display_control_ack_service`. The production firmware registers no `ResourceArbiter` probes. The
Appearance and Inbox gates call the observation block directly. Only those two consumers read
the observations, which reserve nothing and prove no SRAM recovery. The suite provides no
evidence of device timing, internal SRAM or DMA headroom.
