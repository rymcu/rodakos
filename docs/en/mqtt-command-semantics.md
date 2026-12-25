# MQTT Command Semantics

> [简体中文](../mqtt-command-semantics.md)
>
> Part of [Rodak AIoT v1](rodak-aiot-contract-v1.md). Read §8 of the contract first.
> This document is normative for the replay ledger, exact stream Stop, and stream result delivery.
> Text marked *Informative* describes the current RodakOS implementation.

The contract lists commands, payloads, and error codes. This document specifies when a command executes, when it replays a cached answer, and which results survive reconnects.

## Terms

| Term | Meaning |
| --- | --- |
| Authority | The server identity that issued the current credentials. Replacing it clears the ledger. |
| Generation | Counter of MQTT client instances. A new client gets a new generation. |
| Connection epoch | Counter of connections within one generation. Each reconnect gets a new epoch. |
| Instance nonce | Non-reused number for one stream Start. It separates two sessions with the same `sessionId`. |
| Stream lease | Binding of generation, epoch, instance nonce, and session ID. Signals and Stop require the current lease. |
| Completed-cleanup proof | Record that native Stop of a successful Start returned. Used for `already_stopped`. |
| Tombstone | Ledger entry kept after its reply body was dropped. Replay returns `command_result_unavailable`. |

## Command results and replay boundary

The ordinary failure envelope is `{"status":"error","errorCode":"unsupported_command"}`. Camera and display failures use `camera_stream_unavailable` / `display_stream_unavailable`, `camera_stream_busy` / `display_stream_busy`, `camera_stream_start_failed` / `display_stream_start_failed`, `camera_stream_not_found` / `display_stream_not_found`, and `camera_signal_rejected` / `display_signal_rejected`. Shared validation codes are `invalid_payload`, `missing_session_id`, `invalid_signal`, and `invalid_signal_encoding`. Service availability runs before session validation. Successful stream commands return `result.sessionId`. Start also returns `result.transport: webrtc-datachannel` and `result.startCommandNo` (the original Start command number). These are ordinary command replies without effect IDs, hashes, configuration revisions, persistence, or hardware evidence.

### Exact stream Stop (026)

New clients identify the stream instance with the original Start command number:

```json
{"command":"display.stream.stop","sessionId":"preview-session","startCommandNo":"start-command-1"}
```

`camera.stream.stop` uses the same fields. A successful response carries `result: {sessionId, startCommandNo, stopOutcome}`. `stopOutcome: stopped` means this request revoked the matching active instance and its native Stop returned. `already_stopped` means the latest started instance had already finished that cleanup in the same MQTT generation, connection epoch, and authority. Neither outcome proves physical, DMA, or idle-task resource return. Native joins keep their existing blocking limits, and firmware promises no hard timeout.

Each stream kind retains at most one volatile completed-cleanup proof. Firmware creates it only after native Stop returns for the captured owner of a successful Start. Revocation or a terminal callback alone is not enough, and failed or synchronously stopped starts never create a proof. A replacement Start invalidates the previous proof for that stream kind, while epoch or authority changes clear both kinds. Late cleanup never repopulates a newer scope. Unknown sessions, mismatched `startCommandNo`, the opposite stream kind, and stale proofs return `_stream_not_found` without stopping a replacement session. When present, `startCommandNo` must be a non-empty string of at most 128 bytes, or firmware returns `invalid_start_command_no`. Ambiguous duplicate JSON keys or embedded NUL bytes return `invalid_payload`.

Firmware replays a cached exact-Stop success only while its saved generation, epoch, and instance nonce still match the latest completed-cleanup proof and active connection. Otherwise the redelivered Stop returns `_stream_not_found` without overwriting the ledger record or repeating native cleanup. Cached failures replay as failures, and altered raw payload bytes return `command_conflict`. This rule restricts response scope for exact Stop without renewing an expired lease.

For backward compatibility, a Stop without `startCommandNo` stops the active matching `sessionId`, returning the actual start command number and `stopOutcome: stopped`. It never returns `already_stopped`, and its cached-response behavior stays unchanged. Because a legacy Stop cannot distinguish an old session from a same-named replacement, new clients must allocate a fresh Start `commandNo` per instance and keep it with the session. The 64-command replay window and reboot or eviction limits still apply, so reusing an evicted Start `commandNo` does not provide unbounded exactly-once identity.

### Server-side result recording

Rodak records `status: error` replies as `failed`, keeping the first ACK body, timestamp, and failure detail. It freezes the first terminal command result so duplicate replies, conflicting payloads, or late publish callbacks never overwrite it. HTTP command ACKs follow the same classification, and both transports bind command numbers to the authenticated device. Server-side terminal freezing is independent of the firmware result-delivery queue below.

### Stream callbacks on the ACK topic

Camera and display callbacks reuse the Start command's `/ack` topic. Their nested `result.cameraStream` or `result.displayStream` objects carry `event: signal` or `state`, `sessionId`, peer state, or SDP and ICE candidate data. Rodak treats these messages as sideband traffic: valid signaling never settles the Start command, and later callbacks never overwrite the initial command result. For `closed`, `disconnected`, and `failed` states, Rodak looks up the persisted Start request from the topic command number, then matches `sessionId`, live device, and stream kind. `closed` ends that preview, whereas `disconnected` and `failed` mark it failed. Fresh previews allocate fresh session IDs so old-session callbacks cannot close them.

