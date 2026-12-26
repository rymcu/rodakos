# Rodak machine-readable contracts

Machine-readable form of the Rodak and RodakOS wire contracts. Rodak maintains the authoritative copy and checks real server responses against it. This repository mirrors that copy byte for byte.

| Directory | Contract |
| --- | --- |
| `rodak-aiot/v1/` | [Rodak AIoT v1](../docs/en/rodak-aiot-contract-v1.md) |
| `rodak-realtime-voice/v1/` | [Rodak realtime voice v1](../docs/en/rodak-realtime-voice-contract-v1.md) |

In this repository, these files feed `tools/check_aiot_contract.py`. They also feed the host tests `tests/app_model/contract_fixture_test.cc` and `tests/app_model/voice_contract_fixture_test.cc`.

## Sync rule

- Make any wire change on the server side first, together with its schema and fixtures.
- Copy the changed files here unchanged with LF line endings. Run `python3 -I tools/check_aiot_contract.py` and the `tests/app_model/` host tests.
- Implement every `x-` extension keyword in both the server checker and `tools/check_aiot_contract.py`. Add a fixture that only the new rule rejects.
- Keep text in these files limited to wire behavior: fields, values, codes, topics, and timings. `tools/check_aiot_contract.py` rejects references to server source code.
