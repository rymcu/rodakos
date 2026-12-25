# MQTT Light Patches and Software Receipts

> [简体中文](../mqtt-light-effects.md)

Source baseline: `4a72e8c` plus this integration. The current firmware implements this path in `components/rodakos_core/phone_os/light_service.h`, `components/rodakos_core/phone_os/light_service.cc`, `components/rodakos_core/rodakos_adapters/board_device_adapter.h`, `components/rodakos_core/rodakos_adapters/board_device_adapter.cc`, `components/rodakos_cloud/phone_os/mqtt_light_effect.h`, and `components/rodakos_cloud/phone_os/mqtt_light_effect.cc`. This contract controls discovered Board Manager RGB lights, including BigSmart `board_rgb`. It does not control the LCD backlight. It adds no brightness MCP tool or generic light command.

## Native application

`LightService::ApplyLightPatch` resolves the actual light ID under one service lock. It reads the previous configuration, merges supplied fields, calls production `ApplyBoardLight`, and commits the configuration and revision only after driver success. Local Smart UI setters, Toggle, and Apply share the same path. `SetColor` enables the light, whereas changing brightness alone does not. Legacy partial RGB channels merge under that lock. Correlated patches require all three RGB channels.

The adapter scales RGB by brightness and calls `led_strip_set_pixel` followed by `led_strip_refresh`. A failed call retains the last accepted software configuration and revision. It sets `available=false`, keeps the actual driver `last_error`, and marks `application` as `unverified`. The driver buffer or physical LEDs may already have changed. The firmware claims no hardware rollback or readback. A later successful application can restore availability.

## Desired frame

Publish once to `devices/{deviceKey}/shadow/desired`. Metadata belongs to this single publication only. It must not enter persistent desired state. `shadowVersion` and optional `version` must match.

```json
{
  "deviceKey": "device-1",
  "shadowVersion": 12,
  "desired": {"light": {"id": "board_rgb", "brightness": 30}},
  "_meta": {
    "rodak/deviceEffect": {
      "schema": "rodak.mqtt-light-effect.v1",
      "effectId": "light:12:12345678-1234-1234-1234-123456789abc",
      "parametersHash": "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa",
      "dispatchId": "dispatch-12",
      "shadowVersion": 12,
      "operation": "light.patch",
      "requested": {"lightId": "board_rgb", "patch": {"brightness": 30}}
    }
  }
}
```

- `patch` is non-empty and accepts only `enabled` (boolean), `brightness` (integer 0–100), and `color` (integer `r/g/b`, each 0–255). The firmware rejects unknown or duplicate requested keys.
- `lightId` and `dispatchId` take 1–128 ASCII characters from `[A-Za-z0-9:_-]`. The light ID must match a real discovered `LightState.id`. A UI default does not count as discovery or authorization.
- `effectId` has the shape `light:<shadowVersion>:<canonical UUID>`, with no leading zero in the decimal version and an `8-4-4-4-12` hex UUID. Versions are positive safe integers.
- `parametersHash` is 64 lowercase hexadecimal digits. The device echoes this opaque host correlation value without recomputing the canonical host hash.
- Root `desired` and/or `state.desired` must each contain the matching light ID and every patch field with equal values. Unrequested old desired fields may remain, and only the patch executes.
- The frame metadata schema selects one effect domain. A light frame never applies an old desired volume, and a volume frame never applies an old desired light. Invalid present effect metadata never falls back to legacy mutation.

Without effect metadata, legacy desired light patches remain supported. A missing ID selects the first discovered light, whereas an explicit ID must exist. Numeric brightness and color channels keep legacy clamping. Versioned legacy writes share the light watermark. Unversioned legacy or local operations stay outside correlated deduplication and emit no effect receipt.

## Result and report

Results publish on `devices/{deviceKey}/effects/receipt`, sharing the transport used by volume results. The outer schema is `rodakos.mqtt-light-result.v1` with the original `effectId`, `parametersHash`, `dispatchId`, and `shadowVersion`. A native attempt includes:

