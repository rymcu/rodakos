# AIoT Implementation Notes

> [简体中文](../aiot-implementation-notes.md)
>
> *Informative.* This document describes how RodakOS implements [Rodak AIoT v1](rodak-aiot-contract-v1.md). It adds no wire requirements. Server implementers may skip it. Firmware maintainers keep it synchronized with the live source tree.

## Cloud component layout and leaf trimming

`components/rodakos_cloud/CMakeLists.txt` always compiles the core cloud protocol: MQTT parsing and routing, `MqttCommandLedger`, authority state, `MqttStreamHandler` scope and lease checks, and volume and light effect codecs. It also compiles `UserAppRuntime` (`components/rodakos_cloud/phone_os/user_app_runtime.h` and `components/rodakos_cloud/phone_os/user_app_runtime.cc`) for declarative `UserAppDescriptor` products.

Feature-derived leaves in `rodakos_cloud` compile only when full BigSmart wiring or the owning Stage A feature is active (`RODAKOS_FEATURES_CSV`, verified by `tests/mqtt_cloud_integration/test_cloud_leaf_selection.py`):

- `components/rodakos_cloud/phone_os/inbox_model.cc`, `components/rodakos_cloud/phone_os/inbox_service.cc`, `components/rodakos_cloud/phone_os/wake_on_lan_packet.cc`, and `components/rodakos_cloud/phone_os/wake_on_lan_service.cc` compile for full BigSmart wiring or `apps`.
- `components/rodakos_cloud/phone_os/voice_assistant_transport.cc` compiles for full BigSmart wiring or `voice`.
- `components/rodakos_cloud/phone_os/mqtt_stream_peer_commands.cc` (`RODAKOS_CLOUD_STREAM_PEERS=1`) compiles for full BigSmart wiring or `rtc`. Without it, `components/rodakos_cloud/phone_os/mqtt_stream_handler.cc` runs scope, ledger, and replay checks and returns `camera_stream_unavailable` or `display_stream_unavailable`.

Device outputs (`AudioOutputService` in `rodakos_modules/rodakos_audio`, `LightService` in `components/rodakos_core`, and `VoiceIdentity` in `rodakos_modules/rodakos_voice`) attach through injected bindings so `rodakos_cloud` never includes UI or media headers.

## Volume configuration and evidence

Desired shadow accepts `volume` inside root `desired` or `state.desired` and clamps it to 0–100. `AudioOutputService` reports its accepted runtime configuration, and `AudioService`, playback, and UI read that shared state. If an open codec returns an API error when setting volume, the previous shared configuration stays in place and ordinary MQTT shadow reports keep publishing that retained value. When the codec is closed, setting volume updates the accepted configuration without opening hardware, and the next playback open applies it. If the initial volume API call fails during open, firmware closes the attempt and clears its format state for retry.

This check enforces a software API error boundary rather than hardware verification. RodakOS builds a source-verified overlay for `esp_codec_dev` 1.5.7 so `esp_codec_dev_set_out_vol` propagates driver errors from the active codec or software-volume layer and updates its cache only on success. The upstream managed component stays unmodified on disk. See [dependency maintenance](dependency-maintenance.md). Software API success or a reported shadow volume still does not prove I2C register writeback or audible speaker sound.

Versioned desired-volume frames use root `version` or `shadowVersion` as an ordering watermark, which is distinct from the output-local `configurationRevision`. Ordinary shadow reports carry no volume `effectId`, applied desired revision, or per-effect outcome, and connect events plus unrelated state updates also trigger shadow reports. Neither a matching reported value, an incremented server shadow version, nor an MQTT publish completion proves that a specific Agent Runtime effect ran on the device. Local desired-state compensation on the server likewise does not prove hardware restoration.

A single desired publication may carry top-level `_meta['rodak/deviceEffect']` with `rodak.mqtt-volume-effect.v1` correlation. Firmware publishes the outcome separately on `devices/{deviceKey}/effects/receipt`, never inside reported shadow. See [MQTT volume effects](mqtt-volume-effects.md) for validation, scope, and replay rules. The inner receipt uses `rodakos.volume-receipt.v1` with an output-local configuration revision and never upgrades ordinary shadow reports into execution proof. The retired session-scoped voice MCP volume path ended on 2026-10-21 ([historical contract](../archive/2026-10-21-voice-volume-mcp.md)). `voice_identity` uses its own revision and status rules below and must not be treated as a volume receipt.