## Replay ledger

The firmware keeps a volatile window of the latest 64 admitted command numbers per authority (`components/rodakos_cloud/phone_os/mqtt_command_ledger.h` and `components/rodakos_cloud/phone_os/mqtt_command_ledger.cc`). Each entry begins in `EntryState::kInFlight` (`Disposition::kInFlight` on duplicate delivery, queryable via `IsInFlight(Ticket)`) and moves to `EntryState::kCompleted` once a final ACK is recorded. Identical raw payload bytes (SHA-256) replay the stored final ACK without re-entering the handler. Any byte change, including JSON whitespace, returns `command_conflict`. An in-flight duplicate neither executes nor emits a second reply while the original request runs.

Completed ledger records are immutable, including failures such as `busy` (when the actor queue or the user in-flight cap in `UserAppRuntime` is full) and `command_timeout`. Redelivering the same `commandNo` replays that stored `busy` or `command_timeout` ACK instead of running the command again, so application-level retries MUST allocate a new `commandNo`. Reconnects, routine token refreshes, and Stop/Start cycles on the same service retain the window. Replacing the authority clears the ledger and blocks stale completion tickets from entering the new authority. Exact-Stop cached successes also pass the response-scope check above.

### Limits and eviction

Command numbers allow at most 128 bytes, and inbound payloads allow at most 256 KiB. Cached reply bodies share a 64 KiB budget. When a reply body exceeds remaining cache space, its completed ID stays as a tombstone and replay returns `command_result_unavailable` without re-execution. That error does not prove that the original command never ran. At 64 entries, new admissions evict the oldest completed record in first-admission order. Cache hits do not refresh eviction order, and in-flight entries cannot be evicted. Evicted commands and reboots carry no deduplication guarantee. A cached Start success is historical evidence only and never reopens a stopped stream. Other ledger admission errors are `command_limits_exceeded`, `command_hash_failed`, and `command_capacity_exceeded`.

## Result delivery across reconnects

The MQTT worker drops stale generation or epoch messages before handler entry. Command ACKs and asynchronous camera or display callbacks capture the original generation, epoch, and ACK topic. A bounded result queue drops stale callbacks and clears on every epoch change. The SDK user-event callback rechecks scope and sends a direct QoS 0 message with retain disabled outside the service lock, allowing synchronous disconnect callbacks to re-enter safely. This path bypasses the SDK outbox and never falls back to ordinary `Publish`. A failed send drops without replay.

The result queue holds at most 8 entries, 64 KiB per payload, 128 KiB total payload, and 512 bytes per topic. Queue overflow or unavailable SDK events drop results with a warning. An admitted send can complete only on its original SDK connection, and local send return is not a broker acknowledgement. These queue bounds do not prove that an unacknowledged command failed to run.

## Stream leases

Stream leases bind generation, epoch, a unique instance nonce, and `sessionId`. Start, Stop, and remote signaling share an operation mutex. Epoch changes revoke active leases immediately and schedule worker cleanup outside the MQTT mutex so SDK and peer callbacks never block on the operation mutex. Service `Stop` revokes admission before waiting for active operations, and any Start finishing after revocation stops its own instance immediately. Stale callbacks cannot clear a same-named replacement session. Failed admission returns `command_scope_expired`, and exhausted nonces return `stream_instance_capacity_exceeded`. An action admitted before revocation may finish before cleanup runs. Neither lease revocation nor the replay cache rolls back hardware side effects.

Signaling publications require the active lease. Same-epoch terminal state events survive cleanup only while their instance nonce remains the latest for that stream kind. A replacement Start drops older terminal events. Data-channel close and disconnect map to the `closed` and `disconnected` wire states.

### Compile-time stream peer dispatch

*Informative.* `components/rodakos_cloud/CMakeLists.txt` compiles native peer command dispatch (`components/rodakos_cloud/phone_os/mqtt_stream_peer_commands.cc`, defining `RODAKOS_CLOUD_STREAM_PEERS=1`) only for full BigSmart wiring or recipes enabling the `rtc` Stage A feature. On recipes without stream peers, `components/rodakos_cloud/phone_os/mqtt_stream_handler.cc` still executes scope, ledger, and replay checks and returns `camera_stream_unavailable` or `display_stream_unavailable`. Peer setter symbols are omitted in trimmed builds so a peerless build fails at link time rather than binding a peer silently.

### Remote input grants

*Informative.* Remote input enforces explicit enable and disable controls, sequence checks, and rate limits. Text, shortcuts, pointer events, and deferred navigation carry both a stream lease and an enable grant, verified right before the LVGL action runs. Toggling disable and re-enable never revives an older grant, stale cleanup never releases a newer owner's pointer, and controller teardown cancels deferred navigation. Delayed control ACKs also check an opaque peer-instance token under the peer API lock so sequence numbers alone cannot authorize replies on a replacement peer.

### Other publications

Routine telemetry, shadow `Publish`, and effect receipt publications keep their own SDK outbox paths. Server-side matching of effect receipts against the original authenticated connection remains required.

## Verification

Host fixtures and test scope are documented in [AIoT implementation notes](aiot-implementation-notes.md#command-host-fixture).
