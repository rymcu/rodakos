# Serial Provisioning

> [简体中文](../serial-provisioning.md)

This document defines the serial provisioning path for WiFi and Device Cloud bootstrap configuration (`components/rodakos_cloud/phone_os/serial_provisioning_service.h`, `components/rodakos_cloud/phone_os/serial_provisioning_service.cc`, `components/rodakos_cloud/phone_os/serial_console_transport.h`, and `components/rodakos_cloud/phone_os/serial_console_transport.cc`). It stays separate from the runtime voice protocol. Device binding starts only after serial provisioning writes enough network configuration to reach the Rodak server API. [Rodak AIoT v1](rodak-aiot-contract-v1.md) defines the AIoT endpoint and credential rules. [Rodak realtime voice v1](rodak-realtime-voice-contract-v1.md) defines the voice wire format.

## Scope

Rodak is the operator-side sender, and RodakOS is the device-side receiver. The network configuration in a provisioning request contains only three items:

- WiFi SSID and password for the existing `wifi` NVS namespace.
- Device Cloud bootstrap URL for the existing `device_cloud` NVS namespace (`prov_url` key).
- Optional USB-installed `server_trust` certificate, name, and identity. Trusted endpoints use the atomic authority record instead of replacing `prov_url`. See [trusted server discovery](trusted-server-discovery.md).

A request carrying a binding nonce may also initialize the device-owned random secret in `device_cloud` if no identity exists. Firmware never accepts that secret from the desktop, marks the device registered, or grants cloud access by itself.

Serial requests never carry MQTT credentials, realtime voice descriptors, broker settings, or topic names. RodakOS fetches those values from the configured canonical AIoT bootstrap endpoint after WiFi connects.

The existing Settings pages remain supported for legacy configuration and pairing status. Once USB installs server trust, an unverified manual URL edit cannot replace that authority. Use the trusted USB flow or authenticated discovery instead. RodakOS rejects a USB request carrying a different server trust. To move a pinned device to another server, run **Settings → Factory Reset** first (approved by holding the IO10 key), which erases the default NVS partition on the next boot.

### NVS namespace ownership

The service label is **Device Cloud**, while the persisted NVS namespace is `device_cloud` (not `cloud`). Related namespaces appear below:

| Namespace | Keys written or refreshed | Source |
| --- | --- | --- |
| `wifi` | `ssid`, `password` | Serial provisioning request |
| `device_cloud` | `prov_url` | Serial provisioning request |
| `device_cloud` | `server_pinned`, `server_auth` | Explicit USB trust and authenticated promotion |
| `device_cloud` | AIoT identity and pairing state | Device-owned binding flow |
| `realtime_voice` | Canonical endpoint and audio limits | AIoT bootstrap/token response |
| `unified_mqtt` | Broker, credential, and topic keys | Bootstrap response |

For legacy configurations without a server pin, changing `device_cloud/prov_url` clears cached `realtime_voice` and `unified_mqtt` values before the next bootstrap. When the canonical URL stays unchanged, the provisioning refresh keeps the registered device identity and refreshes only transport credentials. A different origin forms an explicit migration boundary where the operator must select a trusted bootstrap URL. After that change, RodakOS uses the existing device secret to request pairing at the new origin. This legacy flow does not discover or authorize another origin automatically.

