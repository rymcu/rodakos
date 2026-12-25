# Smart App My Home Device Browsing and Control Design

> Language: [简体中文](../smart-home-design.md) | **English**

Status: proposed RFC, not yet implemented (tracked in [#84](https://github.com/rymcu/rodakos/issues/84)). This document defines the architecture, RAM and thread budgets, security gates, and staged qualification plan for browsing and controlling **My Home** devices from the RodakOS `Smart` app.

> Normative scope note: this RFC is a design proposal rather than a live wire contract. Current wire behavior follows [Rodak AIoT Contract v1](rodak-aiot-contract-v1.md). Once Phase 0 passes contract review, §7.7 (draft) and machine-readable JSON Schemas will land under `contracts/rodak-aiot/v1/`.

## Goals

Extend `Smart` (`rodakos_modules/rodakos_apps/apps/smart/`, default `IO10` double-press shortcut) beyond local RGB LED control without adding resident internal-SRAM task stacks. Firmware must keep zero vendor-specific third-party protocols and preserve the `internal_largest >= 8,192 B` Camera and Voice memory gate:

1. Display all visible household devices grouped by My Home rooms, covering both native Rodak AIoT hardware and server-bridged third-party ecosystems.
2. Inspect and control devices through **six server-normalized UI capability primitives** so adding new vendor integrations requires zero firmware updates.
3. Fall back cleanly to local hardware control when unprovisioned, unpinned (legacy HTTP), untrusted (`homeTrusted: false`), or offline, deduplicating the host board entry when enrolled.

## Non-Goals

- Running vendor-specific LAN or cloud protocols or storing third-party account tokens on ESP32-S3.
- Downloading dynamic scripts or binary plugins at runtime (see `AGENTS.md` Non-Goals).
- Performing third-party account QR logins, room management, or device pairing on the `320×240` screen.
- Triggering cross-device `voice.announce` broadcasts or WebRTC audio/video streams between BigSmart boards.
- Allowing cross-device household viewing or control over unpinned legacy `http://` connections.

## Current Baseline

| Area | Current implementation | Source and docs |
| --- | --- | --- |
| `SmartApp` | Binds local `LightService` only with a fixed `kMaxTiles = 4` grid and single-LED RGB controls | `rodakos_modules/rodakos_apps/apps/smart/smart_app.h`, `rodakos_modules/rodakos_apps/apps/smart/smart_app.cc`, `components/rodakos_core/phone_os/light_service.h` |
| Reserved cloud fields | Parses and persists `mqtt_home_enabled` and `mqtt_topic_home_prefix` (`rymcu/home/v1`), unused at runtime | `components/rodakos_cloud/phone_os/device_cloud_config.h`, `rodak-aiot-contract-v1.md` §7.1 |
| Inbox sync | `inbox/changed` dirty signal plus `inbox_sync` (`7 KiB` internal stack) fetching snapshots and posting `opId` actions | `components/rodakos_cloud/phone_os/inbox_service.h`, `components/rodakos_cloud/phone_os/inbox_service.cc`, `rodak-aiot-contract-v1.md` §7.6 |
| MQTT dispatch table | `MqttDispatchTable` caps `kMaxTopicRoutes = 2` and `kMaxConnectedHooks = 2` (`InboxService` uses 1 each) | `components/rodakos_cloud/phone_os/mqtt_dispatch_handler.h`, `main/main.cc` |
| Background busy gate | `ResourceArbiter` defines `kAppearanceUpdate` and `kInboxSync`, yielding to foreground streams, voice, and OTA | `components/rodakos_core/phone_os/resource_arbiter.h`, `components/rodakos_core/phone_os/busy_gate_policy.h` |
| Heap threshold | `CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL=512` places default allocations `<= 512 B` in internal SRAM, while LVGL prefers PSRAM | `rodakos_modules/rodakos_ui/phone_ui/lvgl_psram_alloc.c`, `TROUBLESHOOTING.md` |
| Remote input routing | `InputRouter` merges remote pointers into the main LVGL indev so widget callbacks cannot tell touch from remote clicks | `rodakos_modules/rodakos_ui/phone_os/input_router.cc`, `rodakos_modules/rodakos_ui/phone_os/phone_services.h` |
| Fonts and icons | `font_puhui_16_4.c` renders Chinese room/device names and `icons.json` generates Ionicons glyphs | `rodakos_modules/rodakos_fonts/icons.json`, `rodakos_modules/rodakos_ui/phone_ui/phone_fonts.cc` |

## Core Design Decisions

### 1. Transport and Trust Gate: Pinned HTTPS Plus `homeTrusted`

Household device lists expose room layouts and physical appliance controls, matching the trust bar in [Theme Store Design](theme-store-design.md):

- **Device admission check**: Remote My Home sync and `home_changed` subscriptions activate only when `!cloud.server_trust.empty() && !cloud.server_trust_error` holds. The device must also hold a valid `aiot_access_token` against a pinned HTTPS origin (`https://rodak-<16 hex>.local:<port>`). Legacy unpinned connections stay in local-only mode.
- **Server double check**: Device Cloud issues `home_enabled = 1` and `topics.home_changed` only to certificate-pinned devices with `homeTrusted` enabled. Every `/api/v1/aiot/devices/home*` request verifies credentials, pinned transport, and live `homeTrusted` status, returning HTTP `403` otherwise.
- **Legacy Inbox boundary**: `InboxService` legacy-HTTP convergence remains tracked separately outside this RFC.

### 2. Reserved MQTT Fields and Per-Device Dirty Signal

- **`unifiedMqtt.home_enabled` (`0` / `1`)**: Serves as a token-issuance hint. `0` suppresses polling, whereas `1` permits snapshot fetches subject to live HTTP `homeTrusted` checks.
- **`unifiedMqtt.topics.home_prefix` (`rymcu/home/v1`)**: Marked **Reserved**. Firmware must never subscribe or publish to `rymcu/home/v1/#` because a shared prefix cannot isolate untrusted devices.
- **`unifiedMqtt.topics.home_changed`**: Adds optional per-device topic `devices/{deviceKey}/home/changed`. Firmware subscribes via `MqttDispatchTable::SubscriptionTopic` only when explicitly advertised for its own `deviceKey`, preserving compatibility with older brokers.
- **Dispatch table expansion**: Expands `MqttDispatchTable` `kMaxTopicRoutes` and `kMaxConnectedHooks` from `2` to `4` inside `EXT_RAM_BSS_ATTR` `UnifiedMqttService` with zero internal-SRAM cost.

### 3. Two-Tier HTTP Split: Summary Snapshot Plus On-Demand Detail

Under `CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL=512`, parsing 64 devices with full capabilities (~40–60 KiB JSON) in one pass would allocate thousands of 40 B `cJSON` nodes in internal SRAM. Instead of mutating process-global `cJSON_InitHooks`, the API splits into two bounded tiers:

```mermaid
flowchart LR
  MQ["MQTT devices/{k}/home/changed"] --> W["Shared CloudSyncWorker (7 KiB internal stack)"]
  W -- "1. Summary list (<= 16 KiB)" --> LIST["GET /api/v1/aiot/devices/home"]
  W -- "2. On-demand detail (<= 4 KiB)" --> DET["GET /api/v1/aiot/devices/home/devices/{uid}"]
  W -- "3. Control action" --> ACT["POST /api/v1/aiot/devices/home/actions"]
  LIST --> SLAB["HomeDeviceModel (PSRAM Slab + 4-slot Detail LRU)"]
  DET --> SLAB
  ACT --> SLAB
  SLAB -- "Fixed-size stack POD copy (zero std::string)" --> UI["SmartApp (LVGL)"]
```

1. **Summary list `GET /api/v1/aiot/devices/home`** (`<= 16 KiB`, JSON depth `<= 6`): Returns `homeRevision`, `homeName`, `homeTrusted`, `truncated`, `rooms[]` (up to 16), and compact `devices[]` (up to 64). Each entry carries `uid`, `source`, `deviceKey`, `isSelf`, `name`, `roomId`, `category`, `online`, `accountState`, `revision`, server-formatted `summary`, and optional `primaryToggle` (`{id, value, writable}`).
2. **Single-device detail `GET /api/v1/aiot/devices/home/devices/{uid}?supportedKinds=...`** (`<= 4 KiB`, JSON depth `<= 8`): Fetched on detail-page open when the 4-slot detail LRU misses the latest `revision`, returning up to eight `capabilities[]` and marking unsupported kinds `writable: false`.
3. **Action submission `POST /api/v1/aiot/devices/home/actions`**: Sends `{opId, uid, capabilityId, kind, value}`. If downstream vendor execution exceeds ~2 s, the server returns `outcome: "accepted"` immediately and pushes `home/changed` on completion. Responses carry `{outcome, homeRevision, device}` so the device updates its LRU slot in place without an extra `GET`.

### 4. Six Capability Primitives and Idempotency Tiers

| Primitive `kind` | Typical target | `320×240` widget | Write and reconciliation rule |
| --- | --- | --- | --- |
| `toggle` | Power, outlet, child lock | `56×40` row switch or full-width detail card | Sends target boolean `true`/`false` (never invert) plus `opId`, last writer wins |
| `range` | Brightness, CCT, volume, target temp, curtain `%` | Wide-hit slider plus `-/+` step buttons | Previews locally while dragging, submits absolute value only on `LV_EVENT_RELEASED` or step tap |
| `enum` | HVAC mode, fan speed, curtain state | Segmented pill (`<= 4`) or modal picker (`> 4`) | Submits target key when selecting a non-active option |
| `color_rgb` | Board RGB LED, ambient strip | Six-swatch preset palette | Submits `{r, g, b}` on swatch tap |
| `action` | Pet feeder dispense, litter box clean | Action button (`confirmRequired` supported) | Enforces a **7-day binding-scoped `opId` ledger** and full-screen confirmation, allowing manual same-`opId` retry only |
| `metric` | Temp, humidity, battery, food/filter level | Two-column read-only metric card | Read-only (unknown primitives degrade to `metric` or device `summary`) |

State-overwrite kinds (`toggle`, `range`, `enum`, `color_rgb`) omit device-wide `expectedRevision` locks so independent capability edits never collide. Other BigSmart boards in the home expose `metric`, RGB light (`toggle` + `range` + `color_rgb`), and speaker volume (`range`) only.

### 5. Zero-Fragmentation PSRAM Slabs and Fixed-Size POD Views

1. **Pre-allocated PSRAM slabs**: `HomeDeviceModel` allocates two fixed ~24 KiB PSRAM slabs (`MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT`, active + staging). Each slab holds 16 rooms, 64 device summaries, 4 detail LRU slots, and a packed string pool with zero `std::string` or `std::vector` members.
2. **Atomic staging swap**: The worker populates the staging slab, verifies `binding_epoch` under mutex, swaps pointers (or merges newer detail slots), and bumps `view_revision`.
3. **Allocation-free UI reads**: `HomeDeviceService` copies fixed-size POD structs (`char uid[40]`, `char name[49]`, `char summary[65]`) into caller stack or PSRAM buffers via `memcpy` under lock, never returning `std::string` across thread boundaries.
4. **Monotonic revisions and `PendingOp` overlay**: Updates apply only when `incoming.revision > cached.revision` (clearing the LRU if `homeRevision` regresses). In-flight writes live in a fixed `PendingOp` table overlaid onto UI reads without mutating snapshot slots.
5. **Deterministic truncation**: Overflowing 64 devices, 16 rooms, or the string pool retains leading items and sets `truncated = true` rather than failing valid JSON.

### 6. Shared `CloudSyncWorker`, Two-Tier BusyGate, and Aging Fairness

Refactoring `InboxService`'s existing `7 KiB` internal-stack `inbox_sync` task into a shared `CloudSyncWorker` avoids adding any new internal-SRAM task stack:

1. **Two new `ResourceConsumer` bits (`components/rodakos_core/phone_os/resource_arbiter.h`)**: `kHomeSync` (background list sync) yields to `kForegroundResources | kAppearanceUpdate`. `kHomeInteractive` (foreground actions and open detail fetches) yields only to `kOtaUpdate | kVoiceTransport | kVoiceRecorder | kRemoteCameraStream`.
2. **Per-class gate scanning and aging**: Priority runs `kHomeInteractive` action > detail fetch > `kHomeSync` > `kInboxSync` action > `kInboxSync` dirty flag. After four consecutive high-priority dequeues, one ready `kInboxSync` job runs to prevent starvation. Blocked `kHomeInteractive` actions fail fast with `busy` instead of queuing delayed appliance actuations.
3. **Coalescing, TTLs, and wall-clock HTTP deadlines**: Queued overwrites coalesce per `(uid, capabilityId)` and expire after `10 s`. `action` jobs reject duplicates and expire after `5 s`. HTTP loops enforce hard wall-clock deadlines (`3,500 ms` interactive, `6,000 ms` home sync, `8,000 ms` inbox sync).

### 7. Self Deduplication, Screen-Share Mask, and Remote-Control Write Block

1. **Self deduplication**: Entries matching `isSelf: true` or `config.mqtt_device_key` keep their server room and name while reading and writing local `LightService` and `AudioOutputService` directly (`0 ms` latency). Unpinned or untrusted devices fall back to the existing local LED view.
2. **Screen-share privacy cover (`IsScreenShareActive()`)**: Masks household, room, and device names while WebRTC screen sharing is active, matching `MessagesApp`.
3. **Remote-control write block (`IsRemoteControlActive()`)**: `HomeDeviceService` checks `IsRemoteControlActive()` both at enqueue time and before worker transmission, rejecting remote-session writes and closing confirmation modals immediately.

### 8. `320×240` LVGL Layout, Row Pooling, and Glyph Safety

- **Three-band layout**: `40 px` header + `28 px` horizontal room-pill strip + `172 px` device list.
- **Fixed 8-row LVGL pool**: Rebinds rows by `uid` on `view_revision` updates instead of calling `lv_obj_clean`. Structural rebinds defer whenever a finger press, slider drag, list scroll, or confirmation modal is active.
- **Touch guards and glyph sanitization**: Row toggles ignore scroll gestures, and slider release suppresses click-through for `300 ms`. `OnBackRequested` and `OnThemeChanged` preserve room filters and scroll offsets. Unknown glyphs and Emoji map to safe placeholders via `lv_font_get_glyph_dsc`, and `rodakos_modules/rodakos_fonts/icons.json` adds `< 6 KiB` of 20 px appliance icons.

## Delivery Phases and Verification Gates

| Phase | Scope | Core deliverables | Required verification gates |
| --- | --- | --- | --- |
| **Phase 0: Contract and Schemas** | `rodakos` (`contracts/`, `docs/`) | Draft AIoT contract §7.7, `home-*` JSON Schemas, reserve `home_prefix` | Python contract schema checks and `site` protocol tests |
| **Phase 1: Server Aggregation** | Server | Unified My Home projection, `2 s` `accepted` handoff, 7-day `opId` ledger, pinned + `homeTrusted` auth | Server unit and integration suites across auth, concurrency, and replay |
| **Phase 2: Sync Worker and Model** | `rodakos` (`components/rodakos_core/phone_os/`, `components/rodakos_cloud/phone_os/`) | `ResourceArbiter` consumers, 4-slot `MqttDispatchTable`, `CloudSyncWorker`, PSRAM `HomeDeviceModel`, `HomeDeviceService` | Planned `home_device_service` host suite (Debug + ASan/UBSan + leak) plus `tests/resource_arbiter`, `tests/mqtt_dispatch`, `tests/messages_ui` |
| **Phase 3A: List and Base UI** | `rodakos` (`rodakos_modules/rodakos_apps/apps/smart/`, `rodakos_modules/rodakos_fonts/`) | Appliance icons, room pills, row pool, `metric` + `toggle`, self merge, privacy mask, remote write block | `tests/smart_ui` visual and interaction suite plus ESP-IDF 6.0.2 build |
| **Phase 3B: Range and Enum UI** | `rodakos` (`rodakos_modules/rodakos_apps/apps/smart/`) | Detail fetch + 4-slot LRU, `range`, `enum`, `color_rgb`, `PendingOp` overlay | `tests/smart_ui` concurrent refresh, coalescing, and timeout rollback |
| **Phase 3C: Action UI and Hardware Gate** | End-to-end bench | `action` modal confirmation, manual same-`opId` retry, BigSmart hardware qualification | Verify `internal_largest >= 8,192 B` across Camera cycles, multi-turn voice, and 50 consecutive home syncs |