## Light configuration and evidence

Desired `light` patches control Board Manager RGB lights discovered at startup. Legacy messages without an ID select the first discovered light, whereas correlated `light.patch` requests require a real reported light ID and valid non-empty `enabled`, `brightness`, or full `color` fields. `LightService` merges and applies fields under one lock and commits the accepted configuration and revision only after driver success. A driver failure retains prior values and reports `available=false`, numeric `last_error`, and `application: unverified`, without claiming hardware rollback after a partial LED strip write. Every reported light object carries `id`, `available`, `last_error`, `configurationRevision`, `application`, `enabled`, `brightness`, and `color`. Since 2026-11-05, the `rymcu-bigsmart` product Thing Model declares all eight fields so the server accepts them without unknown-property warnings.

`rodak.mqtt-light-effect.v1` request metadata and `rodakos.mqtt-light-result.v1` results share the desired and `effects/receipt` topics used by volume effects. Because the metadata schema selects exactly one effect domain, stale fields in the desired shadow snapshot never trigger unrelated mutations. Light receipts report complete `previous` and `current` state snapshots plus the resolved `id`. Ordinary shadow reports remain state snapshots and never settle an effect by value comparison. The 64-entry light result cache evicts the oldest entry past 64 writes, while version-bound effect IDs and an authority-wide monotonic watermark block stale replay after eviction. See [MQTT light effects](mqtt-light-effects.md) for the full wire and cancellation rules.

This path drives board RGB LEDs rather than the LCD backlight or any MCP brightness tool. Voice identity, local music playback, WebRTC streaming, and OTA each keep their own execution and verification contracts.

## Voice identity persistence

Persistent identities carry no active expiry timestamp, whereas temporary identities require a positive Unix-millisecond `expiresAtMs`. RodakOS validates all identity fields and reports `status`, `runtime`, `model`, `revisionWatermark`, `activeConfirmed`, and optional `error` in reported shadow. Firmware tracks the highest accepted revision watermark separately from the active identity so temporary expiry never lowers the watermark or lets an older revision reactivate. Same-revision content conflicts are rejected. One bounded schema-1 NVS record stores the full persistent, active, and accepted snapshot. Uncertain NVS writes or failed runtime recovery disable identity-driven wake listening rather than running unverified state. States `pending`, `pending_clock`, and `recovery_failed` always report `activeConfirmed=false`. State transitions publish shadow reports immediately. Acoustic wake accuracy and physical NVS power-cut resilience remain separate gates. See [voice identity and wake word](voice-identity-wake-word.md).

## Verification evidence

### Command host fixture

The independent [command host fixture](../../tests/mqtt_volume_service/README.md#independent-command-fixture-and-tests) runs the production registered MQTT callback, fragment assembler, bounded queues, worker thread, command handler, and captured publications. Its host cases and the 21 cross-repository conformance cases test real `ping` shapes, unsupported and malformed commands, unavailable camera and display services, terminal replay behavior, and device-key isolation. Host tests also simulate queued-versus-wire outbox stages, held SDK user events, reconnects, late stream callbacks, and synchronous disconnects during direct QoS 0 sends. The network SDK itself remains a host fake, while direct QoS 0 outbox assumptions are verified against the pinned ESP-MQTT source hashes recorded by the test runner. The cross-repository command conformance runner records frozen source and binary digests. These counts do not substitute for volume, light, WebRTC, or physical hardware acceptance.

### Current test scope

Snapshot as of the 2026-11-20 split and Architecture V2/V2.1 modularization (re-verify counts before quoting in release notes):

- `tests/mqtt_volume_service/mqtt_command_service_test.cc` and the command fixture CLI: 55 command cases plus 31 effect cases, passing Debug and ASan/UBSan/leak builds.
- Remote input-controller verification compiles production code against real host LVGL in `tests/remote_input`.
- Architecture V2/V2.1 host suites cover trimmed peerless stream replies (`tests/mqtt_volume_service/mqtt_stream_trimmed_test.cc`), `rodakos_cloud` leaf selection (`tests/mqtt_cloud_integration/test_cloud_leaf_selection.py`), and `UserAppRuntime` command and shadow bridging (`tests/user_app_actor`).
- These host suites run no serial, flash, physical NVS, or board-hardware steps.

Consult the frozen-input host runner and [OTA release readiness](../ota-release-readiness.md) for exact release build digests.