```json
{
  "schema": "rodakos.light-receipt.v1",
  "effectId": "light:12:12345678-1234-1234-1234-123456789abc",
  "parametersHash": "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa",
  "operation": "light.patch",
  "requested": {"lightId": "board_rgb", "patch": {"brightness": 30}},
  "previous": {"id": "board_rgb", "enabled": false, "brightness": 60, "color": {"r": 32, "g": 160, "b": 255}},
  "current": {"id": "board_rgb", "enabled": false, "brightness": 30, "color": {"r": 32, "g": 160, "b": 255}},
  "configurationRevision": 1,
  "status": "configured",
  "application": "driver-applied",
  "persistence": "volatile",
  "physicalVerified": false
}
```

A failed native attempt returns `status: rejected`, `application: unverified`, `errorCode: light-driver-rejected`, and the unchanged accepted configuration and revision. Pre-execution errors return an outer `errorCode` (`invalid-request`, `effect-conflict`, `stale-shadow`, or `outcome-unknown`) without a `receipt`. Unusable correlation identifiers cannot receive a correlated result and are dropped. None of these fields prove physical LED emission or non-volatile persistence.

Ordinary `shadow/report.light` carries `id`, `enabled`, `brightness`, `color`, `available`, numeric `last_error`, `configurationRevision`, and `application`. It remains a state snapshot without an `effectId`. Matching values alone never settle an effect.

## Ordering, cancellation and retention

The light ledger stores the latest 64 unique native-attempt outcomes, including rejections. Exact semantic retries return their original result before watermark checks. A changed retained request with the same `effectId` returns `effect-conflict`. Cache hits do not extend retention. New writes continue past 64 operations by evicting the oldest entry.

A monotonically increasing authority-wide light version guards all discovered lights alongside per-light watermarks. A missing cache entry at or below that watermark returns `stale-shadow` without calling the driver. Embedding the version inside `effectId` prevents version rewriting after eviction. The authority-wide watermark also blocks retargeting an evicted ID to another light with a lower watermark. Because device shadow versions are global, this rule conservatively rejects an out-of-order lower version even when it targets another light.

The ledger and watermarks are volatile and scoped to the current boot and authenticated binding. Ordinary reconnects, Stop/Start cycles, and token refreshes preserve them. Binding replacement or unbind clears them. They do not guarantee exactly-once execution across a reboot or authority change.

Production `UnifiedMqttService` holds its MQTT lock across epoch validation and native application, including legacy patches. Stop, disconnect, and credential changes share this boundary. Fragment assembly and queued work carry both client generation and connection epoch. Receipts use the SDK custom-event path, and the service discards queued old-epoch receipts. Once the SDK outbox accepts a publication, the firmware cannot recall it. The server must still verify the original authenticated connection binding.

## Validation boundary

`tests/light_service` compiles real `LightService` and `board_device_adapter.cc`. Only Board Manager, LED, and button SDK APIs use host fakes. Its 23 cases test RGB scaling, logical ranges, local setter semantics, invalid patches, pixel and refresh failures, recovery, missing handles, atomic snapshots, and concurrent toggles.

`tests/mqtt_volume_service` also compiles the real light service and adapter. Its 20 light cases cover fragmented routing, stale desired values, malformed metadata, shadow reports, 70 writes, eviction and retargeting, failure replay, Stop, connection epochs, token refresh, and binding replacement. The 21 volume cases run in the same target while unrelated device services use fakes.

The `rodakos_mqtt_light_fixture` CLI outputs production result publications and raw shadow report payloads for cross-repository checks. See its [host fixture workflow](../../tests/mqtt_volume_service/README.md) and the [native driver test workflow](../../tests/light_service/README.md). These host tests execute no hardware, serial, or NVS operations. Release and hardware acceptance remain separate gates.
