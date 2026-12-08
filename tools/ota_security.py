"""Sign OTA manifests and generate the firmware's public trust anchor."""

import argparse
import hashlib
import json
from pathlib import Path
import re

from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import padding, rsa

ALGORITHM = "rsa2048-sha256"
DEFAULT_PRODUCT_KEY = "rymcu-bigsmart"
DEFAULT_TARGET_SLOT = "ota_0"
VALID_TARGET_SLOTS = ("ota_0", "ota_ab")
PRODUCT_KEY_PATTERN = re.compile(r"^[a-z0-9]+(-[a-z0-9]+)+$")
PREFIX = f"rodakos-ota-v2\n{DEFAULT_PRODUCT_KEY}\n{DEFAULT_TARGET_SLOT}\n{ALGORITHM}\n"
FAULT_MARKER = b"RODAKOS_RELEASE_FAULT_INJECTION_ACTIVE"


def resolve_target(manifest, product_key=None, target_slot=None):
    pk = manifest.get("productKey", DEFAULT_PRODUCT_KEY) if product_key is None else product_key
    slot = manifest.get("targetSlot", DEFAULT_TARGET_SLOT) if target_slot is None else target_slot
    if not isinstance(pk, str) or len(pk) > 64 or not PRODUCT_KEY_PATTERN.fullmatch(pk):
        raise ValueError("Invalid productKey")
    if not isinstance(slot, str) or slot not in VALID_TARGET_SLOTS:
        raise ValueError("Invalid targetSlot")
    return pk, slot


def public_key(path):
    key = serialization.load_pem_public_key(Path(path).read_bytes())
    if not isinstance(key, rsa.RSAPublicKey) or key.key_size != 2048:
        raise ValueError("Verification key must be an RSA-2048 public key")
    return key


def key_id(key):
    return hashlib.sha256(key.public_bytes(
        serialization.Encoding.DER, serialization.PublicFormat.SubjectPublicKeyInfo)).hexdigest()


def payload(manifest, product_key=None, target_slot=None):
    pk, slot = resolve_target(manifest, product_key, target_slot)
    if type(manifest.get("manifestVersion")) is not int or manifest["manifestVersion"] != 2:
        raise ValueError("manifestVersion must equal 2")
    for field, limit in (("taskNo", 95), ("version", 127)):
        value = manifest.get(field)
        if not isinstance(value, str) or not 0 < len(value.encode("utf-8")) <= limit:
            raise ValueError(f"Invalid {field}")
        if any(ord(ch) < 32 or ord(ch) == 127 for ch in value):
            raise ValueError(f"Control character in {field}")
    size = manifest.get("fileSize")
    if type(size) is not int or not 0 < size <= 0xD50000:
        raise ValueError("Invalid fileSize")
    if manifest.get("checksumType") != "sha256" or not re.fullmatch(
            "[0-9a-f]{64}", manifest.get("checksumValue", "")):
        raise ValueError("Invalid SHA-256 checksum")
    return (
        f"rodakos-ota-v2\n{pk}\n{slot}\n{ALGORITHM}\n"
        f'{manifest["taskNo"]}\n{manifest["version"]}\n{size}\n'
        + manifest["checksumValue"] + "\n"
    ).encode("utf-8")


def check_image(manifest, path):
    data = Path(path).read_bytes()
    if len(data) != manifest["fileSize"] or hashlib.sha256(data).hexdigest() != manifest["checksumValue"]:
        raise ValueError("Image size or SHA-256 does not match manifest")


def verify(manifest, key, image=None, product_key=None, target_slot=None):
    data = payload(manifest, product_key=product_key, target_slot=target_slot)
    if manifest.get("signatureType") != ALGORITHM or not re.fullmatch(
            "[0-9a-f]{512}", manifest.get("signatureValue", "")):
        raise ValueError("Missing or malformed signature")
    if manifest.get("signingKeyId") != key_id(key):
        raise ValueError("Signing key does not match verification key")
    key.verify(bytes.fromhex(manifest["signatureValue"]), data, padding.PKCS1v15(), hashes.SHA256())
    if image:
        check_image(manifest, image)


