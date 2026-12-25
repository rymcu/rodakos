# Rodak AIoT v1 Cross-Repository Contract

> [简体中文](../rodak-aiot-contract-v1.md)
>
> Contract: `rodak-aiot/v1`
> Canonical server: Rodak
> Firmware implementation: RodakOS `components/rodakos_cloud/phone_os/` and `components/rodakos_core/phone_os/`
> Machine-readable form: [`contracts/rodak-aiot/v1/`](../../contracts/rodak-aiot/v1/README.md)
> Source of truth: the Rodak server behavior. When this document and the server disagree, update this document.

This document is the normative contract for device identity, owner binding, credentials, unified MQTT, shadow state, and OTA coordination. The keywords MUST, MUST NOT, SHOULD, and MAY follow RFC 2119. Text marked *Informative* describes the current implementation and places no requirement on the peer.

The realtime voice wire contract lives in [Rodak realtime voice v1](rodak-realtime-voice-contract-v1.md). XiaoZhi compatibility sits outside this contract, and Rodak includes no XiaoZhi adapter.

## 0. Reading guide

| Reader role | Read | Follow-up reference |
| --- | --- | --- |
| Implementing or changing the Rodak server side | §2, §4, §5, §7, §8, §9, §12 | [Command semantics](mqtt-command-semantics.md) |
| Building a device or simulator | §2–§9 | [Command semantics](mqtt-command-semantics.md), [Implementation notes](aiot-implementation-notes.md) |
| Maintaining RodakOS firmware | All sections | [Implementation notes](aiot-implementation-notes.md) |
| Checking a wire payload | §14 | `contracts/rodak-aiot/v1/schemas/` |

Documentation splits across three layers:

| Document | Content |
| --- | --- |
| This contract | Wire payloads and rules that each side MUST send and accept. |
| [MQTT command semantics](mqtt-command-semantics.md) | Replay ledger, exact stream Stop, stream leases, and result queue limits. |
| [AIoT implementation notes](aiot-implementation-notes.md) | Firmware internals: volume, light, and voice-identity evidence, codec overlay, and host test scope. |

## 1. Overview and terms

```mermaid
flowchart LR
  subgraph Device[RodakOS device]
    DCC[DeviceCloudConfigService]
    UMS[UnifiedMqttService]
    OTA[OtaUpdateService]
  end
  subgraph Rodak[Rodak server]
    HTTP[HTTP API /api/v1/aiot]
    MQ[MQTT broker]
    DESK[Desktop owner UI]
  end
  DCC -- bootstrap, binding, token --> HTTP
  DESK -- owner confirms pairing code (desktop IPC) --> Rodak
  UMS <-- telemetry, shadow, commands --> MQ
  OTA -- manifest, ticket, result --> HTTP
  MQ -- ota/notify --> OTA
```

| Term | Meaning |
| --- | --- |
| Device key | Stable device identity. Default: lowercase WiFi STA MAC, `aa:bb:cc:dd:ee:ff`. |
| Device secret | RodakOS generates 32 random bytes as 64 lowercase hex characters and sends them as `deviceSecret` and `credentialSecret`. Rodak stores only the hash. Pairing accepts any non-empty trimmed string, while token refresh caps it at 512 characters without control characters. |
| Request ID | 32 lowercase hex characters issued by Rodak. |
| Request token | 32 random bytes encoded as base64url (43 characters). Bearer token for binding status polls and `/trust` (rotated once during trust setup). |
| Access token | HS256 JWT with header `{"alg":"HS256"}`, claims `tv` and `exp`, plus a compact subset of `did`, `dk`, `pk` (§4.4). Used as MQTT password and HTTP or WebSocket Bearer token. |
| Envelope | Rodak HTTP response wrapper `{"code","message","data"}` (§4.1). |
| Legacy mode | No installed server trust pin. Plain HTTP and MQTT are permitted. |
| Pin mode | Installed server trust anchor and fixed TLS name `rodak-<16 hex>.local` via USB or LAN trust setup. See [trusted server discovery](trusted-server-discovery.md) and [LAN onboarding](lan-onboarding-design.md). |
| Authority | One server identity (origin plus trust) that issued the active credentials. Replacing it clears device-side command state. |
| Board Manager | Espressif board abstraction layer. Its underscored board name (for example `rymcu_bigsmart` or `rymcu_esp32c3_devkitm_1`) is distinct from the hyphenated cloud `productKey`. |

## 2. Onboarding sequence

```mermaid
sequenceDiagram
  autonumber
  participant D as RodakOS
  participant S as Rodak HTTP
  participant O as Owner (Rodak desktop)
  participant B as Rodak MQTT
  D->>S: GET /bootstrap
  S-->>D: module, protocol, productKey, mqttPort, realtimeVoice
  Note over D: generate + persist device secret (if absent)
  D->>S: POST /binding/request (identity, secret)
  S-->>D: requestId, requestToken, 8-digit pairingCode, expiresAt (+10 min), pollIntervalSeconds=2
  D->>D: show pairingCode on screen
  loop every pollIntervalSeconds
    D->>S: GET /binding/requests/{id}/status (Bearer requestToken)
    S-->>D: status=pending
  end
  O->>O: owner enters pairingCode in Rodak desktop (IPC, not HTTP)
  D->>S: GET /binding/requests/{id}/status
  S-->>D: status=confirmed + token response (accessToken, unifiedMqtt, mqttConnectInfo, realtimeVoice)
  Note over D: pending marker -> commit token + MQTT + voice as one snapshot
  D->>B: CONNECT (username=deviceKey, password=accessToken)
  D->>B: SUBSCRIBE shadow/desired, ota/notify, commands/+, pc_status
  D->>B: PUBLISH telemetry, shadow/report
```

A bound device with an expired token skips steps 3–9 and calls `POST /auth/token` (§4.4).

LAN trust setup (HTTPS listener, no USB cable) replaces the server-generated pairing code with an SRP6a exchange. `binding/request` sends `trustSetup`, status moves from `pending` to `awaiting-device`, and the device posts its proof to `binding/requests/{id}/trust`. The sealed reply delivers the server trust anchor and a rotated request token, after which the confirmed poll proceeds as above. See [LAN onboarding](lan-onboarding-design.md).

## 3. Identity

| Field | Value |
| --- | --- |
| `protocol` | `rodak-aiot` |
| `protocolVersion` | `1` |
| `productKey` | Registered RodakOS product key matching `^[a-z0-9]+(-[a-z0-9]+)+$` (at most 64 characters). Built-in prototype keys: `rymcu-bigsmart`, `rymcu-esp32-devkitc`, `rymcu-esp32c3-devkitm-1`, `rymcu-esp32s3-devkitc-1`, plus custom registered keys matching the same pattern. |
| Board discriminator | Board Manager name in `board.type` (for example `rymcu_bigsmart`, `rymcu_esp32_devkitc`, `rymcu_esp32c3_devkitm_1`, `rymcu_esp32s3_devkitc_1`). Rodak also reads `board.board_manager_type` and `board.name`. |
| `application.name` | `rodakos` |

