# Rodak Identity and Wake Word

> Language: [简体中文](../voice-identity-wake-word.md) | **English**

The `voice_identity` desired and reported shadow fields belong to the [Rodak AIoT Contract v1](rodak-aiot-contract-v1.md). This document covers the local ESP-SR command graph, identity persistence, expiry rollback, and wake-word policy in `rodakos_modules/rodakos_voice/phone_os/` (`voice_identity.h`, `voice_identity.cc`, `voice_identity_record.cc`, `voice_wake_service.h`, `voice_wake_service.cc`, `voice_wake_settings.h`, and `voice_wake_settings.cc`).

Rodak shares one product identity across the desktop Agent Runtime and RodakOS firmware. The initial identity is `"罗达克"` (`Rodak`), and the default displayed wake phrase remains `"你好达克"` (`ni hao da ke`) until the device accepts a new identity configuration.

## ESP-SR Boundary

RodakOS loads `espressif/esp-sr` 2.2.2 with the Chinese `mn5q8_cn` MultiNet model. MultiNet is a speech command recognizer whose command graph updates at runtime through `esp_mn_commands_add()` and `esp_mn_commands_update()`. Adding `luo da ke` therefore requires no model retraining or image repacking. Chinese MultiNet5 commands take space-separated toneless pinyin syllables, so the display phrase `"罗达克"` and the recognizer command `luo da ke` live in separate fields.

Runtime pinyin updates support persistent and temporary user customization, but they do not guarantee wake recognition for arbitrary pronunciations. `rodak` is a short English-like token and must not be fed raw into the Chinese phoneme graph. Supporting an English `Rodak` wake word in production requires either an English MultiNet model or a dedicated WakeNet model trained for that pronunciation. Any custom WakeNet model must still pass multi-distance, multi-speaker, noise, microphone-array, and false-accept gates before becoming a supported product model.

Firmware keeps the recognition threshold as an explicit product-policy constant. The current baseline lowers the MultiNet threshold from `0.20` to `0.14` to improve far-field recall. This setting is a measured baseline rather than an accuracy guarantee, because a lower threshold can raise false wakes. [Wake Word Evaluation](voice-wake-evaluation.md) records the phrase comparison, model benchmark, and detection-window realignment data, including why `hai da ke` was rejected.

## Shadow Contract

Rodak writes the following patch into the device desired shadow:

```json
{
  "voice_identity": {
    "name": "Rodak",
    "wakeWord": "你好达克",
    "wakeCommand": "ni hao da ke",
    "mode": "persistent",
    "revision": 2
  }
}
```

Temporary identity requests require `mode: "temporary"` and an absolute Unix-millisecond `expiresAtMs`. Revisions are positive `uint32` integers, and `expiresAtMs` must be a positive JavaScript-safe integer. The parser caps `name` and display `wakeWord` at 32 UTF-8 bytes each, caps `wakeCommand` at 128 bytes, and rejects control characters before writing NVS or updating MultiNet.

`VoiceWakeService` serializes identity admission, revision checks, shadow reporting, and recovery. It stores the highest accepted request independently of the currently active identity. Expiry of a temporary identity can restore an older persistent identity without lowering `revisionWatermark`. Re-sending an already accepted revision with identical fields never reactivates an expired temporary identity, and re-sending an existing revision with altered fields is rejected.

The reported shadow object adds `revisionWatermark` and `activeConfirmed` alongside `status`, `runtime`, `model`, and optional `error`. Both `applied` and `expired` require verified runtime application and verified NVS storage. `rejected` may keep a verified fallback identity active. `pending`, `pending_clock`, and `recovery_failed` never assert a verified active identity, and the server must not inject an unverified candidate into its base system prompt. The MQTT worker publishes state transitions—including natural expiry—immediately instead of waiting for a new desired patch or broker reconnect.

## Persistence and Recovery

NVS namespace `voice_wake` stores one bounded schema-1 JSON record (up to 4,096 B) under key `identity`, bundling `persistent`, `active`, and `lastAccepted`, while `enabled` remains a separate key. Every write commits explicitly and re-reads through a fresh NVS handle. Storage errors split into `unchanged` versus `indeterminate`: any error after mutating a key is treated as `indeterminate` rather than assuming flash stayed intact. An `indeterminate` storage result stops identity-driven wake listening and freezes ordinary updates until service reconstruction completes a verified storage and runtime recovery.

Migration from legacy `p_*` and `a_*` keys runs only when `identity` is absent. It succeeds only when both legacy records are valid, or when both are absent for defaults. Read errors, type mismatches, partial keys, malformed JSON, and unknown schema versions never fall back silently to defaults. Once written, `identity` is authoritative, and the store neither updates nor deletes legacy keys. Downgrading to older firmware that reads only legacy keys sits outside this migration guarantee.

Bundling all three slots into one JSON record prevents mixed-field snapshots, though it does not by itself prove physical power-cut survival. Runtime command updates, NVS commits, and listener restarts fail independently. When a change fails, the service verifies previous runtime state, NVS contents, and listener health before reporting `rejected`. If rollback fails, the status remains `recovery_failed` and never reports `applied` or `expired`.

## Clock and Disabled Listener

Unix-millisecond expiry checks read one system-clock snapshot against the 2020 product validity floor. That floor catches uninitialized clocks rather than proving authenticated NTP time. Monotonic uptime tracks elapsed duration once a valid wall clock establishes remaining lifetime: a backward clock jump cannot extend a temporary identity, whereas a forward jump may expire it early. Expiry never resets `revisionWatermark`. After a reboot with an unsynchronized clock, the service cannot safely resume a stored temporary identity, so it loads the persistent fallback, reports `pending_clock`, and reconciles once valid time arrives.

Querying identity state while wake listening is disabled must never load MultiNet or open ADC capture. A stored update may remain `pending` and unverified until wake listening is enabled or explicitly applied. Expiry can update the stored record while disabled, but storage updates alone do not prove runtime model application, and shadow statuses never substitute for acoustic wake testing.

## Validation Gates

Every candidate wake phrase must pass hardware evaluation on BigSmart across:

- At least three speakers and at least three microphone distances.
- Quiet room, music playback, overlapping speech, fan/ambient noise, and reverberant room conditions.
- Idle false accepts per hour (FA/h).
- False rejects across repeated utterances at each distance.
- One full reboot, one temporary-identity expiry rollback, and one rejected-command rollback.
- A hardware button or UI manual-wake fallback for low-confidence acoustic environments.

Acceptance reports must publish measured recall and false-accept rates. Neither runtime MultiNet command updates nor custom WakeNet training runs may claim 100% guaranteed wake recognition.
