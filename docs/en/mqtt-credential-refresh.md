# MQTT Credential Refresh and Client Replacement

> [简体中文](../mqtt-credential-refresh.md)

Task 025 changes automatic MQTT credential refresh under the same authority to replace the entire SDK client. The normal path revokes application admission on the old connection, stops and destroys the old SDK client, and creates a new client from persisted credentials. Device services and the rest of the firmware keep running without a reboot.

This document specifies the implementation contract and acceptance procedure (`components/rodakos_cloud/phone_os/unified_mqtt_service.h`, `components/rodakos_cloud/phone_os/unified_mqtt_service.cc`, `components/rodakos_cloud/phone_os/mqtt_credential_refresh_policy.h`, `components/rodakos_cloud/phone_os/mqtt_credential_refresh_policy.cc`, and `components/rodakos_cloud/phone_os/device_cloud_config.cc`). Named package 025 passed a brief outage with a valid token, generation 1→3 replacement after a real authentication rejection, a 65-second outage, and screen checks. See [025 release evidence](../ota-release-readiness.md#2026-10-07-mqtt-credential-client-replacement-025) for the exact package, observation windows, and boundaries. Per the 2026-10-07 engineering decision, acceptance relies on local tests, build and bundle verification, and matching hardware evidence for the exact candidate. Prior GitHub Actions success or repair is not a prerequisite, and earlier CI results remain historical records for their original candidates.

## Scope

The standard replacement path requires `HasSameEffectAuthority()` to return true. That check compares pinned server trust, connect address, broker host and port, device ID, username, MQTT topics, provisioning URL, binding secret, and binding state. Ordinary password or access-token rotation does not change this deduplication domain.

A bounded exception arrived on 2026-10-09 for `GOT_IP`-triggered network refreshes. After real `DeviceCloud` pinned-certificate verification, existing-credential authentication, and persistence succeed, the numeric connect address alone may change. This path requires an unchanged non-empty server pin, certificate, TLS name, and pin version. It also compares broker host and port, device ID, username, topics, HTTP and provisioning URLs, and binding fields. Unpinned trust, certificate or identity changes, and port or topic changes do not qualify for this exception.

A matching `tokenVersion` alone does not prove identical authority. Running on the same laptop or device does not replace those field comparisons either. Authority, route, or explicit USB provisioning changes outside this exception keep the existing isolation policy and may reboot the device. The 025 historical boundary stays intact and does not promise reboot-free handling for every network switch or configuration change.

Automatic refresh under the same authority always replaces the entire SDK client. This rule applies whether the old client is connected, reconnecting, disconnected, or holding a non-empty outbox. The service no longer applies new credentials through `set_config + reconnect` on the old handle.

## Network Address Changes

At startup, the service records the current STA IP, netmask, and gateway as a baseline. When a valid `GOT_IP` differs from that baseline, the service advances the network generation. Identical triples deduplicate, while empty events and zero addresses are ignored. The IP callback queues refresh work on the existing worker even if the old MQTT client remains online. The IP callback never runs HTTP requests or stops the SDK directly.

Every HTTP refresh and client attachment checks the network generation. If the network changes again during HTTP, SDK setup, or voice deferral, the worker drops the stale candidate and processes the latest network. The final exact credential check still compares the complete route and token rather than trusting the network generation alone. Completing one recovery consumes only that round's network event and never clears a later network switch or new-client authentication rejection. After the service stops, it does not recreate connections.

Trusted numeric-route migration preserves same-boot command, volume, and light deduplication records. Replacement still revokes the old connection epoch, SDK outbox, queued results, and media leases. Active voice sessions continue to defer refresh and attachment. A failed address migration never unbinds the device or alters the server pin. Subsequent TCP failure recovery keeps the three-failure threshold and 60-second throttle.

This change does not select unknown SSIDs automatically. When the device IP triple stays unchanged, no `GOT_IP` migration event occurs, so server-only address changes still use the transport recovery path. Real WiFi roaming, media and voice concurrency, and device resource gates require separate verification.

## Normal Replacement Flow

1. Each SDK callback binds to the `ClientInstance` and generation fixed at registration time. Authentication-rejection pending state records that original generation and never reassigns itself to a later global generation.
2. The worker runs the configuration refresh flow. During HTTP requests, the old SDK client may still emit authentication rejections or reconnect events, which stay scoped to the old instance.
3. After refresh succeeds, the worker loads a fresh `DeviceCloudConfig` snapshot and checks MQTT settings, trust, unbind state, and authority. If a voice session is active at the deferral checkpoint, the worker keeps the completed refresh and reloads configuration later without repeating HTTP.
4. Inside a brief state critical section, the worker detaches the sole owner of the old instance, marks it offline, revokes effect and stream admission, and advances generation and epoch. It clears fragments, publish queues, `CONNECT` work, and reliable-send state, wakes `PUBACK` waiters, and coalesces old-generation auth requests.
5. After releasing both the state mutex and client API mutex, the worker cleans up revoked media streams. It then acquires only the client API mutex to stop the old SDK client and waits for confirmed stop and destroy before constructing the next client.
6. The worker reloads persisted configuration, creates the candidate SDK client, and registers its dedicated callback context. After `DeviceCloud` passes the exact credential check, the worker attaches the new instance and starts the SDK task.
7. The new connection resubscribes and publishes current state. Any authentication rejection from the new generation remains pending and is never cleared by the completed previous round.

Same-authority command, volume, and light execution deduplication records remain intact across replacement. The old connection's outbox, unsent results, partial fragments, stream leases, and `PUBACK` waiters do not carry over to the new instance. Deduplication remains bounded by ledger capacity and the current boot, so it does not guarantee once-only execution across device reboots.

## Configuration Snapshots and Attachment Point

The boolean return value of `DeviceCloudConfigService::Load()` reports whether the AIoT identity is complete, not whether storage read succeeded. A valid legacy MQTT-only configuration can return `false` while still providing a usable MQTT setup.

Each load allocates a blank `DeviceCloudConfig` so fields from an earlier snapshot never bleed through. The service evaluates usability from `has_mqtt_config`, trust error or pending-confirmation flags, unbind state, and broker or TLS names. A snapshot that requires a bound identity without a complete AIoT identity cannot go online. If snapshot allocation fails, the service never substitutes an older snapshot as a fresh read.

`cloud_generation` alone cannot prove that credentials remain current because same-authority voice refreshes can rotate tokens without incrementing `cloud_generation`. Final attachment calls `ApplyIfMqttConfigCurrent()`, which reloads and compares current credentials, authority, route, and MQTT material inside the `DeviceCloud` configuration lock.

The callback inside `ApplyIfMqttConfigCurrent()` only attaches the instance and commits its configuration and admission state. That callback marks the exact point where the service accepts the new client. SDK `init/register` runs before the check and `start` runs after it, so neither runs under the configuration lock. If a voice refresh rotates the token during candidate setup, the stale candidate cannot attach and the worker destroys the unstarted client. Credential changes after attachment belong to later events and follow the normal generation recovery path.

Voice deferral is a cooperative check at discrete checkpoints rather than a hard real-time exclusion lock across arbitrary voice transitions.

## Lock Order and Object Lifetime

| Path | Lock Order and Constraints |
| --- | --- |
| Candidate attachment | `client_api_mutex_ → DeviceCloud config_mutex_ → mqtt_mutex_`. The config-lock callback only attaches state and never calls SDK, HTTP, or media cleanup |
| SDK callback | Enters brief `mqtt_mutex_` under the SDK API lock. Never acquires application `client_api_mutex_` or `DeviceCloud` `config_mutex_` |
| Worker retiring old instance | Acquires `client_api_mutex_ → mqtt_mutex_` to detach the owner and revoke admission, then releases both locks |
| Media stream cleanup | Holds neither `client_api_mutex_` nor `mqtt_mutex_` while waiting for peer callbacks to exit |
| SDK stop/destroy | Holds only `client_api_mutex_`. Never holds `mqtt_mutex_` while waiting on SDK callbacks |
| External `Stop()` | Holds service `lifecycle_mutex_`, detaches the owner under a brief state lock, cleans up media and SDK outside state locks, and joins the worker |

The worker never calls service-wide `Stop()` and never acquires `lifecycle_mutex_`, preventing deadlock with an external `Stop()` waiting on the worker.

Once detached, an instance has exactly one destruction owner. External `Stop()` can cancel a candidate during construction or startup, and the shared `client_api_mutex_` serializes SDK calls to prevent double destruction. Each instance owns its callback context, generation, TLS certificate, common name, URI, and client ID buffers until its SDK lifetime ends. Replacement never overwrites strings still borrowed by an older SDK client.

## Failure Boundaries

| Condition | Handling and Boundary |
| --- | --- |
| HTTP refresh failure | Preserves the failure without claiming recovery. Later attempts follow the existing auth and transport recovery policy |
| Snapshot allocation failure after HTTP success | Defers retry and keeps the HTTP result pending without faking a read from stale fields. Pre-HTTP allocation failure ends the attempt for normal retry |
| Persisted configuration unusable after refresh | Revokes admission, isolates the old client, and stays offline. Never converts damaged trust or unbind state into automatic trust |
| Candidate `init/register/start` failure or exact-check rejection | Destroys the unstarted candidate, stays offline, and reloads persisted config with 2 s to 60 s backoff without repeating successful HTTP |
| Authority change | Retains existing reboot isolation rather than counting as a same-authority reboot-free replacement |
| Unconfirmed SDK stop | Retains the sole owner and borrowed buffers in terminal isolation and triggers fail-safe `esp_restart()`, never destroying a possibly running client |

A successful SDK `start` return proves only that task creation succeeded, not that the task has entered its run loop. A failed SDK `stop` return also does not prove task exit because startup or teardown may still be in flight. The service therefore never treats `run=false`, a generation bump, or `destroy()` as a substitute for explicit stop confirmation.

Production `esp_restart()` does not return. When a host test double allows `esp_restart()` to return, the isolated owner remains inside the service and the worker stops creating clients. Fault tests must release the controlled exit gate and join the simulated SDK task before destroying the service. That test cleanup does not mean production code stopped the old SDK, and fail-safe reboot cases never count as reboot-free passes.

Internal SDK stop waits, network or TLS calls, and media peer teardown still carry their own blocking bounds. Client replacement adds no hard cancellation primitive to those calls. Confirmed SDK stop proves that client access and teardown finished, not that the FreeRTOS idle task already reclaimed the TCB, stack, or heap.

## 025 Software Verification

At commit `8d5cf99f95b59d45b0a1e66fc3a02d1a502618a6`, the full MQTT service regression passed 133 positive cases (including 18 client-replacement cases) in both Debug and ASan/UBSan/leak builds. All four full-service negative variants hit their expected assertions. The seven ASan CTest targets also ran six existing diagnostic negative variants. The shared voice-identity service passed four cases in both build configurations.

The real `DeviceCloud` contract suite passed 44 cases in both configurations. The combined target linking real MQTT and real `DeviceCloud` passed six positive cases and two full Cloud negative variants. The pre-025 production source failed the new lifecycle and combined regressions at the expected assertions rather than failing via build errors, timeouts, or sanitizer crashes. Seven function-level SDK overlay scenarios and eight generator checks also passed against the exact generated firmware input. Host overlay tests still do not execute the full ESP-MQTT task loop or prove live network behavior.

See [MQTT suite](../../tests/mqtt_volume_service/README.md) and [Cloud integration suite](../../tests/mqtt_cloud_integration/README.md) for test coverage and host boundaries. Full-repository regressions, firmware builds, and hardware observation windows are tracked separately and cannot be replaced by targeted host suites.

## 2026-10-09 GOT_IP Software Verification

On WSL Debian, both Debug and ASan/UBSan/leak builds passed all eight full-MQTT CTest targets. Coverage includes 162 positive cases (19 network-change cases), six diagnostic negative variants, and four credential negative variants. Real Wake and MQTT identity integration over the shared fake passed four cases in each configuration.

The combined target linking full MQTT and real `DeviceCloud` passed nine positive cases, header-isolation checks, and two exact-credential negative variants. Failure-branch tests contact candidate token endpoints and confirm that TLS failure sends no request body, HTTP 401 halts candidate search, and persistence errors keep prior configuration. Legacy full MQTT source `f58fdf7` compiled cleanly and hit the expected wait assertion in the online `GOT_IP` numeric-route migration test without build, timeout, or sanitizer anomalies.

Host source SHA-256 digests for this round were `1facb05c81ffae04f629e9a27d00851061451b505d398e37f98757c1d83fb27e` for `components/rodakos_cloud/phone_os/unified_mqtt_service.cc` and `ed290871d041294168a3a55188ce9a569750374b14f8a8709ee14ac074eb422a` for `components/rodakos_cloud/phone_os/unified_mqtt_service.h`. Raw logs remain in local WSL `~/.cache/rodakos-mqtt-network-route*`, `rodakos-mqtt-roaming-cloud*`, and `rodakos-mqtt-roaming-old-control` outside Git. These host results do not prove live WiFi roaming, TLS heap headroom, or long-duration hardware stability.

## Hardware Acceptance Procedure

Run hardware verification against the named 025 source, build, and signed bundle while keeping the same bound device and server authority.

- Record device ID, binding state, `tokenVersion`, MQTT online state, and correlatable device uptime before flashing or testing. Never write secret values to logs.
- Test both a brief server outage while credentials remain valid and an authentication-rejection path that requires real credential refresh. An immediate post-flash reconnect may skip refresh and cannot substitute for the rejection test.
- Correlate serial lifecycle markers across `auth refresh requested by generation`, old-generation `retired`, `stop/destroy confirmed`, and new-generation `attached` and `connected`. Verify that stale requests coalesce while rejections on the new generation still trigger recovery.
- Verify that the new connection publishes fresh shadow and telemetry while preserving device ID, binding, and `tokenVersion`. Confirm monotonic uptime and zero boot banners to prove reboot-free replacement, since `connected` alone is insufficient.
- Retain separate software evidence for external `Stop()`, voice deferral, old-outbox isolation, SDK creation failure, and normal recovery. Record unconfirmed-stop fail-safe reboots separately rather than merging them into reboot-free success windows.
- Record final MQTT, voice, and media states, serial-port release, and total observation duration at completion. Short recovery windows do not replace acoustic gates, Camera or media memory reclamation, storage fault tests, or the eight-hour soak.

Package 025 captured bounded hardware recovery evidence under this procedure. Broader voice concurrency, revocation, unconfirmed SDK stop faults, and full resource gates still require independent acceptance. Task 024's proactive reboot-isolation history remains on record and must not be rewritten retroactively as a reboot-free pass.

Related contracts: [MQTT volume effects](mqtt-volume-effects.md), [Command results and replay boundary](mqtt-command-semantics.md#command-results-and-replay-boundary), [Voice and Device Cloud recovery](voice-assistant.md), [Trusted server discovery](trusted-server-discovery.md), and [OTA release readiness](../ota-release-readiness.md).
