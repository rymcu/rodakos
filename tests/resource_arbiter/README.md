# Resource yield policy and busy-gate host target

This suite builds two executables. Both use the shared `tests/app_model` test framework.

- `resource_arbiter_tests` compiles the production header-only `main/phone_os/resource_arbiter.h`.
  It checks the one-way yield bitmask policy and source hygiene.
- `busy_gate_wiring_tests` co-compiles `main/phone_os/busy_gate_policy.h` directly against fake
  OTA, Voice, Display, Camera and Appearance owners, and checks that `main/main.cc` wires
  `rodakos::AppearanceBusyGate` and `rodakos::InboxBusyGate` in the expected order.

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

- The Appearance and Inbox yield masks match the earlier hand-written gates in every owner state.
- The yield is one-way: Inbox yields to an Appearance update, and Appearance never yields to
  Inbox or to itself.
- Voice focus, transport and recorder flags map to their own bits.
- A source scan checks that `resource_arbiter.h` stays pure header-only policy without locks,
  threads, joins, callbacks or an unused probe registry.

## Wiring cases (`busy_gate_wiring`)

- Settled observations match both earlier gates in every combination.
- An unsettled Voice or stream owner defers both consumers without claiming a resource bit.
- An unknown observation value never reads as idle.
- Appearance never yields to itself. Inbox yields to Appearance.
- Each owner is sampled once per poll, and its resource and transition bits come from that one
  sample.
- Polling allocates nothing.
- A gate polled across owner transitions never reports a busy owner as idle.
- `main.cc` includes `phone_os/busy_gate_policy.h` and installs the shared observation gates in
  place of the earlier getters.

## Negative controls

Set `RESOURCE_ARBITER_MAIN_DIR` to an extracted older `main/` tree, such as the rejected
`9dd3cd5` tree, to run the same policy assertions against it. Set `BUSY_GATE_MAIN_CC` to another
`main.cc` to run the wiring assertions against it. Each regression must fail on its own
assertion. CTest does not run these controls automatically.

## Validation boundary

The owners are fakes. The suite does not prove the atomicity of the real Voice, Camera and
Display snapshots. Their own suites cover that: `voice_volume_service` and
`display_control_ack_service`. Only the Appearance and Inbox gates read the observations, which
reserve nothing and prove no SRAM recovery. The suite provides no evidence of device timing,
internal SRAM or DMA headroom.
