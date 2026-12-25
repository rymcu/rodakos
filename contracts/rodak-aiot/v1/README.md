# Rodak AIoT v1 machine-readable contract

Machine-readable form of [Rodak AIoT v1](../../../docs/en/rodak-aiot-contract-v1.md). The prose document is normative. These files encode its wire shapes so both repositories test against one source.

| Path | Content |
| --- | --- |
| `openapi.yaml` | OpenAPI 3.1: device HTTP operations (contract §4, §12). |
| `asyncapi.yaml` | AsyncAPI 3.0: MQTT channels, direction, QoS (contract §7.3). |
| `schemas/*.schema.json` | JSON Schema 2020-12, one per payload, canonical field names. |
| `examples/valid/` | Payloads that the schema MUST accept. |
| `examples/invalid/` | Payloads that the schema MUST reject. |

Each fixture uses the name `<schema-name>.<case>.json`. Each schema needs at least one valid and one invalid fixture.

## Scope

The Rodak server behavior is the source of truth. Each schema states its profile:

| Direction | Schema describes |
| --- | --- |
| Rodak → device | What Rodak emits, field for field. |
| Device → Rodak | What RodakOS emits. The description states where Rodak accepts more. |

- RodakOS also accepts older aliases (contract §7.2). Those aliases are not in the schemas.
- Schemas check payload structure. Live correlation (effect receipts, exact Stop, OTA task ownership) and state rules (§5, §6, §8.5) stay in the prose.
- Most valid fixtures share one device (`aa:bb:cc:dd:ee:ff`), one OTA task, and real Rodak ID formats.
- Each binding request ID covers one scenario (manual, trust setup, expired, or revoked).
- Standalone edge-case fixtures take their names from the rule they show, such as `binding-request.trimmed-key-at-128-units`.
- The access token is an HS256 JWT signed with a fixture-only key.
- `ota-manifest.signed-v2.json` carries a real RSA signature that checks cleanly against `examples/ota-signing-public-key.pem` (a test key that firmware never trusts).

## Extension keywords

Some Rodak rules do not fit plain JSON Schema. The schemas state them with `x-` keywords, and `tools/check_aiot_contract.py` enforces them. The checker enforces UTF-8 and UTF-16 length limits as JavaScript counts them. It also checks equal fields across the token response and both MQTT descriptors. Device topics must use the descriptor's own device key, and endpoint URLs must match host, port, and transport. Effect versions must match the frame version. The checker also enforces `??` secret selection, non-blank base64 signal text, calendar-valid timestamps, and forbidden keys at any depth. A generic JSON Schema library ignores these keywords, so always run the checker.

## Known limits

These limits are deliberate. They do not affect a normal integration path:

- The checker runs only on `schemas/` and `examples/`. It does not check OpenAPI bodies.
- Host names in `servers` (`rodak.local`, `rodak-a1b2c3d4e5f60718.local`) are examples. Rodak uses its advertise host or a local IPv4 address, plus a fingerprint-derived TLS name.
- The schema caps `announceSeq` at 2^53−1 (a JSON safe integer). Rodak's counter has no cap.
- Base64 checks accept non-canonical padding bits (for example `YR==`).
- Live correlation (effect receipt against a pending dispatch, exact Stop, OTA task ownership, and token state) needs server state and stays in the prose.

## Check

```sh
python3 -m venv build/contract-venv
build/contract-venv/bin/python -m pip install "jsonschema==4.23.0" "PyYAML==6.0.2" "cryptography==44.0.0"
build/contract-venv/bin/python -I tools/check_aiot_contract.py
```

`cryptography` is optional. Without it, the checker skips the OTA signature check.

The host test `tests/app_model/contract_fixture_test.cc` parses binding fixtures with production `ParseDevicePairingResponse`. It also parses `realtimeVoice` in bootstrap and token responses with `ParseRealtimeVoiceDescriptor`.

Rodak checks its real responses against these schemas and maintains the authoritative copy. See [contracts/README.md](../../README.md).

## Change rule

When Rodak changes a wire shape, update four items in one commit: the prose contract, the schema, valid and invalid fixtures, and the changelog (§15). Contributors edit the fixtures by hand after an initial one-time generation.