def signing_request(manifest, image, task, version, product_key=None, target_slot=None):
    """Return the exact bytes an offline signer must sign; the image never leaves the build host."""
    pk, slot = resolve_target(manifest, product_key, target_slot)
    data = Path(image).read_bytes()
    request = dict(manifestVersion=manifest.get("manifestVersion"), taskNo=task, version=version,
                   fileSize=len(data), checksumType="sha256",
                   checksumValue=hashlib.sha256(data).hexdigest())
    if pk != DEFAULT_PRODUCT_KEY or "productKey" in manifest:
        request["productKey"] = pk
    if slot != DEFAULT_TARGET_SLOT or "targetSlot" in manifest:
        request["targetSlot"] = slot
    if request["checksumValue"] != manifest.get("checksumValue") or request["fileSize"] != manifest.get("fileSize"):
        raise ValueError("Image size or SHA-256 does not match manifest")
    request["payload"] = payload(request, product_key=pk, target_slot=slot).decode("utf-8")
    return request


def attach_signature(manifest, key, task, version, signature_hex, image, product_key=None, target_slot=None):
    """Merge an offline signature into the manifest only after it verifies against the trust anchor."""
    pk, slot = resolve_target(manifest, product_key, target_slot)
    signed = dict(manifest, taskNo=task, version=version, signatureType=ALGORITHM,
                  signatureValue=signature_hex.strip().lower(), signingKeyId=key_id(key))
    if pk != DEFAULT_PRODUCT_KEY or "productKey" in manifest:
        signed["productKey"] = pk
    if slot != DEFAULT_TARGET_SLOT or "targetSlot" in manifest:
        signed["targetSlot"] = slot
    verify(signed, key, image, product_key=pk, target_slot=slot)
    return signed