- RodakOS MUST reject a bootstrap response whose `module` is present and not `aiot`, whose `protocol` is present and not `rodak-aiot`, or whose `protocolVersion` is present and not `1`.
- RodakOS MUST also reject a bootstrap response whose `productKey` is present and differs from the build's compiled product key (or is missing from `productKeys`).
- RodakOS MUST NOT read legacy XiaoZhi bootstrap fields, WebSocket credentials, or legacy NVS namespaces.

## 4. HTTP API

All paths resolve relative to the configured server origin, which the device derives from the provisioned bootstrap URL.

Operations used by RodakOS:

| Method and path | Auth | Request | Success `data` |
| --- | --- | --- | --- |
| `GET /api/v1/aiot/devices/bootstrap` | none | optional `?productKey=<key>` | [bootstrap](../../contracts/rodak-aiot/v1/schemas/bootstrap.schema.json) |
| `POST /api/v1/aiot/devices/binding/request` | none | [binding-request](../../contracts/rodak-aiot/v1/schemas/binding-request.schema.json) | [binding-request-created](../../contracts/rodak-aiot/v1/schemas/binding-request-created.schema.json) |
| `GET /api/v1/aiot/devices/binding/requests/{requestId}/status` | Bearer request token | – | [binding-status](../../contracts/rodak-aiot/v1/schemas/binding-status.schema.json) |
| `POST /api/v1/aiot/devices/binding/requests/{requestId}/trust` | Bearer request token, HTTPS only | SRP proof | `{status: confirmed, sealed}` or `{status: revoked}` |
| `POST /api/v1/aiot/devices/auth/token` | none (secret in body) | [token-refresh-request](../../contracts/rodak-aiot/v1/schemas/token-refresh-request.schema.json) | [token-response](../../contracts/rodak-aiot/v1/schemas/token-response.schema.json) |
| `POST /api/v1/aiot/devices/binding/unbind` | Bearer access token | ignored | [unbind-response](../../contracts/rodak-aiot/v1/schemas/unbind-response.schema.json) |
| OTA operations | Bearer access token | §12 | §12 |

`GET /api/v1/aiot/devices/bootstrap` accepts an optional `?productKey=<key>` query parameter. When `productKey` is omitted (BigSmart default, preserving `/api/v1/aiot/devices/bootstrap`), Rodak selects `rymcu-bigsmart` and lists all registered keys in `data.productKeys`. Other RodakOS builds pass `?productKey=<key>` (for example `?productKey=rymcu-esp32c3-devkitm-1`). Rodak checks `<key>` against its registered product keys and returns it in `data.productKey` (which MUST appear in `data.productKeys`), or returns business `400` or `404` when malformed or unregistered.

Rodak also exposes HTTP fallback routes (authenticated with the access token) that RodakOS does not call: `POST /heartbeat`, `POST /telemetry`, `POST /shadow/report`, `GET /shadow/desired`, `GET /commands/pull`, `POST /commands/{commandNo}/ack`, and `POST /api/v1/ota/tasks/{taskNo}/progress`. Appearance uses dedicated routes under `/api/v1/aiot/appearance/` (see [appearance customization](appearance-customization.md)). All device routes except Appearance are defined in [`openapi.yaml`](../../contracts/rodak-aiot/v1/openapi.yaml).

Rodak keeps `POST /devices/register` and `/devices/activate` solely as legacy migration endpoints (returning business `403` for `rymcu-bigsmart`). They are outside this contract, and devices MUST NOT call them.

### 4.1 Response envelope

```json
{"code": 200, "message": "获取配对状态成功", "data": { }}
{"code": 401, "message": "配对申请令牌无效", "data": null}
```

| Case | HTTP status | Envelope `code` | `data` |
| --- | --- | --- | --- |
| Success | 200 | 200 | route result |
| Business error (every route except Appearance) | **200** | 400, 401, 403, 404, 409, 410, 413, 429, 500, 503 | `null` |
| Appearance route error (`/api/v1/aiot/appearance/*`) | matches `code` | 400–503 | `null` (an invalid artifact `Range` returns HTTP 416 with an empty body) |
| Access-token pre-handler rejected (missing, invalid, revoked) | **401** | 401 | `null` |

- Clients MUST check HTTP status first and envelope `code` second. In this contract, "401" refers to either layer.
- *Informative:* RodakOS also accepts a flat response object without an envelope as `data`. Rodak always wraps responses in the envelope.

### 4.2 Binding request

The device MUST generate and persist its device secret before sending this request.

```json
{
  "protocol": "rodak-aiot",
  "protocolVersion": 1,
  "productKey": "rymcu-bigsmart",
  "deviceKey": "aa:bb:cc:dd:ee:ff",
  "deviceSecret": "<64 hex characters>",
  "credentialSecret": "<same secret>",
  "clientId": "<persistent client UUID>",
  "application": {"name": "rodakos", "version": "<firmware>"},
  "board": {"type": "rymcu_bigsmart", "productKey": "rymcu-bigsmart"}
}
```

Field precedence read by Rodak:

| Value | Precedence (first non-null field wins) | Rule |
| --- | --- | --- |
| Device key | `deviceKey`, `deviceCode` | Trimmed, 1–128 UTF-16 code units, no C0 control or DEL. Keep plain short ASCII for MQTT (§4.4). |
| Product key | `productKey`, `credentialKey` | Registered RodakOS product key matching `^[a-z0-9]+(-[a-z0-9]+)+$` (max 64 chars, including built-in prototype keys `rymcu-bigsmart`, `rymcu-esp32-devkitc`, `rymcu-esp32c3-devkitm-1`, `rymcu-esp32s3-devkitc-1`). |
| Secret | `deviceSecret`, `credentialSecret`, `secret` | Manual pairing requires a non-empty trimmed selected secret (unbounded here). Trust setup requires an empty selected secret (`deviceSecret ?? credentialSecret`) and an absent `secret` key, rejecting whitespace-only strings. |
| `trustSetup` | `{version: 1, srpSalt, srpB, seenSpki}` | Accepted on the HTTPS listener only. |

"First" means the first key present and not `null`. Rodak coerces it to a string and trims it, so a blank `deviceKey` shadows a populated `deviceCode`. If both the canonical key and its alias are present with unequal values, Rodak returns `400` (enforced on device key and product key, whereas secret uses first-present selection).

Rodak sets `protocol` server-side. At confirmation, it also reads `product_key`, `application`, `board`, `deviceName`, `firmwareVersion`, and `hardwareVersion` to populate the device record. RodakOS sends all of them.

