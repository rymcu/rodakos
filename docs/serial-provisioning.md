# Serial Provisioning

This document defines the serial provisioning path for WiFi and
Device Cloud bootstrap configuration (`components/rodakos_cloud/phone_os/serial_provisioning_service.{h,cc}`
and `serial_console_transport.{h,cc}`). It is intentionally separate from the
runtime voice protocol. Device binding starts only after serial provisioning
supplies enough network configuration to reach the Rodak server API.
[Rodak AIoT v1](rodak-aiot-contract-v1.md) defines the AIoT endpoint and credential rules.
[Rodak realtime voice v1](rodak-realtime-voice-contract-v1.md) defines the voice wire format.

## Scope

Rodak is the operator-side sender. RodakOS is the device-side receiver. The
network configuration supplied by a provisioning request contains only:

- WiFi SSID and password to the existing `wifi` NVS namespace.
- Device Cloud bootstrap URL to the existing `device_cloud` NVS namespace
  (`prov_url` key).
- Optional USB-installed `server_trust` certificate, name, and identity. Trusted endpoints
  use the atomic authority record instead of replacing `prov_url`. See
  [trusted server discovery](trusted-server-discovery.md).

A request carrying a binding nonce may also initialize the device-owned random
secret in `device_cloud` if no identity exists. It never accepts that secret from
the desktop, marks the device registered, or grants cloud access by itself.

MQTT credentials, realtime voice descriptors, broker settings, and topic names are not
sent over serial. RodakOS obtains those values from the configured canonical AIoT bootstrap
endpoint after WiFi connects.

The existing Settings pages remain supported for legacy configuration and pairing status.
After server trust is installed, an unverified manual URL edit cannot replace that authority.
Use the trusted USB flow or authenticated discovery instead. RodakOS rejects a USB request
carrying a different server trust. To move a pinned device to another server, first run
**Settings → 恢复出厂设置** (approved by holding the IO10 key), which erases the default NVS
partition at the next boot.

### NVS namespace ownership

The service label is **Device Cloud**, but the persisted NVS namespace is
`device_cloud` (not `cloud`). Related namespaces are:

| Namespace      | Keys written or refreshed          | Source                      |
| -------------- | ---------------------------------- | --------------------------- |
| `wifi`         | `ssid`, `password`                 | Serial provisioning request |
| `device_cloud` | `prov_url`                         | Serial provisioning request |
| `device_cloud` | `server_pinned`, `server_auth`      | Explicit USB trust and authenticated promotion |
| `device_cloud` | AIoT identity and pairing state    | Device-owned binding flow   |
| `realtime_voice` | Canonical endpoint and audio limits | AIoT bootstrap/token response |
| `unified_mqtt` | Broker, credential, and topic keys | Bootstrap response          |

