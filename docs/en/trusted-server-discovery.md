# Trusted server discovery

> [简体中文](../trusted-server-discovery.md)

The trusted LAN transport builds on serial-binding baseline `7101282` (`components/rodakos_cloud/phone_os/server_trust.cc`, `components/rodakos_cloud/phone_os/server_trust_discovery.cc`, `components/rodakos_cloud/phone_os/server_trust_route.cc`, `components/rodakos_cloud/phone_os/server_trust_transport.cc`, and `components/rodakos_cloud/phone_os/device_cloud_config.cc`). It preserves one Rodak authority across changing laptop IP addresses. USB establishes the trust anchor, mDNS supplies routing candidates, and TLS authenticates every credential destination. A MAC address, cleartext server ID, or signed HTTP nonce alone never authenticates a server before sending the device secret.

## USB trust contract

Firmware advertises `RODAK_PROVISION_READY {"version":1,"server_trust":1}`. A desktop host must observe `server_trust:1` before including this optional object in its `RODAK_PROVISION_V1` frame:

```json
{
  "server_trust": {
    "version": 1,
    "server_id": "<lowercase SHA-256 of certificate SubjectPublicKeyInfo DER>",
    "tls_name": "rodak-<first 16 server_id hex characters>.local",
    "ca_pem": "-----BEGIN CERTIFICATE-----\n...\n-----END CERTIFICATE-----\n"
  }
}
```

The complete frame keeps its 2048-byte limit, and `ca_pem` stays within 1536 bytes. All remaining fields and JSON escaping must also fit inside the 2048-byte frame. Firmware parses one X.509 certificate, verifies its SubjectPublicKeyInfo SHA-256 digest, and requires the exact deterministic `tls_name`. The private key never leaves Rodak.

`bootstrap_url` uses the canonical stable hostname `https://rodak-<id-prefix>.local:9443/api/v1/aiot/devices/bootstrap`. Pin mode rejects numeric IP addresses, plain HTTP, mismatched hostnames, and incompatible pre-existing pins. A plain `READY` banner still accepts legacy frames without `server_trust`. The USB HMAC challenge remains independent device-to-desktop binding evidence.

First-time USB installation trusts the operator-selected workspace explicitly. It does not prove cryptographically which server previously ran an unauthenticated HTTP endpoint. A bound device tests its existing secret only over this newly pinned TLS channel, and rejected authentication never starts replacement pairing.

## Persistence and recovery

`device_cloud/server_auth` stores one bounded, versioned JSON record containing `active` and `pending` endpoints. Version 3 stores their shared trust anchor once at the root. Each endpoint keeps its canonical URL, `requires_bound_identity`, and authenticated numeric `connect_address` route (an empty route uses hostname resolution). Readers still accept version 1 and version 2 records with per-endpoint trust, while writes emit version 3. Encoding rejects mismatched active and pending pins before deduplicating trust. Serialized output fits within 3999 bytes plus the NVS terminating NUL, and NVS validates full capacity before replacing the previous record. The USB trust frame stays at version 1, and existing secret and registration keys keep their storage slots. USB stages a `pending` candidate without overwriting `active`, while cached MQTT and voice capabilities pause until promotion completes.

Promoting an existing binding requires both a TLS `/auth/token` response and a complete secure transport descriptor. Unbound devices may complete the owner-approved pairing flow on the pinned candidate. The guarded credential transaction writes a pending barrier, MQTT and voice caches, the updated authority record, and finally the completed identity. MQTT caches carry a composite server-ID, URL, and route key so mismatched or half-written caches stay inactive. Authentication failures or exhausted discovery attempts keep the prior active authority. Storage write errors roll back the authority record and caches where possible and report uncertainty if rollback fails.

Once firmware writes a version 2 record, package `20261007-010516` (006) and earlier version-1-only readers fail closed on boot. Once firmware writes version 3, version-2-only packages (007 and 008) also fail closed and cannot serve as network-recovery rollbacks. Keep NVS and the immutable Recovery partition intact, build from a source supporting the stored version, and flash with NVS preserved. Erasing NVS to force downgrade compatibility destroys the device binding and falls outside supported migration.

Firmware commits `device_cloud/server_pinned` before writing the first authority record. Once set, any missing, malformed, oversized, or unreadable authority record fails closed instead of falling back to plain HTTP. Bound-identity reads are equally strict, so missing secrets or NVS read faults never mint a replacement device identity.

Interrupted serial provisioning clears WiFi credentials to avoid mixing old and new onboarding data. It preserves any installed server pin and never overwrites a pin with a plaintext default. An unreadable trust record leaves recovery pending. Hardware power-cut and flash-fault recovery remain separate acceptance gates.

The live cloud generation increments whenever USB stages an authority or authenticated discovery updates the endpoint or numeric route. Active voice, OTA, and Appearance snapshots check the current generation before issuing further requests. Network discovery never alters the server pin. Explicit server-approved unbinding clears device credentials while keeping the server pin for a subsequent owner-approved pairing.

## Discovery and transport

Before authenticating a numeric route, connections resolve the stable `.local` hostname through lwIP. When the stored HTTPS endpoint or numeric route fails, bound devices query `_rodak._tcp` via the pinned `espressif/mdns` 1.14.0 component. The mDNS service starts alongside the WiFi adapter and stays resident for the rest of uptime. Before the first connection, it sets the STA DHCP hostname and registers `rodakos-<last three STA MAC bytes>.local` under instance name `RodakOS`. The responder tracks STA `GOT_IP` and `LOST_IP` events, and discovery queries share that same mDNS instance. On PSRAM boards such as BigSmart, mDNS allocates its task stack and records in PSRAM (`CONFIG_MDNS_TASK_CREATE_FROM_SPIRAM`, `CONFIG_MDNS_MEMORY_ALLOC_SPIRAM`), saving roughly 5 KB of internal RAM for WebRTC and TLS. On 4 MiB headless boards without PSRAM, `sdkconfig.defaults.headless` keeps mDNS in internal RAM (`CONFIG_MDNS_TASK_CREATE_FROM_INTERNAL=y`, `CONFIG_MDNS_MEMORY_ALLOC_INTERNAL=y`). If mDNS startup fails, firmware logs a warning while WiFi and the stored route continue operating. The device hostname never participates in server trust or authentication.