Error codes: `400` on invalid input or alias mismatch. `413` if the stored request record (body minus secrets and `trustSetup`, plus the manual-pairing secret hash) exceeds 64 KiB. `429` if 256 unexpired requests exist, the device already has 3 pending requests, or the requester exceeds 20 requests in its 60-second fixed window. `503` when the pairing service is unavailable.

Created response shapes:

| Variant | Fields |
| --- | --- |
| Manual | `requestId`, `requestToken`, `pairingCode` (8 digits), `expiresAt` (ISO timestamp with ms, +10 min), `status: pending`, `pollIntervalSeconds: 2` |
| Trust setup | `requestId`, `requestToken`, `trustSetup: {required: true}`, `expiresAt` (ISO timestamp, +5 min), `status: pending`, `pollIntervalSeconds: 1` |

The device MUST persist `requestId`, `requestToken`, `pairingCode`, and `expiresAt` before displaying the pairing code.

### 4.3 Binding status

The device polls with `Authorization: Bearer <requestToken>`. Every status response carries `requestId`, `deviceKey`, `productKey`, `status`, `requestedAt`, and `expiresAt`, plus `deviceId`, `deviceName`, `confirmedAt`, and `trustSetup` when available.

| `status` | Meaning | Extra fields |
| --- | --- | --- |
| `pending` | Waiting for owner confirmation | – |
| `awaiting-device` | Trust setup: owner entered the code and device must post its SRP proof | `trustSetup: {srpA, srpM1, serverBind}` (base64 of 384, 64, and 32 bytes) |
| `confirmed` | Bound | Full token response (§4.4) merged onto the status record (bare status record if `deviceId` is absent, or business `403` if the device is inactive or unbound) |
| `expired` | Past `expiresAt` while the record still exists (returned once before deletion, or `404` if already purged) | – |
| `revoked` | Cancelled by owner, 5 wrong pairing codes, trust-setup failure, or unbind | – |

- In a `confirmed` response carrying credentials, `expiresAt` is the **token** expiry in Unix seconds (a number) because the token fields overwrite the pairing timestamp. In all other cases it remains an ISO string.
- Business `401` indicates a missing or invalid request token. Business `404` indicates an unknown request or one already purged after `expired`.
- *Informative:* RodakOS normalizes status strings case-insensitively and maps `approved` to `confirmed` and `rejected` to `revoked`, though Rodak emits neither alias.

### 4.4 Token response and refresh

`POST /auth/token` issues a fresh access token to a bound device with no pending pairing request:

```json
{"protocol": "rodak-aiot", "productKey": "rymcu-bigsmart",
 "deviceKey": "aa:bb:cc:dd:ee:ff", "credentialSecret": "<64 hex characters>"}
```

Rodak selects the first non-blank string in order from `credentialKey` / `productKey`, `deviceCode` / `deviceKey`, and `credentialSecret` / `deviceSecret` / `secret` / `devicePassword`, ignoring `protocol`.

Every token response (from `/auth/token` or a `confirmed` status poll) contains:

| Field | Value |
| --- | --- |
| `deviceToken`, `token`, `accessToken` | Identical HS256 JWT string |
| `tokenType` | `Bearer` |
| `expiresIn`, `tokenTtlSeconds` | Lifetime in seconds (at least `1`) |
| `expiresAt`, `expires_at` | Expiry timestamp in Unix seconds |
| `deviceId`, `deviceKey`, `deviceCode` | Identity (`deviceCode` equals `deviceKey`) |
| `productKey`, `credentialKey` | Registered product key (`rymcu-bigsmart` by default, or board-specific key such as `rymcu-esp32c3-devkitm-1` on multi-product builds) |
| `activationStatus`, `activationRequired` | `1`, `false` |
| `unifiedMqtt` | §7.1 |
| `mqttConnectInfo` | camelCase mirror of `unifiedMqtt` without `keepalive`, plus `endpoint`, `sslEndpoint`, `wsEndpoint`, `clientId`, `subscribeTopics`, `publishTopics`, `vendorType: rodak-local`, `authMode: device-jwt` |
| `realtimeVoice` | §11 |
| `mqttHost`, `mqttPort` | Pin mode only: pinned TLS hostname and MQTTS port |

*Informative:* RodakOS reads the JWT from `deviceToken`, `accessToken`, `token`, or `mqttToken`, and clears any cached voice descriptor if `realtimeVoice` is omitted (Rodak always includes it).

Token refresh business errors (Rodak never returns `401` on `/auth/token`):

| Code | Cause |
| --- | --- |
| 400 | Missing, oversized, or control-character credential field |
| 403 | Product or secret mismatch, inactive device, or unpaired registered RodakOS device |
| 404 | Unknown device |

| Mode | Device action on `403` or `404` |
| --- | --- |
| Legacy | Clear token and MQTT settings and return to owner binding (§5). |
| Pin | Retain device identity, report `credentials rejected`, and do not start pairing automatically. |

Routine token refresh MUST NOT create a replacement binding silently.

The access token is an HS256 JWT (`{"alg":"HS256"}`) carrying `dk` (device key), `tv` (token version), and `exp`. It adds `did` (device ID) and `pk` (product key) whenever the encoded JWT fits within 255 characters. The MQTT broker verifies that `dk` matches the MQTT username.

### 4.5 Unbind

The device posts `Authorization: Bearer <accessToken>` (Rodak ignores the body and RodakOS sends `{}`):

```json
{"code": 200, "message": "设备已解除绑定", "data": {"deviceId": "6f1c2b9a-…", "status": "unbound"}}
```

A successful unbind deactivates the device and revokes the token immediately. Retrying with the old token after a dropped HTTP response therefore receives HTTP `401` rather than a second `200`.

## 5. Binding state machine

```mermaid
stateDiagram-v2
  [*] --> unbound
  unbound --> pending: POST binding/request OK
  pending --> pending: status = pending
  pending --> awaiting: status = awaiting-device (trust setup)
  awaiting --> pending: POST /trust, sealed reply
  pending --> bound: status = confirmed (credentials committed)
  pending --> unbound: status = expired | revoked
  pending --> unbound: code 401 | 404 on status poll
  bound --> bound: auth/token OK
  bound --> unbound: auth/token 403 | 404 (legacy mode only)
  bound --> unbinding: user requests unbind
  unbinding --> unbound: data.status = unbound + local cleanup
  unbinding --> unbinding: request or cleanup failed (retry)
```

