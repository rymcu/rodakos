# MQTT Volume Effects and Software Receipts

> [简体中文](../mqtt-volume-effects.md)

The MQTT `volume.set` path supports a versioned, correlated software result alongside ordinary desired and reported shadow state. It is the sole firmware volume-control path for Rodak models after the session-scoped voice MCP tools retired on 2026-10-21 ([historical contract](../archive/2026-10-21-voice-volume-mcp.md)). `components/rodakos_cloud` keeps the protocol codec (`components/rodakos_cloud/phone_os/mqtt_volume_effect.h` and `components/rodakos_cloud/phone_os/mqtt_volume_effect.cc`) and `UnifiedMqttService` in the mandatory core. When the `audio` feature is active, it invokes atomic `AudioOutputService::ApplyVolume` (`rodakos_modules/rodakos_audio`) through an injected binding. This protocol adds no `volume.set` command on `commands/+` and no relative volume delta in shadow. Rodak computes relative adjustments from reported volume and sends an absolute `volume.set`.

## Single-dispatch request

Rodak attaches metadata to one non-retained desired publication. Metadata stays outside persisted `desired` state, and ordinary subscription or reconnect sync must never replay it:

```json
{
  "deviceKey": "device-1",
  "shadowVersion": 42,
  "version": 42,
  "desired": {"volume": 30},
  "state": {"desired": {"volume": 30}},
  "_meta": {
    "rodak/deviceEffect": {
      "schema": "rodak.mqtt-volume-effect.v1",
      "effectId": "effect-1",
      "parametersHash": "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa",
      "dispatchId": "dispatch-1",
      "shadowVersion": 42,
      "operation": "volume.set",
      "requested": {"volume": 30}
    }
  }
}
```

The inbound topic must match the configured desired topic. Correlation requires the outer `deviceKey` to match the active MQTT identity, a positive safe integer shadow version, and an integer volume from 0 to 100. Either `shadowVersion` or `version` suffices, and both must match when present. The same rule governs `desired.volume` and `state.desired.volume`. Metadata version and requested volume must match those outer values. The firmware rejects unknown fields inside the effect or requested object, duplicate keys, malformed IDs, and malformed hashes. `effectId` and `dispatchId` accept 1–128 ASCII characters from `[A-Za-z0-9:_-]`. Hashes take 64 lowercase hex digits. Tokens, passwords, and device secrets never belong in this payload.

Present but invalid effect metadata never falls back to the legacy volume setter. When identity fields cannot safely correlate an error, the request emits no receipt. Without effect metadata, legacy volume updates still clamp numeric `valueint` values to 0–100. A valid versioned ordinary volume write also advances the volume ordering watermark, while equal or older versions take no effect. Unversioned legacy volume updates keep their existing behavior.

## Separate result topic

The device publishes results exclusively on `devices/{deviceKey}/effects/receipt` at QoS 0 without retain. Ordinary shadow reports remain plain state snapshots and never embed or imply effect receipts:

```json
{
  "schema": "rodakos.mqtt-volume-result.v1",
  "effectId": "effect-1",
  "parametersHash": "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa",
  "dispatchId": "dispatch-1",
  "shadowVersion": 42,
  "receipt": {
    "schema": "rodakos.volume-receipt.v1",
    "effectId": "effect-1",
    "parametersHash": "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa",
    "operation": "volume.set",
    "requested": {"volume": 30},
    "previousVolume": 60,
    "volume": 30,
    "configurationRevision": 1,
    "status": "configured",
    "application": "deferred",
    "persistence": "volatile",
    "physicalVerified": false
  }
}
```

`receipt` (`rodakos.volume-receipt.v1`) records the original atomic outcome. A closed-codec write reports `deferred`, an accepted open-codec API call reports `codec-applied`, and a failed codec call reports `rejected` / `unverified` with inner `errorCode: "codec-volume-rejected"`. A failed call retains the prior configured volume and revision without claiming physical hardware restoration. Every accepted write, including an unchanged value, increments the output-local `configurationRevision`. That revision is volatile and independent of MQTT shadow versions. Every receipt sets `persistence: "volatile"` and `physicalVerified: false`. `codec-applied` means only that the codec API accepted the write, not I2C register readback or measured speaker loudness.

Protocol or lifecycle rejection emits one outer `errorCode` instead of `receipt`: `stale-shadow`, `effect-conflict`, `effect-capacity`, `invalid-request`, or `outcome-unknown`. An envelope never carries both `receipt` and `errorCode`. Rodak checks the authenticated device socket, `effectId`, `parametersHash`, `dispatchId`, `shadowVersion`, and receipt fields before accepting a software result. `dispatchId` is a correlation token rather than a credential, and firmware adds no separate session-nonce handshake. Rodak binds each dispatch to one authenticated socket and rejects late receipts from older connections.

## Ordering and lifecycle

The firmware keeps at most 64 effect records in RAM without eviction. Exact duplicates replay the original serialized result before checking the current watermark, even after a newer valid volume write. Reusing an `effectId` with a different hash, dispatch ID, volume, or version returns `effect-conflict`. A full ledger rejects new effects with `effect-capacity`. New effects at or below the volume watermark return `stale-shadow`. The service reserves result storage before mutating state so an allocation failure cannot make a retry re-run the codec write.

The ledger and watermark survive same-boot Stop/Start cycles, same-authority network reconnects, and routine token refreshes. Any device, binding, authority, or route change—or an explicit unbind—clears them. A firmware reboot clears both, so this protocol does not provide cross-boot exactly-once execution.

Transport cancellation runs separately. Every MQTT `CONNECT`, `DISCONNECT`, `Stop`, or credential replacement advances the connection epoch and clears partial frames plus pending results. The worker queue carries the received client generation and connection epoch into the execution lock. That lock spans the scope check, ledger lookup, and atomic volume call, preventing `Stop` from slipping between a passing scope check and the API commit.

Pending receipts keep their original expected scope in a bounded eight-entry queue. The worker posts an ESP-MQTT custom event while guarding the client pointer against destruction. Inside `MQTT_USER_EVENT`, the SDK task rechecks scope and enqueues the publication without substituting a newer client or epoch. This lock order avoids deadlocks because ESP-MQTT holds its recursive API lock during callbacks. Lost or failed sends leave the outcome cached on the device while leaving the server unverified, with no automatic re-execution. Epoch cancellation drops service-queued receipts, whereas publications already accepted into the SDK outbox cannot be recalled. Rodak's original-connection binding rejects any late outbox delivery after reconnect.

## Verification boundary

`tests/app_model/mqtt_volume_effect_test.cc` tests production parsing, ordering, bounded deduplication, atomic outcomes, and error envelopes. `tests/mqtt_volume_service` compiles real `UnifiedMqttService` and drives its registered MQTT callback, fragmented payloads, worker queue, desired handling, and SDK-task output. Its fake SDK holds the same recursive API lock across callbacks and `Stop` or destroy interleavings. See the [host and cross-repository fixture workflow](../../tests/mqtt_volume_service/README.md).

The cross-repository test runs a real Rodak broker, forwards the complete desired envelope to the C++ service fixture, and feeds the unmodified firmware result back to the broker. Network transport, hardware, and Board Manager APIs remain host fakes. These tests do not prove physical speaker output, I2C readback, non-volatile persistence, power-loss recovery, or signed-release readiness.