Each `_rodak._tcp` query uses a 1500 ms timeout and caps results at eight records. Only records matching the expected hostname, one `v=1` TXT entry, and one matching full `id` entry yield candidate routes. Firmware inspects up to eight addresses per record and tests at most six distinct address-and-port pairs under a six-second bootstrap-and-token deadline each. Candidate HTTP probing therefore stays bounded to 36 seconds beyond the initial connection attempt and mDNS query. Supported routes include IPv4 and non-scoped IPv6 addresses. Firmware rejects unspecified, loopback, multicast, IPv4-mapped IPv6, IPv4 link-local `169.254/16`, and link-local or scoped IPv6 addresses. Because persisted routes store a plain address string without interface scope, IPv4 link-local and scoped IPv6 routes remain excluded until an interface-lifetime contract exists.

Each candidate dials its numeric address directly while verifying the pinned certificate and deterministic TLS name/SNI. Firmware probes multiple addresses for one hostname and port independently. DNS-SD TXT, SRV, A, and AAAA records remain untrusted hints, so `bootstrap` success alone never promotes a route. Both `/auth/token` authentication and full secure-descriptor validation must succeed on the same candidate before persistence. A TLS-verified 401 credential rejection halts discovery immediately without triggering replacement pairing. A mutex serializes USB provisioning against background refresh, generation checks drop stale commits, and discovery never migrates unconfirmed pairings.

| Channel | Pinned transport requirements |
| --- | --- |
| Bootstrap, token, pairing, and unbind | HTTPS with installed certificate and constant expected TLS name. HTTP redirects disabled |
| MQTT | `unifiedMqtt.transport: "mqtts"`, broker host equal to `tls_name`, validated port, and identical TLS pin and name |
| Voice | WSS on the HTTPS origin. Verifies identical certificate and TLS name before sending the Bearer token |
| OTA API, ticket, manifest, artifact, and result | HTTPS on the active logical origin. Prohibits cross-origin artifact fetches and cross-origin Bearer forwarding |
| Appearance API and artifact | HTTPS on the active logical origin. Existing publisher-key pinning remains an independent gate |

Default secure ports are 9443 for HTTPS/WSS and 8883 for MQTTS, while discovery takes actual ports from the authenticated descriptor. Pin mode disables both the public CA bundle and the global CA store and never skips common-name verification. Certificate and TLS-name buffers outlive every asynchronous client and reconnect cycle.

Bootstrap, token refresh, MQTTS, WSS, OTA, and Appearance all reuse the authenticated numeric route across client recreation and reboots. Stored capability URLs and origin checks keep logical hostnames while only the dial URI carries the numeric IP. Outbound HTTP requests overwrite their single `Host` header with the logical hostname and port. The ESP WebSocket client derives its wire `Host` header from the numeric dial URI. Constant TLS SNI, certificate verification, and the server pin still authenticate Rodak, though arbitrary virtual-host proxies are unsupported. Non-scoped IPv6 numeric `Host` formatting represents an accepted private-service boundary rather than general WSS virtual-host compatibility, and firmware never appends a duplicate `Host` header. The patched WebSocket overlay rejects HTTP redirects before starting a second handshake and must ship whenever numeric routing is active.

MQTT route changes revoke the old connection epoch and SDK client state. Since 2026-10-09, any STA IP, netmask, or gateway change schedules authenticated discovery even while the old MQTT client still reports connected. A verified numeric-route-only change under the same pinned authority replaces the SDK client without rebooting the device. Broker port, topic, binding, or trust changes keep reboot isolation. Network generation counters prevent an older HTTP or SDK candidate from consuming a newer `GOT_IP` event. See [credential refresh](mqtt-credential-refresh.md) for exact scope and host test evidence (live roaming hardware windows remain separate). Independently, once an explicit WiFi `Connect` generation obtains an IP, the WiFi adapter retries AP loss with capped backoff and a 20-second connect deadline. Credentials that never connected in the current generation keep finite initial retries. Explicit disconnect, reconfiguration, or shutdown cancels the retry generation. Timer callbacks only post events, the API mutex serializes driver calls, and active netif checks drop stale STA/IP events.

`CONFIG_MBEDTLS_HAVE_TIME_DATE` stays disabled in this firmware. TLS authenticates the pinned key and expected TLS name without claiming wall-clock certificate-expiry enforcement. Secure Boot, Flash Encryption, production certificate rotation or revocation, and recovery from tampered trust storage require dedicated policies outside LAN discovery.

Appearance trust binds both the publisher key and the exact origin string. Upgrading from HTTP to HTTPS changes the origin and requires physical on-device publisher confirmation once. Subsequent numeric IP changes preserve the logical HTTPS origin, whereas an HTTPS port change constitutes a new origin. Network route migration never rewrites or grants Appearance publisher trust.

## Validation

`tests/server_trust` compiles the production trust codec, HTTP TLS setup, DNS-SD filter, and `DeviceCloudConfigService`. Its 57 Debug and ASan/UBSan/leak cases contain 54 cases in `server_trust_test.cc` and 3 cases in `device_cloud_json_test.cc`. They cover SPKI digest mismatch, URL confusion, HTTP downgrade, pre-write TLS open failure, bound-identity promotion, and credential rejection without re-pairing. They also test malformed MQTT descriptors, spoofed mDNS candidates before a valid server, candidate exhaustion, reboot, and repeat USB refresh. Fault cases cover authority/identity/barrier read faults, NVS write faults, missing-record downgrade rejection, same-port multi-address failover, and route persistence across reboot. Format cases verify v1/v2 compatibility, compact v3 shared-trust migration within size bounds, conflicting pins, constant `Host`/SNI with numeric dialing, address-family filtering, and USB-vs-refresh serialization. MQTT host suites separately verify client replacement on numeric-route changes and reboot isolation outside the `GOT_IP` exception, while voice-identity integration passes with route sources linked. The production WiFi adapter suite passes 22 Debug and ASan/UBSan/leak cases covering retry backoff, cancellation, deadlines, and stale events. Because HTTP, mDNS, and NVS are host test doubles here, these suites do not execute live TLS handshakes or prove flash power-cut behavior.

