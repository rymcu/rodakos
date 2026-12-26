# QR Code Provisioning Payload Format v1

> [简体中文](../qr-provisioning.md)

Status: Draft format. Firmware parsing, decoding, persistence, scan service, and Settings UI are implemented and pass host tests plus firmware builds. Hardware acceptance remains pending (see "Hardware Acceptance" below). This document specifies the QR code payload format shared between RodakOS and server consoles (first adopter: IntelliConnect). Post-connection protocols follow [Rodak AIoT v1](rodak-aiot-contract-v1.md) and [Rodak realtime voice v1](rodak-realtime-voice-contract-v1.md) without modification.

## Goals and Scope

A server console encodes Wi-Fi credentials and the server URL into one QR code. The user scans the code with the device camera and confirms on screen. The device saves Wi-Fi and the bootstrap URL, then runs the existing AIoT binding flow. This targets deployments where the server sits outside the local LAN and mDNS discovery cannot reach it.

The QR code supplies only two items:

- Wi-Fi SSID, authentication type, and password.
- The HTTPS URL of the server.

The QR code never carries certificates, device secrets, tokens, MQTT settings, or voice settings. Firmware validates the server certificate and hostname against the built-in public CA bundle (`CONFIG_MBEDTLS_CERTIFICATE_BUNDLE_DEFAULT_FULL`). It fetches all remaining configuration from `bootstrap` and binding responses under the same rules as [serial provisioning](serial-provisioning.md).

Non-goals:

- Self-signed certificates, bare IP addresses, or `.local` servers. Use USB or [LAN first-time onboarding](lan-onboarding-design.md) for those deployments.
- Replacing the server on a device that already pins a server certificate.
- Enterprise Wi-Fi (802.1X) and WEP.

## Payload Syntax

The QR code uses byte mode with UTF-8 text, following the common `WIFI:` QR convention:

```text
RODAK:V:1;S:<SSID>;T:<auth-type>;P:<password>;U:<server-url>;;
```

- The `RODAK:` prefix is case-sensitive.
- Each field has the form `<name>:<value>;`. `<name>` is a single uppercase ASCII letter, separated from `<value>` by the first unescaped `:`. Any later `:` characters inside `<value>` are literal.
- The payload ends with an empty field, meaning a second `;` immediately follows the last field's trailing `;`.
- Fields may appear in any order.
- The decoded payload length must not exceed 512 bytes.

### Escaping

Literal `\` and `;` inside values must appear as `\\` and `\;`. Generators may also escape `,`, `:`, and `"` as `\,`, `\:`, and `\"`. The parser accepts only those five escape sequences. Any other backslash sequence or a trailing single `\` invalidates the payload.

Double quotes `"` carry no quoting semantics in `RODAK:` payloads and parse as literal characters.

### Fields

| Field | Required | Rule |
| --- | --- | --- |
| `V` | Yes | Format version, `1` in this specification. Other values return `qr_version_unsupported` |
| `S` | Yes | SSID, 1–32 bytes, with no control characters (`0x00`–`0x1F` or `0x7F`) |
| `T` | Yes | `WPA` or `nopass`, see table below |
| `P` | Depends on `T` | Wi-Fi password |
| `U` | Yes | Server URL, see "Server URL" below |
| `H` | No | Hidden-network flag, parsed and ignored in v1 |

Duplicate fields invalidate the payload. Unknown single-letter fields are ignored in v1 for future minor extensions. Any mandatory new field requires bumping `V`.

| `T` Value (Case-Insensitive) | Handling | `P` Rule |
| --- | --- | --- |
| `WPA`, `WPA2`, `WPA3`, `SAE` | Personal encrypted network | Passphrase of 8–63 bytes. Firmware rejects raw keys of 64 hexadecimal characters. |
| `nopass` | Open network | Omitted or empty |
| `WEP`, values containing `EAP`, or any other value | Returns `qr_auth_unsupported` | — |

Generators must emit only `WPA` or `nopass`. The remaining aliases exist only for hand-authored codes.

### Server URL

`U` must satisfy every rule below, or the parser returns `qr_url_invalid` unless another error code is specified:

