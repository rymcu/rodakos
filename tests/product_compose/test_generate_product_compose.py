"""Unit and host-compilation tests for tools/generate_product_compose.py and StandardProductSpec."""

from __future__ import annotations

import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import unittest

REPO_ROOT = Path(__file__).resolve().parents[2]
if str(REPO_ROOT / "tools") not in sys.path:
    sys.path.insert(0, str(REPO_ROOT / "tools"))

import generate_product_compose  # noqa: E402
import rodak_paths  # noqa: E402

FIXTURES = Path(__file__).resolve().parent / "fixtures"
SHIPPED_PRODUCTS = ("env_display_node", "esp32s3_devkitc_psram_node")
# Root CMakeLists.txt Stage A feature -> rodakos_modules/ directories it adds.
STAGE_A_MODULE_DIRS = {
    "iot_kit": ("rodakos_iot_kit",),
    "storage": ("rodakos_storage",),
    "usb_msc": ("rodakos_usb_msc",),
    "jpeg_alloc": ("rodakos_jpeg_alloc",),
    "ui": ("rodakos_fonts", "rodakos_ui"),
    "appearance": ("rodak_appearance",),
    "motion": (),
    "audio": ("rodakos_audio",),
    "voice": ("rodakos_voice",),
    "camera": ("quirc", "rodakos_camera"),
    "rtc": ("esp_peer", "rodakos_rtc"),
    "apps": ("rodakos_apps",),
}
# The C++ shape of each Stage A module that must be absent from a probe that leaves it out: the
# symbol is checked on the compiled object, not on archives or the dependency graph.
FORBIDDEN_PROBE_SYMBOLS = {
    "appearance": ("rodakos::AppearanceService", "DecodeAppearancePackage"),
    "motion": ("rodakos::MotionService",),
    "audio": ("rodakos::AudioService", "rodakos::AudioOutputService"),
    "voice": ("rodakos::VoiceAssistantService",),
    "camera": ("rodakos::CameraService", "rodakos::WebRtcCameraService", "quirc_"),
    "storage": ("rodakos::FileService", "rodakos::WebFileSystemService"),
    "usb_msc": ("EnterUsbMscMode", "CheckMscButtonAtStartup"),
}