`tests/server_trust_nvs_storage` links the production authority codec against the ESP-IDF NVS `Storage`, `Page`, and `PageManager` sources and official CRC implementation. Its six Debug and ASan/UBSan/leak cases run on synthetic six-page NOR flash with the public test certificate rather than real device partitions or secrets. The suite reproduces v2 write failure under single-page fragmentation despite aggregate free space. It then verifies that the prior authority and adjacent sentry key survive untouched, and writes the compact v3 record on the identical page layout. Thirty pending-to-active cycles exercise 60 writes, reload verification, and real ESP-IDF NVS garbage collection while rejecting upstream SDK source drift at build time. These tests prove the page-capacity defect and v3 fix without retroactively naming 007's unlogged SDK error code or proving physical power-loss behavior.

Numeric routing, WebSocket redirect rejection, and continuous WiFi recovery passed host verification. Compact-v3 package 009 also passed the bounded COM3 USB/port/telemetry hardware gate, a 45-second hotspot-outage recovery run, and a same-port two-address failover run recorded below. Wider roaming and candidate-failure matrices remain open. The 006 hardware records below predate numeric routing and v3 storage. On `main` (PR #96), `kProvisioningTaskStackBytes` later grew from 6144 to 8192 bytes (`components/rodakos_cloud/phone_os/serial_provisioning_service.cc`) for multi-board Xtensa and RISC-V stack margin. Additional 006 cross-subnet, MQTTS-negative, and WSS checks appear in the server-side network verification record.

```powershell
wsl -d Debian -- cmake -S /mnt/d/workspace/rodakos/tests/server_trust `
  -B /home/ronger/.cache/rodakos-server-trust -G Ninja -DCMAKE_BUILD_TYPE=Debug
wsl -d Debian -- cmake --build /home/ronger/.cache/rodakos-server-trust
wsl -d Debian -- ctest --test-dir /home/ronger/.cache/rodakos-server-trust --output-on-failure
```

The MQTT service host target independently verifies the `mqtts://` URI and certificate/TLS-name buffer lifetimes after asynchronous client setup returns. The release host runner executes both `server_trust` and `serial_provisioning`. Every hardware log on COM3 must tie back to an exact signed bundle. Package 006 passed the bounded COM3 gate for trusted USB refresh, authenticated MQTTS telemetry, and bidirectional SRV port migration below, with supplementary 006 subnet and WSS checks noted above. Package 007's NVS failure, 008's diagnostics, and 009's compact-v3 validation follow in chronological order. Extended memory-pressure soak, wider roaming faults, and physical trust or power-loss recovery remain separate gates that earlier hotspot tests do not close.

### Signed build package

Package `20261007-000651` built uncommitted trusted-server changes atop `7101282` with ESP-IDF 6.0.2 and `ninja -C build -j2`. An initial unconstrained parallel build hit an internal GCC compiler crash inside unchanged ESP-DSP convolution code, whereas `-j2` and the incremental rebuild succeeded cleanly. The signed bundle reuses immutable Recovery from `20260930-231358` and keeps the partition table and OTA verification public key. This section records build provenance only, not flash or network acceptance.

| Artifact | Identity |
| --- | --- |
| Main image | 7,080,096 bytes, SHA-256 `22fa8544be031a2c39a574f2d97b1af644cc3e2e17dc5e71c11651571538de2c` |
| Merged image | 16,777,216 bytes, SHA-256 `38179b2d7b6309d3768d333716616f4f4fe289e8b57c66046978b092f0694068` |
| Immutable Recovery | SHA-256 `ffa412ebe30c714c691bba73c8ab6e4efcaaab14fce5229f595707a8a08f75fd` |
| Version / signing task | `0.1.2-dev.1` / `trusted-server-lan-001`, development RSA-2048/SHA-256 signature |
| Flavor | Production app set, Home test population and release fault injection disabled |
| `sdkconfig` | SHA-256 `d241f837ae97109b3b7cd10d8c74e9d81a59c4e176bd7a77df3362fda6ba41fc` |
| `dependencies.lock` | SHA-256 `62261e93cf1d9df629c38af9ce54eae6a1b34e1318a1c8455d098059027f19b9` |

Packaging verified main-image fit against `ota_0` (49% free) and immutable Recovery fit against the factory partition (87% free). Ignore the generic ESP-IDF root-build warning comparing the main image against the smaller Recovery partition, and always flash via the signed-bundle workflow.

### First hardware attempt: failed acceptance

On COM3, package `20261007-000651` accepted trusted USB provisioning and briefly reconnected under the existing binding at token version 4, then panicked repeatedly. Captured logs show `LoadProhibited`, an interrupt watchdog reset, and FreeRTOS stack-overflow reports on both `main` and `serial_prov`. Those crashes invalidate network acceptance despite the legacy script printing `ROUND_VERIFIED`. The updated collector now saves full redacted serial logs and aborts immediately on any panic or stack overflow.

Redacted logs remain in `.codex-temp/trusted-network-hardware.log`, `trusted-network-hardware-repro.log`, and `trusted-serial-live.log`, paired with ELF `build/logs/trusted-network-first.elf` (SHA-256 `660f38d631845096319a670ed14e1e36ff9dc72354ceb9bfaf75e46e43f36924`). Backtraces resolve to the FreeRTOS stack-overflow hook, where the trailing NVS frame reflects a corrupted stack pointer rather than an NVS bug.

Root-cause analysis showed `app_main` polling `AppearanceService::OnNetworkReady` every five seconds after MQTT connected. Before the fix, `app_main` held a 720-byte base frame and allocated an 816-byte stack `DeviceCloudConfig` snapshot. Entering `Load`, authority JSON decoding, X.509 parsing, and EC public-key import added at least 2160 bytes and overflowed the 3584-byte `main` stack. Repeat USB provisioning ran the same X.509 validation inside `serial_prov`'s 4096-byte stack and exhausted its margin too.

The fix moves `OnNetworkReady`'s cloud snapshot to temporary heap storage and raises both `main` and `serial_prov` stacks to 8192 bytes. Every NVS trust load still runs full X.509 and SPKI validation without caching or bypasses. `main` logs stack high-water marks and internal heap every 30 seconds, and `serial_prov` logs them after each frame. Those enlarged stacks consume 8704 additional bytes of internal RAM, requiring a fresh signed build and hardware heap verification. Cross-subnet roaming, multi-address probing, and power-cut trust recovery remain separate open gates.

### Stack repair build

Replacement package `20261007-002717` (`trusted-server-stack-002`) completed a full ESP-IDF 6.0.2 `ninja -C build -j2` build and preserved-Recovery bundle check. Its main image is 7,079,472 bytes (SHA-256 `4cb272857b9acd664e2c59d8850af1c4aeaa65bef81c729490a8c091e4c976b9`) and its merged image SHA-256 is `7445542f2b4d18de4439661512f963fad2ad81bc827a173d60c482dee6f617fe`. Version `0.1.2-dev.1`, immutable Recovery, development signing, production app selection, and disabled test/fault modes remain unchanged.

The updated `sdkconfig` SHA-256 is `767b0e9a2a238a7e0557937c4b44ddaa940bcb5c1cab4775af37950b27f17077`, while `dependencies.lock` is unchanged. Generated `build/config/sdkconfig.h` confirms that both the main-stack constant and its compatibility alias resolve to 8192, and disassembly confirms `OnNetworkReady`'s stack frame shrank from 816 bytes to 48 bytes. All 19 trust-service host tests passed under ASan/UBSan/leak, though host tests cannot measure ESP32 internal RAM fragmentation, and the hardware run below failed heap allocation.

### Second hardware attempt: internal heap exhaustion

Package `20261007-002717` eliminated all stack-overflow panics. Minimum free stack measured 3976 bytes on `serial_prov` (4216 used) and 2640 bytes on `main` (5552 used), with wake reporting `enabled=1 listening=1`. After HTTPS token refresh succeeded, ESP-MQTT failed to allocate its 6144-byte task stack. Internal free heap reached 10591 bytes (later ~9443 bytes), yet the largest contiguous block stayed at 4096 bytes. Token exchange alone therefore failed to bring up MQTTS or continuous shadow reporting.

Serial logs sit in `.codex-temp/trusted-network-hardware-serial-1791304199043.log` with summary output in `trusted-network-hardware-fixed.log`. The run preserved WiFi credentials, the server pin, and device binding. Neither erasing NVS nor disabling local wake listening is an acceptable workaround.

The next candidate kept `main` at 8192 bytes and trimmed `serial_prov` to 6144 bytes using its 3976-byte measured margin. It also reserved a 7168-byte contiguous internal block during MQTT startup before wake initialization. It released that block right before starting the authenticated SDK task after generation admission, and freed it once on stop or setup failure. Freeing a reservation is not atomic across dual cores and reduces memory during wake startup. Hardware verification still had to prove simultaneous wake listening, MQTTS, telemetry, and clean heap margins.

### Internal-memory repair build

Package `20261007-004058` (`trusted-server-memory-003`) built the 7168-byte reservation strategy incrementally under ESP-IDF 6.0.2 (`ninja -C build -j2`) and passed preserved-Recovery packaging. Its main image is 7,080,496 bytes (SHA-256 `294e70c650efcfe23f220cc74fcce0f5937b0f9b4f5567097db4fa95dd6814d9`) and its merged image SHA-256 is `0af84b91e1cda6a151f6b0c7a7bf74972018dc061bfe5498bd28c8d4fcc34056`. It keeps the `sdkconfig`, immutable Recovery, version, and signing settings from 002.

All three MQTT host suites passed in Debug and ASan/UBSan/leak builds. Added cases cover reservation failure, repeated unconfigured start/stop, concurrent start/stop, pre-SDK release, and MQTTS certificate buffer lifetimes. Host suites do not model ESP32 DMA heap exhaustion, and the hardware attempt below crashed during audio DMA setup, so package 003 cannot ship.

### Third hardware attempt: rejected reservation strategy

Package `20261007-004058` starved internal DMA RAM during local wake startup, logging `allocate memory for dma descriptor failed` followed immediately by `LoadProhibited`. Resolving ELF `build/logs/trusted-network-memory-third.elf` (SHA-256 `b59a78bfe19b4c61f325d598511f27557aa28460b74c2625cf773bdc219a9649`) traced the null dereference to `i2s_tx_channel_start` via `i2s_channel_enable`, codec I2S reconfiguration, `AudioCodecInput::OpenForOwner`, and `VoiceAudioFrontend::StartListening`. Holding 7168 internal bytes before MQTT starts deprives the wake listener of required DMA descriptors and cannot ship.

Full flash and crash logs remain in `.codex-temp/trusted-network-memory-flash.log`, where the runner exited with code 3. Preserved-NVS rollback to package 002 restored normal Recovery, main, OTA, Home, and `listening=1` wake boot checks (`.codex-temp/trusted-network-safe-rollback-flash.log`).

Firmware removed the 7168-byte reservation and its host test doubles while keeping the `Start`/`Stop` lifecycle mutex, final SDK start admission check, 8192-byte `main` stack, and 6144-byte `serial_prov` stack. Follow-up work tested the 2048-byte `serial_prov` reduction alone while developing an `esp_codec_dev` overlay so failed I2S DMA allocations abort cleanly instead of dereferencing null pointers.

### Serial-stack-only build

Package `20261007-004529` (`trusted-server-serial-budget-004`) combined the 8192-byte `main` stack, 6144-byte `serial_prov` stack, zero early reservation, and MQTT lifecycle/admission locks (prior to the codec DMA null-guard overlay). All three MQTT host targets, the ESP-IDF 6.0.2 build, and preserved-Recovery bundle checks passed.

Its main image is 7,079,920 bytes (SHA-256 `dafcfb7e20a249c2731ce1aca405f49249e8e46d5e3bbd7b2db44daa107d79b7`) and its merged image SHA-256 is `0f95cc9cb1ec9d4c1e9e615f2fcfa08520bc1703efcb0ee42872407e3703b882`, with unchanged `sdkconfig`, immutable Recovery, version, and development signing.

On hardware, package 004 booted cleanly with NVS preserved, wake `listening=1`, and 1932 bytes of minimum free `serial_prov` stack. After HTTPS token refresh, internal free heap reached 12451 bytes, yet fragmentation capped the largest block at 4608 bytes (later 4096 bytes). Consequently, 6144-byte MQTT task creation failed again (`.codex-temp/trusted-network-hardware-serial-1791305225438.log`, ELF `build/logs/trusted-network-serial-fourth.elf`, SHA-256 `628b730c5654afe65aa40617667137da80033dc63507079e86c7247702b7e779`).

The next memory budget step shrank both internal RGB565 display DMA buffers from 40 rows to 32 rows across the 320-pixel panel. That change freed 10240 persistent internal bytes (from 51200 to 40960 bytes) while keeping double buffering, full resolution, and wake listening. Full-screen redraws simply split across slightly more DMA flush chunks, and boot logs print row count and byte size. Hardware acceptance for 005 added display rendering checks alongside the reviewed codec DMA fault-latch overlay.

### Display-DMA budget and codec repair build

Package `20261007-005456` (`trusted-server-dma-budget-005`) paired 32-row display DMA buffers with the reviewed `esp_codec_dev` DMA failure-handling overlay (`esp_codec_dev.c` and `platform/audio_codec_data_i2s.c`). Replacing the removed ESP-IDF 5 `SOC_I2S_NUM` macro with ESP-IDF 6 `I2S_LL_GET(INST_NUM)` in both the overlay and host fake allowed low-concurrency build and preserved-Recovery packaging to pass.

The main image is 7,080,224 bytes (SHA-256 `574be45b38c08026315c569809ee55a15e328c67b5ceb608f1c1205adcfc00c0`), merged image SHA-256 is `eaaeeed0e07cbcec0f54b80ba3f91598b2e554cfc843849d4f80401cb099fd18`, and ELF `build/logs/trusted-network-dma-fifth.elf` has SHA-256 `0b342706b63b7516a9640de05f5ec95d4a7093b1b1e5936567f6677569beb683`, with unchanged version, `sdkconfig`, Recovery, and signing.

The codec overlay passed 19 Debug and ASan/UBSan/leak host tests plus 15 generator checks, whereas unpatched upstream source failed 11 negative-control cases including both I2S DMA allocation faults. All three MQTT host targets also passed. The codec fault latch binds to the physical I2S port across codec recreation until a reboot clears it, preventing null-DMA crashes without claiming audio continuity under severe memory exhaustion.

### Fifth hardware attempt: protocol recovery works, TLS coexistence fails

On COM3, package 005 accepted two trusted USB refreshes (`bindingStatus=not_needed`) and preserved token version 4. It migrated MQTTS across HTTPS/MQTTS port changes in both directions and published fresh telemetry and shadow with wake `listening=1`. Minimum free stacks measured 2640 B on `main` and 1896 B on `serial_prov`. Those observations confirmed protocol logic without passing resource stability.

Serial log `.codex-temp/trusted-network-hardware-serial-1791305836753.log` revealed repeated `esp-aes: Failed to allocate memory`, TLS read/write `-0x0084`, and HTTPS `mbedtls_ssl_setup returned -0x008D`. Minimum internal free heap dipped to 103 bytes and MQTT worker stack margin dropped to 900 bytes. The early collector printed `HARDWARE_TRUSTED_NETWORK_GATE_PASSED` because it checked panics and wake status without scanning for crypto allocation errors. The hardened collector now rejects any crypto or task allocation failure.

In ESP-IDF 6.0.2, `-0x008D` maps to `PSA_ERROR_INSUFFICIENT_MEMORY` (-141), which Mbed TLS also reports for `MBEDTLS_ERR_SSL_ALLOC_FAILED`. `mbedtls_ssl_setup` allocates PSRAM I/O buffers and initializes handshake hashes whose hardware-accelerated PSA SHA contexts require internal DMA RAM. Meanwhile, the AES driver allocates 1600-byte internal DMA bounce buffers for unaligned PSRAM inputs. Although `-0x008D` alone does not name the exact sub-allocation, internal DMA starvation caused both errors.

The next layout shrank both display DMA buffers from 32 rows to 24 rows (30720 bytes total), freeing another 10240 internal bytes. It also grew the internal MQTT worker stack from 6144 to 8192 bytes, yielding a net 8192-byte internal RAM gain. `main` stayed at 8192 B, `serial_prov` at 6144 B, and ESP-MQTT's SDK task at 6144 B. Full-screen flushes moved from roughly eight to ten DMA chunks with double buffering intact. Health logs added `DMA | 8BIT` free and largest-block metrics plus separate SDK-callback stack watermarks. The strict gate requires zero crypto or task allocation errors, active wake listening, bidirectional port recovery, and at least 1024 B free stack per measured task.

### TLS headroom build

Package `20261007-010516` (`trusted-server-tls-headroom-006`) shipped the 24-row display DMA buffers, 8 KiB MQTT worker stack, and split DMA/SDK-stack diagnostics. Its main image is 7,081,040 bytes (SHA-256 `8f2af6a9155035cc56a6c1c9c73ab5f2f5d3dbb3f93ace1867088d663fec8dfa`), merged image SHA-256 is `c7581cbd35c06cc3adf41a039368a4baae500fbd63ce83cb56584d96dd2000c8`, and ELF `build/logs/trusted-network-tls-sixth.elf` has SHA-256 `1c40e3e46ff4e697d16ad5c65149b109b54ce66f64854601958d33b5f2a46a10`. All three MQTT host suites passed ASan/UBSan/leak, ESP-IDF 6.0.2 build and preserved-Recovery bundle checks succeeded, and version, `sdkconfig`, Recovery, and signing remained unchanged.

### Sixth hardware attempt: bounded strict gate passed

On 2026-10-07, package `20261007-010516` passed preserved-NVS COM3 boot verification and the hardened trusted-network collector with exit code 0 (`.codex-temp/trusted-network-hardware-serial-1791307010945.log` and `.codex-temp/trusted-network-hardware-final.log`). The five-minute run included a trailing one-minute steady-state window and does not replace the eight-hour release soak.

Device `44:1b:f6:c3:b4:30` remained on the laptop's `RodakOS-Lab` hotspot (`192.168.137.24`). Two trusted USB refreshes returned `not_needed` while keeping device ID, binding, and token version 4 intact. Each round established an authenticated MQTTS session, published current shadow, and delivered at least two telemetry reports. Migrating HTTPS/MQTTS ports from 9443/8883 to 9444/8884 and back succeeded via authenticated DNS-SD discovery. Recovery still included retries against the retired port and controlled device-reboot isolation rather than zero-downtime live cutover or subnet roaming.

Home startup, local OTA boot confirmation, and `listening=1` wake monitoring stayed healthy across reboots (confirming armed wake capture rather than spoken-word accuracy). Zero panics, task allocation failures, `esp-aes` allocation errors, TLS `-0x008D` errors, TLS `-0x0084` errors, or Thing Model schema warnings occurred across the entire run.

| Measurement across the complete run | Observed minimum |
| --- | --- |
| Main free stack / 8192-byte budget | 2640 bytes |
| Serial provisioning free stack / 6144-byte budget | 1904 bytes |
| MQTT worker free stack / 8192-byte budget | 3076 bytes |
| MQTTS SDK free stack / 6144-byte budget | 3128 bytes |
| Wake supervisor free stack | 2436 bytes |
| Sampled internal DMA free heap | 7083 bytes |
| Sampled largest internal DMA block | 6656 bytes |
| Reported internal heap low-water mark | 5799 bytes |

Periodic DMA heap samples are point-in-time readings rather than continuous allocator-floor proofs. Display initialization and touch polling stayed active, though visual readability and frame rate were not benchmarked here. Spoken WSS voice turns, laptop IP changes, multi-A/AAAA candidate probing, power cuts, damaged-pin recovery, and extended soak remained open in [the roadmap](roadmap.md). The next section records the companion wrong-certificate negative test.

### HTTPS wrong-certificate hardware rejection

Package `20261007-010516` also passed a dedicated COM3 negative gate (exit code 0). A spoofed HTTPS listener on port 9443 presented the expected `tls_name` signed by a different self-signed key. The device executed a live TLS handshake and aborted with `mbedtls_ssl_handshake returned -0x2700`, leaving one logged TLS failure and zero HTTP requests on the rogue listener without panics or allocation errors. Restoring the genuine Rodak server recovered the original device ID, token version 4, binding, MQTTS session, and two fresh telemetry reports without re-pairing.

Logs sit in `.codex-temp/trusted-negative-hardware-final.log` and `.codex-temp/trusted-negative-serial-1791307651509.log`. Running the rogue listener inside the firewall-permitted Electron host process delivered real TCP reachability (an earlier standalone Node listener hit firewall timeouts without handshaking and was discarded). This gate proves HTTPS wrong-key rejection only and does not cover WSS or MQTTS rogue listeners, token replay or expiry, multi-address failover, key rotation, or physical trust reset.

### Numeric-route and WiFi recovery build

Package `20261007-020911` (`trusted-server-route-recovery-007`) built clean committed source `8188e7e22364ca9373cfb020ef834745cd80a609` under ESP-IDF 6.0.2 (`ninja -C build -j2`) and passed preserved-Recovery bundle checks. It added numeric-route authentication and persistence, cross-service route reuse, patched WebSocket redirect rejection, and continuous post-`GOT_IP` WiFi retry with stale-event guards, compiling both the generated WebSocket overlay and route module.

| Artifact | Identity |
| --- | --- |
| Main image | 7,093,088 bytes, SHA-256 `8e0beefcc725dc7b9651e27f1cf82ec0b4b38011ff18724c05c4f175e7cf704c` |
| Merged image | SHA-256 `d077e6e2bebed5ed9e8c3befdb93b84a19e9394de7aff4ce269299b7697bb80e` |
| Retained ELF | `build/logs/trusted-network-route-seventh.elf`, SHA-256 `bb1f7c91abc82f0af0bb736ee5e0333ea9089f8af89050e57585b8b6be44c699` |
| Immutable Recovery | Reused from `20260930-231358`, SHA-256 `ffa412ebe30c714c691bba73c8ab6e4efcaaab14fce5229f595707a8a08f75fd` |

Version `0.1.2-dev.1`, development signing, disabled Home/fault modes, `sdkconfig` (`767b0e9a2a238a7e0557937c4b44ddaa940bcb5c1cab4775af37950b27f17077`), and `dependencies.lock` (`62261e93cf1d9df629c38af9ce54eae6a1b34e1318a1c8455d098059027f19b9`) matched prior builds, leaving 49% of `ota_0` and 87% of Recovery free.

All 26 trust host tests, three MQTT suites, voice-identity integration, 22 WiFi adapter tests, and WebSocket overlay checks passed on host. Once firmware writes an authority v2 record, downgrading to v1-only package 006 fails closed, so any recovery must preserve NVS on a v2-capable or newer build.

### Seventh hardware attempt: NVS write gate failed

Package 007 booted cleanly with NVS preserved, yet its first trusted USB refresh returned `nvs_state_uncertain`. The error occurred during NVS authority persistence after JSON encoding and round-trip checks succeeded. A read-only partition snapshot showed an intact v2 `active` record with an empty route, proving initial v1-to-v2 migration succeeded. Device ID and token version 4 remained unchanged.

In that snapshot, the single-endpoint v2 record occupied 994 bytes. Staging a `pending` endpoint duplicated `ca_pem` into a 1946-byte v2 blob requiring 62 contiguous NVS entries on one 4 KiB page. The active page had only 43 tail entries, and garbage collection yielded a best page right at the 62-entry ceiling. Replaying that snapshot in memory against real ESP-IDF NVS succeeded. By contrast, synthetic multi-key fragmentation reproduced `ESP_ERR_NVS_NOT_ENOUGH_SPACE` while leaving the old value intact despite ample aggregate free entries. That finding exposed single-page NVS blob pressure missed by the host map fake, without naming 007's unlogged hardware error code.

Redacted logs remain in `.codex-temp/trusted-network-seventh-hardware.log` and `.codex-temp/trusted-network-hardware-serial-1791310298167.log`, while raw NVS dumps containing device secrets stay private outside Git.

### NVS diagnostic build

Package `20261007-022059` (`trusted-server-nvs-diagnostic-008`, commit `38d79bb3fb5f9a704d52d841a0c0ebab54b11d80`) added value-redacted NVS error diagnostics to the production Settings writer. Logged fields cover namespace, key, `esp_err_t`, byte length, prior-size lookup status, and NVS page entry counts without altering storage policy.

ESP-IDF 6.0.2 build and preserved-Recovery packaging produced a 7,094,080-byte main image (SHA-256 `05865dc206b40474d4c380bc7d4f3e1acc7c4f31653596024caa80f889964618`) and merged image SHA-256 `61fec43fc33726f7227ef4031710a2a831ef6d786305b13bd2b1a03558e0af1a`. Retained ELF `build/logs/trusted-network-nvs-eighth.elf` has SHA-256 `640748619c9690391510e4430132c17861af83a76ec9b5f750d9f36307493c30`, with Recovery, `sdkconfig`, dependencies, version, and production flags unchanged.

### Eighth hardware attempt: bounded gate passed

Package 008 passed the COM3 collector with exit code 0 (`.codex-temp/trusted-network-eighth-hardware.log` and `.codex-temp/trusted-network-hardware-serial-1791311102582.log`). Two trusted USB refreshes returned `not_needed`, preserving device ID, binding, and token version 4. HTTPS/MQTTS migrated `9443/8883 → 9444/8884 → 9443/8883` and completed a 60-second steady window with healthy wake, zero allocation errors, and zero Thing Model warnings. Minimum free stacks measured 2640 B (`main`), 1696 B (`serial_prov`), 2852 B (MQTT worker), and 2988 B (SDK MQTT).

No NVS write error recurred during 008 because boot recovery had already processed 007's serial pending marker and cleared WiFi keys, shifting NVS page occupancy. Passing 008 therefore neither identified 007's exact `esp_err_t` nor eliminated the 1946-byte duplicated-certificate page pressure, motivating compact authority v3 below.

### Compact-authority build

Package `20261007-023218` (`trusted-server-compact-authority-009`, commit `2af9ce5afd8652b97e8aafa644506b6a58bf4e0b`) deduplicated shared trust into root authority v3 while keeping strict v1/v2 readers and atomic record replacement. Only unrelated host CI workflow and documentation edits were uncommitted at build time, and `build/logs/trusted-network-compact-ninth.json` records full build metadata.

| Artifact | Identity |
| --- | --- |
| Main image | 7,095,392 bytes, SHA-256 `54454d01c01bd9682572b78b0f37d65eff6a7cae34ca42bd24fb281b655a1b38` |
| Merged image | SHA-256 `1a5f0d2c0cb078db375ca787ad408d952488f2f9fa5e02f7e742943b60b2b101` |
| Retained ELF | `build/logs/trusted-network-compact-ninth.elf`, SHA-256 `7dee4ca8add14bfd7173ea15b341c5e16b377c193a11c29a0a73fd57069536e6` |

`sdkconfig`, `dependencies.lock`, immutable Recovery, development signing, and disabled Home/fault flags remained unchanged. All 29 trust-service host cases at that commit (54 today) plus all six real-IDF NVS page-pressure cases passed Debug and ASan/UBSan/leak builds. Once firmware writes a v3 authority record, any future flash must use a v3-capable build with NVS preserved.

### Ninth hardware attempt: bounded gate passed

After preserved-NVS flashing on COM3, package 009 passed the bounded collector with exit code 0 (`.codex-temp/trusted-network-ninth-hardware.log` and `.codex-temp/trusted-network-hardware-serial-1791311628082.log`). Both trusted USB refreshes returned `not_needed`, keeping device ID, binding, and token version 4. Each round established MQTTS with current shadow and two telemetry reports across `9443/8883 → 9444/8884 → 9443/8883` port migrations (including controlled reboot isolation) and a 60-second window.

Wake stayed healthy with zero allocation errors or Thing Model warnings. Minimum free stacks measured 2640 B (`main`), 1808 B (`serial_prov`), 2812 B (MQTT worker), and 3132 B (SDK MQTT). This run verified compact-v3 USB refresh and port migration within a short window rather than power-cut recovery or eight-hour soak. Three targeted 009 runs follow below.

### Ninth-package known-hotspot outage recovery

The 009 AP-outage collector exited 0 after stopping the Windows laptop hotspot via WinRT for 45 seconds and restarting it (`.codex-temp/trusted-wifi-recovery-ninth.log` and `.codex-temp/wifi-recovery-serial-1791311934626.log`). Firmware executed six reconnect attempts across its `1/2/4/8/16/30`-second capped backoff and acquired a new DHCP lease (`192.168.137.60` → `192.168.137.139`). It then restored MQTTS and two fresh telemetry reports under the original device ID, binding, and token version 4 (`rebootCount=0`, `fault=false`, `serialProvisioningUsed=false`).

This run proves temporary outage recovery on a known saved SSID across a client DHCP lease change. Unknown-SSID selection, AP client isolation, exhausted DHCP pools, server-IP migration, and multi-hour outages remain outside this gate.

### Ninth-package WSS silence and resource boundary

The 009 WSS collector exited 0 after running two live WSS voice sessions fed with synthetic silence through `ready`, input, and explicit stop while MQTTS stayed online. Logs sit in `.codex-temp/trusted-wss-ninth.log` and `.codex-temp/trusted-wss-serial-1791312060232.log`. Afterward, wake monitoring remained active, two fresh telemetry reports arrived, and `fault=false` held.

During the run, historical minimum free internal heap dipped to **863 bytes**. One session-start sample showed 2727 free internal bytes (2176 B largest block) alongside 25776 B free assistant I/O stack (PSRAM) and 1848 B free wake supervisor stack. Ample task stack margin does not offset an 863-byte internal heap floor. Passing silent WSS sessions therefore does not prove safety under spoken audio, concurrent OTA/Appearance TLS transfers, or eight-hour soak (tracked under RodakOS issue #28).

### Ninth-package same-port two-address recovery

The 009 multi-address collector exited 0 (`.codex-temp/trusted-multia-ninth.log` and `.codex-temp/trusted-multia-serial-1791312183343.log`). Migrating HTTPS/MQTTS to `9444/8884` triggered `_rodak._tcp` discovery returning unreachable `192.168.137.254` ahead of genuine `192.168.137.1` on the same SRV port. Probing `192.168.137.254` timed out after roughly six seconds (`credential_rejection=0`). Next, `192.168.137.1` passed pinned TLS verification, `/auth/token`, and secure-descriptor checks and promoted its numeric route.

Following controlled reboot isolation, the device dialed the persisted numeric route on MQTTS port 8884 and delivered two telemetry reports. It then opened a silent WSS session on that numeric route through `ready` and input while keeping device ID, binding, and token version 4. Withdrawing the unreachable address and restoring `9443/8883` migrated cleanly back to the baseline ports, two fresh telemetry reports, and idle voice (`MULTIA_GATE_PASSED`).

This gate proves sequential candidate probing across two A records on one hostname and SRV port plus persisted numeric-route reuse across MQTTS and WSS after reboot. Because the genuine server kept `192.168.137.1` and the first address simply timed out, live server-IP changes and wrong-certificate first candidates remain separate gates. IPv6 routes, token replay/expiry variants, full duplex audio, and concurrent OTA/Appearance downloads also require dedicated evidence.

### MQTT client replacement and voice internal memory

When WiFi switches networks, authenticated route migration replaces the ESP-MQTT client in place. On pre-fix `0.1.2-dev.1`, switching once from hotspot to router (generation `1 → 3`) shrank the largest free internal block from 11,264 B to 5,888 B. About 5.3 hours later, voice wake logged `internal_largest=5888`, failed `Error create websocket task` (`required_internal_stack=6144`), and spoke `"Device memory low"`. Heap mapping showed the replacement 6 KiB MQTT task stack landing inside the former 11.7 KiB free span and splitting it. [Dependency maintenance](dependency-maintenance.md) documents the root cause and the `esp_mqtt` static task-storage overlay.

Hardware verification of the overlay ran on main SHA-256 `c90f7b283324a10636d57f8a9c2a5bb524a854df116f171ee16ad93cd17ad8e6` with NVS preserved. After boot and 150 s idle, six WiFi switches between hotspot and router replaced the client (generations `1 → 13`), capturing a heap map and silent wake each time:

| Switch | Largest internal block | Largest at WebSocket start | Wake |
|---|---|---|---|
| Before switches | 11,264 B | — | — |
| 1–6 | 10,752–11,264 B | 10,240 B | 6/6 ready |

Zero panics, `Device memory low` alerts, task-creation failures, or stack errors occurred across the 13-minute run (serial SHA-256 `4f80319393aa99d2f9d18c664b49034b9abd5786bc47ff0be289aaea8faaf6cc`, `.codex-temp/gain-host/wifi-cycle-fixed.log`).

A six-hour soak on committed source `ee656d4` (main SHA-256 `2f6b3d64d3317d3c6b6d6e32dcd7cf46f242f05d12080a9ede3ba1b5adc2f909`, NVS preserved) ran 75 rounds. Each round executed one spoken turn awaiting TTS playback plus two silent wakes, switching between hotspot and router every three rounds:

| Result | Count |
|---|---|
| WiFi switches that replaced the MQTT client | 27 / 27 |
| Wakes that reached WebSocket start | 184 (largest internal block 8,192 B at every start) |
| Spoken sessions with a TTS reply | 61 (34–389 packets) |
| Wakes that failed in the 3 s credential preparation on the hotspot | 36 |
| Session with no audio after `output.start` (round 74) | 1 (blocked 5 later wakes) |

Outside the stalled round-74 session, every idle heap map recorded an 8,192 B largest internal block (save one 4,608 B sample mid-teardown). Total free internal RAM stayed flat between 20.9 KB and 25.3 KB without panics, `Device memory low` alerts, dropped MQTT messages, task-creation failures, or stack errors.

All 36 hotspot wake-preparation timeouts occurred ~575 s after switching onto the hotspot when the 10-minute token neared expiry. Refreshing credentials takes two HTTPS round-trips that exceeded the 3 s wake budget on the hotspot (median WebSocket connect took 1.9 s on hotspot versus 0.9 s on router). Background token renewal in [voice assistant](voice-assistant.md) addresses that latency.

In round 74, Rodak sent `output.start` followed by neither audio packets nor `output.stop`, holding the WebSocket open for 17 min 45 s. Active session buffers held the largest internal block at 2,176 B during that stall (all 184 active sessions measured 2,048–2,432 B). The next WiFi switch closed the stalled socket and restored 24,983 B free internal RAM with an 8,192 B largest block. The 20 s reply-stall watchdog in [voice assistant](voice-assistant.md) now closes silent post-`output.start` sessions automatically (serial SHA-256 `e87508c9ad70ec57aeb808597a4da765baf56146ced222f948b148cf17e265ea`, `.codex-temp/gain-host/soak-6h.log` and `soak-6h.csv`).