1. The scheme must be `https`. `http` returns `qr_url_insecure`.
2. The host must be an ASCII domain name (use `xn--` Punycode for internationalized domains). Bare IP addresses and `.local` suffixes are rejected. Firmware validates TLS against this hostname and shows it on the confirmation screen.
3. An optional port in `1`–`65535` is allowed. Normalization strips `:443`.
4. The path must be empty, `/`, or `/api/v1/aiot/devices/bootstrap`. Subpath deployments are not supported.
5. Userinfo (`user@`), query strings, fragments, whitespace, and backslashes are forbidden.
6. Legacy paths such as `/xiaozhi/ota/` and hosts under `tenclass.net` return `qr_url_legacy`. Serial provisioning still accepts `/xiaozhi/ota/` as a legacy alias, whereas QR provisioning rejects it.
7. Total `U` length must not exceed 256 bytes.

Normalization produces `https://<host>[:<port>]/api/v1/aiot/devices/bootstrap` with a lowercase hostname, matching `NormalizeSerialProvisioningBootstrapUrl`.

## Compatibility with Standard Wi-Fi Codes

Firmware also accepts standard phone "Share Wi-Fi" QR codes:

```text
WIFI:T:WPA;S:HomeNet;P:s3cret-pass;;
```

Scanning a `WIFI:` code saves only Wi-Fi credentials and leaves the server URL unchanged. In `WIFI:` codes, omitting `T` defaults to `nopass`, and matching unescaped leading and trailing `"` around a value are stripped. All other validation rules match `RODAK:`.

## Device Workflow

1. The user opens **QR Setup** in Settings. Firmware opens only the camera without starting voice or cloud transports, for the memory reasons documented in [camera teardown diagnostics](camera-teardown-diagnostics.md).
2. As soon as a frame decodes, firmware stops the camera before parsing the payload. If parsing fails, the screen displays the error and offers a rescan.
3. The confirmation screen displays the SSID and server hostname without revealing the password. Firmware writes nothing until the user confirms.
4. If the device already pins a server certificate, firmware returns `qr_server_pinned` and leaves all settings untouched. The operator must unbind and clear server trust first, or use USB.
5. Persistence follows the serial provisioning transaction rules and shares the `serial_prov/pending` crash-recovery marker: set marker → save Wi-Fi → save bootstrap URL with `kPreserveCredentials` → clear marker. If saving the URL fails, firmware restores the previous Wi-Fi configuration (or clears Wi-Fi if none existed). If the normalized URL matches the current URL, existing binding and credentials remain intact. If the URL changes, firmware clears AIoT, MQTT, and voice caches under the serial migration rules. If rollback fails or cloud state becomes uncertain, the pending marker remains set so `SerialProvisioningService::RecoverPendingTransaction` clears Wi-Fi and resets the bootstrap URL on the next boot. `WIFI:` codes update Wi-Fi only and are allowed even on certificate-pinned devices.
6. Firmware saves the first Wi-Fi credentials directly. When the user changes confirmed credentials, firmware keeps the old credentials during a trial of the new network. An unbound device accepts the network after it receives an IP address. A bound device must also connect to MQTT on that network. If the trial fails, firmware restores the old credentials and attempts to reconnect.
7. For initial binding, the device requests `bootstrap` and `binding/request` over Wi-Fi, then displays a pairing code. After the user confirms the code on the server, the device polls `status` for the access token and `unifiedMqtt`.

Firmware never writes `P` or the raw QR payload to logs, serial replies, or telemetry. Leaving the scan page releases all camera frame and decoder buffers.

### Error Codes

Error codes drive logging and localized UI messages without echoing payload contents.

| Error Code | Cause |
| --- | --- |
| `qr_not_provisioning` | Payload does not start with `RODAK:` or `WIFI:` |
| `qr_version_unsupported` | `V` is missing or not `1` |
| `qr_syntax_invalid` | Invalid escape, missing trailing `;;`, duplicate field, or length over 512 bytes |
| `qr_ssid_invalid` | `S` is missing, empty, over 32 bytes, or contains control characters |
| `qr_auth_unsupported` | `T` is missing (`RODAK:` only) or unsupported |
| `qr_password_invalid` | `P` does not match `T` or violates length bounds |
| `qr_url_invalid` | `U` is missing or violates "Server URL" rules other than rules 1 and 6 |
| `qr_url_insecure` | `U` uses `http` |
| `qr_url_legacy` | `U` uses a legacy path or legacy service hostname |
| `qr_server_pinned` | Server certificate is pinned, or the trust record cannot be read |

