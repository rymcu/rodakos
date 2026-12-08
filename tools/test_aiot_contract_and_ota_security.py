"""Unit tests for multi-product AIoT v1 contract schemas and OTA v2 signing."""

from __future__ import annotations

import copy
import hashlib
import importlib
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

from cryptography.exceptions import InvalidSignature
from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import padding, rsa
from jsonschema import Draft202012Validator
from referencing import Registry, Resource

TOOLS_DIR = Path(__file__).resolve().parent
if str(TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(TOOLS_DIR))
contract_checker = importlib.import_module("check_aiot_contract")
ota = importlib.import_module("ota_security")


def build_aiot_validators():
    schema_dir = contract_checker.SCHEMAS
    schemas = {
        path.name.removesuffix(".schema.json"): contract_checker.load_json(path)
        for path in sorted(schema_dir.glob("*.schema.json"))
    }
    registry = Registry()
    for name, schema in schemas.items():
        resource = Resource.from_contents(schema)
        registry = registry.with_resource(schema["$id"], resource)
        registry = registry.with_resource(f"{name}.schema.json", resource)
    validators = {
        name: Draft202012Validator(schema, registry=registry)
        for name, schema in schemas.items()
    }
    return schemas, validators


def validate_payload(schema_name: str, payload: dict, schemas: dict, validators: dict) -> list[str]:
    errors = [err.message for err in validators[schema_name].iter_errors(payload)]
    errors.extend(contract_checker.extension_errors(schemas[schema_name], payload, schemas))
    return errors


class ContractMultiProductAndSensorTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.schemas, cls.validators = build_aiot_validators()
        cls.valid_dir = contract_checker.EXAMPLES / "valid"

    def test_contract_checker_passes_all_contracts_and_public_text(self):
        self.assertEqual(contract_checker.main(), 0)

    def test_product_keys_accepted_across_identity_schemas(self):
        max_len_key = "rymcu-" + ("a" * 56) + "-1"
        self.assertEqual(len(max_len_key), 64)
        valid_keys = (
            "rymcu-bigsmart",
            "rymcu-esp32-devkitc",
            "rymcu-esp32c3-devkitm-1",
            "rymcu-esp32s3-devkitc-1",
            "custom-iot-node-v2",
            max_len_key,
        )
        bootstrap_base = contract_checker.load_json(self.valid_dir / "bootstrap.legacy.json")
        binding_req_base = contract_checker.load_json(self.valid_dir / "binding-request.rodakos.json")
        binding_status_base = contract_checker.load_json(self.valid_dir / "binding-status.pending.json")
        refresh_base = contract_checker.load_json(self.valid_dir / "token-refresh-request.rodakos.json")
        token_resp_base = contract_checker.load_json(self.valid_dir / "token-response.legacy.json")

        for pk in valid_keys:
            with self.subTest(product_key=pk):
                boot = copy.deepcopy(bootstrap_base)
                boot["productKey"] = pk
                boot["productKeys"] = ["rymcu-bigsmart", pk] if pk != "rymcu-bigsmart" else [pk]
                self.assertEqual(validate_payload("bootstrap", boot, self.schemas, self.validators), [])

                req = copy.deepcopy(binding_req_base)
                req["productKey"] = pk
                req["product_key"] = pk
                req["credentialKey"] = pk
                req["board"]["productKey"] = pk
                self.assertEqual(validate_payload("binding-request", req, self.schemas, self.validators), [])

                status = copy.deepcopy(binding_status_base)
                status["productKey"] = pk
                self.assertEqual(validate_payload("binding-status", status, self.schemas, self.validators), [])

                refresh = copy.deepcopy(refresh_base)
                refresh["productKey"] = pk
                self.assertEqual(validate_payload("token-refresh-request", refresh, self.schemas, self.validators), [])

                resp = copy.deepcopy(token_resp_base)
                resp["productKey"] = pk
                resp["credentialKey"] = pk
                self.assertEqual(validate_payload("token-response", resp, self.schemas, self.validators), [])

    def test_malformed_or_conflicting_product_keys_rejected(self):
        too_long_key = "rymcu-" + ("a" * 57) + "-1"
        self.assertEqual(len(too_long_key), 65)
        bad_keys = (
            "",
            "singleword",
            "rymcu_bigsmart",
            "RYMCU-BIGSMART",
            "-rymcu-esp32",
            "rymcu-esp32-",
            "rymcu--esp32",
            "rymcu-esp32.v1",
            too_long_key,
        )
        refresh_base = contract_checker.load_json(self.valid_dir / "token-refresh-request.rodakos.json")
        for bad in bad_keys:
            with self.subTest(bad_key=bad):
                refresh = copy.deepcopy(refresh_base)
                refresh["productKey"] = bad
                self.assertNotEqual(
                    validate_payload("token-refresh-request", refresh, self.schemas, self.validators), []
                )

        boot = contract_checker.load_json(self.valid_dir / "bootstrap.legacy.json")
        boot["productKey"] = "rymcu-esp32c3-devkitm-1"
        boot["productKeys"] = ["rymcu-bigsmart"]
        self.assertNotEqual(validate_payload("bootstrap", boot, self.schemas, self.validators), [])

        req = contract_checker.load_json(self.valid_dir / "binding-request.rodakos.json")
        req["productKey"] = "rymcu-esp32-devkitc"
        req["credentialKey"] = "rymcu-esp32c3-devkitm-1"
        self.assertNotEqual(validate_payload("binding-request", req, self.schemas, self.validators), [])

    def test_sensors_and_capabilities_rules(self):
        telemetry_base = contract_checker.load_json(self.valid_dir / "telemetry.no-battery.json")
        telemetry_ok = copy.deepcopy(telemetry_base)
        telemetry_ok["sensors"] = {
            "temperature_c": -40.0,
            "humidity_rh": 100.0,
            "temp_humidity": {
                "status": "ok",
                "model": "sht3x",
                "address": "0x45",
                "temperature_c": -40.0,
                "humidity_rh": 100.0,
            },
        }
        self.assertEqual(validate_payload("telemetry", telemetry_ok, self.schemas, self.validators), [])

        for bad_status in ("offline", "error"):
            with self.subTest(status=bad_status):
                guessed_nested = copy.deepcopy(telemetry_base)
                guessed_nested["sensors"] = {
                    "temp_humidity": {"status": bad_status, "humidity_rh": 50.0},
                }
                self.assertNotEqual(
                    validate_payload("telemetry", guessed_nested, self.schemas, self.validators), []
                )
                guessed_top = copy.deepcopy(telemetry_base)
                guessed_top["sensors"] = {
                    "temperature_c": 22.0,
                    "temp_humidity": {"status": bad_status},
                }
                self.assertNotEqual(
                    validate_payload("telemetry", guessed_top, self.schemas, self.validators), []
                )

        mismatched = copy.deepcopy(telemetry_ok)
        mismatched["sensors"]["temp_humidity"]["temperature_c"] = 25.0
        self.assertNotEqual(validate_payload("telemetry", mismatched, self.schemas, self.validators), [])

        shadow_offline = {
            "firmware": "1.5.0",
            "sensors": {"temp_humidity": {"status": "offline"}},
            "capabilities": {
                "profile": "headless-aiot",
                "ota_mode": "direct-ab",
                "features": ["light", "button", "sensor.temp_humidity"],
            },
        }
        self.assertEqual(validate_payload("shadow-report", shadow_offline, self.schemas, self.validators), [])

        duplicate_features = copy.deepcopy(shadow_offline)
        duplicate_features["capabilities"]["features"] = ["light", "light"]
        self.assertNotEqual(
            validate_payload("shadow-report", duplicate_features, self.schemas, self.validators), []
        )


class OtaMultiProductSigningTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.private_key = rsa.generate_private_key(public_exponent=65537, key_size=2048)
        cls.public_key = cls.private_key.public_key()

    def setUp(self):
        self.temp_dir = tempfile.TemporaryDirectory()
        self.root = Path(self.temp_dir.name)
        self.image_bytes = b"rodakos-headless-firmware" * 64
        self.image_path = self.root / "rodakos.bin"
        self.image_path.write_bytes(self.image_bytes)
        self.priv_path = self.root / "ota-private.pem"
        self.pub_path = self.root / "ota-public.pem"
        self.priv_path.write_bytes(
            self.private_key.private_bytes(
                serialization.Encoding.PEM,
                serialization.PrivateFormat.PKCS8,
                serialization.NoEncryption(),
            )
        )
        self.pub_path.write_bytes(
            self.public_key.public_bytes(
                serialization.Encoding.PEM,
                serialization.PublicFormat.SubjectPublicKeyInfo,
            )
        )
        self.base_manifest = {
            "manifestVersion": 2,
            "fileName": "rodakos.bin",
            "taskNo": "ota_1796800000000_1234abcd",
            "version": "1.5.0",
            "fileSize": len(self.image_bytes),
            "checksumType": "sha256",
            "checksumValue": hashlib.sha256(self.image_bytes).hexdigest(),
        }

    def tearDown(self):
        self.temp_dir.cleanup()

    def test_default_payload_matches_bigsmart_ota0_prefix(self):
        raw = ota.payload(self.base_manifest)
        lines = raw.decode("utf-8").split("\n")
        self.assertEqual(
            lines,
            [
                "rodakos-ota-v2",
                "rymcu-bigsmart",
                "ota_0",
                "rsa2048-sha256",
                self.base_manifest["taskNo"],
                self.base_manifest["version"],
                str(self.base_manifest["fileSize"]),
                self.base_manifest["checksumValue"],
                "",
            ],
        )

    def test_multi_product_and_direct_ab_domain_separation(self):
        for pk in (
            "rymcu-esp32-devkitc",
            "rymcu-esp32c3-devkitm-1",
            "rymcu-esp32s3-devkitc-1",
            "acme-headless-sensor",
        ):
            with self.subTest(product_key=pk):
                data = ota.payload(self.base_manifest, product_key=pk, target_slot="ota_ab")
                lines = data.decode("utf-8").splitlines()
                self.assertEqual(lines[1], pk)
                self.assertEqual(lines[2], "ota_ab")
                sig = self.private_key.sign(data, padding.PKCS1v15(), hashes.SHA256()).hex()
                signed = dict(
                    self.base_manifest,
                    signatureType=ota.ALGORITHM,
                    signatureValue=sig,
                    signingKeyId=ota.key_id(self.public_key),
                )
                ota.verify(signed, self.public_key, self.image_path, product_key=pk, target_slot="ota_ab")
                with self.assertRaises(InvalidSignature):
                    ota.verify(
                        signed, self.public_key, self.image_path, product_key="rymcu-bigsmart", target_slot="ota_ab"
                    )
                with self.assertRaises(InvalidSignature):
                    ota.verify(signed, self.public_key, self.image_path, product_key=pk, target_slot="ota_0")

    def test_invalid_product_key_or_target_slot_rejected(self):
        for bad_pk in ("", "rymcu_bigsmart", "RYMCU-BIGSMART", "single", "a-" + ("b" * 63)):
            with self.subTest(bad_pk=bad_pk), self.assertRaises(ValueError):
                ota.payload(self.base_manifest, product_key=bad_pk, target_slot="ota_0")
        for bad_slot in ("", "ota_1", "factory", "ota-ab", "OTA_AB"):
            with self.subTest(bad_slot=bad_slot), self.assertRaises(ValueError):
                ota.payload(self.base_manifest, product_key="rymcu-bigsmart", target_slot=bad_slot)

    def test_cli_sign_verify_and_offline_round_trip(self):
        manifest_path = self.root / "manifest.json"
        manifest_path.write_text(json.dumps(self.base_manifest), encoding="utf-8")

        subprocess.run(
            [
                sys.executable,
                str(TOOLS_DIR / "ota_security.py"),
                "sign",
                "--manifest",
                str(manifest_path),
                "--private-key",
                str(self.priv_path),
                "--public-key",
                str(self.pub_path),
                "--image",
                str(self.image_path),
                "--task",
                "ota_1796800000000_1234abcd",
                "--version",
                "1.5.0",
                "--product-key",
                "rymcu-esp32c3-devkitm-1",
                "--target-slot",
                "ota_ab",
            ],
            check=True,
        )
        signed_manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
        self.assertEqual(signed_manifest["productKey"], "rymcu-esp32c3-devkitm-1")
        self.assertEqual(signed_manifest["targetSlot"], "ota_ab")
        self.assertEqual(contract_checker.verify_ota_signature(manifest_path, self.pub_path), [])

        subprocess.run(
            [
                sys.executable,
                str(TOOLS_DIR / "ota_security.py"),
                "verify",
                "--manifest",
                str(manifest_path),
                "--public-key",
                str(self.pub_path),
                "--image",
                str(self.image_path),
                "--product-key",
                "rymcu-esp32c3-devkitm-1",
                "--target-slot",
                "ota_ab",
            ],
            check=True,
        )

        wrong_target = subprocess.run(
            [
                sys.executable,
                str(TOOLS_DIR / "ota_security.py"),
                "verify",
                "--manifest",
                str(manifest_path),
                "--public-key",
                str(self.pub_path),
                "--image",
                str(self.image_path),
            ],
            capture_output=True,
            text=True,
            check=False,
        )
        self.assertNotEqual(wrong_target.returncode, 0)

        offline_manifest_path = self.root / "offline-manifest.json"
        offline_manifest_path.write_text(json.dumps(self.base_manifest), encoding="utf-8")
        request_path = self.root / "signing-request.json"
        subprocess.run(
            [
                sys.executable,
                str(TOOLS_DIR / "ota_security.py"),
                "signing-request",
                "--manifest",
                str(offline_manifest_path),
                "--image",
                str(self.image_path),
                "--task",
                "ota_1796800000000_5678ef01",
                "--version",
                "1.5.1",
                "--product-key",
                "rymcu-esp32-devkitc",
                "--target-slot",
                "ota_ab",
                "--output",
                str(request_path),
            ],
            check=True,
        )
        req_data = json.loads(request_path.read_text(encoding="utf-8"))
        sig_hex = self.private_key.sign(
            req_data["payload"].encode("utf-8"), padding.PKCS1v15(), hashes.SHA256()
        ).hex()
        sig_path = self.root / "offline.sig"
        sig_path.write_text(sig_hex + "\n", encoding="ascii")

        subprocess.run(
            [
                sys.executable,
                str(TOOLS_DIR / "ota_security.py"),
                "attach-signature",
                "--manifest",
                str(offline_manifest_path),
                "--public-key",
                str(self.pub_path),
                "--image",
                str(self.image_path),
                "--task",
                "ota_1796800000000_5678ef01",
                "--version",
                "1.5.1",
                "--signature",
                str(sig_path),
                "--product-key",
                "rymcu-esp32-devkitc",
                "--target-slot",
                "ota_ab",
            ],
            check=True,
        )
        self.assertEqual(contract_checker.verify_ota_signature(offline_manifest_path, self.pub_path), [])


if __name__ == "__main__":
    unittest.main()
