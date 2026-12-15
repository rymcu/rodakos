# Production OTA Signing

This procedure keeps the production private key on an offline signing host. The build host, the
repository, firmware images, OTA packages and the Rodak server receive only the public key.
Development test keys under `build/test-keys/` never qualify a release.

## Roles

| Host | Holds | Does |
| ---- | ----- | ---- |
| Offline signing host | RSA-2048 private key | Generates the key pair once and signs one payload per Rodak task |
| Build host | Public key PEM | Builds main and Recovery, packages, writes signing requests, attaches signatures |
| Rodak | Nothing secret | Accepts the signed manifest per task through `server:attachOtaTaskSignature` |

## 1. Generate the key pair (offline host, once)

```sh
openssl genpkey -algorithm RSA -pkeyopt rsa_keygen_bits:2048 -aes-256-cbc -out rodak-ota-release-private.pem
openssl pkey -in rodak-ota-release-private.pem -pubout -out rodak-ota-release-public.pem
openssl pkey -pubin -in rodak-ota-release-public.pem -outform DER | openssl dgst -sha256
```

`-aes-256-cbc` encrypts the private key with a passphrase. OpenSSL asks for it here and at every
signature. Store the passphrase apart from the key file.

The last line prints the key fingerprint. Firmware embeds it as `RODAK_OTA_TRUST:<fingerprint>`,
and signed manifests carry it as `signingKeyId`. Record the fingerprint with the release. Move only
`rodak-ota-release-public.pem` to the build host. Keep at least two sealed offline backups of the
private key. If you lose it, every installed Recovery needs a new wired migration.

## 2. Build with the public key (build host)

Configure both BigSmart projects with the production public key and package without any private key:

```powershell
.\build_ota_bundle.ps1 `
  -VerificationKeyPath C:\secure\rodak-ota-release-public.pem `
  -SigningTaskNo <rodak-taskNo> `
  -SigningVersion <compiled-version> `
  -OfflineSigning
```

`-OfflineSigning` refuses `-SigningKeyPath`. It writes `signing-request.json` inside the package
directory and stops before `verify-package`, so operators cannot flash or upload the unsigned
package by mistake. The request contains the exact UTF-8 `payload` that the device checks:

```text
rodakos-ota-v2
rymcu-bigsmart
ota_0
rsa2048-sha256
<taskNo>
<version>
<fileSize>
<lowercase SHA-256>
```

For 4 MiB Direct A/B boards and declarative products, pass `--product-key <productKey>` and
`--target-slot ota_ab` to `tools/ota_security.py` (`signing-request`, `attach-signature`, `sign`,
`verify`, and `verify-package`). Those values replace `rymcu-bigsmart` and `ota_0` in the signed
payload.

A changed production key changes the trust anchor in Recovery. Recovery is immutable for normal
OTA, so the first production build needs a wired Recovery migration. Back up the full flash, flash
the merged image, then read both partitions from flash and compare them (step 5).

## 3. Sign one payload (offline host)

Copy only `signing-request.json` to the offline host. Write its `payload` field byte for byte, with
no added newline conversion, and sign it:

```sh
python3 -c "import json;open('payload.txt','w',newline='').write(json.load(open('signing-request.json'))['payload'])"
openssl dgst -sha256 -sign rodak-ota-release-private.pem -out signature.bin payload.txt
python3 -c "print(open('signature.bin','rb').read().hex(), end='')" > signature.hex
```

Before you sign, check that `taskNo`, `version`, `fileSize`, and `checksumValue` in the
request match the intended release. Copy only `signature.hex` back to the build host.

## 4. Attach and check (build host)

```powershell
python tools/ota_security.py attach-signature --manifest <pkg>\manifest.json `
  --public-key C:\secure\rodak-ota-release-public.pem --image <pkg>\rodakos.bin `
  --task <rodak-taskNo> --version <compiled-version> --signature signature.hex
python tools/ota_security.py verify-package --directory <pkg>
```

`attach-signature` checks the signature against the public key before writing the manifest. A
signature for a different task, version, image, or key fails. For a Rodak OTA, attach the same
signed manifest with `server:attachOtaTaskSignature` and pass the public key so Rodak checks it
too. A Rodak retry creates a new `taskNo` and needs a new signature.

## 5. Read back after a wired flash

After a wired migration, read the installed regions from flash and compare them with the package:

```powershell
python -m esptool --chip esp32s3 -p COM3 read-flash 0x20000 0x280000 recovery-readback.bin
python -m esptool --chip esp32s3 -p COM3 read-flash 0x2a0000 0xd50000 app-readback.bin
```

The first `rodakos_recovery.bin`-sized bytes of `recovery-readback.bin` must match
`rodakos_recovery.bin`. The first `rodakos.bin`-sized bytes of `app-readback.bin` must match
`rodakos.bin`. Both images must contain `RODAK_OTA_TRUST:<production fingerprint>`.
`flash_and_test.ps1 -VerifyOnly` must then pass.

## Status

The offline tooling and procedure exist. No production key exists or runs on hardware yet. The
production-root gate in [OTA release readiness](ota-release-readiness.md) stays open until a
device runs a production-signed Recovery and main image, passes readback, and completes a Rodak OTA
signed on the offline host.