Apply status codes (`SetupQrApplyStatusCode`):

| Status Code | Meaning | Next Action |
| --- | --- | --- |
| `qr_wifi_saved` | Saved Wi-Fi only | Reconnect Wi-Fi |
| `qr_server_unchanged` | Saved Wi-Fi with an unchanged bootstrap URL, keeping existing binding | Reconnect Wi-Fi |
| `qr_server_changed` | Saved Wi-Fi and a new bootstrap URL, clearing cloud caches | Reconnect Wi-Fi and restart cloud service |
| `qr_storage_failed` | No state changed, or all changes rolled back cleanly | Prompt user to retry |
| `qr_state_uncertain` | Rollback failed, keeping the pending recovery marker | Prompt user to reboot device |

## Server Requirements

IntelliConnect with nginx TLS termination serves as the reference deployment.

### QR Code Generation

- Emit `V:1`, restrict `T` to `WPA` or `nopass`, and set `U` to the public HTTPS domain of the console.
- Use error-correction level M with a 4-module quiet zone and dark modules on a white background. Keep payloads compact: typical 100–150-byte payloads fit QR versions 6–8 and scan reliably off phone screens.
- Because the code contains the plaintext Wi-Fi password, render it only on explicit user demand, never log it, and never persist rendered QR images.

### HTTPS and nginx

- Use a certificate issued by a public CA whose SAN covers the hostname in `U`, and serve the full chain (`fullchain.pem`).
- Never return HTTP 301 or 302 under `/api/v1/aiot/`. Firmware disables HTTP redirects, so trailing-slash or HTTP-to-HTTPS redirects fail closed.
- Expose the five device endpoints in Section 2 of [Rodak AIoT v1](rodak-aiot-contract-v1.md) from the domain root.

### Realtime Voice

- Return a `wss://` voice URL from `bootstrap` or `status` backed by a public-CA certificate.
- Configure `proxy_http_version 1.1`, `Upgrade`, and `Connection` headers on the voice route in nginx. Set `proxy_read_timeout` above 30 seconds because the device sends a ping every 30 seconds.
- Follow the wire protocol in [Rodak realtime voice v1](rodak-realtime-voice-contract-v1.md).

### MQTT

- When no server certificate is pinned, current firmware connects to `unifiedMqtt` over plaintext `mqtt://`, ignores the `transport` field, and skips broker certificate checks. `unifiedMqtt` must point to the plaintext broker listener (typically port 1883 in EMQX). v1 does not require MQTT over TLS.
- Risk note: the MQTT password defaults to the device access token and crosses the network in plaintext. On public-internet deployments, keep access-token lifetimes short and scope broker ACLs strictly to per-device topics.

## Scan Service and Settings Page

`rodakos_modules/rodakos_camera/phone_os/setup_qr_scan_service.cc` runs the entire scan loop on a single background task with a 12 KiB PSRAM stack:

1. Acquire exclusive audio focus and release audio codecs (matching the Camera app) to reserve internal DMA headroom for the DVP camera driver.
2. Open a 320×240 preview under the `kLocal` lease. If the Camera app or remote stream already holds the camera, return `qr_camera_busy` without preempting the active lease.
3. Sample a fresh frame every 150 ms into `SetupQrDecoder` and yield 20 ms between decode attempts. Return `qr_camera_unavailable` if no frame arrives within 5 seconds or preview fails, and return `qr_scan_timeout` after 90 seconds without a match.
4. On decode success, stop the camera, release audio focus, and free decoder buffers before parsing the payload. Camera buffers and Wi-Fi/TLS stacks never overlap in RAM.
5. Enter confirmation state. The UI snapshot exposes only the SSID, open-network boolean, and server `host[:port]`, omitting the password.
6. After user confirmation, `app_main` saves the configuration on its internal RAM stack. If the save succeeds, the scan worker waits for Wi-Fi to disconnect. Then `app_main` calls `Connect()` on its internal RAM stack because the Wi-Fi trial reads and writes NVS. If the bootstrap URL changed, firmware calls `UnifiedMqttService::RequestCredentialRefresh()` to reboot.
7. Cancel, navigating away, or pressing Back stops the camera within one poll cycle and wipes any parsed payload.