| From | Event | To | Device action |
| --- | --- | --- | --- |
| `pending` | `pending` | `pending` | Keep MQTT and voice disabled. |
| `pending` | `confirmed` | `bound` | Commit token, MQTT, and voice atomically as one snapshot (§6.1). |
| `pending` | `expired` or `revoked` | `unbound` | Clear saved request and require explicit user action to start new pairing. |
| `pending` | status poll `401` or `404` | `unbound` | Clear saved request. |
| `pending` | `awaiting-device` | trust setup | Handled solely by `LanOnboardingService` (main pairing path fails closed). |
| `pending` | unknown value | `pending` | Fail closed and keep Device Cloud disabled. |
| `pending` | missing required fields or credentials | `pending` | Reject response and leave live configuration untouched. |
| `bound` | unbind confirmed | `unbound` | Clear token, request, MQTT, and voice while keeping WiFi and bootstrap URL. |

*Informative:* RodakOS also clears a saved request on business `410` (emitted by Rodak only from `/trust`).

Unbind requires server confirmation. If either the HTTP call or local NVS cleanup fails, firmware stays in `unbinding` and retries. Firmware MUST NOT report unbind complete until both steps succeed.

## 6. Credentials and transport modes

### 6.1 Transaction rules

- Firmware MUST commit AIoT identity, access token, realtime voice descriptor, and unified MQTT settings as one atomic transaction.
- Firmware MUST persist a pending marker before writing candidate values. If a reset leaves the marker set, the next boot MUST ignore the candidate and retry or clean up based on binding state.
- Any failed commit MUST restore the prior complete snapshot.
- Passwords, access tokens, request tokens, and device secrets MUST NOT appear in routine logs, serial responses, or shadow payloads.

### 6.2 Legacy mode and pin mode

| Aspect | Legacy mode | Pin mode |
| --- | --- | --- |
| Trust source | Public CA bundle or plaintext transport | Server certificate and TLS name `rodak-<16 hex>.local` installed over USB or LAN trust setup |
| HTTP | `http` or `https` | `https` on the pinned origin only |
| MQTT | Rodak omits `transport` | Rodak sets `transport: mqtts`, and RodakOS requires MQTTS with broker host equal to pinned TLS name |
| `http_base_url` | Any origin (defaults to bootstrap origin) | MUST match the active pinned HTTPS origin |
| Realtime voice | `ws://` (or `wss://` behind a trusted HTTPS proxy) | `wss://` on the pinned origin |
| Redirects and public-CA fallback | Allowed by HTTP client | Disabled |
| OTA and Appearance downloads | Configured origin | Same pinned certificate and TLS name |
| Token refresh rejected | Return to owner binding | Retain identity and report error |
| Provisioning URL change | Clear AIoT, MQTT, and voice before next bootstrap | Stage candidate endpoint and certificate, promoting only after authenticated verification |

Serial provisioning writes only WiFi credentials, bootstrap URL, and an optional server trust anchor—never MQTT or voice credentials. See [serial provisioning](serial-provisioning.md) and [QR provisioning](qr-provisioning.md).

## 7. Unified MQTT

### 7.1 `unifiedMqtt` descriptor

The MQTT payload version (`protocol_version: 2`) versions the MQTT descriptor independently of the `rodak-aiot` protocol version `1`.

```json
{
  "protocol_version": 2,
  "broker_address": "rodak.local",
  "broker_port": 1883,
  "username": "aa:bb:cc:dd:ee:ff",
  "password": "<access token>",
  "keepalive": 240,
  "device_key": "aa:bb:cc:dd:ee:ff",
  "http_base_url": "http://rodak.local:8080",
  "http_bearer_token": "<access token>",
  "home_enabled": 0,
  "topics": {
    "telemetry": "devices/aa:bb:cc:dd:ee:ff/telemetry",
    "shadow_report": "devices/aa:bb:cc:dd:ee:ff/shadow/report",
    "shadow_desired": "devices/aa:bb:cc:dd:ee:ff/shadow/desired",
    "ota_notify": "devices/aa:bb:cc:dd:ee:ff/ota/notify",
    "ota_progress": "devices/aa:bb:cc:dd:ee:ff/ota/progress",
    "commands": "devices/aa:bb:cc:dd:ee:ff/commands/+",
    "pc_status": "devices/aa:bb:cc:dd:ee:ff/pc_status",
    "home_prefix": "rymcu/home/v1"
  }
}
```

Rodak always emits every field above:

- `username` equals `device_key`, and `password` and `http_bearer_token` both equal the access token.
- `keepalive` is `240` and `protocol_version` is `2`.
- `home_enabled` is integer `0` or `1` (*Informative:* RodakOS ignores JSON booleans here).
- `home_prefix` is the shared Home broker prefix (default `rymcu/home/v1`), permitted by broker ACLs (*Informative:* RodakOS v1 persists it without subscribing).
- Pin mode adds `"transport": "mqtts"`, while legacy mode omits `transport`.

*Informative:* Fallback defaults applied by RodakOS when optional fields are omitted by third-party servers:

| Field | Default |
| --- | --- |
| `broker_address` | Bootstrap origin host (legacy mode only) |
| `broker_port` | Bootstrap `mqttPort`, else `1883` |
| `username` | `device_key` |
| `password` | Access token |
| `device_key` | WiFi STA MAC device key |
| `http_base_url` | Bootstrap origin |
| `keepalive` | `240` |
| `protocol_version` | `2` |
| Device topics (except `home_prefix`) | `devices/{deviceKey}/...` (§7.3) |

### 7.2 Accepted aliases

*Informative.* Rodak emits canonical field names. During the v1 compatibility window, RodakOS also accepts the first matching alias in table order:

| Canonical | Also accepted |
| --- | --- |
| `unifiedMqtt` (token response) | `unified_mqtt`, `mqttConnectInfo`, `mqtt_connect_info`, `mqtt`, else bootstrap root |
| `broker_address` | `brokerAddress`, `host`, `address`, `broker.address`, `broker.host`, `broker.brokerAddress`, bootstrap `mqttHost` / `mqtt_host` |
| `broker_port` | `brokerPort`, `port`, `broker.port`, `broker.brokerPort`, bootstrap `mqttPort` / `mqtt_port` |
| `protocol_version` | `protocolVersion` |
| `password` | `httpBearerToken`, `http_bearer_token` |
| `device_key` | `deviceKey` |
| `http_base_url` | `httpBaseUrl`, `baseUrl` |
| `home_enabled` | `homeEnabled` |
| `topics.shadow_report`, etc. | camelCase counterparts (`shadowReport`, `otaNotify`, `pcStatus`, `homePrefix`) |
| `requestId`, `requestToken`, `pairingCode`, `expiresAt` | snake_case counterparts |
| `realtimeVoice` | `realtime_voice` |

### 7.3 Topics