class GenerateProductComposeTests(unittest.TestCase):
    def test_validates_and_orders_features_and_rejects_missing_backing_feature(self):
        with tempfile.TemporaryDirectory(prefix="rodak-prod-compose-") as tmp:
            tmp_dir = Path(tmp)
            pdir = tmp_dir / "sample_prod"
            pdir.mkdir()
            (pdir / "sdkconfig.defaults.user").write_text("CONFIG_SPIRAM=n\n", encoding="utf-8")
            pjson = pdir / "product.json"
            pjson.write_text(
                json.dumps(
                    {
                        "product": "sample_prod",
                        "tier": "standard",
                        "board": "rymcu_esp32s3_devkitc_1",
                        "features": ["ui", "iot_kit"],
                        "sdkconfig_defaults_user": "sdkconfig.defaults.user",
                        "capabilities": {
                            "status_led": True,
                            "temp_humidity_sensor": True,
                            "board_buttons": True,
                            "compact_display": True,
                            "battery": False,
                            "relay_actuator": True,
                        },
                    }
                ),
                encoding="utf-8",
            )
            spec = generate_product_compose.load_and_validate_product(pjson, repo_root=REPO_ROOT)
            # Features must be canonicalized in Stage A topological order.
            self.assertEqual(spec["features"], ["iot_kit", "ui"])
            self.assertTrue(spec["capabilities"]["relay_actuator"])

            # Capability compact_display without 'ui' in Stage A features must fail fast.
            bad_json = pdir / "bad_product.json"
            bad_json.write_text(
                json.dumps(
                    {
                        "product": "bad_prod",
                        "tier": "standard",
                        "board": "rymcu_esp32s3_devkitc_1",
                        "features": ["iot_kit"],
                        "capabilities": {"compact_display": True},
                    }
                ),
                encoding="utf-8",
            )
            with self.assertRaisesRegex(ValueError, "compact_display.*requires Stage A feature 'ui'"):
                generate_product_compose.load_and_validate_product(bad_json, repo_root=REPO_ROOT)

            # Capability relay_actuator without 'iot_kit' in Stage A features must fail fast.
            bad_relay_json = pdir / "bad_relay_product.json"
            bad_relay_json.write_text(
                json.dumps(
                    {
                        "product": "bad_relay_prod",
                        "tier": "standard",
                        "board": "rymcu_esp32s3_devkitc_1",
                        "features": ["ui"],
                        "capabilities": {
                            "status_led": False,
                            "temp_humidity_sensor": False,
                            "relay_actuator": True,
                        },
                    }
                ),
                encoding="utf-8",
            )
            with self.assertRaisesRegex(
                ValueError, "relay_actuator.*requires Stage A feature 'iot_kit'"
            ):
                generate_product_compose.load_and_validate_product(
                    bad_relay_json, repo_root=REPO_ROOT
                )

    def test_generated_compose_standard_compiles_and_executes_in_topological_order_on_host(self):
        compiler = shutil.which("clang++") or shutil.which("c++") or shutil.which("g++")
        self.assertIsNotNone(compiler, "C++20 compiler is required for host compose test")

        psram_product_json = REPO_ROOT / "products" / "esp32s3_devkitc_psram_node" / "product.json"
        self.assertTrue(psram_product_json.is_file())

        with tempfile.TemporaryDirectory(prefix="rodak-compose-host-") as tmp:
            out_dir = Path(tmp)
            spec = generate_product_compose.generate_product_compose(
                psram_product_json, out_dir, repo_root=REPO_ROOT
            )
            self.assertEqual(spec["product"], "esp32s3_devkitc_psram_node")
            self.assertTrue((out_dir / "rodakos_compose_generated.h").is_file())
            self.assertTrue((out_dir / "rodakos_compose_generated.cc").is_file())

            # Minimal SDK header shims so standard_product_runner.h compiles standalone on any host
            shims = out_dir / "shims"
            for rel_hdr in (
                "esp_event.h",
                "mqtt_client.h",
                "freertos/FreeRTOS.h",
                "freertos/semphr.h",
                "freertos/queue.h",
                "freertos/task.h",
                "freertos/timers.h",
            ):
                p = shims / rel_hdr
                p.parent.mkdir(parents=True, exist_ok=True)
                p.write_text(
                    "#pragma once\n"
                    '#include "host_sdk.h"\n',
                    encoding="utf-8",
                )

            harness_cc = out_dir / "compose_harness.cc"
            harness_cc.write_text(
                r'''
#include "rodakos_compose_generated.h"
#include <cassert>
#include <cstring>
#include <string>
#include <vector>

namespace {
std::vector<std::string>* g_steps = nullptr;

#define STEP_FN(name) \
    bool Step_##name(rodak::StandardCtx&) { \
        g_steps->push_back(#name); \
        return true; \
    }

STEP_FN(init_cloud_config)
STEP_FN(init_wifi)
STEP_FN(init_light)
STEP_FN(init_status_led)
STEP_FN(init_temp_humidity_sensor)
STEP_FN(init_actuator_hub)
STEP_FN(init_ota_direct_ab)
STEP_FN(init_unified_mqtt)
STEP_FN(init_board_buttons)
STEP_FN(init_lan_onboarding)
STEP_FN(init_serial_provisioning)
STEP_FN(bind_user_app_runtime)
}  // namespace

int main() {
    const auto& spec = rodak::generated::GetProductSpec();
    assert(std::strcmp(spec.product_name, "esp32s3_devkitc_psram_node") == 0);
    assert(std::strcmp(spec.board_name, "rymcu_esp32s3_devkitc_1") == 0);
    assert(spec.capabilities.status_led);
    assert(spec.capabilities.temp_humidity_sensor);
    assert(spec.capabilities.board_buttons);
    assert(!spec.capabilities.compact_display);
    assert(!spec.capabilities.relay_actuator);

    std::vector<std::string> steps;
    g_steps = &steps;
    const rodak::StandardComposeOps ops{
        .init_cloud_config = Step_init_cloud_config,
        .init_wifi = Step_init_wifi,
        .init_light = Step_init_light,
        .init_status_led = Step_init_status_led,
        .init_temp_humidity_sensor = Step_init_temp_humidity_sensor,
        .init_actuator_hub = Step_init_actuator_hub,
        .init_ota_direct_ab = Step_init_ota_direct_ab,
        .init_unified_mqtt = Step_init_unified_mqtt,
        .init_board_buttons = Step_init_board_buttons,
        .init_lan_onboarding = Step_init_lan_onboarding,
        .init_serial_provisioning = Step_init_serial_provisioning,
        .bind_user_app_runtime = Step_bind_user_app_runtime,
    };
    rodak::StandardCtx ctx{.ops = &ops};
    assert(rodak::generated::ComposeStandard(ctx));
    assert(ctx.spec == &spec);

    const std::vector<std::string> expected{
        "init_cloud_config",
        "init_wifi",
        "init_light",
        "init_status_led",
        "init_temp_humidity_sensor",
        "init_ota_direct_ab",
        "init_unified_mqtt",
        "init_board_buttons",
        "init_lan_onboarding",
        "init_serial_provisioning",
        "bind_user_app_runtime",
    };
    assert(steps == expected);
    return 0;
}
''',
                encoding="utf-8",
            )

            bin_path = out_dir / "compose_harness"
            cmd = [
                compiler,
                "-std=c++20",
                "-Wall",
                "-Wextra",
                "-Wpedantic",
                "-Werror",
                f"-I{out_dir}",
                f"-I{REPO_ROOT / 'tests/mqtt_volume_service/fakes'}",
                f"-I{REPO_ROOT / 'tests/light_service/fakes'}",
                f"-I{REPO_ROOT / 'third_party/cjson'}",
                *[f"-I{inc}" for inc in rodak_paths.resolve_include_roots(REPO_ROOT)],
                f"-I{REPO_ROOT / 'components/rodak_ota_state/include'}",
                str(harness_cc),
                str(out_dir / "rodakos_compose_generated.cc"),
                str(rodak_paths.resolve_source("phone_os/product_stage_runner.cc", REPO_ROOT)),
                "-o",
                str(bin_path),
            ]
            # Add mbedtls include path on macOS/Homebrew if present
            for hb_inc in ("/opt/homebrew/opt/mbedtls/include", "/usr/local/opt/mbedtls/include"):
                if os.path.isdir(hb_inc):
                    cmd.insert(6, f"-I{hb_inc}")
            subprocess.run(cmd, check=True)
            subprocess.run([str(bin_path)], check=True)

    def test_relay_actuator_product_generates_and_runs_init_actuator_hub_step(self):
        compiler = shutil.which("clang++") or shutil.which("c++") or shutil.which("g++")
        self.assertIsNotNone(compiler, "C++20 compiler is required for host compose test")

        with tempfile.TemporaryDirectory(prefix="rodak-relay-compose-") as tmp:
            out_dir = Path(tmp)
            pjson = out_dir / "product.json"
            pjson.write_text(
                json.dumps(
                    {
                        "product": "relay_controller_node",
                        "tier": "standard",
                        "board": "rymcu_esp32c3_devkitm_1",
                        "features": ["iot_kit"],
                        "capabilities": {
                            "status_led": True,
                            "temp_humidity_sensor": False,
                            "relay_actuator": True,
                            "board_buttons": True,
                            "compact_display": False,
                            "battery": False,
                        },
                    }
                ),
                encoding="utf-8",
            )
            spec = generate_product_compose.generate_product_compose(
                pjson, out_dir, repo_root=REPO_ROOT
            )
            self.assertTrue(spec["capabilities"]["relay_actuator"])
            self.assertFalse(spec["capabilities"]["temp_humidity_sensor"])

            harness_cc = out_dir / "relay_harness.cc"
            harness_cc.write_text(
                r'''
#include "rodakos_compose_generated.h"
#include <cassert>
#include <string>
#include <vector>

namespace {
std::vector<std::string>* g_steps = nullptr;

#define STEP_FN(name) \
    bool Step_##name(rodak::StandardCtx&) { \
        g_steps->push_back(#name); \
        return true; \
    }

STEP_FN(init_cloud_config)
STEP_FN(init_wifi)
STEP_FN(init_light)
STEP_FN(init_status_led)
STEP_FN(init_temp_humidity_sensor)
STEP_FN(init_actuator_hub)
STEP_FN(init_ota_direct_ab)
STEP_FN(init_unified_mqtt)
STEP_FN(init_board_buttons)
STEP_FN(init_lan_onboarding)
STEP_FN(init_serial_provisioning)
STEP_FN(bind_user_app_runtime)
}  // namespace

int main() {
    const auto& spec = rodak::generated::GetProductSpec();
    assert(spec.capabilities.relay_actuator);
    assert(!spec.capabilities.temp_humidity_sensor);

    std::vector<std::string> steps;
    g_steps = &steps;
    const rodak::StandardComposeOps ops{
        .init_cloud_config = Step_init_cloud_config,
        .init_wifi = Step_init_wifi,
        .init_light = Step_init_light,
        .init_status_led = Step_init_status_led,
        .init_temp_humidity_sensor = Step_init_temp_humidity_sensor,
        .init_actuator_hub = Step_init_actuator_hub,
        .init_ota_direct_ab = Step_init_ota_direct_ab,
        .init_unified_mqtt = Step_init_unified_mqtt,
        .init_board_buttons = Step_init_board_buttons,
        .init_lan_onboarding = Step_init_lan_onboarding,
        .init_serial_provisioning = Step_init_serial_provisioning,
        .bind_user_app_runtime = Step_bind_user_app_runtime,
    };
    rodak::StandardCtx ctx{.ops = &ops};
    assert(rodak::generated::ComposeStandard(ctx));

    const std::vector<std::string> expected{
        "init_cloud_config",
        "init_wifi",
        "init_light",
        "init_status_led",
        "init_actuator_hub",
        "init_ota_direct_ab",
        "init_unified_mqtt",
        "init_board_buttons",
        "init_lan_onboarding",
        "init_serial_provisioning",
        "bind_user_app_runtime",
    };
    assert(steps == expected);
    return 0;
}
''',
                encoding="utf-8",
            )

            bin_path = out_dir / "relay_harness"
            cmd = [
                compiler,
                "-std=c++20",
                "-Wall",
                "-Wextra",
                "-Wpedantic",
                "-Werror",
                f"-I{out_dir}",
                f"-I{REPO_ROOT / 'tests/mqtt_volume_service/fakes'}",
                f"-I{REPO_ROOT / 'tests/light_service/fakes'}",
                f"-I{REPO_ROOT / 'third_party/cjson'}",
                *[f"-I{inc}" for inc in rodak_paths.resolve_include_roots(REPO_ROOT)],
                f"-I{REPO_ROOT / 'components/rodak_ota_state/include'}",
                str(harness_cc),
                str(out_dir / "rodakos_compose_generated.cc"),
                str(rodak_paths.resolve_source("phone_os/product_stage_runner.cc", REPO_ROOT)),
                "-o",
                str(bin_path),
            ]
            for hb_inc in ("/opt/homebrew/opt/mbedtls/include", "/usr/local/opt/mbedtls/include"):
                if os.path.isdir(hb_inc):
                    cmd.insert(6, f"-I{hb_inc}")
            subprocess.run(cmd, check=True)
            subprocess.run([str(bin_path)], check=True)

    def test_env_display_node_hybrid_product_manifest_validates_and_generates_compose(self):
        env_product_json = REPO_ROOT / "products" / "env_display_node" / "product.json"
        self.assertTrue(env_product_json.is_file())
        with tempfile.TemporaryDirectory(prefix="rodak-env-compose-") as tmp:
            out_dir = Path(tmp)
            spec = generate_product_compose.generate_product_compose(
                env_product_json, out_dir, repo_root=REPO_ROOT
            )
            self.assertEqual(spec["product"], "env_display_node")
            self.assertEqual(spec["board"], "rymcu_esp32s3_devkitc_1")
            self.assertEqual(spec["profile"], "hybrid-aiot")
            self.assertEqual(spec["features"], ["iot_kit", "ui"])
            self.assertTrue(spec["capabilities"]["compact_display"])
            self.assertTrue(spec["capabilities"]["temp_humidity_sensor"])
            self.assertFalse(spec["capabilities"]["battery"])
            self.assertFalse(spec["capabilities"]["relay_actuator"])
            cc_text = (out_dir / "rodakos_compose_generated.cc").read_text(encoding="utf-8")
            self.assertIn(".compact_display = true", cc_text)
            self.assertIn(".relay_actuator = false", cc_text)
            self.assertIn('"iot_kit", "ui"', cc_text)