With a USB-installed pin, RodakOS discovers only the same trusted authority. HTTPS, MQTTS, and WSS use its certificate and constant hostname. An already bound device authenticates with its existing secret over TLS before promoting a candidate route. Rejection never triggers re-pairing. Stable-name resolution handles ordinary IP changes, while bounded DNS-SD queries locate changed HTTPS ports. Firmware does not probe individual A/AAAA candidates independently yet. Cross-network hardware switching, damaged-trust recovery, and power-cut acceptance remain open in [trusted server discovery](trusted-server-discovery.md#validation). Serial request fields never accept MQTT or voice credentials.

Firmware does not expose text commands such as `cloud bootstrap set` or `wifi provision`. Provisioning accepts only the framed `RODAK_PROVISION_V1` line below. The namespace names above describe NVS storage only. The separate runtime app-start command (`RODAK_APP_LAUNCH_V1`) neither reads nor writes provisioning state.

## Wire Format

The current implementation uses newline-delimited UTF-8 JSON with an explicit framing prefix:

```text
RODAK_PROVISION_V1 {"ssid":"...","password":"...","bootstrap_url":"..."}\n
```

The device replies with one JSON result per line. Because ESP-IDF log output and the provisioning stream share the serial console, the host must also recognize a marker adjacent to a log prefix on the same line.

While running, the service emits `RODAK_PROVISION_READY {"version":1,"server_trust":1}` immediately and roughly every five seconds. The sender must wait for this marker (or a plain `RODAK_PROVISION_READY` line) before sending a legacy request. A request carrying `server_trust` requires the explicit numeric capability `server_trust:1`. Desktop clients must never send `server_trust` to older firmware that might ignore an unknown JSON field. The service runs `SerialConsoleTransport` over the configured board console (USB Serial/JTAG, UART, or dual UART plus USB Serial/JTAG). It never installs a duplicate driver on an already owned port. Do not start an ESP-IDF REPL or another reader on the same console during provisioning because both readers compete for the RX stream.

```text
RODAK_PROVISION_RESULT {"ok":true,"deviceKey":"44:1b:f6:c3:b4:30"}\n
```

For an operator-authorized automatic binding attempt, Rodak may include an optional `binding_nonce` containing 32 random bytes encoded as 64 hexadecimal ASCII characters. Firmware rejects an invalid nonce before changing WiFi or cloud settings. It ensures the random device secret used by AIoT pairing is saved in NVS, then adds `bindingProof` to the success reply. Omitting `binding_nonce` stays compatible and omits `bindingProof`.

```text
bindingProof = lowercaseHex(HMAC-SHA256(
  key = SHA256(UTF8(deviceSecret)),
  message = ASCII(binding_nonce)
))
```

The HMAC key is the raw 32-byte digest rather than its hexadecimal string. Firmware preserves nonce letter case when computing the proof. Neither the nonce nor the proof writes to NVS, and firmware never returns the long-term secret over serial. Each nonce applies to one desktop provisioning attempt. Rodak must never authorize binding from a MAC address alone or reuse a prior proof for another attempt.

Secret creation distinguishes an absent NVS key from a read, type, or size error. Any storage error aborts immediately without replacing the stored identity. Serial cloud persistence holds the same refresh lock as pairing and unbind while creating the proof and saving the URL. An active cloud refresh returns a retryable provisioning error instead of blocking past the serial deadline. WiFi changes roll back through the normal transaction failure path.

Error replies return a stable error code and never echo credentials:

```text
RODAK_PROVISION_RESULT {"ok":false,"error":"invalid_bootstrap_url"}\n
```

The receiver rejects oversized frames, malformed JSON, control characters inside values, unknown protocol versions, and schemes other than `http` or `https`. Bootstrap URLs require a non-empty host, a valid optional port, and no userinfo. The receiver accepts only the canonical `/api/v1/aiot/devices/bootstrap` path, an HTTP(S) origin, or the exact legacy alias `/xiaozhi/ota/`. It normalizes that alias to the canonical AIoT path and rejects other legacy paths, query strings, and fragments. Replies and logs never print credentials. An empty `password` is valid for an open WiFi network. Non-empty passwords allow at most 63 bytes, and SSIDs allow at most 32 bytes.

The 2048-byte frame limit covers the entire wire line: prefix, JSON payload, and trailing LF. Both LF and CRLF line endings work, and CRLF counts both bytes toward the 2048-byte cap. After rejecting an oversized line, the receiver discards bytes through the terminating LF and reads the next frame normally.

## Runtime App Start (`RODAK_APP_LAUNCH_V1`)

On builds that include `PhoneSystem` and `rodakos_apps` (such as BigSmart), a local serial client can launch a registered app by exact ID or alias after `PhoneSystem` starts:

```text
RODAK_APP_LAUNCH_V1 camera\n
```

The service resolves aliases through `PhoneAppRegistry` and queues navigation on the LVGL thread. Acceptance and completion emit separate lines:

```text
RODAK_APP_LAUNCH_RESULT {"queued":true}
RODAK_APP_LAUNCH_COMPLETE {"ok":true}
```

An unknown app ID or full queue returns `RODAK_APP_LAUNCH_RESULT` with `queued:false`. A navigation failure after admission returns `RODAK_APP_LAUNCH_COMPLETE` with `ok:false`. This command serves local wired diagnostics only and grants no extra app privileges.

### 030 bounded navigation admission

`PhoneSystem::Start()` preallocates four pending request slots in PSRAM and one 30 ms LVGL timer before registering the serial app-start callback. Callback registration runs only after system startup succeeds. Alias lookup compares the finalized registry directly without allocating a temporary normalized string. The queue copies the canonical ID instead of borrowing the serial RX buffer. Firmware rejects IDs longer than 63 bytes or containing NUL bytes.

The producer neither acquires the LVGL lock nor allocates a dynamic `lv_async_call` object per request. A full, unavailable, or closed queue returns `queued:false` without overwriting accepted requests or retrying automatically. The timer dispatches at most one request per callback on the LVGL thread. Once execution starts, the queue slot becomes free, allowing up to four queued requests alongside one executing request.

`queued:true` indicates queue admission only. The 30 ms timer period is not a completion deadline because rendering, Camera Start/Stop, earlier requests, and lifecycle callbacks can delay execution. Shutdown cancels pending requests with `ok:false`, while an already executing request finishes independently. Recoverable failures cover only factory/preallocation errors and `OnCreate` failures whose partial UI and timers tear down cleanly. The host restores its transition guard via RAII. Unknown lifecycle exceptions or teardown failures abort to avoid running with dangling timer userdata, so an admitted request may emit no completion line. Completion-callback exceptions stay contained without replaying the request. Admission remains distinct from completed navigation.

Camera Back/Home shares the same bounded queue and shows a retry toast on rejection. Other apps and asynchronous LVGL paths keep their existing implementation. Timer creation at startup still uses real LVGL allocation with its configured malloc assertion, and this change does not claim general UI OOM recovery.

The 028 `home queued:false` hardware event remains a separate historical failure with later recovery. Its original logs did not separate an LVGL-lock timeout from async enqueue failure. The 030 real-LVGL host suite checks the new admission queue rather than that historical root cause or a new hardware run. See [030 task retirement and navigation](task-retirement.md) and [navigation host coverage](../../tests/navigation_ui/README.md).

## Transaction Rules

1. Check the complete request before mutating NVS.
2. Commit WiFi credentials and the bootstrap URL within one provisioning transaction.
3. Invalidate cached realtime voice and MQTT capabilities on every accepted request, including repeat requests for the same bootstrap URL. Legacy mode clears caches, while trusted mode stages a candidate and suppresses caches until authenticated promotion.
4. Return `ok:true` only after the NVS commit succeeds.
5. Start or reconnect WiFi using the newly saved credentials.
6. After WiFi connects, wait until the serial transport drains the success reply, then invoke the cloud refresh callback. When the unified MQTT service is already active, that callback reboots the device so an in-flight bootstrap task or MQTT outbox cannot cross the new configuration boundary.
7. After reboot, call Device Cloud `bootstrap` and save the canonical realtime voice descriptor plus unified MQTT configuration.

When the broker rejects MQTT authentication later, RodakOS refreshes `bootstrap` credentials without reading any secret over serial. Since 025, an unchanged effect authority replaces the SDK client in place, including connected clients and non-empty outboxes. Firmware revokes old work, waits for SDK stop and destroy, and attaches a fresh client after checking persisted credentials. An initialization failure retries offline without repeating a successful HTTP refresh. Changed authority or unconfirmed SDK stop keeps full reboot isolation, and explicit serial provisioning also keeps the reboot boundary above. See [MQTT credential refresh](mqtt-credential-refresh.md) for callback generations, voice deferral, failure limits, and validation.

Partial requests never erase a working configuration. A failed bootstrap refresh may keep previous cloud credentials, whereas an accepted legacy request clears them. A trusted request retains the prior identity and active authority while blocking cached transports until the candidate passes authentication.

### Interrupted transaction recovery

Before mutating provisioning keys in NVS, RodakOS commits `serial_prov/pending=true`. It clears that marker only after WiFi credentials, the bootstrap URL, and cloud cache invalidation all commit. If power drops while the marker is set, the next boot never mixes old and new fields. Instead, firmware clears saved WiFi credentials, restores the default bootstrap URL, invalidates cached realtime voice and MQTT credentials, and clears the marker.

An installed server pin tightens this cleanup: firmware clears WiFi while keeping the pinned authority and staged candidate intact instead of restoring a plaintext default URL. An unreadable trust record leaves recovery pending and disables cloud transports. If any cleanup write fails, firmware leaves the marker set so the next boot retries the same conservative cleanup.

This recovery requires the operator to provision the device again rather than letting a half-written WiFi/cloud pair contact a server. Runtime failures after clearing the marker, such as a WiFi disconnect timeout or association failure, keep the committed values for the next normal boot.

## Security and Console Transport

The serial link assumes physical local access rather than an authenticated remote management channel. The desktop sender must require an explicit operator action and use a short-lived provisioning session. Firmware never echoes the WiFi password, MQTT password, JWT, or realtime voice token. Serial provisioning alone grants no Device Cloud access. The device-owned pairing request still needs owner approval before receiving an AIoT access token or enabling MQTT and realtime voice. Rodak auto-approves pairing for an explicit serial provisioning session only when the session nonce and HMAC proof match the pending pairing identity. Otherwise short-code approval remains mandatory.

`SerialConsoleTransport` (`components/rodakos_cloud/phone_os/serial_console_transport.h` and `components/rodakos_cloud/phone_os/serial_console_transport.cc`) reuses the board's ESP-IDF console VFS without opening a second serial interface. It selects one of three backends from chip and board console settings:

- `kUsbSerialJtag`: backs the USB Serial/JTAG console VFS with Espressif's ring-buffer driver (4096-byte RX ring, 512-byte TX buffer). The raw hardware RX FIFO holds only 64 bytes, whereas a provisioning frame can reach 2048 bytes. Provisioning RX polls the driver ring directly with zero wait instead of `/dev/console` or `stdin`, while stdout and logs keep using the console VFS on the same COM port.
- `kUart`: installs the UART console driver with a 4096-byte RX ring on UART-only boards (such as `rymcu_esp32_devkitc`) and attaches the UART VFS to that driver.
- `kDualUartAndUsbJtag`: runs on dual-port boards such as `rymcu_esp32s3_devkitc_1` where UART is the primary console and USB Serial/JTAG is also wired. It polls both ports with separate frame buffers and replies on the port that delivered each request.

RodakOS refuses to take over a USB Serial/JTAG or UART driver already owned by another service. Firmware pins the `serial_prov` task to the CPU core that installed the driver so shutdown drains and uninstalls the driver on that same core, satisfying ESP-IDF rules.

### Task stack budget (PR #96)

`kProvisioningTaskStackBytes` in `components/rodakos_cloud/phone_os/serial_provisioning_service.cc` is 8192 bytes. Earlier builds used 6144 bytes and overflowed on `rymcu_esp32_devkitc` (ESP32 Xtensa LX6) during initial `server_trust` installation (NVS decode, `ServerAuthority` encode, and nested X.509/PSA public-key import). PR #96 raised `kProvisioningTaskStackBytes` to 8192 bytes (measured `stack_min_free=1944 B` on COM7) and raised `CONFIG_ESP_MAIN_TASK_STACK_SIZE` in `sdkconfig.defaults.headless` from 8192 to 10240 bytes.

## Device Binding

The device owns the binding flow and starts it after WiFi connects. Firmware never copies secrets from Rodak over serial.

1. RodakOS generates a random device secret on first use and commits it to `device_cloud` before contacting a server.
2. Firmware posts the device identity to `/api/v1/aiot/devices/binding/request`. A successful response returns a request ID, request token, 8-digit pairing code, expiry timestamp, and optional status, accepting both camelCase and snake_case field names.
3. RodakOS saves those request fields and displays the pairing code on the Settings Device Cloud page. A reboot resumes the same request without generating a new secret or pairing code.
4. Device Cloud refresh polls `/api/v1/aiot/devices/binding/requests/{requestId}/status` with the request token. While `pending`, cloud access stays disabled.
5. Only `confirmed` or `approved` states consume the returned access token and MQTT settings and commit them transactionally. Unknown status strings fail closed.
6. An expired request (including HTTP 404 or 410 from `status`) clears the stored request so Settings can open a new one. Firmware marks a rejected or `revoked` request as rejected and requires an explicit restart rather than reusing it.

The request token authorizes `status` polling only. Owner approval issues the device access token used for authenticated device operations. Neither Settings nor serial logs ever display tokens or the device secret.

### Unbinding

Settings shows **Unbind Device** only after AIoT setup completes. While connected to WiFi, RodakOS posts to `/api/v1/aiot/devices/binding/unbind` with the current device access token. Once the server approves the unbind, firmware clears local AIoT access state, pairing request data, MQTT credentials, and the realtime voice descriptor. Saved WiFi credentials and the bootstrap URL stay intact so the operator can bind the device again.

If the HTTP call or server reply fails, RodakOS keeps local credentials and reports the error. If the server unbinds the device while local NVS cleanup fails, Settings reports a local cleanup failure requiring retry or recovery rather than claiming a clean unbind.

### Binding Response Host Tests

`tests/app_model/device_pairing_protocol_test.cc` tests the production pairing response parser on host without ESP-IDF hardware. It covers the standard Rodak response envelope, flat JSON payloads, camelCase and snake_case aliases, status normalization, required fields, server rejection, malformed JSON, and zero partial mutation on failure. `tests/app_model/device_pairing_policy_test.cc` checks independently that only `confirmed` or `approved` states enable Device Cloud.

These unit tests do not replace an HTTP/NVS integration fixture or the hardware gate. Remaining host integration work should inject fake HTTP and NVS backends into `DeviceCloudConfigService`. That fixture should check request persistence across restarts, `pending`-to-`confirmed` polling, rejected or expired restarts, transactional credential commits, and approved unbind cleanup.

`tests/serial_provisioning` compiles the production URL/frame parser, binding-proof logic, and `SerialConsoleTransport` against host Mbed TLS. Its 23 tests (15 frame/URL, 4 binding-proof, and 4 `SerialConsoleTransport`) check the legacy `/xiaozhi/ota/` alias, invalid URL boundaries, oversized-frame recovery, and HMAC vectors. They also cover nonce format checks, case-sensitive nonce bytes, per-device and per-session isolation, and USB-JTAG/UART/dual-port routing:

```sh
cmake -S tests/serial_provisioning -B ~/.cache/rodakos-serial-provisioning -G Ninja
cmake --build ~/.cache/rodakos-serial-provisioning
ctest --test-dir ~/.cache/rodakos-serial-provisioning --output-on-failure
```

Host proof tests do not run the live USB/UART hardware driver, flash NVS, live HTTP approval, or device reboot. The integrated hardware gate verifies those paths.

## Rodak Integration

Rodak's Serial Lab provides a provisioning form for the target serial port, WiFi credentials, and bootstrap URL. An explicit operator action starts a fresh nonce challenge, and the desktop server auto-approves the matching pending pairing request only against its local server instance. The UI separates serial configuration acceptance from the subsequent binding outcome and hides the nonce, proof, and device secret.

The `.env` helper script remains available as a compatibility path that reads `WIFI_SSID`, `WIFI_PASSWORD`, and `RODAK_BOOTSTRAP_URL` from a local gitignored file and asks for confirmation before sending. It skips server-side automatic binding approval, so the device may still require manual short-code confirmation.

The server `bootstrap` endpoint remains the authoritative configuration source for MQTT and realtime voice capabilities and never accepts MQTT secrets from the desktop provisioning client.

## Acceptance

- A wiped device accepts a valid provisioning frame and connects to WiFi automatically.
- Firmware persists a valid bootstrap URL and reuses it across reboots.
- After sending `ok:true`, the running device waits for the serial TX buffer to drain before scheduling cloud refresh and executing one controlled device reboot.
- Malformed or oversized frames leave existing NVS entries untouched.
- Next-boot recovery detects any reset mid-NVS-write and prevents booting with mixed old and new WiFi/cloud settings.
- Every accepted request refreshes stale transport state while preserving a proven existing binding, and rejected authentication never re-pairs silently.
- Serial output prints zero passwords or tokens.
- Rodak displays the serial reply and then observes the device `bootstrap` call and MQTT connection.

## Historical Hardware Acceptance

The earlier hardware gate below ran before the nonce/HMAC automatic-binding extension. It records the serial, `bootstrap`, and MQTT behavior verified in that run without claiming coverage of automatic-binding proofs, NVS fault paths, or newer firmware builds.

The wired BigSmart gate tested settings-preserving firmware flashing and serial provisioning over the board's USB Serial/JTAG port. Captured boot logs showed `RODAK_PROVISION_READY`, `ok:true`, a leased WiFi IP, and `Unified MQTT connected`. Rodak then received periodic device telemetry, confirming the end-to-end `bootstrap` and MQTT path.

Boot logs also showed MultiNet loaded on TDM slot 2 (MIC2) with `listening=1`. Nobody spoke the wake phrase at the bench during that run, so `listening=1` confirms an armed wake engine rather than a live human wake test. Local MultiNet startup needs no Rodak near-field recording preset, and audio fixtures exercise only the post-wake cloud pipeline.

## Hardware gate

### 2026-10-06 hotspot and binding-proof gate

Built from baseline `b8d8f8a` plus the serial binding-proof change under ESP-IDF 6.0.2. Development-signed package `build/packages/ota/20261006-225642`, task `serial-binding-20261006-001`, version `0.1.2-dev.1`, using the standard application flavor without fault injection or Home test fixtures. The main image measured 7,015,312 bytes with SHA-256 `ad93a118807ac909066d91229302d22fee46f9a16ccaf3da69cec835d9e7c7a3`, and the 16 MiB merged image had SHA-256 `0dffd4a47c53b45767157f23cdf4b735ec922dd0109d1d1ab91b6408e3935428`.

Running `flash_and_test.ps1 -Port COM3 -NoMonitor -AllowDevelopmentPackage` preserved NVS and reused verified immutable Recovery package `20260930-231358`. `build/logs/first-boot-20261006-225704.log` passed Recovery, main startup, Home rendering, and local OTA boot confirmation.

Device `44:1b:f6:c3:b4:30` joined the Windows `RodakOS-Lab` hotspot (2.4 GHz WPA2) at `192.168.137.24` against canonical bootstrap `192.168.137.1:9080`. The laptop used wired Ethernet upstream, so concurrent WiFi upstream plus hotspot operation was not tested. Rodak Serial Lab returned `bound` at 15:00:14 UTC after verifying the device-secret HMAC proof. Sending the same configuration again returned `not_needed` at 15:00:53 UTC with `tokenVersion` unchanged at 4. Both rounds established a fresh MQTT session, reported device shadow, and delivered at least two telemetry messages. Restoring the standard desktop instance reconnected the device cleanly. The desktop test host retained the serial-binding hardware log and verification record.

The existing appearance revision reported `fallback/package_unavailable` because no appearance package was redeployed or trusted in this run. This dated gate ran before the [trusted server transport and DNS-SD path](trusted-server-discovery.md) and did not test server-key migration, power loss, rejected pairing, credential rotation, production signing, or live acoustics.

Host test counts on that date: 19 protocol/proof tests under Debug and ASan/UBSan with leak checks, plus 278 app-model tests. The two hardware rounds above verify the live USB/NVS/HTTP/MQTT path that host tests alone cannot prove.

### 2026-10-07 trusted-network gate

Development-signed package `20261007-010516` (`trusted-server-tls-headroom-006`) passed the strict COM3 gate on the same device and hotspot. Two trusted USB refreshes returned `not_needed`, keeping the device ID and token version 4. Both rounds established fresh MQTTS connections, synced shadow state, and sent repeated telemetry. Cycling HTTPS/MQTTS ports through `9443/8883 → 9444/8884 → 9443/8883` recovered automatically via authenticated discovery and controlled device restarts without USB intervention or re-pairing.

Throughout the run, wake stayed at `listening=1` and Home plus OTA started cleanly. Observed minimum free stack stayed at or above 1024 bytes across `main`, serial provisioning, MQTT worker, MQTT SDK, and wake supervisor tasks. Zero panics, task-allocation failures, or crypto-allocation failures occurred. Serial provisioning recorded 1904 free stack bytes out of 6144 (prior to PR #96 raising the stack to 8192 bytes). See [package identity and full measurements](trusted-server-discovery.md#sixth-hardware-attempt-bounded-strict-gate-passed).

This five-minute run covered retained-binding serial refresh and same-LAN port migration. It did not test cross-subnet WiFi roaming, WSS voice streams, long-duration soak, per-record A/AAAA probing, damaged-trust hardware recovery, or power cuts. A separate HTTPS wrong-certificate gate rejected a same-name server with a different key before sending any HTTP request. It then reconnected to the genuine server with the original binding and fresh telemetry. See [negative evidence](trusted-server-discovery.md#https-wrong-certificate-hardware-rejection). That run does not imply hardware coverage of replay, expiry, or other negative protocol cases.

### Full regression requirements

Always use the Recovery-preserving flash workflow before testing serial provisioning. Verify the installed partition table and immutable Recovery image, then attach the serial monitor with `--no-reset` to capture the full sequence.

Mark the hardware gate green only after observing every step below in order:

1. `RODAK_PROVISION_READY`.
2. `RODAK_PROVISION_RESULT` with `ok:true` and zero echoed credentials.
3. WiFi association followed by the configured AIoT `bootstrap` request.
4. Owner-approved binding or valid bound-device token refresh.
5. `Unified MQTT connected`, an initial reported shadow, and at least two telemetry messages.
6. Normal Home startup and local OTA boot confirmation.

Repeat the sequence after a controlled reboot, an interrupted NVS transaction, an expired or rejected pairing request, and a server token rotation. These checks verify serial, AIoT, and MQTT persistence and recovery only, not live human MultiNet wake accuracy or acoustic quality.
