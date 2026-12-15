# Rodak Identity And Wake Word

The `voice_identity` desired/reported shadow fields belong to the
[Rodak AIoT v1 contract](rodak-aiot-contract-v1.md). This document covers the local ESP-SR command
graph, identity persistence, expiry, and wake-word policy in
`rodakos_modules/rodakos_voice/phone_os/` (`voice_identity.{h,cc}`, `voice_identity_record.cc`,
`voice_wake_service.{h,cc}`, `voice_wake_settings.{h,cc}`).

Rodak uses one product identity across the desktop Agent Runtime and RodakOS. The initial identity
is `罗达克（Rodak）`. The default displayed wake phrase stays `你好达克` until a device receives
another identity configuration.

## ESP-SR boundary

RodakOS currently loads `espressif/esp-sr` 2.2.2 and the Chinese `mn5q8_cn` MultiNet model.
MultiNet is a speech command recognizer. Its command graph can change at runtime with
`esp_mn_commands_add()` followed by `esp_mn_commands_update()`, so adding `luo da ke` does not
require retraining or repacking the model. Chinese MultiNet5 commands use pinyin units. A display
phrase such as `罗达克` and the recognizer command `luo da ke` are separate fields.

This path is useful for persistent and temporary user configurations, but it does not guarantee a
wake match. `rodak` is a short English-like phrase and should not be sent as-is to the Chinese
model. A product-grade `Rodak` wake word needs either an English MultiNet model or a dedicated
WakeNet model trained for that pronunciation. A custom WakeNet model still needs distance, speaker,
noise, microphone-array, and false-accept testing before it can be treated as a supported product
model.

The firmware keeps the threshold at a configurable product policy level. The current baseline moves
the MultiNet threshold from `0.20` to `0.14` to improve distant speech recall. This is a measured
starting point, not an accuracy guarantee: lowering the threshold can increase false wakes.
[Wake word evaluation](voice-wake-evaluation.md) records the phrase, model, and detection-window
measurements, including why `hai da ke` is not used.

## Shadow contract

Rodak writes this patch to the device desired shadow:

```json
{
  "voice_identity": {
    "name": "罗达克",
    "wakeWord": "罗达克",
    "wakeCommand": "luo da ke",
    "mode": "persistent",
    "revision": 2
  }
}
```

Temporary requests require `mode: "temporary"` and an absolute Unix-millisecond `expiresAtMs`.
Revisions are positive uint32 integers. Expiry is a positive JavaScript-safe integer. The parser
limits names and display wake words to 32 UTF-8 bytes each, and recognizer commands to 128 bytes.
It rejects control characters. These limits apply before persistence or MultiNet application.

The service serializes identity admission, revision checks, state publication, and recovery. It
retains the complete highest accepted request independently of the active identity. Expiry may
restore an older persistent identity without lowering that watermark. Repeating the same accepted
revision and content does not reactivate an expired temporary identity. The service rejects the
same revision with different content.

The reported object adds `revisionWatermark` and `activeConfirmed` alongside `status`, `runtime`,
`model`, and optional `error`. `applied` and `expired` require checked configuration and storage.
`rejected` can retain a successfully restored earlier identity. `pending`, `pending_clock`, and
`recovery_failed` do not assert an active checked identity. Rodak must not inject an unchecked
candidate into its Base System Prompt. The MQTT worker reports state changes, including expiry,
rather than waiting for another desired patch or reconnect.

## Persistence and recovery

The NVS namespace `voice_wake` stores one bounded schema-1 JSON value at `identity`, containing
`persistent`, `active`, and `lastAccepted`. `enabled` remains independent. A save explicitly
commits and rereads through a fresh handle. The store classifies errors as unchanged or
indeterminate. It never treats an error returned after writing a new item as proof that storage
stayed unchanged. An indeterminate result stops identity-driven wake listening and freezes ordinary
identity updates until an explicit service reconstruction and successful storage/runtime recovery.

Only an absent `identity` key allows migration from the old `p_*` / `a_*` fields. Migration
requires both complete, valid configurations, or both entirely absent for defaults. Read/type
errors, partial fields, malformed records, and unknown schemas do not fall back to defaults. The
new key is authoritative. The store neither updates nor deletes legacy keys. Downgrading to
firmware that only reads those legacy keys may restore stale settings and sits outside this
migration guarantee.

One complete record prevents mixed-field snapshots. It does not prove real power-cut recovery.
Runtime configuration, persistence, and listener restart have separate failure points. A failed
change reports rejection only after checking the previous runtime, storage, and listening state.
Failed recovery stays explicit and cannot report as `applied` or `expired`.

## Clock and disabled listener

Unix expiry uses one system-clock snapshot with the existing product validity floor of 2020. This
is a plausibility check, not independent proof of accurate network time. Uptime measures elapsed
duration only: after a trusted clock establishes the remaining lifetime, a backward wall-clock
adjustment cannot extend it. A forward adjustment may expire it sooner. Expiry does not reset the
accepted revision. After reboot, an unsynchronized clock cannot safely resume a stored temporary
identity. The service uses the persistent fallback while reporting `pending_clock`, then reconciles
when time is valid.

Reading state while wake listening stays off must not load the speech model or open microphone
input. A stored identity can stay `pending` and unchecked until explicit application or enabling
the runtime. Expiry can still update the stored record while off. That update alone is not runtime
application evidence. None of these statuses proves acoustic wake recognition.

## Validation gates

Each candidate wake phrase must pass evaluation on the target BigSmart hardware with:

- at least three speakers and at least three microphone distances.
- quiet room, music playback, speech overlap, fan/noise, and reverberant room samples.
- false accepts per hour while the device stays idle.
- false rejects across repeated utterances at each distance.
- one reboot, one temporary expiry, and one rejected command rollback.
- a physical or UI manual wake fallback when local wake confidence is insufficient.

The acceptance report must publish recall and false-accept measurements. Neither a MultiNet runtime
command update nor a custom WakeNet training run should be described as guaranteeing every wake.