def _write_manifest(directory: Path, name: str, manifest: dict) -> Path:
    path = directory / f"{name}.json"
    path.write_text(json.dumps(manifest), encoding="utf-8")
    return path


def _host_compiler() -> str | None:
    return shutil.which("g++") or shutil.which("clang++") or shutil.which("c++")


class StageARecipeValidationTests(unittest.TestCase):
    def test_canonical_features_match_root_cmake_stage_a_table(self):
        root = (REPO_ROOT / "CMakeLists.txt").read_text(encoding="utf-8")
        mapped = re.findall(r'_rodak_feat STREQUAL "([a-z_]+)"\)', root)
        self.assertEqual(sorted(mapped), sorted(generate_product_compose.CANONICAL_STAGE_A_FEATURES))
        self.assertEqual(sorted(STAGE_A_MODULE_DIRS), sorted(mapped))
        for feature, modules in STAGE_A_MODULE_DIRS.items():
            for module in modules:
                with self.subTest(feature=feature, module=module):
                    self.assertIn(f'"{module}"', root)
                    self.assertTrue((REPO_ROOT / "rodakos_modules" / module).is_dir())

    def test_prerequisites_follow_module_requires(self):
        # Each prerequisite is a module the selected module REQUIRES unconditionally, or a root
        # Stage A gate rule; nothing here is derived from Kconfig.
        requires = {
            "usb_msc": ("rodakos_usb_msc", "rodakos_storage"),
            "voice": ("rodakos_voice", "rodakos_audio"),
            "camera": ("rodakos_camera", "rodakos_audio"),
        }
        for feature, (module, needed) in requires.items():
            with self.subTest(feature=feature):
                text = (REPO_ROOT / "rodakos_modules" / module / "CMakeLists.txt").read_text(encoding="utf-8")
                block = text[text.index("REQUIRES"):]
                self.assertIn(needed, block[: block.index(")")])
        camera_cmake = (REPO_ROOT / "rodakos_modules/rodakos_camera/CMakeLists.txt").read_text(encoding="utf-8")
        self.assertIn("rodakos_jpeg_alloc", camera_cmake)
        root = (REPO_ROOT / "CMakeLists.txt").read_text(encoding="utf-8")
        self.assertIn("foreach(_rodak_ui_child IN ITEMS appearance motion apps)", root)
        self.assertEqual(
            generate_product_compose.FEATURE_PREREQUISITES,
            {
                "usb_msc": ("storage",),
                "appearance": ("ui",),
                "motion": ("ui",),
                "voice": ("audio",),
                "camera": ("audio", "jpeg_alloc"),
                "apps": ("ui",),
            },
        )

    def test_invalid_recipes_fail_before_compose_files_are_written(self):
        cases = json.loads((FIXTURES / "invalid_recipes.json").read_text(encoding="utf-8"))
        self.assertGreaterEqual(len(cases), 15)
        self.assertEqual(len({c["name"] for c in cases}), len(cases))
        with tempfile.TemporaryDirectory(prefix="rodak-invalid-recipe-") as tmp:
            tmp_dir = Path(tmp)
            for case in cases:
                with self.subTest(case=case["name"]):
                    manifest = {
                        "product": "ci_invalid_recipe",
                        "board": "rymcu_bigsmart",
                        "features": case["features"],
                    }
                    if "capabilities" in case:
                        manifest["capabilities"] = case["capabilities"]
                    path = _write_manifest(tmp_dir, case["name"], manifest)
                    out_dir = tmp_dir / f"out-{case['name']}"
                    with self.assertRaises(ValueError) as caught:
                        generate_product_compose.generate_product_compose(
                            path, out_dir, repo_root=REPO_ROOT
                        )
                    self.assertIn(case["error"], str(caught.exception))
                    self.assertFalse(out_dir.exists(), "an invalid recipe must not emit compose files")

    def test_cli_exits_non_zero_for_an_invalid_recipe(self):
        with tempfile.TemporaryDirectory(prefix="rodak-invalid-cli-") as tmp:
            tmp_dir = Path(tmp)
            path = _write_manifest(tmp_dir, "voice", {
                "product": "ci_invalid_recipe", "board": "rymcu_bigsmart", "features": ["voice"],
            })
            result = subprocess.run(
                [sys.executable, "-I", str(REPO_ROOT / "tools/generate_product_compose.py"),
                 "--product-json", str(path), "--output-dir", str(tmp_dir / "out")],
                capture_output=True, text=True, check=False,
            )
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("'voice' requires ['audio']", result.stderr)
            self.assertFalse((tmp_dir / "out").exists())

    def test_repeated_keys_and_non_standard_constants_are_rejected(self):
        with tempfile.TemporaryDirectory(prefix="rodak-json-shape-") as tmp:
            tmp_dir = Path(tmp)
            cases = {
                "repeated_capability": (
                    '{"product": "ci_dup", "board": "rymcu_bigsmart", "features": ["iot_kit"], '
                    '"capabilities": {"battery": false, "battery": true}}',
                    "repeats key 'battery'",
                ),
                "repeated_features": (
                    '{"product": "ci_dup", "board": "rymcu_bigsmart", "features": ["ui"], '
                    '"features": ["iot_kit"]}',
                    "repeats key 'features'",
                ),
                "nan_capability": (
                    '{"product": "ci_dup", "board": "rymcu_bigsmart", "features": ["iot_kit"], '
                    '"capabilities": {"battery": NaN}}',
                    "non-standard JSON constant NaN",
                ),
            }
            for name, (text, fragment) in cases.items():
                with self.subTest(case=name):
                    path = tmp_dir / f"{name}.json"
                    path.write_text(text, encoding="utf-8")
                    with self.assertRaisesRegex(ValueError, re.escape(fragment)):
                        generate_product_compose.load_and_validate_product(path, repo_root=REPO_ROOT)

    def test_legal_trimmed_recipes_validate(self):
        legal = (
            ["iot_kit"],
            ["ui", "apps"],
            ["jpeg_alloc", "ui", "rtc"],
            ["jpeg_alloc", "audio", "camera", "rtc"],
            ["storage", "usb_msc"],
            ["audio", "voice"],
            ["ui", "appearance", "motion", "apps"],
            ["storage", "usb_msc", "jpeg_alloc", "ui", "appearance", "motion", "audio", "voice",
             "camera", "rtc", "apps"],
        )
        with tempfile.TemporaryDirectory(prefix="rodak-legal-recipe-") as tmp:
            for index, features in enumerate(legal):
                with self.subTest(features=features):
                    path = _write_manifest(Path(tmp), f"legal-{index}", {
                        "product": "ci_legal_recipe", "board": "rymcu_bigsmart",
                        "features": list(reversed(features)),
                    })
                    spec = generate_product_compose.load_and_validate_product(path, repo_root=REPO_ROOT)
                    self.assertEqual(
                        spec["features"],
                        [f for f in generate_product_compose.CANONICAL_STAGE_A_FEATURES if f in features],
                    )

    def test_undeclared_capabilities_keep_their_original_defaults(self):
        with tempfile.TemporaryDirectory(prefix="rodak-cap-defaults-") as tmp:
            tmp_dir = Path(tmp)
            expectations = {
                ("iot_kit",): {"status_led": True, "temp_humidity_sensor": True, "board_buttons": True,
                               "compact_display": False, "battery": False, "relay_actuator": False},
                ("ui", "apps"): {"status_led": False, "temp_humidity_sensor": False,
                                 "board_buttons": True, "compact_display": False, "battery": False,
                                 "relay_actuator": False},
            }
            for features, expected in expectations.items():
                with self.subTest(features=features):
                    path = _write_manifest(tmp_dir, "-".join(features), {
                        "product": "ci_defaults", "board": "rymcu_bigsmart", "features": list(features),
                    })
                    spec = generate_product_compose.load_and_validate_product(path, repo_root=REPO_ROOT)
                    self.assertEqual(spec["capabilities"], expected)
                    self.assertTrue(all(type(v) is bool for v in spec["capabilities"].values()))

    def test_root_cmake_configure_gate_agrees_on_invalid_and_probe_recipes(self):
        """Run the unmodified root CMakeLists.txt in script mode through the post-project gate
        harness: every recipe it covers fails at configure time, and the probes pass it with the
        components their features resolve."""
        cmake = shutil.which("cmake")
        if cmake is None:
            self.skipTest("cmake is required to run the root Stage A gate")
        gate_dir = REPO_ROOT / "tests" / "mqtt_cloud_integration"
        if str(gate_dir) not in sys.path:
            sys.path.insert(0, str(gate_dir))
        import test_post_project_gate as gate  # noqa: PLC0415

        cases = [c for c in json.loads((FIXTURES / "invalid_recipes.json").read_text(encoding="utf-8"))
                 if "root_gate" in c]
        self.assertGreaterEqual(len(cases), 9)
        with tempfile.TemporaryDirectory(prefix="rodak-root-gate-") as tmp:
            harness = gate.Harness(Path(tmp) / "root", REPO_ROOT / "CMakeLists.txt")
            manifests = Path(tmp) / "manifests"
            manifests.mkdir()
            known = generate_product_compose.CANONICAL_STAGE_A_FEATURES
            for case in cases:
                with self.subTest(case=case["name"]):
                    manifest = {"product": "ci_invalid_recipe", "board": "rymcu_bigsmart",
                                "features": case["features"]}
                    if "capabilities" in case:
                        manifest["capabilities"] = case["capabilities"]
                    path = _write_manifest(manifests, case["name"], manifest)
                    components = gate.components_for([f for f in case["features"] if f in known])
                    code, output = harness.run(product=path, components=components,
                                               config=gate.resolved_config(components, adc=True))
                    self.assertNotEqual(code, 0, output)
                    self.assertNotIn(gate.PASS_MARKER, output)
                    self.assertIn(case["root_gate"], gate.flat(output))
            for probe in CiLinkProbeFixtureTests.PROBES:
                with self.subTest(probe=probe):
                    path = FIXTURES / probe / "product.json"
                    spec = generate_product_compose.load_and_validate_product(path, repo_root=REPO_ROOT)
                    components = gate.components_for(spec["features"])
                    code, output = harness.run(product=path, components=components,
                                               config=gate.resolved_config(components, adc=True))
                    self.assertEqual(code, 0, output)
                    self.assertIn(gate.PASS_MARKER, output)