def write_json(path, value):
    path = Path(path)
    temporary = path.with_suffix(path.suffix + ".part")
    temporary.write_text(json.dumps(value, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
    temporary.replace(path)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    header = commands.add_parser("key-header")
    header.add_argument("--public-key", default="")
    header.add_argument("--output", required=True)
    for action in ("sign", "verify"):
        sub = commands.add_parser(action)
        sub.add_argument("--manifest", required=True)
        sub.add_argument("--public-key", required=True)
        sub.add_argument("--image", required=True)
        sub.add_argument("--product-key", default=DEFAULT_PRODUCT_KEY)
        sub.add_argument("--target-slot", default=DEFAULT_TARGET_SLOT, choices=VALID_TARGET_SLOTS)
        if action == "sign":
            sub.add_argument("--private-key", required=True)
            sub.add_argument("--task", required=True)
            sub.add_argument("--version", required=True)
    request = commands.add_parser("signing-request",
                                  help="Write the payload an offline signer signs; needs no private key")
    request.add_argument("--manifest", required=True)
    request.add_argument("--image", required=True)
    request.add_argument("--task", required=True)
    request.add_argument("--version", required=True)
    request.add_argument("--output", required=True)
    request.add_argument("--product-key", default=DEFAULT_PRODUCT_KEY)
    request.add_argument("--target-slot", default=DEFAULT_TARGET_SLOT, choices=VALID_TARGET_SLOTS)
    attach = commands.add_parser("attach-signature",
                                 help="Verify an offline signature with the public key and merge it")
    attach.add_argument("--manifest", required=True)
    attach.add_argument("--public-key", required=True)
    attach.add_argument("--image", required=True)
    attach.add_argument("--task", required=True)
    attach.add_argument("--version", required=True)
    attach.add_argument("--signature", required=True, help="File holding 512 lowercase hex characters")
    attach.add_argument("--product-key", default=DEFAULT_PRODUCT_KEY)
    attach.add_argument("--target-slot", default=DEFAULT_TARGET_SLOT, choices=VALID_TARGET_SLOTS)
    package = commands.add_parser("verify-package")
    package.add_argument("--directory", required=True)
    package.add_argument("--allow-faults", action="store_true")
    package.add_argument("--product-key", default=None)
    package.add_argument("--target-slot", default=None, choices=VALID_TARGET_SLOTS)
    args = parser.parse_args()
    if args.command == "key-header":
        key = public_key(args.public_key) if args.public_key else None
        pem = key.public_bytes(serialization.Encoding.PEM, serialization.PublicFormat.SubjectPublicKeyInfo).decode() if key else ""
        marker = "RODAK_OTA_TRUST:" + (key_id(key) if key else "unconfigured")
        Path(args.output).write_text(
            '#pragma once\ninline constexpr char kOtaPublicKeyPem[] = ' + json.dumps(pem) + ';\n'
            + 'inline constexpr char kOtaTrustMarker[] = ' + json.dumps(marker) + ';\n', encoding="utf-8")
        return
    if args.command == "verify-package":
        directory = Path(args.directory)
        manifest = json.loads((directory / "manifest.json").read_text(encoding="utf-8-sig"))
        name = manifest["fileName"]
        if Path(name).name != name:
            raise ValueError("Package image must be a basename")
        key = public_key(directory / "ota-public.pem")
        verify(manifest, key, directory / name,
               product_key=args.product_key, target_slot=args.target_slot)
        if manifest.get("otaJournalSchemaVersion") != 1:
            raise ValueError("Unsupported Recovery journal ABI")
        image = (directory / name).read_bytes()
        # esp_app_desc_t follows the 24-byte image header and first 8-byte segment header.
        if len(image) < 80 or image[0] != 0xe9 or int.from_bytes(image[32:36], "little") != 0xabcd5432:
            raise ValueError("Missing ESP application descriptor")
        compiled_version = image[48:80].split(b"\0", 1)[0].decode("utf-8")
        if compiled_version != manifest["version"]:
            raise ValueError("Signed version does not match embedded application descriptor")
        marker = ("RODAK_OTA_TRUST:" + key_id(key)).encode()
        fault_build = False
        for file in (name, "rodakos_recovery.bin"):
            data = (directory / file).read_bytes()
            if marker not in data:
                raise ValueError(f"Unmatched trust anchor: {file}")
            fault_build = fault_build or FAULT_MARKER in data
        if fault_build != manifest.get("releaseFaultInjection", False):
            raise ValueError("Binary and manifest fault-injection flavor disagree")
        if fault_build and not (args.allow_faults and manifest.get("developmentPackage") is True
                                and manifest.get("buildFlavor") == "release-fault-test"):
            raise ValueError("Fault-injection packages require an explicit development test opt-in")
        return
    manifest = json.loads(Path(args.manifest).read_text(encoding="utf-8-sig"))
    if args.command == "signing-request":
        write_json(args.output, signing_request(
            manifest, args.image, args.task, args.version,
            product_key=args.product_key, target_slot=args.target_slot))
        return
    key = public_key(args.public_key)
    if args.command == "attach-signature":
        signature = Path(args.signature).read_text(encoding="ascii")
        write_json(args.manifest, attach_signature(
            manifest, key, args.task, args.version, signature, args.image,
            product_key=args.product_key, target_slot=args.target_slot))
        return
    if args.command == "sign":
        private = serialization.load_pem_private_key(Path(args.private_key).read_bytes(), password=None)
        if not isinstance(private, rsa.RSAPrivateKey) or private.key_size != 2048 or key_id(private.public_key()) != key_id(key):
            raise ValueError("Private key must match the configured RSA-2048 trust anchor")
        pk, slot = resolve_target(manifest, args.product_key, args.target_slot)
        manifest.update(taskNo=args.task, version=args.version)
        if pk != DEFAULT_PRODUCT_KEY or "productKey" in manifest:
            manifest["productKey"] = pk
        if slot != DEFAULT_TARGET_SLOT or "targetSlot" in manifest:
            manifest["targetSlot"] = slot
        check_image(manifest, args.image)
        signature = private.sign(
            payload(manifest, product_key=pk, target_slot=slot), padding.PKCS1v15(), hashes.SHA256())
        manifest.update(signatureType=ALGORITHM, signatureValue=signature.hex(), signingKeyId=key_id(key))
        verify(manifest, key, args.image, product_key=pk, target_slot=slot)
        write_json(args.manifest, manifest)
    else:
        verify(manifest, key, args.image,
               product_key=args.product_key, target_slot=args.target_slot)


if __name__ == "__main__":
    main()
