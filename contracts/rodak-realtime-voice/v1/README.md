# Rodak realtime voice v1 machine-readable contract

Machine-readable form of [Rodak realtime voice v1](../../../docs/en/rodak-realtime-voice-contract-v1.md). The prose document is normative. The Rodak server behavior is the source of truth.

| Path | Content |
| --- | --- |
| `schemas/<event>.schema.json` | One JSON Schema 2020-12 per control event, for example `session-open` or `output-start`. |
| `schemas/control-message.schema.json` | Union of the fourteen events, including draft `turn.accepted`, `turn.progress`, and `output.caption`. Rejects legacy XiaoZhi keys at any depth. |
| `schemas/rav1-frame.schema.json` | RAV1 binary frame. Fixtures store it as lowercase hex. |
| `examples/valid/`, `examples/invalid/` | Fixtures that each schema MUST accept or reject. |

The `realtimeVoice` descriptor that AIoT sends lives in [`../../rodak-aiot/v1/schemas/realtime-voice-descriptor.schema.json`](../../rodak-aiot/v1/schemas/realtime-voice-descriptor.schema.json).

## Profiles

| Direction | Events | Schema describes |
| --- | --- | --- |
| Device → server | `session.open`, `wake.detected`, `input.start`, `input.stop`, `playback.abort`, `vad`, `session.end` | Use `input.stop` to submit input and `session.end` to leave a realtime conversation. |
| Server → device | `session.ready`, `output.start`, `output.stop`, `session.end`, `error` | What Rodak emits and RodakOS accepts. |
| Server → device (draft) | `turn.accepted`, `turn.progress` | Contract §6.1. RodakOS implements both. Sent only after `session.open` sets `features.turn_accepted: 1` and `features.turn_progress: 1`. |
| Server → device (draft) | `output.caption` | Contract §6.2. RodakOS and Rodak implement it. Sent only after `session.open` sets `features.output_caption: 1`. |

Schemas cover one message at a time. Ordering rules stay in the prose: one `session.ready` per generation, increasing `playbackEpoch` and RAV1 sequence, and stale-generation drops (§2, §5, §6).

## Check

```sh
build/contract-venv/bin/python -I tools/check_aiot_contract.py
```

The checker checks both contracts. `tests/app_model/voice_contract_fixture_test.cc` runs server-event and RAV1 fixtures through the firmware parsers. It also compares device `session.open`, `wake.detected`, `input.start`, and `playback.abort` payloads with the fixtures.

## Change rule

When Rodak changes a voice wire shape, update the prose contract, schema, fixtures, and changelog (§10) in one commit.