For legacy configurations without a server pin, changing `device_cloud/prov_url`
clears cached `realtime_voice` and `unified_mqtt` values before the next bootstrap.
When the canonical URL is unchanged, the
provisioning refresh preserves the registered/activated device identity and only
refreshes transport credentials. A different origin remains an explicit migration
boundary that requires the operator to explicitly select a trusted bootstrap URL.
After that change, RodakOS uses the existing device secret to request pairing at the new
origin. This legacy flow does not discover or authorize another origin automatically.
With a USB-installed pin, only the same trusted authority may be discovered: HTTPS,
MQTTS and WSS use its certificate and constant name. An already bound device uses its
existing secret over TLS before promoting the candidate. Rejection does not re-pair.
Stable-name resolution handles ordinary address changes, while bounded DNS-SD queries
can find changed HTTPS ports. Individual A/AAAA candidates are not yet probed independently.
Cross-network hardware, explicit damaged-trust recovery and physical power-cut acceptance
remain open in [trusted server discovery](trusted-server-discovery.md#validation).
MQTT and voice credentials are never accepted as serial request fields.

The firmware does not expose textual commands such as `cloud bootstrap set` or
`wifi provision`. Provisioning uses only the framed `RODAK_PROVISION_V1` line
below. The namespace names above describe persistence only. The separate
runtime app-start command (`RODAK_APP_LAUNCH_V1`) does not read or write provisioning state.

## Wire Format

The first implementation uses newline-delimited UTF-8 JSON with an explicit
framing marker:

```text
RODAK_PROVISION_V1 {"ssid":"...","password":"...","bootstrap_url":"..."}\n
```

The device replies with one JSON result per line. Because ESP-IDF log output and
the provisioning stream share the serial console, the host must also recognize a
marker that is adjacent to a log prefix in the same packet or line:

When the service is running it emits `RODAK_PROVISION_READY {"version":1,"server_trust":1}`
immediately and approximately every five seconds. The sender must wait for this
marker (a plain `RODAK_PROVISION_READY` is also accepted) before sending a
legacy request. A request carrying `server_trust` requires the explicit numeric
capability `server_trust:1`. A desktop must not send that request to older firmware
which could ignore an unknown JSON field. The service uses `SerialConsoleTransport` over the
board's configured serial console (USB Serial/JTAG, UART, or dual UART plus USB Serial/JTAG)
and does not install a duplicate driver on an already owned port.
Do not start an ESP-IDF REPL or another reader on the same console while a
provisioning session is active. Both readers would consume the same RX stream.

```text
RODAK_PROVISION_RESULT {"ok":true,"deviceKey":"44:1b:f6:c3:b4:30"}\n
```

For an operator-authorized automatic binding attempt, Rodak may include an optional
`binding_nonce`: 32 random bytes encoded as exactly 64 hexadecimal ASCII characters.
The firmware rejects an invalid nonce before changing WiFi or cloud configuration.
It ensures the same random device secret used by AIoT pairing is persisted, then adds
`bindingProof` to the success reply. A request without the field remains compatible
and receives no binding proof.

```text
bindingProof = lowercaseHex(HMAC-SHA256(
  key = SHA256(UTF8(deviceSecret)),
  message = ASCII(binding_nonce)
))
```

The HMAC key is the raw 32-byte digest, not its hexadecimal spelling. Nonce case is
preserved when computing the proof. The nonce and proof are not persisted in NVS.
The long-term secret is never returned over serial. A nonce is scoped to one desktop
provisioning attempt: Rodak must not authorize binding from a MAC address alone or
reuse a prior successful proof for another attempt.

Secret creation distinguishes an absent NVS value from a read/type/size error. Errors
abort without replacing the stored identity. The serial cloud save holds the same
refresh lock as pairing and unbind while it creates the proof and saves the URL.
An active cloud refresh causes a retryable provisioning failure instead of waiting
past the serial response deadline. WiFi changes roll back through the normal
provisioning transaction failure path.

Errors use a stable code and do not echo credentials:

```text
RODAK_PROVISION_RESULT {"ok":false,"error":"invalid_bootstrap_url"}\n
```

The receiver must reject oversized frames, malformed JSON, control characters
inside values, unknown protocol versions, and URLs using schemes other than
`http` or `https`. Bootstrap URLs also require a non-empty authority, a valid
port when present, and no embedded user information. The receiver accepts only the canonical
`/api/v1/aiot/devices/bootstrap` path, an HTTP(S) origin, or the exact legacy alias
`/xiaozhi/ota/`. It normalizes the alias to the canonical AIoT path.
It rejects other legacy paths, query strings, and fragments. Credentials must never be
printed in replies or logs.
An empty `password` is valid for an open WiFi network. Non-empty passwords are
limited to 63 bytes and SSIDs to 32 bytes.

The 2048-byte frame limit is the complete wire size: prefix, JSON payload, and
terminating LF are all included. Both LF and CRLF work. With CRLF, both line
ending bytes count toward the same limit. After rejecting an oversized line,
the receiver discards bytes through its terminating LF and then accepts the
next frame normally.

## Runtime App Start (`RODAK_APP_LAUNCH_V1`)

On builds that include `PhoneSystem` and `rodakos_apps` (such as BigSmart), after `PhoneSystem`
starts, a local serial client can request a registered app by exact ID or alias:

```text
RODAK_APP_LAUNCH_V1 camera\n
```

The service resolves aliases through `PhoneAppRegistry` and queues navigation
on the LVGL thread. Acceptance and completion report separately:

```text
RODAK_APP_LAUNCH_RESULT {"queued":true}
RODAK_APP_LAUNCH_COMPLETE {"ok":true}
```

An unknown identity or a request that cannot be queued returns
`RODAK_APP_LAUNCH_RESULT` with `queued:false`. A navigation failure after a
successful queue returns `RODAK_APP_LAUNCH_COMPLETE` with `ok:false`. This is a
physically local diagnostic/control path and does not grant new app privileges.

### 030 bounded navigation admission

`PhoneSystem::Start()` preallocates four pending requests in PSRAM and one
30 ms LVGL timer before registering the serial app-start callback. Registration
happens only after system startup succeeds. Alias lookup compares the finalized
registry without allocating a normalized temporary string. The queue copies the
canonical ID, so it does not borrow the serial input buffer. IDs longer than
63 bytes or containing NUL are rejected.

The producer no longer acquires the LVGL lock or allocates an `lv_async_call`
request for each app-start request. A full, unavailable or closed queue returns `queued:false`
without overwriting accepted work or automatically retrying. The timer dispatches
at most one request per callback on the LVGL thread. Once a request is executing,
its slot is available again: four pending requests may coexist with one executing
request.

`queued:true` is admission only. The 30 ms period is not a completion deadline:
rendering, Camera Start/Stop, prior requests and app lifecycle callbacks can delay
execution. Shutdown cancels pending requests with failed completion. An already
executing request finishes independently. Recoverable failures are limited to
factory/preallocation and `OnCreate` failures whose partial UI/timers are successfully
destroyed. The host restores its transition guard with RAII. Unknown lifecycle
exceptions or teardown failures abort to avoid continuing with dangling timer
userdata. An admitted request may then have no completion line. Completion-notification
exceptions are contained without replaying the request. Admission remains distinct
from successful navigation.

Camera Back/Home uses the same queue and reports rejection with a retry toast.
Other apps and other asynchronous LVGL paths retain their existing implementation.
The timer still uses real LVGL allocation at startup, including the configured
malloc assertion. This change does not establish arbitrary UI OOM recovery.

The 028 `home queued:false` hardware result remains a failure with a separate later
recovery. Its original logs did not distinguish an LVGL-lock timeout from async
enqueue failure. The 030 real-LVGL host cases check the new admission path, not
that historical root cause or a new device result. See
[030 task retirement and navigation](task-retirement.md) and
[navigation host coverage](../tests/navigation_ui/README.md).

## Transaction Rules

1. Check the complete request before changing NVS.
2. Save WiFi credentials and bootstrap URL as one provisioning transaction.
3. Invalidate cached realtime voice and MQTT capabilities for every accepted request,
   including a repeat request for the same bootstrap URL. Legacy mode clears caches.
   Trusted mode stages a candidate and suppresses caches until authenticated promotion.
4. Return success only after NVS commit succeeds.
5. Start or restart WiFi connection using the saved credentials.
6. Once connected, wait until the success result has drained to the serial transport, then call
   the cloud refresh callback. When the unified MQTT service is already running,
   that callback restarts the device so an in-flight old bootstrap task and MQTT
   outbox cannot cross the new configuration boundary.
7. After the restart, call Device Cloud bootstrap and persist its canonical realtime voice
   descriptor and unified MQTT response.

When MQTT authentication is rejected later, RodakOS refreshes bootstrap credentials
without accepting any secret over serial. Since 025, an unchanged effect authority
uses complete SDK-client replacement, including connected clients and nonempty outboxes:
revoke old work, wait for SDK stop/destroy, then attach a new client using an exact persisted
credential check. An initialization failure retries offline without repeating a successful
HTTP refresh. Changed authority or unconfirmed SDK stop retain restart isolation.
Explicit serial provisioning keeps the restart boundary described above. See
[MQTT credential refresh](mqtt-credential-refresh.md) for callback generations, voice
deferral, failure limits and validation.

Partial requests must not erase an existing working configuration. A failed
bootstrap refresh may retain the previous cloud credentials. An accepted legacy
request clears them. A trusted request keeps the prior identity and active authority
but prevents its caches from being used while the candidate awaits authentication.

### Interrupted transaction recovery

Before the first provisioning NVS mutation, RodakOS commits
`serial_prov/pending=true`. It clears that marker only after the WiFi credentials,
bootstrap URL, and cloud credential invalidation have all committed. If power is
lost while the marker is set, the next boot does not try to combine old and new
fields: it clears the saved WiFi credentials, restores the default bootstrap URL,
invalidates cached realtime voice descriptor and MQTT credentials, and then clears the marker.
An installed server pin changes this cleanup: WiFi is cleared, but the authority and
its candidate remain intact instead of restoring a plaintext default. An unreadable
trust record keeps recovery pending and cloud transports disabled.
If any recovery write fails, the marker remains set so the same conservative
cleanup is retried on the next boot.

This recovery deliberately requires the operator to provision the device again.
It prevents a partially written WiFi/cloud pair from reaching the server. A
failure after the marker has been cleared, such as a live WiFi disconnect timeout
or connection-start failure, does not erase the fully committed new values. The
next normal boot can use them.

## Security and Console Transport

The serial link is assumed to be physically local. It is not an authenticated
remote management channel. The sender must require an explicit operator action
and should use a short-lived provisioning session. The device must not echo the
WiFi password, MQTT password, JWT, or realtime voice token. Serial provisioning does
not authorize Device Cloud access by itself. The device-owned pairing request still
requires owner approval before it obtains an AIoT access token or enables MQTT
and realtime voice capabilities. Rodak may complete that approval for an explicit
serial provisioning action only when the session nonce/HMAC matches the pending
pairing identity. Otherwise the short-code approval remains required.

`SerialConsoleTransport` (`components/rodakos_cloud/phone_os/serial_console_transport.{h,cc}`)
reuses the board's ESP-IDF console VFS without creating an extra serial interface. It supports
three backends selected from chip and board console configuration:

- `kUsbSerialJtag`: backs the USB Serial/JTAG console VFS with Espressif's ring-buffer driver
  (4096-byte RX ring, 512-byte TX buffer) because the no-driver hardware RX FIFO is only 64 bytes
  while a provisioning JSON frame can reach 2048 bytes. Provisioning RX reads the driver ring
  directly with a zero-wait call instead of `/dev/console` or `stdin`, while stdout and logs keep
  using the console VFS on the same COM port.
- `kUart`: installs the UART console driver on UART boards without USB Serial/JTAG (such as
  `rymcu_esp32_devkitc`) with the same 4096-byte RX ring and attaches UART VFS to that driver.
- `kDualUartAndUsbJtag`: used on dual-port boards such as `rymcu_esp32s3_devkitc_1` where UART is
  the primary console and USB Serial/JTAG is also present. It polls both channels with independent
  frame accumulators and routes each reply back to the channel that received the request.

RodakOS refuses to take over a USB Serial/JTAG or UART driver already owned by another service.
The `serial_prov` task is pinned to the core that installs the driver so shutdown drains and
uninstalls the driver on the same core, as required by ESP-IDF.

### Task stack budget (PR #96)

`kProvisioningTaskStackBytes` in `components/rodakos_cloud/phone_os/serial_provisioning_service.cc`
is 8192 bytes. Earlier builds used 6144 bytes, which overflowed on `rymcu_esp32_devkitc` (ESP32
Xtensa LX6) during fresh `server_trust` provisioning (NVS decode, `ServerAuthority` encode, and
nested X.509/PSA public-key import). PR #96 raised `kProvisioningTaskStackBytes` to 8192 bytes
(observed `stack_min_free=1944 B` on COM7) and raised `CONFIG_ESP_MAIN_TASK_STACK_SIZE` in
`sdkconfig.defaults.headless` from 8192 to 10240 bytes.

## Device Binding

The binding flow is device-owned and starts after WiFi is connected. Secrets
are never copied from Rodak over serial.

1. RodakOS generates a random device secret on first use and commits it to the
   `device_cloud` namespace before sending it to a server.
2. It posts the device identity to
   `/api/v1/aiot/devices/binding/request`. A successful response supplies a
   request ID, request token, 8-digit pairing code, expiry time, and optional
   status. Both camel-case and snake-case response field names are accepted.
3. RodakOS persists the request fields and shows the pairing code on the
   Settings Device Cloud page. A reset can therefore resume the same request
   without generating another secret or code.
4. Device Cloud refresh polls
   `/api/v1/aiot/devices/binding/requests/{requestId}/status`, authenticating
   with the request token. `pending` keeps cloud access disabled.
5. Only `confirmed` or `approved` may consume the access token and MQTT
   configuration returned by the status endpoint and commit them transactionally.
   Unknown status values fail closed.
6. An expired request, including HTTP 404 or 410 from the status endpoint,
   clears the saved request so Settings can start a new one. A rejected or
   revoked request is shown as rejected and must also be explicitly restarted.
   It must never reuse the rejected request to enable cloud access.

The request token authorizes only status lookup. The device access token is
issued after owner approval and is the credential used for authenticated
device operations. Neither token nor the device secret is shown in Settings
or written to logs.

### Unbinding

Settings offers **解除设备绑定** only after AIoT configuration is complete. With
WiFi connected, RodakOS posts to `/api/v1/aiot/devices/binding/unbind` using the
current device access token. It clears local AIoT access state, pairing request,
MQTT credentials, and the realtime voice descriptor only after the server approves the
request. WiFi credentials and the configured provisioning URL remain available
so the operator can bind the same device again.

If the network request or server response fails, RodakOS keeps the local
credentials and reports the failure. If the server succeeds but local NVS
cleanup fails, Settings reports that cleanup failed. This state requires a
retry or recovery rather than claiming a successful local unbind.

### Binding Response Host Tests

`tests/app_model/device_pairing_protocol_test.cc` exercises the production
pairing response parser without ESP-IDF hardware. It covers the standard Rodak
response envelope, flat responses, camel-case and snake-case aliases, status
normalization, required create/status fields, server rejection, malformed JSON,
and failure without partial output mutation. `device_pairing_policy_test.cc`
separately checks that only `confirmed` or `approved` states can enable Device Cloud.

These tests do not replace an HTTP/NVS integration fixture or the hardware gate.
The remaining integration coverage should inject a fake HTTP transport and NVS
store into `DeviceCloudConfigService`, then check request persistence across a
service restart, pending-to-`confirmed` polling, rejected/expired restart, the
transactional credential commit, and server-approved unbind cleanup.

`tests/serial_provisioning` builds the production URL/frame parser, binding-proof
implementation, and `SerialConsoleTransport` against host Mbed TLS. Its 23 tests
(15 frame/URL, 4 binding-proof, and 4 `SerialConsoleTransport`) cover the exact legacy alias,
invalid URL boundaries, frame recovery, independent HMAC vectors, nonce checks,
case-sensitive nonce bytes, separation across device identities/sessions, and
USB-JTAG/UART/dual-channel console routing:

```sh
cmake -S tests/serial_provisioning -B ~/.cache/rodakos-serial-provisioning -G Ninja
cmake --build ~/.cache/rodakos-serial-provisioning
ctest --test-dir ~/.cache/rodakos-serial-provisioning --output-on-failure
```

The host proof tests do not exercise the live USB/UART hardware driver, real NVS persistence,
HTTP approval or a device reboot. Those remain part of the integrated hardware gate.

## Rodak Integration

Rodak's Serial Lab provides a provisioning form with the target serial port,
WiFi credentials and bootstrap URL. An explicit operator action starts a fresh
nonce challenge. The main process may approve the matching pending pairing request
only against the local running server. The UI distinguishes configuration acceptance
from the later binding result and does not expose the nonce, proof or device secret.

The `.env` helper remains a compatibility path: it reads `WIFI_SSID`,
`WIFI_PASSWORD`, and `RODAK_BOOTSTRAP_URL` from a local, ignored file and requires
approval before sending. It does not perform the server-side automatic binding
approval, so the device may still require the ordinary short-code flow.

The server-side bootstrap endpoint remains the source of truth for MQTT and
realtime voice capabilities. It must not accept MQTT secrets from the desktop
provisioning flow.

## Acceptance

- A wiped device accepts a valid frame and auto-connects to WiFi.
- A valid bootstrap URL is persisted and used after reboot.
- After a successful result, the running device schedules the cloud refresh only
  after the result has drained to the serial transport, then performs one device-owned restart.
- A malformed or oversized frame leaves existing NVS unchanged.
- A reset during NVS mutation is detected on the next boot and cannot bring up a
  mixed WiFi/cloud configuration.
- Every accepted provisioning request refreshes stale network/transport state. A proven
  existing binding is preserved. Rejected authentication must not silently re-pair.
- Serial output contains no password or token.
- Rodak reports the device result and subsequently observes the device's
  bootstrap request and MQTT connection.

## Historical Hardware Acceptance

The following earlier gate predates the nonce/HMAC extension. It establishes the
serial, bootstrap and MQTT behavior observed in that run. It does not check the
current automatic-binding proof, its NVS failure paths, or a newly built firmware.

The wired BigSmart gate checked settings-preserving firmware updates and
serial provisioning on the board's USB Serial/JTAG port. The captured boot log
contained `RODAK_PROVISION_READY`, a successful provisioning result, a WiFi
address, and `Unified MQTT connected`. Rodak subsequently received periodic
telemetry for the device, establishing the bootstrap and MQTT path.

The firmware log also reports MultiNet loaded with TDM slot 2 (MIC2) and
`listening=1`. No one was at the device to speak the wake phrase during this
gate, so this is an armed/listening result, not a claim of a successful
real-person wake. A Rodak near-field recording preset is not required for the local
MultiNet gate. Audio fixtures only exercise the post-wake cloud path.

## Hardware gate

### 2026-10-06 hotspot and binding-proof gate

Source baseline `b8d8f8a` plus this serial provisioning change, built with ESP-IDF 6.0.2.
Development-signed package `build/packages/ota/20261006-225642`, task
`serial-binding-20261006-001`, version `0.1.2-dev.1`. Normal application flavor with no fault
injection or Home test population. Main image is 7,015,312 bytes, SHA-256
`ad93a118807ac909066d91229302d22fee46f9a16ccaf3da69cec835d9e7c7a3`.
The 16 MiB merged image SHA-256 is
`0dffd4a47c53b45767157f23cdf4b735ec922dd0109d1d1ab91b6408e3935428`.

The supported `flash_and_test.ps1 -Port COM3 -NoMonitor -AllowDevelopmentPackage` refresh
preserved NVS and reused checked immutable Recovery package `20260930-231358`.
`build/logs/first-boot-20261006-225704.log` passed Recovery, main, Home and OTA boot confirmation.

Device `44:1b:f6:c3:b4:30` joined the Windows `RodakOS-Lab` hotspot (2.4 GHz/WPA2), received
`192.168.137.24`, and used canonical bootstrap at `192.168.137.1:9080`. The laptop's upstream
was Ethernet. Simultaneous WiFi upstream/hotspot operation was not tested. Rodak Serial Lab IPC
returned `bound` at 15:00:14 UTC after checking the device-secret proof. Repeating the same
configuration returned `not_needed` at 15:00:53 UTC, with tokenVersion unchanged at 4. Both rounds
observed a new MQTT connection, reported shadow and at least two telemetry reports. The normal
desktop instance was restored and the device reconnected. Desktop evidence is
`D:/workspace/rodak/.codex-temp/serial-binding-hardware.log` and
`D:/workspace/rodak/docs/serial-provisioning-verification.md`.

The existing appearance revision reported `fallback/package_unavailable`. No appearance package
was redeployed or publisher trust granted. This dated gate predates the subsequently implemented
[trusted server transport and DNS-SD path](trusted-server-discovery.md). It does not cover server-key
migration, power cuts, rejected pairing, credential rotation, production signing or acoustic tests.

Host checks (at that date): 19 protocol/proof tests in Debug and ASan/UBSan with leak detection,
and 278 app-model tests. The real USB/NVS/HTTP/MQTT path is supported by the two hardware rounds
above. The host tests alone do not establish it.

### 2026-10-07 trusted-network gate

Development-signed package `20261007-010516`, task `trusted-server-tls-headroom-006`,
passed the strict COM3 gate on the same device and hotspot. Two trusted USB refreshes
returned `not_needed`, preserving the device ID and token version 4. Both produced
new MQTTS connections, current shadow and repeated telemetry. HTTPS/MQTTS ports
9443/8883 → 9444/8884 → 9443/8883 recovered through authenticated discovery and
controlled device restarts without another USB configuration or pairing.

The complete run retained wake `listening=1`, healthy Home/OTA startup, and at least
1024 bytes of observed free stack for main, serial provisioning, MQTT worker, MQTT
SDK and wake supervisor. The gate rejected panic, task-allocation and crypto-allocation
errors. None occurred. Serial minimum free stack was 1904 bytes out of 6144 (before PR #96
raised the budget to 8192 bytes).
See [package identity and full measurements](trusted-server-discovery.md#sixth-hardware-attempt-bounded-strict-gate-passed).

This five-minute run covers retained-binding serial refresh and same-LAN port
recovery. It does not cover an actual WiFi/subnet/address change, WSS interaction,
long soak, independent A/AAAA probes, physical damaged-trust recovery or power cuts.
A separate HTTPS wrong-certificate gate rejected a same-name/different-key server
before any HTTP request, then recovered the genuine server with the original
binding/token and fresh telemetry. See [negative evidence](trusted-server-discovery.md#https-wrong-certificate-hardware-rejection).
Replay, expiry and other protocol negative cases are not implied by that result.

### Full regression requirements

Use the Recovery-safe refresh flow before testing provisioning. Check the
installed partition table and immutable Recovery image, then capture the full
serial sequence with the monitor attached using `--no-reset`.

The gate is green only when it observes, in order:

1. `RODAK_PROVISION_READY`.
2. A successful provisioning result with no credential echo.
3. WiFi association and the configured AIoT bootstrap request.
4. Owner-approved binding or a valid bound-device token refresh.
5. `Unified MQTT connected`, a reported shadow, and at least two telemetry reports.
6. Normal Home startup and local OTA boot confirmation.

Repeat the flow after a controlled reboot, an interrupted NVS transaction, an
expired/rejected pairing request, and a server token rotation. These checks cover
serial/AIoT/MQTT persistence and recovery only. They do not claim a real-person
MultiNet wake or acoustic voice quality.
