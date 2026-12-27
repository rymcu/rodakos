#!/usr/bin/env python3
"""Generate deterministic ephemeral RSA-2048 test keypairs for tests/miniapp_sandbox."""

from __future__ import annotations

import hashlib
import json
from pathlib import Path
import sys

from cryptography.hazmat.primitives import serialization
from cryptography.hazmat.primitives.asymmetric import rsa


def make_keypair() -> tuple[str, str, str]:
    priv = rsa.generate_private_key(public_exponent=65537, key_size=2048)
    priv_pem = priv.private_bytes(
        serialization.Encoding.PEM,
        serialization.PrivateFormat.TraditionalOpenSSL,
        serialization.NoEncryption(),
    ).decode("ascii")
    pub_pem = priv.public_key().public_bytes(
        serialization.Encoding.PEM,
        serialization.PublicFormat.SubjectPublicKeyInfo,
    ).decode("ascii")
    pub_der = priv.public_key().public_bytes(
        serialization.Encoding.DER,
        serialization.PublicFormat.SubjectPublicKeyInfo,
    )
    key_id = hashlib.sha256(pub_der).hexdigest()
    return priv_pem, pub_pem, key_id


def main() -> int:
    out_dir = Path(sys.argv[1])
    out_dir.mkdir(parents=True, exist_ok=True)
    trusted_priv, trusted_pub, trusted_id = make_keypair()
    wrong_priv, wrong_pub, wrong_id = make_keypair()

    lines = [
        "#pragma once",
        f"inline constexpr char kTrustedPrivatePem[] = {json.dumps(trusted_priv)};",
        f"inline constexpr char kTrustedPublicPem[] = {json.dumps(trusted_pub)};",
        f"inline constexpr char kTrustedKeyId[] = {json.dumps(trusted_id)};",
        f"inline constexpr char kWrongPrivatePem[] = {json.dumps(wrong_priv)};",
        f"inline constexpr char kWrongPublicPem[] = {json.dumps(wrong_pub)};",
        f"inline constexpr char kWrongKeyId[] = {json.dumps(wrong_id)};",
        "",
    ]
    (out_dir / "miniapp_test_keys.h").write_text("\n".join(lines), encoding="utf-8")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