The Settings page (`rodakos_modules/rodakos_apps/apps/settings/settings_setup_qr_page.cc`, compiled by `rodakos_apps` only when the `camera` Stage A feature is enabled) adds **Scan QR for Wi-Fi & Server** at the bottom of the **Connect Rodak** page. It hides that entry whenever a server certificate is pinned or the trust record is unreadable. The full-screen view renders `Opening camera → Scanning (inspected frame count) → Confirm → Saving → Result` from the service snapshot, maps every error code to a localized prompt, and omits **Rescan** for `qr_server_pinned` and `qr_state_uncertain`.

## Hardware Acceptance

Pending execution on BigSmart hardware:

- Measure time from opening the scan page to first camera frame, plus working distance and decode latency for level-M version 5–8 codes under indoor lighting.
- Check `internal_free` and `internal_largest` in `Main health` during scanning and after camera teardown, confirming the largest internal block returns above the 8 KiB threshold.
- Confirm that Cancel, Back, and timeout all stop the camera cleanly and allow reopening the Camera app afterward.
- Confirm that `qr_server_changed` reboots the device, connects to the new server, and displays a pairing code, while `qr_server_unchanged` preserves existing binding.
- Confirm that pinned devices hide the entry while `WIFI:` codes still update Wi-Fi only.
- Confirm that cutting power mid-save triggers `serial_prov/pending` cleanup on the next boot, clearing Wi-Fi and resetting the bootstrap URL.

## Test Vectors

Normalized URLs below omit the common `/api/v1/aiot/devices/bootstrap` suffix for brevity.

| # | Payload | Result |
| --- | --- | --- |
| 1 | `RODAK:V:1;S:HomeNet;T:WPA;P:s3cret-pass;U:https://ic.example.com;;` | Valid. SSID `HomeNet`, URL `https://ic.example.com` |
| 2 | `RODAK:V:1;S:Cafe\;2F;T:nopass;U:https://IC.Example.com:8443/api/v1/aiot/devices/bootstrap;;` | Valid. SSID `Cafe;2F` (open network), URL `https://ic.example.com:8443` |
| 3 | `RODAK:U:https://ic.example.com:443/;T:wpa;P:s3cret-pass;S:HomeNet;V:1;;` | Valid. Arbitrary field order, URL `https://ic.example.com` |
| 4 | `RODAK:V:1;S:HomeNet;T:WPA;P:s3cret-pass;U:http://ic.example.com;;` | `qr_url_insecure` |
| 5 | `RODAK:V:1;S:HomeNet;T:WPA;P:s3cret-pass;U:https://192.168.1.10;;` | `qr_url_invalid` |
| 6 | `RODAK:V:1;S:HomeNet;T:WPA;P:s3cret-pass;U:https://ic.example.com/xiaozhi/ota/;;` | `qr_url_legacy` |
| 7 | `RODAK:V:2;S:HomeNet;T:WPA;P:s3cret-pass;U:https://ic.example.com;;` | `qr_version_unsupported` |
| 8 | `RODAK:V:1;S:HomeNet;T:WPA;P:short;U:https://ic.example.com;;` | `qr_password_invalid` |
| 9 | `RODAK:V:1;S:HomeNet;S:Other;T:WPA;P:s3cret-pass;U:https://ic.example.com;;` | `qr_syntax_invalid` |
| 10 | `RODAK:V:1;S:HomeNet;T:WEP;P:s3cret-pass;U:https://ic.example.com;;` | `qr_auth_unsupported` |
| 11 | `RODAK:V:1;S:HomeNet;T:WPA;P:s3cret-pass;U:https://ic.example.com` | `qr_syntax_invalid` (missing trailing `;;`) |
| 12 | `WIFI:T:WPA;S:"HomeNet";P:s3cret-pass;;` | Valid, Wi-Fi only. SSID `HomeNet` |
| 13 | `https://ic.example.com` | `qr_not_provisioning` |

## Firmware Implementation

1. Parser `ParseSetupQr()` (completed): pure function reusing serial bootstrap URL normalization and tested on host against the 13 vectors above.
2. Decoder `SetupQrDecoder` (completed): converts camera RGB565 frames to grayscale and decodes with quirc using PSRAM buffers.
3. Scan service and Settings UI (completed, pending hardware acceptance): see "Scan Service and Settings Page".
4. Persistence `ApplySetupQrProvisioning` (completed): runs transaction logic against the `SetupQrProvisioningStore` interface with host fault-injection tests on every write step, while `DeviceSetupQrProvisioningStore` wraps `WiFiConfig`, the recovery marker, and `DeviceCloudConfigService`.