| Topic | Direction | QoS | Retain | Payload |
| --- | --- | --- | --- | --- |
| `devices/{k}/telemetry` | device → server | 0 | no | [telemetry](../../contracts/rodak-aiot/v1/schemas/telemetry.schema.json) |
| `devices/{k}/shadow/report` | device → server | 0 | no | [shadow-report](../../contracts/rodak-aiot/v1/schemas/shadow-report.schema.json) |
| `devices/{k}/ota/progress` | device → server | 0 (1 for `stepCode: staged` on RodakOS) | no | [ota-progress](../../contracts/rodak-aiot/v1/schemas/ota-progress.schema.json) |
| `devices/{k}/effects/receipt` | device → server | 0 | no | [effect-receipt](../../contracts/rodak-aiot/v1/schemas/effect-receipt.schema.json) |
| `devices/{k}/commands/{commandNo}/ack` | device → server | 0 | no | [command-ack](../../contracts/rodak-aiot/v1/schemas/command-ack.schema.json) |
| `devices/{k}/shadow/desired` | server → device | 0 | no | [shadow-desired](../../contracts/rodak-aiot/v1/schemas/shadow-desired.schema.json) |
| `devices/{k}/ota/notify` | server → device | 0 | no | [ota-notify](../../contracts/rodak-aiot/v1/schemas/ota-notify.schema.json) |
| `devices/{k}/commands/{commandNo}` | server → device | 0 (device subscribes `commands/+`) | no | [command-request](../../contracts/rodak-aiot/v1/schemas/command-request.schema.json) |
| `devices/{k}/pc_status` | server → device | – | – | Reserved compatibility topic with no built-in producer |
| `devices/{k}/inbox/changed` | server → device | 0 | no | [inbox-changed](../../contracts/rodak-aiot/v1/schemas/inbox-changed.schema.json) (draft, §7.6) |

- Broker ACLs authorize these exact per-device topics plus `home_prefix` descendants without enforcing QoS or retain. Since Rodak 1.1.1, subscribe ACLs allow `inbox/changed` (§7.6) for the device's own key and reject foreign keys with SUBACK `128`.
- `effects/receipt` uses the fixed path `devices/{k}/effects/receipt`. Although omitted from `topics` and `mqttConnectInfo.publishTopics`, the broker ACL allows it.
- Subscribing triggers immediate server delivery: `shadow/desired` sends the current desired snapshot, `commands/+` replays pending commands, and `ota/notify` pushes the latest active signed task, eliminating reconnect polling.
- Firmware connects once WiFi obtains an IP address and immediately publishes telemetry and reported shadow.
- `pc_status` remains permitted for firmware compatibility without a built-in server producer, so silence on that topic is normal.
- *Informative:* Other authorized server components may publish custom payloads to `devices/{k}/` topics (excluding `shadow/desired`), so devices MUST validate every inbound payload strictly.

MQTT channel definitions live in [`asyncapi.yaml`](../../contracts/rodak-aiot/v1/asyncapi.yaml).

### 7.6 Message center (draft)

> Status: draft. Both RodakOS and Rodak implement this workflow (`unifiedMqtt.topics.inbox_changed`, broker ACLs, and the HTTPS snapshot and action endpoints). Firmware also syncs over HTTPS on MQTT connect and at most every 15 minutes so a missed signal only delays refresh. The wire shape may still evolve.

The server stores household notices and todo reminders for each bound device independently of voice announcements. `voice.announce` (§8.4) is an ephemeral 30 s playback trigger that skips offline devices and never acts as an inbox record. Played audio never proves that a user read or heard the item.

Four identifiers isolate retries and stale UI views:

| Field | Meaning | Device action |
| --- | --- | --- |
| `noticeId` | One displayed notice record | Mark read |
| `todo.taskId` | Underlying todo item | Complete |
| `todo.occurrenceId` | Active reminder occurrence of that todo | Snooze 10, 30, or 60 minutes |
| announce sequence | One voice announce attempt (§8.4) | None (not an inbox record) |

Sync and action flow:

1. When records change, the server increments `inboxRevision` and publishes bodyless [`inbox/changed`](../../contracts/rodak-aiot/v1/schemas/inbox-changed.schema.json) (signals may drop, repeat, or carry `{}`).
2. Firmware calls `GET /api/v1/aiot/devices/inbox` on the pinned HTTPS origin with its access token to fetch an [inbox snapshot](../../contracts/rodak-aiot/v1/schemas/inbox-snapshot.schema.json). It fetches newest-first records plus total `unreadCount` on boot, rebind, unseen revision, or a 15-minute timer.
3. Firmware posts user actions to `POST /api/v1/aiot/devices/inbox/actions` using [inbox-action-request](../../contracts/rodak-aiot/v1/schemas/inbox-action-request.schema.json) and receives [inbox-action-result](../../contracts/rodak-aiot/v1/schemas/inbox-action-result.schema.json).

Rules:

- The server returns only household-visible records because the device lock screen is a swipe cover without a personal PIN.
- Firmware generates `opId`. The server caches outcomes per `(binding, opId)` for 7 days so a same-`opId` retry executes at most once. Reusing an `opId` for a different payload returns business `409`.
- `conflict` means the item changed elsewhere (such as desktop UI) and returns the latest `item` for display rather than a user-facing error, whereas `rejected` is terminal.
- The server computes snooze deadlines from its own clock against a single `occurrenceId` without shifting future recurrences.
- Unbinding clears the device view while preserving household records on the server.

*Informative:* RodakOS stores up to 40 records in RAM only (zero NVS writes). One worker serializes HTTPS requests while pausing during active voice, WebRTC, OTA, or Appearance transfers. Offline completion and snooze stay disabled, and unanswered actions show `"pending verification"` for same-`opId` retry. Completed todos remain visible for 24 hours. On 2026-11-27, BigSmart hardware testing verified sub-second `inbox/changed` sync plus idempotent `+10 min` snooze and completion actions.

## 8. Commands

### 8.1 Envelope

Commands arrive on `devices/{k}/commands/{commandNo}`. Rodak formats `commandNo` as a 32-hex UUIDv4 for ordinary commands, `rodak-video-start-<32 hex>` for stream Start, `rodak-video-<32 hex>` for stream Signal, and `rodak-video-stop-<32 hex>` for stream Stop. Payloads are JSON objects carrying `command` (or `type`) plus arguments (`ping` also accepts raw text or a JSON string). Managed stream commands include `_meta["rodak/videoSignal"]` (`schema: "rodak.videoSignal.v1"`, `dispatchId`), which RodakOS ignores.

The device publishes one reply on `devices/{k}/commands/{commandNo}/ack`:

```json
{"status": "ok", "result": {"pong": true, "firmware": "1.4.0"}}
{"status": "error", "errorCode": "unsupported_command"}
```

`ok` indicates command admission rather than asynchronous completion (§10).

### 8.2 Command list