class ShippedAndFixtureOutputTests(unittest.TestCase):
    # SHA-256 of header + NUL + source for the shipped manifests, recorded from the generator
    # before Stage A recipe validation was added; validation must not change shipped output.
    SHIPPED_DIGESTS = {
        "env_display_node": "10916c5733893e694e890058ed391577cadcbbc67b47883eb938cbf3e0b58f3e",
        "esp32s3_devkitc_psram_node": "4522f4f2304aec854b20a97fe36da60ba4bd606e340c86c092d96e7301b0dab0",
    }

    def _render(self, product_json: Path) -> tuple[str, str]:
        spec = generate_product_compose.load_and_validate_product(product_json, repo_root=REPO_ROOT)
        return generate_product_compose.render_compose_files(spec)

    def test_shipped_products_generate_unchanged_output(self):
        for product in SHIPPED_PRODUCTS:
            with self.subTest(product=product):
                header, source = self._render(REPO_ROOT / "products" / product / "product.json")
                digest = hashlib.sha256(f"{header}\0{source}".encode()).hexdigest()
                self.assertEqual(digest, self.SHIPPED_DIGESTS[product])

    def test_existing_minimal_env_recipe_is_iot_kit_plus_ui(self):
        spec = generate_product_compose.load_and_validate_product(
            REPO_ROOT / "products/env_display_node/product.json", repo_root=REPO_ROOT
        )
        self.assertEqual(spec["features"], ["iot_kit", "ui"])
        for feature in ("apps", "appearance", "motion", "audio", "voice", "camera", "storage",
                        "usb_msc", "rtc", "jpeg_alloc"):
            self.assertNotIn(feature, spec["features"])

    def test_output_is_byte_deterministic_and_rewrites_nothing(self):
        manifests = [REPO_ROOT / "products" / p / "product.json" for p in SHIPPED_PRODUCTS]
        manifests += [FIXTURES / "mid_ui_apps_probe/product.json",
                      FIXTURES / "rtc_display_probe/product.json"]
        with tempfile.TemporaryDirectory(prefix="rodak-compose-determinism-") as tmp:
            for manifest in manifests:
                with self.subTest(manifest=manifest.parent.name):
                    first = Path(tmp) / f"{manifest.parent.name}-a"
                    second = Path(tmp) / f"{manifest.parent.name}-b"
                    for out in (first, second):
                        subprocess.run(
                            [sys.executable, "-I", str(REPO_ROOT / "tools/generate_product_compose.py"),
                             "--product-json", str(manifest), "--output-dir", str(out)],
                            check=True,
                        )
                    names = sorted(p.name for p in first.iterdir())
                    self.assertEqual(names, ["rodakos_compose_generated.cc", "rodakos_compose_generated.h"])
                    self.assertEqual(names, sorted(p.name for p in second.iterdir()))
                    for name in names:
                        data = (first / name).read_bytes()
                        self.assertEqual(data, (second / name).read_bytes())
                        self.assertNotIn(b"\r", data)
                        self.assertNotIn(str(REPO_ROOT).encode(), data)
                        self.assertNotIn(str(Path(tmp)).encode(), data)
                    stamp = (first / names[0]).stat().st_mtime_ns
                    generate_product_compose.generate_product_compose(manifest, first, repo_root=REPO_ROOT)
                    self.assertEqual((first / names[0]).stat().st_mtime_ns, stamp)

    def test_feature_order_in_manifest_does_not_change_output(self):
        base = json.loads((FIXTURES / "rtc_display_probe/product.json").read_text(encoding="utf-8"))
        with tempfile.TemporaryDirectory(prefix="rodak-compose-order-") as tmp:
            renders = set()
            for order in (["jpeg_alloc", "ui", "rtc"], ["rtc", "ui", "jpeg_alloc"], ["ui", "rtc", "jpeg_alloc"]):
                manifest = dict(base, features=order)
                path = _write_manifest(Path(tmp), "-".join(order), manifest)
                renders.add(self._render(path))
            self.assertEqual(len(renders), 1)