## Decoder and quirc

`rodakos_modules/quirc/` (compiled conditionally with the `camera` Stage A feature) vendors the unmodified `lib/` source and license from ESP-IDF component registry `espressif/quirc` 1.2.0 (upstream [dlbeer/quirc](https://github.com/dlbeer/quirc), ISC license). Firmware vendors it directly rather than through `idf_component.yml` because registry dependencies mutate `dependencies.lock`, which the Camera overlay rejects when unreviewed. `rodakos_modules/quirc/provenance.json` records the upstream archive digest and LF-normalized SHA-256 of each file. Build flags match upstream: `QUIRC_FLOAT_TYPE=float` and `QUIRC_USE_TGMATH`.

`rodakos_modules/rodakos_camera/phone_os/setup_qr_decoder.cc` wraps quirc:

- Convert little-endian RGB565 (`stride` in bytes) to 8-bit BT.601 luma with white mapped to 255.
- Return the first decoded symbol, retrying once with horizontal mirroring if needed. Drop any payload over 512 bytes.
- Allocate all working buffers on the heap so `CONFIG_SPIRAM_USE_MALLOC` places them in PSRAM. `QUIRC_MAX_REGIONS` is 254 and writes region labels in place inside the image buffer. A 320×240 decode uses ~105 KB: 76,800 B image, ~12 KB `struct quirc`, ~13 KB `quirc_code` + `quirc_data`, and ~2.5 KB flood-fill stack. Xtensa struct sizes match or stay below those 64-bit host measurements, and `Release()` frees every buffer.
- Zero `quirc_data` immediately after each decode so reusable buffers never retain Wi-Fi passwords.
- Upstream measurements show `quirc_end` and `quirc_decode` consume ~10 KiB of stack on Xtensa. Callers must invoke the decoder from a dedicated task with at least 12 KiB of stack, never from LVGL or camera callbacks.

### Flash and RAM Delta

Two ESP-IDF 6.0.2 builds ran on 2026-11-20 against the same workspace. The second build added one `volatile`-guarded unreachable call to force-link the decoder and parser for `esp_idf_size --diff`, then removed that temporary probe.

| Metric | Baseline | With Decoder Linked | Delta |
| --- | --- | --- | --- |
| Image (`esp_idf_size`) | 7,182,809 B | 7,207,405 B | +24,596 B |
| `libquirc.a` contribution | — | — | +17,010 B (12,946 B code, 4,064 B `version_db` constants) |
| `libmain.a` contribution | — | — | +6,900 B (decoder, parser, template instantiations) |
| IRAM | 16,384 B (100%) | 16,384 B | 0 |
| DIRAM `.bss` | 27,496 B | 27,512 B | +16 B |

The ~24 KB delta consumes 0.18% of `ota_0` (13.3125 MiB). IRAM stays unchanged, static internal `.bss` grows by 16 B, and large runtime buffers allocate on demand in PSRAM.

A third build in the same workspace added the scan service and Settings page (compared against "With Decoder Linked" above):

| Metric | With Decoder Linked | Complete QR Feature | Delta |
| --- | --- | --- | --- |
| Image | 7,207,405 B | 7,226,105 B | +18,700 B |
| IRAM | 16,384 B (100%) | 16,384 B | 0 |
| DIRAM `.bss` | 27,512 B | 27,784 B | +272 B (service instance) |

Relative to the initial baseline, the complete QR provisioning feature adds +43,296 B of Flash, +288 B of static internal RAM, and 0 B of IRAM.

### Host Tests

`tests/setup_qr_decoder/` compiles the exact firmware quirc source on host. It covers the upstream `test of quirc` fixture, grayscale and 320×240 RGB565 frames carrying a version-5 level-M `RODAK:` payload, and padded RGB565 row strides. It also tests mirrored codes, buffer reuse across frame dimensions, blank frames, and invalid geometry arguments. Committed PGM fixtures under `fixtures/` come from `generate_fixtures.py` (segno 1.6.6), so running the host suite needs no QR encoder library.

On its initial `quirc_resize`, quirc calls `memcpy` with a null pointer and zero length. The call is benign in practice, though it trips UBSan `nonnull-attribute`. The test target disables only that check on `quirc.c` without modifying vendored upstream source.