| Command | Required fields | Success `result` | Reference |
| --- | --- | --- | --- |
| `ping` | – | `{pong: true, firmware}` | – |
| `voice.announce` | `announceSeq`, `priority` (`normal` or `urgent`, always sent by Rodak) | none | §8.4 |
| `camera.stream.start` / `display.stream.start` | Rodak sends `sessionId` (UUIDv4), `transport`, `width: 320`, `height: 240`, `fps: 5`, `expiresAt`, optional `clientId`, and `quality: 65` on display (RodakOS requires `sessionId`) | `{sessionId, transport: "webrtc-datachannel", startCommandNo}` | [Peer integration](esp-peer-integration.md) |
| `camera.stream.stop` / `display.stream.stop` | `sessionId`, `startCommandNo` (always sent by Rodak, optional on RodakOS for legacy callers) | `{sessionId, startCommandNo, stopOutcome}` | [Exact Stop](mqtt-command-semantics.md#exact-stream-stop-026) |
| `camera.stream.signal` / `display.stream.signal` | `sessionId`, `type` (`sdp` or `candidate`), base64 `data` | `{sessionId}` | [Peer integration](esp-peer-integration.md) |

All other command names return `unsupported_command`. Volume and light never use `commands/+` and update solely via desired shadow (§9.3).

Camera and display streams are mutually exclusive. Subsequent WebRTC signaling and state callbacks reuse the Start command's `/ack` topic under `result.cameraStream` or `result.displayStream` as sideband events without altering the settled Start outcome.

Rodak classifies ordinary ACKs in three steps:

1. Sideband: top-level `event: signal` or `state`, or a `cameraStream` / `camera_stream` / `displayStream` / `display_stream` object carrying `event: signal` or `state` or `type` in `sdp`, `offer`, `candidate`, `ice-candidate`.
2. Failure: `status: "error"` or `ok: false`, reading failure text from `errorMessage`, `message`, `errorCode`, or `error_code`.
3. Success: any other non-sideband payload, including plain text (stream Signal and Stop ACKs additionally require matching session fields, and the first terminal outcome is frozen).

### 8.3 Error codes

| `errorCode` | Cause |
| --- | --- |
| `unsupported_command` | Unknown command name or missing handler outcome. |
| `invalid_payload` | Malformed fields, duplicate JSON keys, embedded NUL bytes, or invalid `announceSeq`. |
| `missing_session_id` | Stream command missing `sessionId`. |
| `invalid_start_command_no` | Present `startCommandNo` is empty, non-string, or exceeds 128 bytes. |
| `invalid_signal` / `invalid_signal_encoding` | Invalid signal `type` or `data`, or malformed base64 in `data`. |
| `camera_stream_unavailable` / `display_stream_unavailable` | Stream service absent in this build (checked before session validation). |
| `camera_stream_busy` / `display_stream_busy` | Another stream session is active. |
| `camera_stream_start_failed` / `display_stream_start_failed` | Native stream start failed. |
| `camera_stream_not_found` / `display_stream_not_found` | Unknown session, wrong `startCommandNo`, wrong stream kind, or stale cleanup proof. |
| `camera_signal_rejected` / `display_signal_rejected` | Native WebRTC peer rejected the signal. |
| `stream_instance_capacity_exceeded` | Stream instance nonces exhausted. |
| `stream_lease_expired`, `command_scope_expired` | Connection epoch or authority changed before completion. |
| `voice_unavailable` | Build omits the voice announce handler. |
| `busy` | Announce rejected, actor queue full, or user in-flight limit reached (cached per `commandNo`, so retries require a fresh `commandNo`). |
| `command_timeout`, `command_abandoned` | Deferred user command timed out or was cancelled (cached as terminal failure for that `commandNo`). |
| `command_conflict` | Reused `commandNo` with different raw payload bytes. |
| `command_result_unavailable` | Reused `commandNo` whose reply body was evicted to a tombstone (original command may have run). |
| `command_limits_exceeded`, `command_hash_failed`, `command_capacity_exceeded` | Replay ledger admission error. |

### 8.4 `voice.announce`

```json
{"command": "voice.announce", "announceSeq": 17, "priority": "normal"}
```

Server rules:

- Rodak skips dispatch when the target device is inactive, offline, or already holds a pending or claimed announce.
- `announceSeq` increments from `1` per server process (*Informative:* RodakOS rejects values above `4294967295` with `invalid_payload`).
- Rodak holds the announce claim open for 30 seconds. Late claims receive `session.end` with `reason: "announce-expired"`, and stale announces never replay across reconnects or restarts.

Device rules:

- The MQTT payload carries no spoken text. Audio streams solely inside the authenticated voice WebSocket ([realtime voice §8](rodak-realtime-voice-contract-v1.md#8-server-initiated-announce)).
- Field validation precedes handler lookup so an invalid `announceSeq` returns `invalid_payload` even on voiceless builds (`voice_unavailable`).
- Only exact `"urgent"` is urgent. Any other value or omission defaults to `normal`.
- Active local music rejects `normal` announces with `busy`, whereas `urgent` pauses music and resumes it afterward.
- Idle voice queues the session immediately, while an active turn holds at most one deferred request (newest wins) or returns `busy`.
- Firmware emits one `{"status":"ok"}` ACK upon admission without sending a second ACK if the later WebSocket connection fails, and expires unclaimed local requests after 30 seconds (see [architecture](architecture.md)).

### 8.5 Replay summary

- Firmware caches the latest 64 `commandNo` entries per authority: identical bytes replay the stored terminal ACK (including `busy` and `command_timeout`), whereas modified bytes return `command_conflict`.
- Reboot, eviction, or authority change clears deduplication state.
- Servers MUST allocate a fresh `commandNo` for every new command or retry and a fresh Start `commandNo` per stream session.
- Full ledger and lease rules live in [MQTT command semantics](mqtt-command-semantics.md).

## 9. Shadow and telemetry

### 9.1 Telemetry

| Field | Type | Present when |
| --- | --- | --- |
| `firmware` | string | always |
| `wifi_rssi` | integer dBm | WiFi associated |
| `volume` | integer 0–100 | audio output present |
| `battery` | integer 0–100 | ADC read valid |
| `charging` | boolean | charging state valid |
| `free_heap`, `minimum_free_heap_size`, `uptime_ms` | integer | always |
| `ota_slot` | string | always |
| `sensors` | object | environmental sensor readings available |

`sensors` carries optional environmental data:

- `temperature_c`: finite number in `-40` to `125` (°C), included only after a valid read.
- `humidity_rh`: finite number in `0` to `100` (%RH), included only after a valid read.
- `temp_humidity`: optional `{status, model?, address?, temperature_c?, humidity_rh?}` with `status` in `"ok"`, `"offline"`, `"error"`, sensor `model` (such as `"aht20"` or `"sht3x"`), 7-bit I2C hex `address` (`"0x38"`, `"0x44"`, `"0x45"`), and readings matching top-level numbers when present.

Failed ADC or sensor reads MUST omit `battery`, `temperature_c`, and `humidity_rh` rather than emitting guessed values. *Informative:* Rodak accepts arbitrary telemetry objects, extracts `firmware` or `firmwareVersion`, and logs warnings for properties outside the Thing Model.

### 9.2 Reported shadow

| Field | Content |
| --- | --- |
| `firmware` | Running firmware version |
| `volume` | Accepted output configuration (0–100) |
| `light` | `{id, available, last_error, configurationRevision, application, enabled, brightness, color{r,g,b}}` |
| `battery`, `charging` | Same rules as §9.1 |
| `appearance` | Appearance state ([appearance customization](appearance-customization.md)) |
| `voice_identity` | §9.4 |
| `sensors` | Optional sensor state obeying §9.1 bounds and omitting numbers when `status` is `"offline"` or `"error"` |
| `capabilities` | Optional node profile `{profile, ota_mode, features}` (`"phone-os"` or `"headless-aiot"`, `"sd-recovery"` or `"direct-ab"`, unique feature names, omitted on BigSmart by default) |

Rodak stores the reported map, increments `shadowVersion`, and merges `voice_identity`. Because connect events and local changes also publish reported shadow, a reported snapshot alone never proves that a specific desired write ran (§10).

### 9.3 Desired shadow

Rodak publishes the full shadow envelope:

```json
{
  "deviceKey": "aa:bb:cc:dd:ee:ff",
  "shadowVersion": 42, "version": 42,
  "desired":  {"volume": 30},
  "reported": {"firmware": "1.4.0", "volume": 60},
  "state": {"desired": {"volume": 30}, "reported": {"firmware": "1.4.0", "volume": 60}},
  "_meta": {"rodak/shadowWrite": {"dispatchId": "a3bb189e-…"}}
}
```

- `shadowVersion` and `version` match, starting at `0` and incrementing on every stored report or desired write.
- Each MQTT desired frame carries either `_meta["rodak/shadowWrite"]` (sync) or `_meta["rodak/deviceEffect"]` (correlated effect), whereas HTTP `GET /shadow/desired` omits `_meta`.
- Rodak enforces JSON structure limits (64 KiB, depth 32, plain objects, no prototype keys) plus `voice_identity` schema checks.

Firmware reads desired fields from root `desired` or `state.desired`:

| Field | Rule | Reference |
| --- | --- | --- |
| `volume` | Integer clamped to 0–100 | [Volume effects](mqtt-volume-effects.md) |
| `light` | RGB light patch (missing `id` selects first discovered light) | [Light effects](mqtt-light-effects.md) |
| `appearance` | Signed appearance deployment | [Appearance customization](appearance-customization.md) |
| `voice_identity` | §9.4 | [Voice identity](voice-identity-wake-word.md) |

Correlated `_meta["rodak/deviceEffect"]` dispatches select one domain at a time:

| `schema` | `operation` | `requested` |
| --- | --- | --- |
| `rodak.mqtt-volume-effect.v1` | `volume.set` | `{volume}` |
| `rodak.mqtt-light-effect.v1` | `light.patch` | `{lightId, patch}` (`enabled`, `brightness`, `color{r,g,b}`) |

Each effect carries `effectId` (UUIDv4 for volume, `light:<shadowVersion>:<UUIDv4>` for light), 64-hex `parametersHash`, `dispatchId`, and `shadowVersion`. Firmware publishes the outcome on `effects/receipt` (at most 16 KiB) over the original authenticated MQTT connection. Each result carries either `receipt` (`physicalVerified: false`, `persistence: volatile`) or `errorCode` (`stale-shadow`, `effect-conflict`, `effect-capacity`, `invalid-request`, or `outcome-unknown`).

### 9.4 Voice identity

```json
{"voice_identity": {"name": "罗达克", "wakeWord": "你好达克", "wakeCommand": "ni hao da ke",
                    "mode": "persistent", "revision": 1}}
```

- `mode` is `persistent` (omits `expiresAtMs`, though RodakOS also accepts `0`) or `temporary` (requires a positive future Unix-ms safe integer `expiresAtMs`, reporting `expired` if republished past expiry).
- `revision` is a positive `uint32`. Trimmed non-empty `name` and `wakeWord` allow up to 32 UTF-8 bytes and `wakeCommand` up to 128 bytes without C0 control or DEL characters.
- Reported shadow adds `status` (`applied`, `expired`, `pending`, `pending_clock`, `rejected`, `recovery_failed`), `runtime`, `model`, `revisionWatermark`, `activeConfirmed`, and optional `error`.
- Revisions at or below `revisionWatermark` MUST NOT reactivate, same-revision content conflicts are rejected, and `voice_identity` never acts as a volume receipt.

## 10. Evidence levels

Each signal establishes only its own tier without implying higher tiers:

| Level | Signal | Establishes | Does not establish |
| --- | --- | --- | --- |
| L0 | Local MQTT publish returns | SDK queued the packet | Broker or device arrival |
| L1 | Command ACK `ok` | Device admitted the command | Asynchronous completion or physical output |
| L2 | Reported shadow value | Current accepted software configuration | Causal link to one desired write |
| L3 | Effect receipt (`effects/receipt`) | Correlated effect reached stated software stage | Physical speaker or LED output |
| L4 | Hardware measurement | Physical acoustic or optical output | – |

Firmware claims at most L3 (`physicalVerified: false`) for volume and light.

## 11. Realtime voice handoff

Rodak includes `realtimeVoice` in every bootstrap and token response conforming to [Rodak realtime voice v1](rodak-realtime-voice-contract-v1.md). It advertises `<ws|wss>://<origin>/api/v1/aiot/devices/realtime-voice`, Opus 16 kHz uplink / 24 kHz downlink, 60 ms frames, and 8192/65536 byte limits. It also lists seven capabilities, twelve base events, and three VAD strategies with preferred `hybrid-fallback`. RodakOS persists it transactionally with the AIoT token, authenticates WebSocket upgrades with `Authorization: Bearer <accessToken>`, and rejects legacy XiaoZhi WebSocket objects.

## 12. OTA

```mermaid
sequenceDiagram
  participant S as Rodak
  participant D as RodakOS
  participant R as Recovery app
  S->>D: MQTT ota/notify {protocolVersion, taskNo, packageCode, fromVersion?, toVersion}
  D->>S: GET /api/v1/ota/check
  S-->>D: {upgradeAvailable, taskNo, packageCode, fromVersion, toVersion}
  D->>S: POST /api/v1/ota/download-ticket {taskNo}
  S-->>D: {taskNo, ticketId (UUID), expiresInSeconds: 600}
  D->>S: GET /api/v1/ota/manifest/{taskNo}?ticketId=...
  D->>S: GET manifest.url, normally /api/v1/ota/artifacts/{taskNo}?ticketId=...
  D-->>S: ota/progress check, prepare, download (QoS 0), staged (QoS 1)
  D->>R: reboot into Recovery, write ota_0
  D->>S: POST /api/v1/ota/tasks/{taskNo}/result {success, detail}
  D-->>S: ota/progress success | failed | result_rejected
```

- Task IDs follow `ota_<epoch ms>_<8 hex>`, and all OTA HTTP calls use `http_base_url` with `Authorization: Bearer <accessToken>`.
- Rodak withholds `ota/notify` for any `manifestVersion: 2` task lacking an attached task signature.
- RodakOS requires `manifestVersion: 2`, matching `taskNo` and `version`, `packageCode`, `fileSize > 0`, 64-hex `sha256` `checksumValue`, `signatureType: rsa2048-sha256`, 512-hex `signatureValue`, and optional `signingKeyId`, `productKey`, and `targetSlot`, signed with RSA PKCS#1 v1.5 SHA-256 over:

```text
rodakos-ota-v2\n<productKey>\n<targetSlot>\nrsa2048-sha256\n<taskNo>\n<version>\n<fileSize>\n<checksumValue>\n
```

- `<productKey>` defaults to `rymcu-bigsmart`, and `<targetSlot>` is `"ota_0"` (16 MiB SD-staged factory Recovery layout) or `"ota_ab"` (4 MiB+ Direct A/B layout, see [modular AIoT design](modular-aiot-design.md)).
- Manifest business errors return `403` (bad or expired ticket), `404` (unowned task), or `409` (terminal or unsigned task).
- Artifact downloads return HTTP `200` or single-range RFC 9110 `206` (`416` on out-of-bounds range, or HTTP `403`/`404`/`409` JSON envelope on errors). Devices MUST NOT flash non-2xx bodies.
- On `ota_0` SD-Recovery boards, both main firmware and Recovery verify size, SHA-256, and RSA signature before flashing `ota_0`. On `ota_ab` Direct A/B boards, the running app verifies the RSA-2048 signature and passive slot size before `esp_ota_begin()` and checks byte count and SHA-256 before `esp_ota_end()` and `esp_ota_set_boot_partition()`.
- Progress reports never settle a task. Only `POST /tasks/{taskNo}/result` with boolean `success` records `succeeded` or `failed` (non-boolean returns business `400`).
- Error codes, A/B recovery journal rules, and rollback gates live in [MQTT and SD Recovery OTA](mqtt-ota-sd-recovery.md).

## 13. Ownership

| Concern | Firmware owner |
| --- | --- |
| Device identity and credential transactions | `DeviceCloudConfigService` |
| MQTT session, topics, shadow, commands, telemetry | `UnifiedMqttService` |
| OTA staging, journal, Recovery handoff, result | `OtaUpdateService` and factory Recovery image |
| Voice identity persistence and watermark | `VoiceWakeService` |
| Realtime voice WebSocket transport | `RodakRealtimeVoiceTransport` (`rodak-realtime-voice/v1`) |
| XiaoZhi compatibility | None (not a RodakOS wire or credential path) |

## 14. Machine-readable contract and verification

[`contracts/rodak-aiot/v1/`](../../contracts/rodak-aiot/v1/README.md) contains `openapi.yaml` (§4, §12), `asyncapi.yaml` (§7.3), `schemas/*.schema.json`, and `examples/valid/` plus `examples/invalid/` fixtures (including `ota-manifest.signed-v2.json` verified against test key `examples/ota-signing-public-key.pem`).

| Payload direction | Schema profile |
| --- | --- |
| Rodak → device (HTTP responses, desired, notify, commands) | Exact fields emitted by Rodak. |
| Device → Rodak (requests, telemetry, report, ACK, receipt, progress) | Exact fields emitted by RodakOS (prose notes where Rodak accepts wider legacy aliases). |

`python3 -I tools/check_aiot_contract.py` validates every schema, fixture, spec reference, and OTA signature. `tests/app_model/contract_fixture_test.cc` runs those fixtures through production firmware parsers.

Additional firmware verification suites:

- `tests/app_model/device_pairing_protocol_test.cc`, `tests/app_model/device_pairing_policy_test.cc`, `tests/app_model/mqtt_credential_refresh_policy_test.cc`, `tests/app_model/voice_identity_test.cc`, `tests/app_model/realtime_voice_contract_test.cc`, and `tests/mqtt_volume_service/`.
- `tests/voice_volume_service/` for `voice.announce` admission, deferral, and expiry.
- Wired hardware refresh via [serial provisioning](serial-provisioning.md) and Recovery-safe `flash_and_test.ps1`.

Test counts and build digests appear in [AIoT implementation notes](aiot-implementation-notes.md#verification-evidence).

## 15. Changelog

| Date | Change |
| --- | --- |
| 2026-12-08 | Added multi-product `productKey` / `credentialKey` pattern (`^[a-z0-9]+(-[a-z0-9]+)+$`, max 64 chars) and optional `?productKey=<key>` on `GET /bootstrap` (§3, §4), optional `sensors` and `capabilities` in telemetry and reported shadow (§9.1, §9.2), and parameterized `<productKey>` and `<targetSlot>` (`ota_0` or `ota_ab`) in `rodakos-ota-v2` signatures (§12). |
| 2026-11-30 | Updated §7.3 for Rodak 1.1.1 broker subscribe ACLs allowing own-key `inbox/changed` and rejecting foreign keys with SUBACK `128`. |
| 2026-11-27 | Added draft message center (§7.6) with `inbox/changed`, `GET /api/v1/aiot/devices/inbox`, and idempotent `POST /api/v1/aiot/devices/inbox/actions`. |
| 2026-11-20 | Aligned HTTP `200` business-error envelopes, binding states (`pending`/`awaiting-device`/`confirmed`/`expired`/`revoked`), Unix-second confirmed `expiresAt`, `/auth/token` `400`/`403`/`404` codes, `mqttConnectInfo`, integer `home_enabled`, `_meta` desired frames, `rodak/videoSignal`, RFC 9110 `Range`, `/trust`, and split out [command semantics](mqtt-command-semantics.md) and [implementation notes](aiot-implementation-notes.md). |
| 2026-11-05 | Declared reported `light` properties in the `rymcu-bigsmart` Thing Model. |
| 2026-10-26 | Retired built-in host `pc_status` sampling while keeping the topic open for future host collectors. |
| 2026-10-21 | Removed session-scoped voice MCP volume tools ([archive](../archive/2026-10-21-voice-volume-mcp.md)). |
| 2026-10-06 | Added exact stream Stop (026) with `startCommandNo` and `stopOutcome`. |