class CiLinkProbeFixtureTests(unittest.TestCase):
    """The probes are CI-only manifests for the coordinator's ESP-IDF link matrix. On the host they
    are validated, generated and compiled with only the include roots of their own Stage A
    modules, and the probe object must reference the production symbols the link has to resolve."""

    PROBES = {
        "mid_ui_apps_probe": {
            "features": ["ui", "apps"],
            "required": ("RegisterRodakBuiltInApps(PhoneAppRegistry&)", "PhoneAppRegistry::Finalize()"),
        },
        "rtc_display_probe": {
            "features": ["jpeg_alloc", "ui", "rtc"],
            "required": (
                "rodakos::DisplayService::DisplayService(",
                "rodakos::DisplayService::~DisplayService()",
                "rodakos::WebRtcDisplayService::WebRtcDisplayService(rodakos::DisplayService*)",
                "rodakos::WebRtcDisplayService::~WebRtcDisplayService()",
                "rodakos::WebRtcDisplayService::HandleRemoteMessage(",
                "rodakos::WebRtcDisplayService::ObserveLifecycle() const",
            ),
        },
    }
    ABSENT = ("appearance", "motion", "voice", "camera", "storage", "usb_msc", "audio")

    def test_probes_are_ci_fixtures_not_shipped_products(self):
        products_dir = (REPO_ROOT / "products").resolve()
        for name, expected in self.PROBES.items():
            with self.subTest(probe=name):
                manifest_path = FIXTURES / name / "product.json"
                manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
                self.assertFalse(manifest_path.resolve().is_relative_to(products_dir))
                self.assertTrue(manifest["product"].startswith("ci_"))
                self.assertIn("not a product", manifest["device_name"])
                self.assertNotIn("amend_dir", manifest)
                self.assertNotIn("sdkconfig_defaults_user", manifest)
                self.assertEqual(manifest["features"], expected["features"])
                for feature in self.ABSENT:
                    self.assertNotIn(feature, manifest["features"])
                # A probe claims nothing, so no generated stage reaches a device peripheral.
                self.assertFalse(any(manifest["capabilities"].values()))
                spec = generate_product_compose.load_and_validate_product(manifest_path, repo_root=REPO_ROOT)
                self.assertEqual(spec["features"], expected["features"])
                self.assertFalse(any(spec["capabilities"].values()))
        shipped = sorted(p.parent.name for p in (REPO_ROOT / "products").glob("*/product.json"))
        self.assertEqual(shipped, sorted(SHIPPED_PRODUCTS))

    def test_probe_sources_perform_no_device_actions(self):
        banned = re.compile(
            r"\b(gpio_|i2c_|spi_|uart_|nvs_|esp_partition|esp_ota|esp_flash|esp_restart|"
            r"esp_board_manager|esp_wifi|lvgl_port_add|Start\(|StartCapture|StartJpegStream|"
            r"Attach\(|create\(\)|esp_peer_open)"
        )
        for name in self.PROBES:
            with self.subTest(probe=name):
                text = (FIXTURES / name / "main/app_main.cc").read_text(encoding="utf-8")
                self.assertIsNone(banned.search(text), banned.search(text))
                self.assertIn('extern "C" void app_main(void)', text)

    def _probe_include_roots(self, features: list[str], shim: Path) -> list[Path]:
        # SDK-only host fakes (FreeRTOS, LVGL, heap, timer); none of them stands in for a RodakOS
        # module, so a probe header reaching an unselected module still fails to compile.
        roots = [shim, REPO_ROOT / "tests/task_retirement/fakes", REPO_ROOT / "tests/display_service/fakes",
                 REPO_ROOT / "tests/screen_jpeg_allocator/fakes",
                 REPO_ROOT / "components/rodakos_core", REPO_ROOT / "components/rodakos_cloud"]
        for feature in features:
            for module in STAGE_A_MODULE_DIRS[feature]:
                module_dir = REPO_ROOT / "rodakos_modules" / module
                roots.append(module_dir)
                if (module_dir / "include").is_dir():
                    roots.append(module_dir / "include")
        return roots

    def _compile_probe(self, name: str, out_dir: Path) -> Path:
        compiler = _host_compiler()
        if compiler is None:
            self.skipTest("a host C++20 compiler is required for the probe object check")
        features = self.PROBES[name]["features"]
        shim = out_dir / "shim"
        shim.mkdir(parents=True)
        (shim / "esp_log.h").write_text(
            "#pragma once\n#include <cstdio>\n"
            "#define ESP_LOGI(tag, fmt, ...) std::printf(\"%s: \" fmt \"\\n\", tag __VA_OPT__(,) __VA_ARGS__)\n",
            encoding="utf-8",
        )
        obj = out_dir / f"{name}.o"
        cmd = [
            compiler, "-std=c++20", "-Wall", "-Wextra", "-Wpedantic", "-Werror", "-c",
            *[f"-I{root}" for root in self._probe_include_roots(features, shim)],
            str(FIXTURES / name / "main/app_main.cc"), "-o", str(obj),
        ]
        result = subprocess.run(cmd, capture_output=True, text=True, check=False)
        self.assertEqual(result.returncode, 0, result.stderr)
        return obj

    def _undefined_symbols(self, obj: Path) -> str:
        nm = shutil.which("nm")
        if nm is None:
            self.skipTest("binutils nm is required for the probe symbol check")
        result = subprocess.run([nm, "-u", "-C", str(obj)], capture_output=True, text=True, check=True)
        return result.stdout

    def test_probe_objects_reference_production_symbols_and_no_trimmed_module(self):
        with tempfile.TemporaryDirectory(prefix="rodak-link-probe-") as tmp:
            for name, expected in self.PROBES.items():
                with self.subTest(probe=name):
                    probe_dir = Path(tmp) / name
                    probe_dir.mkdir()
                    undefined = self._undefined_symbols(self._compile_probe(name, probe_dir))
                    for symbol in expected["required"]:
                        self.assertIn(symbol, undefined)
                    for feature in self.ABSENT:
                        for symbol in FORBIDDEN_PROBE_SYMBOLS[feature]:
                            self.assertNotIn(symbol, undefined, f"{feature} leaked into {name}")

    def test_probe_definitions_exist_only_in_the_selected_modules(self):
        definitions = {
            "mid_ui_apps_probe": (
                ("rodakos_apps", "apps/built_in_apps.cc", "void RegisterRodakBuiltInApps(PhoneAppRegistry& registry)"),
                ("rodakos_ui", "phone_os/phone_app_registry.cc", "bool PhoneAppRegistry::Finalize()"),
            ),
            "rtc_display_probe": (
                ("rodakos_rtc", "phone_os/webrtc_display_service.cc",
                 "WebRtcDisplayService::WebRtcDisplayService(DisplayService* display_service)"),
                ("rodakos_ui", "phone_os/display_service.cc", "DisplayService::DisplayService(lv_display_t* display"),
            ),
        }
        for name, rows in definitions.items():
            for module, source, signature in rows:
                with self.subTest(probe=name, source=source):
                    self.assertIn(signature, (REPO_ROOT / "rodakos_modules" / module / source).read_text(encoding="utf-8"))
        # The mid-tier registry definition and the display-only peer are compiled for exactly
        # these recipes by the module CMake files, without appearance, motion or camera.
        apps_cmake = (REPO_ROOT / "rodakos_modules/rodakos_apps/CMakeLists.txt").read_text(encoding="utf-8")
        self.assertIn('"apps/built_in_apps.cc"', apps_cmake[: apps_cmake.index("set(_rodak_apps_requires")])
        ui_cmake = (REPO_ROOT / "rodakos_modules/rodakos_ui/CMakeLists.txt").read_text(encoding="utf-8")
        shell = ui_cmake[ui_cmake.index("if(_rodak_ui_shell)"):]
        self.assertIn('"phone_os/phone_app_registry.cc"', shell[: shell.index("endif()")])
        jpeg = ui_cmake[ui_cmake.index("if(_rodak_ui_jpeg)"):]
        self.assertIn('"phone_os/display_service.cc"', jpeg[: jpeg.index("endif()")])
        rtc_cmake = (REPO_ROOT / "rodakos_modules/rodakos_rtc/CMakeLists.txt").read_text(encoding="utf-8")
        display_peer = rtc_cmake[rtc_cmake.index("if(_rodak_rtc_display_peer)\n"):]
        self.assertIn('"phone_os/webrtc_display_service.cc"', display_peer[: display_peer.index("endif()")])

    def test_probe_generated_compose_links_with_the_standard_stage_runner(self):
        compiler = _host_compiler()
        if compiler is None:
            self.skipTest("a host C++20 compiler is required for host compose test")
        with tempfile.TemporaryDirectory(prefix="rodak-probe-compose-") as tmp:
            for name in self.PROBES:
                with self.subTest(probe=name):
                    out_dir = Path(tmp) / name
                    generate_product_compose.generate_product_compose(
                        FIXTURES / name / "product.json", out_dir, repo_root=REPO_ROOT
                    )
                    harness = out_dir / "probe_harness.cc"
                    harness.write_text(
                        "#include \"rodakos_compose_generated.h\"\n#include <cstring>\n"
                        "int main() {\n"
                        "    const auto& spec = rodak::generated::GetProductSpec();\n"
                        "    if (spec.capabilities.status_led || spec.capabilities.board_buttons ||\n"
                        "        spec.capabilities.compact_display || spec.capabilities.relay_actuator) return 1;\n"
                        "    if (std::strncmp(spec.product_name, \"ci_\", 3) != 0) return 2;\n"
                        "    rodak::StandardCtx ctx{};\n"
                        "    return rodak::generated::ComposeStandard(ctx) ? 3 : 0;\n"
                        "}\n",
                        encoding="utf-8",
                    )
                    binary = out_dir / "probe_harness"
                    cmd = [
                        compiler, "-std=c++20", "-Wall", "-Wextra", "-Wpedantic", "-Werror",
                        f"-I{out_dir}",
                        f"-I{REPO_ROOT / 'tests/mqtt_volume_service/fakes'}",
                        f"-I{REPO_ROOT / 'tests/light_service/fakes'}",
                        f"-I{REPO_ROOT / 'third_party/cjson'}",
                        *[f"-I{inc}" for inc in rodak_paths.resolve_include_roots(REPO_ROOT)],
                        f"-I{REPO_ROOT / 'components/rodak_ota_state/include'}",
                        str(harness), str(out_dir / "rodakos_compose_generated.cc"),
                        str(rodak_paths.resolve_source("phone_os/product_stage_runner.cc", REPO_ROOT)),
                        "-o", str(binary),
                    ]
                    for hb_inc in ("/opt/homebrew/opt/mbedtls/include", "/usr/local/opt/mbedtls/include"):
                        if os.path.isdir(hb_inc):
                            cmd.insert(6, f"-I{hb_inc}")
                    subprocess.run(cmd, check=True)
                    subprocess.run([str(binary)], check=True)


if __name__ == "__main__":
    unittest.main()
