"""Unit and host-compilation tests for tools/generate_product_compose.py and StandardProductSpec."""

from __future__ import annotations

import contextlib
import hashlib
import io
import json
import logging
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

REPO_ROOT = Path(__file__).resolve().parents[2]
if str(REPO_ROOT / "tools") not in sys.path:
    sys.path.insert(0, str(REPO_ROOT / "tools"))

import generate_product_compose  # noqa: E402
import rodak_paths  # noqa: E402

FIXTURES = Path(__file__).resolve().parent / "fixtures"
SHIPPED_PRODUCTS = (
    "env_display_node",
    "esp32_oled_button_node",
    "esp32s3_devkitc_psram_node",
)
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
    "miniapp": ("rodakos_miniapp",),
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
    "miniapp": ("rodakos::MiniAppSandbox", "rodakos::VerifyMiniAppPackage"),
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
            self.assertEqual(spec["requires"], [])

            # Optional 'requires' validates custom component names and rejects disabled Stage A modules.
            req_json = pdir / "req_product.json"
            req_json.write_text(
                json.dumps(
                    {
                        "product": "req_prod",
                        "tier": "standard",
                        "board": "rymcu_esp32_devkitc",
                        "features": ["iot_kit"],
                        "requires": ["my_custom_sensor", "esp_adc"],
                    }
                ),
                encoding="utf-8",
            )
            req_spec = generate_product_compose.load_and_validate_product(req_json, repo_root=REPO_ROOT)
            self.assertEqual(req_spec["requires"], ["my_custom_sensor", "esp_adc"])

            for bad_requires, pattern in (
                (["rodakos_ui"], "requires Stage A feature 'ui'"),
                (["rodakos_release_diag"], "RODAKOS_RELEASE_TESTS"),
                (["dup_comp", "dup_comp"], "duplicate entries in 'requires'"),
                (["../bad"], "invalid component names in 'requires'"),
            ):
                bad_req_json = pdir / "bad_req_product.json"
                bad_req_json.write_text(
                    json.dumps(
                        {
                            "product": "bad_req_prod",
                            "tier": "standard",
                            "board": "rymcu_esp32_devkitc",
                            "features": ["iot_kit"],
                            "requires": bad_requires,
                        }
                    ),
                    encoding="utf-8",
                )
                with self.assertRaisesRegex(ValueError, pattern):
                    generate_product_compose.load_and_validate_product(
                        bad_req_json, repo_root=REPO_ROOT
                    )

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

            for cap_key, req_feat in (
                ("sd_storage", "storage"),
                ("audio_output", "audio"),
                ("motion_sensor", "motion"),
            ):
                bad_cap_json = pdir / f"bad_{cap_key}.json"
                bad_cap_json.write_text(
                    json.dumps(
                        {
                            "product": f"bad_{cap_key}_prod",
                            "tier": "standard",
                            "board": "rymcu_esp32s3_devkitc_1",
                            "features": ["ui"],
                            "capabilities": {cap_key: True},
                        }
                    ),
                    encoding="utf-8",
                )
                with self.assertRaisesRegex(
                    ValueError, f"{cap_key}.*requires Stage A feature '{req_feat}'"
                ):
                    generate_product_compose.load_and_validate_product(
                        bad_cap_json, repo_root=REPO_ROOT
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

    def test_v23_media_storage_motion_and_confined_amend_validation(self):
        compiler = shutil.which("clang++") or shutil.which("c++") or shutil.which("g++")
        self.assertIsNotNone(compiler, "C++20 compiler is required for host compose test")

        with tempfile.TemporaryDirectory(prefix="rodak-v23-compose-") as tmp:
            out_dir = Path(tmp)
            pjson = out_dir / "product.json"
            pjson.write_text(
                json.dumps(
                    {
                        "product": "v23_media_motion_node",
                        "tier": "standard",
                        "board": "rymcu_esp32s3_devkitc_1",
                        "features": ["storage", "ui", "motion", "audio"],
                        "capabilities": {
                            "status_led": False,
                            "temp_humidity_sensor": False,
                            "board_buttons": True,
                            "compact_display": True,
                            "battery": False,
                            "relay_actuator": False,
                            "sd_storage": True,
                            "audio_output": True,
                            "motion_sensor": True,
                        },
                    }
                ),
                encoding="utf-8",
            )
            spec = generate_product_compose.generate_product_compose(
                pjson, out_dir, repo_root=REPO_ROOT
            )
            self.assertTrue(spec["capabilities"]["sd_storage"])
            self.assertTrue(spec["capabilities"]["audio_output"])
            self.assertTrue(spec["capabilities"]["motion_sensor"])

            harness_cc = out_dir / "v23_harness.cc"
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
STEP_FN(init_sd_storage)
STEP_FN(init_audio_output)
STEP_FN(init_motion_sensor)
STEP_FN(init_ota_direct_ab)
STEP_FN(init_unified_mqtt)
STEP_FN(init_board_buttons)
STEP_FN(init_lan_onboarding)
STEP_FN(init_serial_provisioning)
STEP_FN(bind_user_app_runtime)
}  // namespace

int main() {
    const auto& spec = rodak::generated::GetProductSpec();
    assert(spec.capabilities.sd_storage);
    assert(spec.capabilities.audio_output);
    assert(spec.capabilities.motion_sensor);

    std::vector<std::string> steps;
    g_steps = &steps;
    const rodak::StandardComposeOps ops{
        .init_cloud_config = Step_init_cloud_config,
        .init_wifi = Step_init_wifi,
        .init_light = Step_init_light,
        .init_sd_storage = Step_init_sd_storage,
        .init_audio_output = Step_init_audio_output,
        .init_motion_sensor = Step_init_motion_sensor,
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
        "init_sd_storage",
        "init_audio_output",
        "init_motion_sensor",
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
            bin_path = out_dir / "v23_harness"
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

            # Confined amend_dir rejects blank strings and escaping apply items.
            for bad_amend in ("", " ", None, 7):
                bad_p = _write_manifest(out_dir, "bad_amend", {
                    "product": "bad_amend_prod",
                    "board": "rymcu_esp32s3_devkitc_1",
                    "features": ["iot_kit"],
                    "amend_dir": bad_amend,
                })
                with self.assertRaisesRegex(ValueError, "'amend_dir' must be a non-empty string"):
                    generate_product_compose.load_and_validate_product(bad_p, repo_root=REPO_ROOT)

            amend_dir = out_dir / "escaped_amend"
            amend_dir.mkdir()
            (out_dir / "outside.yaml").write_text("peripherals: []\n", encoding="utf-8")
            (amend_dir / "board_amend.yaml").write_text(
                'version: "1.0"\napply:\n  - ../outside.yaml\n', encoding="utf-8"
            )
            esc_p = _write_manifest(out_dir, "escaped_amend_prod", {
                "product": "escaped_amend_prod",
                "board": "rymcu_esp32s3_devkitc_1",
                "features": ["iot_kit"],
                "amend_dir": amend_dir.as_posix(),
            })
            if generate_product_compose._load_amend_yaml("version: '1.0'\n") is not None:
                with self.assertRaisesRegex(ValueError, "escapes amend_dir"):
                    generate_product_compose.load_and_validate_product(esc_p, repo_root=REPO_ROOT)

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


# Both probes take the compact no-PSRAM Env display recipe (CJK font off, size optimisation)
# by repository path; the Env Board Manager amendment is not imported. The RTC probe's own copy
# adds only the mbedTLS options that esp_peer's DTLS-SRTP transport compiles against.
PROBE_BOARD = "rymcu_esp32s3_devkitc_1"
ENV_USER_DEFAULTS = "products/env_display_node/sdkconfig.defaults.user"
RTC_USER_DEFAULTS = "tests/product_compose/fixtures/rtc_display_probe/sdkconfig.defaults.user"
PROBE_USER_DEFAULTS = {"mid_ui_apps_probe": ENV_USER_DEFAULTS, "rtc_display_probe": RTC_USER_DEFAULTS}
RTC_MBEDTLS_DEFAULTS = ("CONFIG_MBEDTLS_SSL_PROTO_DTLS=y", "CONFIG_MBEDTLS_SSL_DTLS_SRTP=y",
                        "CONFIG_MBEDTLS_X509_CREATE_C=y")
PROBE_DEFAULTS_MARKER = "RODAK_PROBE_LAYERED_DEFAULTS="


def _defaults_settings(relative: str) -> list[str]:
    """The non-comment lines of a defaults file, plus the explicit 'is not set' entries."""
    lines = (REPO_ROOT / relative).read_text(encoding="utf-8").splitlines()
    return [line.strip() for line in lines
            if line.strip() and (not line.startswith("#") or line.endswith(" is not set"))]


def _probe_gate_harness(gate, work: Path):
    """The post-project gate harness with the repository-relative user defaults the probes name,
    so the unmodified root CMakeLists.txt resolves them as it does in the real tree."""
    harness = gate.Harness(work, REPO_ROOT / "CMakeLists.txt")
    for relative in sorted(set(PROBE_USER_DEFAULTS.values())):
        target = harness.project / relative
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(REPO_ROOT / relative, target)
    # Echo the layered defaults the root CMakeLists.txt hands to ESP-IDF, after it has run.
    runner = harness.runner.read_text(encoding="utf-8")
    marker = f'message(STATUS "{gate.PASS_MARKER}")'
    if marker not in runner:
        raise AssertionError("post-project gate runner changed; update the defaults echo")
    harness.runner.write_text(runner.replace(
        marker, f'message(STATUS "{PROBE_DEFAULTS_MARKER}${{SDKCONFIG_DEFAULTS}}|")\n{marker}'),
        encoding="utf-8")
    return harness


def _layered_defaults(output: str) -> list[str]:
    found = re.findall(re.escape(PROBE_DEFAULTS_MARKER) + r"([^|]*)\|", output)
    if len(found) != 1:
        raise AssertionError(f"expected one layered defaults echo, found {len(found)}:\n{output}")
    return [entry for entry in found[0].split(";") if entry]


def _unconditional_requires(module: str) -> str:
    """The module's REQUIRES list, or the requirement list variable it registers with."""
    text = (REPO_ROOT / "rodakos_modules" / module / "CMakeLists.txt").read_text(encoding="utf-8")
    listed = re.search(r"set\(_rodak_[a-z_]+_requires\n(.*?)\n\)", text, re.S)
    if listed is not None:
        return listed.group(1)
    block = text[text.index("REQUIRES"):]
    return block[: block.index(")")]


def _cmake_list(text: str, name: str) -> tuple[str, ...]:
    found = re.findall(rf"set\({name} ([a-z0-9 ]+)\)", text)
    if len(found) != 1:
        raise AssertionError(f"expected one set({name} ...), found {found}")
    return tuple(found[0].split())


def _import_post_project_gate():
    gate_dir = REPO_ROOT / "tests" / "mqtt_cloud_integration"
    if str(gate_dir) not in sys.path:
        sys.path.insert(0, str(gate_dir))
    import test_post_project_gate as gate  # noqa: PLC0415

    return gate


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
            "camera": ("rodakos_camera", "rodakos_jpeg_alloc"),
            "miniapp": ("rodakos_miniapp", "rodakos_ui"),
        }
        for feature, (module, needed) in requires.items():
            with self.subTest(feature=feature):
                self.assertIn(needed, _unconditional_requires(module))
        self.assertIn("rodakos_apps", _unconditional_requires("rodakos_miniapp"))
        self.assertNotIn("rodakos_storage", _unconditional_requires("rodakos_miniapp"))
        self.assertNotIn("rodakos_audio", _unconditional_requires("rodakos_camera"))
        self.assertNotIn("esp_http_server", _unconditional_requires("rodakos_camera"))
        root = (REPO_ROOT / "CMakeLists.txt").read_text(encoding="utf-8")
        self.assertIn("foreach(_rodak_ui_child IN ITEMS appearance motion apps)", root)
        rules = re.search(r"foreach\(_rodak_prereq_rule IN ITEMS ([^)]*)\)", root)
        self.assertIsNotNone(rules, "root module-prerequisite rule table not found")
        root_rules = {}
        for entry in re.findall(r'"([a-z_]+):([a-z_,]+)"', rules.group(1)):
            root_rules[entry[0]] = tuple(entry[1].split(","))
        self.assertEqual(
            root_rules,
            {f: r for f, r in generate_product_compose.FEATURE_PREREQUISITES.items() if r != ("ui",)},
        )
        self.assertEqual(
            generate_product_compose.FEATURE_PREREQUISITES,
            {
                "usb_msc": ("storage",),
                "appearance": ("ui",),
                "motion": ("ui",),
                "voice": ("audio",),
                "camera": ("jpeg_alloc",),
                "apps": ("ui",),
                "miniapp": ("ui", "apps"),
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
            ["ui", "apps", "miniapp"],
            ["jpeg_alloc", "camera"],
            ["jpeg_alloc", "camera", "rtc"],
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

    def test_chip_gates_follow_soc_caps_and_root_cmake(self):
        # ESP-IDF 6.0.2 soc_caps.h: esp32 has SPIRAM and no USB OTG, esp32s3 has both, esp32c3
        # has neither. The root CMakeLists.txt and rodakos_ui name the same chip lists.
        self.assertEqual(
            {f: c for f, (_, c) in generate_product_compose.FEATURE_CHIP_TARGETS.items()},
            {"usb_msc": generate_product_compose.USB_OTG_TARGETS,
             **{f: generate_product_compose.PSRAM_TARGETS
                for f in ("jpeg_alloc", "audio", "voice", "camera", "rtc")}},
        )
        self.assertEqual(generate_product_compose.MANAGED_COMPONENT_TARGETS, ("esp32s3",))
        root = (REPO_ROOT / "CMakeLists.txt").read_text(encoding="utf-8")
        self.assertEqual(_cmake_list(root, "_rodak_usb_otg_targets"), generate_product_compose.USB_OTG_TARGETS)
        self.assertEqual(_cmake_list(root, "_rodak_psram_targets"), generate_product_compose.PSRAM_TARGETS)
        gated = re.findall(r"set\(_rodak_esp32s3_only_features ([a-z_ ]+)\)", root)
        self.assertEqual(len(gated), 1, gated)
        self.assertEqual(tuple(gated[0].split()), tuple(generate_product_compose.FEATURE_CHIP_TARGETS))
        self.assertIn('if(NOT rodak_selected_target STREQUAL "esp32s3")', root)
        # The chip rules read the board's chip; IDF_TARGET is only compared with it afterwards.
        chip_rules = root[root.index("foreach(_rodak_chip_feat IN LISTS _rodak_esp32s3_only_features)"):
                          root.index("if(DEFINED IDF_TARGET AND NOT IDF_TARGET STREQUAL")]
        self.assertNotIn("IDF_TARGET}", chip_rules)
        self.assertNotIn("IDF_TARGET IN_LIST", chip_rules)
        for module in ("rodakos_ui", "rodakos_audio", "rodakos_voice", "rodakos_camera", "rodakos_rtc",
                       "rodakos_jpeg_alloc", "rodakos_miniapp"):
            with self.subTest(module=module):
                text = (REPO_ROOT / "rodakos_modules" / module / "CMakeLists.txt").read_text(encoding="utf-8")
                self.assertEqual(_cmake_list(text, "_rodak_psram_targets"), generate_product_compose.PSRAM_TARGETS)
                self.assertNotIn("esp_psram", _unconditional_requires(module))
        for chip in ("esp32", "esp32s3"):
            self.assertIn(chip, generate_product_compose.PSRAM_TARGETS)
        self.assertIn("esp32s3", generate_product_compose.USB_OTG_TARGETS)
        for chip in ("esp32", "esp32c3"):
            self.assertNotIn(chip, generate_product_compose.USB_OTG_TARGETS)
        self.assertNotIn("esp32c3", generate_product_compose.PSRAM_TARGETS)

    def test_gated_modules_are_esp32s3_only_in_their_manifests_and_abi(self):
        # Every managed component these modules need resolves only for esp32s3, so the
        # esp32s3-only rule follows the manifests rather than a policy choice.
        gated = {"usb_msc": "rodakos_usb_msc", "jpeg_alloc": "rodakos_jpeg_alloc", "audio": "rodakos_audio",
                 "voice": "rodakos_voice", "camera": "rodakos_camera", "rtc": "esp_peer"}
        self.assertEqual(set(gated), set(generate_product_compose.FEATURE_CHIP_TARGETS))
        for feature, module in gated.items():
            with self.subTest(feature=feature):
                manifest = (REPO_ROOT / "rodakos_modules" / module / "idf_component.yml").read_text(encoding="utf-8")
                managed = [name for name in re.findall(r"^  ([\w./-]+):\s*$", manifest, re.M) if name != "idf"]
                self.assertTrue(managed, module)
                self.assertEqual(manifest.count('- if: "target == esp32s3"'), len(managed), module)
        allocator = (REPO_ROOT / "rodakos_modules/rodakos_jpeg_alloc/phone_os/screen_jpeg_allocation.cc").read_text(
            encoding="utf-8")
        self.assertIn("#if !defined(CONFIG_IDF_TARGET_ESP32S3) || !CONFIG_IDF_TARGET_ESP32S3\n#error", allocator)
        playback = (REPO_ROOT / "rodakos_modules/rodakos_audio/rodakos_adapters/audio_codec_output.cc").read_text(
            encoding="utf-8")
        self.assertIn("MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT", playback)

    def test_chip_limits_reject_only_proven_hard_requirements(self):
        cases = (
            ("rymcu_esp32_devkitc", ["storage", "usb_msc"], "'usb_msc' requires a chip with USB OTG"),
            ("rymcu_esp32c3_devkitm_1", ["storage", "usb_msc"], "'usb_msc' requires a chip with USB OTG"),
            ("rymcu_esp32c3_devkitm_1", ["jpeg_alloc"], "'jpeg_alloc' requires a chip with PSRAM"),
            ("rymcu_esp32c3_devkitm_1", ["audio", "voice"], "'audio' requires a chip with PSRAM"),
            ("rymcu_esp32c3_devkitm_1", ["jpeg_alloc", "audio", "camera"], "'jpeg_alloc' requires a chip with PSRAM"),
            ("rymcu_esp32c3_devkitm_1", ["ui", "appearance"], "'appearance' requires a chip with PSRAM"),
            ("rymcu_esp32c3_devkitm_1", ["ui", "apps", "miniapp"], "'miniapp' requires a chip with PSRAM"),
            ("rymcu_esp32c3_devkitm_1", ["iot_kit", "audio", "camera", "rtc"],
             "'camera' requires ['jpeg_alloc']"),
            ("rymcu_esp32c3_devkitm_1", ["iot_kit", "storage", "audio"], "'audio' requires a chip with PSRAM"),
            # esp32 supports PSRAM, but these modules' managed components and ABI are esp32s3-only.
            ("rymcu_esp32_devkitc", ["audio", "voice"], "'audio' is restricted to ['esp32s3']"),
            ("rymcu_esp32_devkitc", ["iot_kit", "audio"], "'audio' is restricted to ['esp32s3']"),
            ("rymcu_esp32_devkitc", ["jpeg_alloc", "audio", "camera", "rtc"],
             "'jpeg_alloc' is restricted to ['esp32s3']"),
            ("rymcu_esp32_devkitc", ["jpeg_alloc"], "'jpeg_alloc' is restricted to ['esp32s3']"),
            ("rymcu_esp32_devkitc", ["jpeg_alloc", "ui", "rtc"], "'jpeg_alloc' is restricted to ['esp32s3']"),
        )
        legal = (
            # The S3 DevKitC fits no PSRAM; the chip supports it, so they stay valid.
            ("rymcu_esp32s3_devkitc_1", ["storage", "usb_msc"]),
            ("rymcu_esp32s3_devkitc_1", ["jpeg_alloc", "ui", "rtc"]),
            ("rymcu_esp32s3_devkitc_1", ["jpeg_alloc", "audio", "camera", "rtc"]),
            ("rymcu_esp32s3_devkitc_1", ["audio", "voice"]),
            # storage has no chip limit.
            ("rymcu_esp32_devkitc", ["iot_kit", "storage"]),
            ("rymcu_esp32_devkitc", ["iot_kit", "ui"]),
            ("rymcu_esp32_devkitc", ["ui", "appearance"]),
            ("rymcu_esp32_devkitc", ["ui", "apps", "miniapp"]),
            ("rymcu_esp32s3_devkitc_1", ["ui", "apps", "miniapp"]),
            ("rymcu_esp32c3_devkitm_1", ["iot_kit", "storage"]),
            ("rymcu_esp32c3_devkitm_1", ["iot_kit", "ui"]),
            ("rymcu_esp32s3_devkitc_1", ["jpeg_alloc", "camera"]),
        )
        with tempfile.TemporaryDirectory(prefix="rodak-chip-gate-") as tmp:
            for index, (board, features, fragment) in enumerate(cases):
                with self.subTest(board=board, features=features):
                    path = _write_manifest(Path(tmp), f"chip-bad-{index}", {
                        "product": "ci_chip_gate", "board": board, "features": features})
                    with self.assertRaisesRegex(ValueError, re.escape(fragment)):
                        generate_product_compose.load_and_validate_product(path, repo_root=REPO_ROOT)
            for index, (board, features) in enumerate(legal):
                with self.subTest(board=board, features=features):
                    path = _write_manifest(Path(tmp), f"chip-ok-{index}", {
                        "product": "ci_chip_gate", "board": board, "features": features})
                    spec = generate_product_compose.load_and_validate_product(path, repo_root=REPO_ROOT)
                    self.assertEqual(spec["features"], features)

    def test_stale_idf_target_is_rejected_after_recipe_and_chip_rules(self):
        c3, s3 = "rymcu_esp32c3_devkitm_1", "rymcu_esp32s3_devkitc_1"
        cases = (
            # The board's chip decides; a stale esp32s3 target never opens a C3 recipe.
            (c3, ["storage", "usb_msc"], "esp32s3", "'usb_msc' requires a chip with USB OTG"),
            (c3, ["iot_kit", "audio"], "esp32s3", "'audio' requires a chip with PSRAM"),
            ("rymcu_esp32_devkitc", ["audio", "voice"], "esp32s3", "'audio' is restricted to ['esp32s3']"),
            (c3, ["iot_kit"], "esp32s3", "IDF_TARGET 'esp32s3' does not match board 'rymcu_esp32c3_devkitm_1' "
                                         "chip 'esp32c3'"),
            (s3, ["storage", "usb_msc"], "esp32c3", "IDF_TARGET 'esp32c3' does not match board "
                                                    "'rymcu_esp32s3_devkitc_1' chip 'esp32s3'"),
            # Recipe rules keep priority over a stale target.
            (c3, ["apps"], "esp32s3", "'apps' requires ['ui']"),
            (s3, ["ui", "rtc"], "esp32c3", "select the display peer, which requires 'jpeg_alloc'"),
            (s3, ["jpeg_alloc", "rtc"], "esp32c3", "'rtc' has no transport"),
            (s3, ["voice"], "esp32c3", "'voice' requires ['audio']"),
        )
        with tempfile.TemporaryDirectory(prefix="rodak-stale-target-") as tmp:
            for index, (board, features, target, fragment) in enumerate(cases):
                with self.subTest(board=board, features=features, target=target):
                    path = _write_manifest(Path(tmp), f"stale-{index}", {
                        "product": "ci_stale_target", "board": board, "features": features})
                    with self.assertRaisesRegex(ValueError, re.escape(fragment)):
                        generate_product_compose.load_and_validate_product(
                            path, repo_root=REPO_ROOT, idf_target=target)
            for index, (board, features, target) in enumerate((
                    (c3, ["iot_kit"], "esp32c3"), (s3, ["storage", "usb_msc"], "esp32s3"),
                    (s3, ["iot_kit"], None), (s3, ["iot_kit"], ""))):
                with self.subTest(board=board, target=target):
                    path = _write_manifest(Path(tmp), f"match-{index}", {
                        "product": "ci_stale_target", "board": board, "features": features})
                    spec = generate_product_compose.load_and_validate_product(
                        path, repo_root=REPO_ROOT, idf_target=target)
                    self.assertEqual(spec["chip"], "esp32c3" if board == c3 else "esp32s3")
            path = _write_manifest(Path(tmp), "cli", {
                "product": "ci_stale_target", "board": c3, "features": ["iot_kit"]})
            result = subprocess.run(
                [sys.executable, "-I", str(REPO_ROOT / "tools/generate_product_compose.py"),
                 "--product-json", str(path), "--output-dir", str(Path(tmp) / "out"), "--idf-target", "esp32s3"],
                capture_output=True, text=True, check=False,
            )
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("IDF_TARGET 'esp32s3' does not match board", result.stderr)
            self.assertFalse((Path(tmp) / "out").exists())

    def test_recipe_diagnostic_priority_matches_root_cmake(self):
        # A recipe breaking several rules names the 'ui' child first, then the rtc peer rule, and
        # only then a module prerequisite, as the root CMakeLists.txt does.
        cases = (
            (["apps", "voice"], "'apps' requires ['ui']"),
            (["ui", "camera", "rtc"], "select the display peer, which requires 'jpeg_alloc'"),
            (["usb_msc", "rtc"], "'rtc' has no transport"),
            (["usb_msc", "voice"], "'usb_msc' requires ['storage']"),
            (["voice", "camera"], "'voice' requires ['audio']"),
        )
        with tempfile.TemporaryDirectory(prefix="rodak-recipe-priority-") as tmp:
            for index, (features, fragment) in enumerate(cases):
                with self.subTest(features=features):
                    path = _write_manifest(Path(tmp), f"priority-{index}", {
                        "product": "ci_priority", "board": "rymcu_bigsmart", "features": features})
                    with self.assertRaisesRegex(ValueError, re.escape(fragment)):
                        generate_product_compose.load_and_validate_product(path, repo_root=REPO_ROOT)

    def test_undeclared_capabilities_keep_their_original_defaults(self):
        with tempfile.TemporaryDirectory(prefix="rodak-cap-defaults-") as tmp:
            tmp_dir = Path(tmp)
            expectations = {
                ("iot_kit",): {"status_led": True, "temp_humidity_sensor": True, "board_buttons": True,
                               "compact_display": False, "battery": False, "relay_actuator": False,
                               "sd_storage": False, "audio_output": False, "motion_sensor": False},
                ("ui", "apps"): {"status_led": False, "temp_humidity_sensor": False,
                                 "board_buttons": True, "compact_display": False, "battery": False,
                                 "relay_actuator": False, "sd_storage": False,
                                 "audio_output": False, "motion_sensor": False},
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
        gate = _import_post_project_gate()

        cases = [c for c in json.loads((FIXTURES / "invalid_recipes.json").read_text(encoding="utf-8"))
                 if "root_gate" in c]
        self.assertGreaterEqual(len(cases), 9)
        # The module prerequisites now fail before project() too; firmware_ci.py keeps its six
        # PRE_PROJECT_NEGATIVE_CASES, so these root texts live here rather than in the fixture.
        prerequisite_root_gates = {
            "voice_without_audio": "RodakOS Stage A feature 'voice' requires 'audio'",
            "camera_without_jpeg": "RodakOS Stage A feature 'camera' requires 'jpeg_alloc'",
            "camera_with_audio_without_jpeg": "RodakOS Stage A feature 'camera' requires 'jpeg_alloc'",
            "usb_msc_without_storage": "RodakOS Stage A feature 'usb_msc' requires 'storage'",
        }
        fixture = {c["name"]: c for c in json.loads((FIXTURES / "invalid_recipes.json").read_text(encoding="utf-8"))}
        for name, root_gate in prerequisite_root_gates.items():
            self.assertNotIn("root_gate", fixture[name])
            cases.append(dict(fixture[name], root_gate=root_gate))
        with tempfile.TemporaryDirectory(prefix="rodak-root-gate-") as tmp:
            harness = _probe_gate_harness(gate, Path(tmp) / "root")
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
                    # The root CMakeLists.txt layers the probe's own recipe last, from the
                    # repository path the manifest names, so it wins over every other layer.
                    layered = _layered_defaults(output)
                    expected = (harness.project / PROBE_USER_DEFAULTS[probe]).as_posix()
                    self.assertEqual(Path(layered[-1]).as_posix(), expected)
                    self.assertEqual([e for e in layered if e.endswith("sdkconfig.defaults.user")], [layered[-1]])


class ShippedAndFixtureOutputTests(unittest.TestCase):
    # SHA-256 of header + NUL + source for the shipped manifests, recorded from the generator
    # before Stage A recipe validation was added; validation must not change shipped output.
    SHIPPED_DIGESTS = {
        "env_display_node": "4045816a5a1ae5ab49ec351cd096f694230dc7499cf53ef7c9d73c8a572d7cb9",
        "esp32_oled_button_node": "28b96d3626eec1de564708c44ac2c96d343b050dcff0819ddc56fb479882aeaa",
        "esp32s3_devkitc_psram_node": "2ae680ba9fe18d6ccf6c5b482aa44b0455bfe10d20afe8cd803c59baebfc2f46",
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
                        "usb_msc", "rtc", "jpeg_alloc", "miniapp"):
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
                # The public screen encoder entry keeps EncodeJpeg, jpeg_enc_open and the wrapped
                # allocators in the ELF, so the post-build allocator audit has real code to check.
                "rodakos::DisplayService::CaptureJpeg(",
            ),
        },
    }
    ABSENT = ("appearance", "motion", "voice", "camera", "storage", "usb_msc", "audio", "miniapp")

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
                # A headless board without camera, codec or SD card devices, sized with the
                # compact no-PSRAM product recipe.
                self.assertEqual(manifest["board"], PROBE_BOARD)
                self.assertEqual(manifest["sdkconfig_defaults_user"], PROBE_USER_DEFAULTS[name])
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

    def test_probe_defaults_are_the_compact_recipe_and_only_rtc_adds_mbedtls(self):
        env = _defaults_settings(ENV_USER_DEFAULTS)
        env_only = ("CONFIG_RODAKOS_IOT_DRIVER_SSD1306=n", "CONFIG_RODAKOS_IOT_DRIVER_RELAY=n",
                    "CONFIG_RODAKOS_IOT_ACTUATOR_HUB=n",
                    "CONFIG_RODAKOS_UI_LUNAR_FONT=n", "CONFIG_RODAKOS_UI_BOOT_LOGO_FONT=n",
                    "CONFIG_RODAKOS_UI_ICON_FONT=n", "CONFIG_RODAKOS_UI_LARGE_ICON_FONT=n")
        for setting in ("# CONFIG_SPIRAM is not set", "CONFIG_RODAKOS_UI_CJK_FONT=n",
                        "CONFIG_COMPILER_OPTIMIZATION_SIZE=y"):
            self.assertIn(setting, env)
        root = _defaults_settings("sdkconfig.defaults")
        for name, relative in PROBE_USER_DEFAULTS.items():
            with self.subTest(probe=name):
                settings = _defaults_settings(relative)
                self.assertEqual(len(settings), len(set(settings)))
                # No line may turn PSRAM, the CJK font or another optimisation level back on.
                self.assertFalse([s for s in settings if s.startswith("CONFIG_SPIRAM")])
                self.assertFalse([s for s in settings
                                  if s.startswith("CONFIG_COMPILER_OPTIMIZATION_") and not s.endswith("_SIZE=y")])
                added = [s for s in settings if s not in env]
                missing = [s for s in env if s not in settings]
                if name == "rtc_display_probe":
                    # Env alone trims the iot_kit leaves it does not use (the probe has no iot_kit) and
                    # the lunar and boot wordmark fonts; the RTC probe keeps both font defaults.
                    self.assertCountEqual(missing, list(env_only))
                    for setting in env_only:
                        self.assertEqual(env.count(setting), 1, setting)
                        self.assertEqual(settings.count(setting), 0, setting)
                    self.assertTrue((FIXTURES / name / "sdkconfig.defaults.user").is_file())
                    self.assertEqual(added, list(RTC_MBEDTLS_DEFAULTS))
                    # The same values the BigSmart root defaults already set.
                    for setting in RTC_MBEDTLS_DEFAULTS:
                        self.assertIn(setting, root)
                else:
                    self.assertEqual(missing, [])
                    self.assertEqual(added, [])
                    self.assertFalse([s for s in settings if s.startswith("CONFIG_MBEDTLS_")])
        # The fixture copy names no product and the shipped Env recipe is unchanged.
        self.assertFalse([s for s in env if s.startswith("CONFIG_MBEDTLS_")])
        self.assertFalse((FIXTURES / "mid_ui_apps_probe" / "sdkconfig.defaults.user").exists())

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

    def test_rtc_probe_capture_takes_the_idle_early_return(self):
        # The probe never starts capture, so CaptureJpeg reaches EncodeLatestJpeg's first guard and
        # returns before any buffer, permit or encoder; EncodeJpeg stays only as a linked callee.
        source = (REPO_ROOT / "rodakos_modules/rodakos_ui/phone_os/display_service.cc").read_text(encoding="utf-8")
        capture = source[source.index("bool DisplayService::CaptureJpeg("):]
        self.assertIn("EncodeLatestJpeg(0, jpeg,", capture[: capture.index("\n}\n")])
        latest = source[source.index("DisplayService::EncodeStatus DisplayService::EncodeLatestJpeg("):]
        guard = latest.index("if (!capture_running_ || !has_frame_")
        self.assertLess(guard, latest.index("TryAcquireStream"))
        self.assertLess(guard, latest.index("EncodeJpeg(aligned_rgb888"))
        probe = (FIXTURES / "rtc_display_probe/main/app_main.cc").read_text(encoding="utf-8")
        self.assertIn("rodakos::DisplayService display(nullptr);", probe)
        self.assertIn("display.CaptureJpeg(jpeg)", probe)
        self.assertNotIn("EncodeJpeg", probe.split("extern \"C\"", 1)[1])
        self.assertNotIn("__attribute__", probe)
        self.assertNotIn("[[gnu::used]]", probe)
        audit = (REPO_ROOT / "cmake/screen_jpeg_allocator.cmake").read_text(encoding="utf-8")
        self.assertIn('"${PROJECT_DIR}/tests/product_compose/fixtures/rtc_display_probe/product.json"', audit)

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


def _generate_board_manager_inputs(gate, board: str, amend_dir: Path | None = None) -> tuple[set[str], dict]:
    """Run Board Manager 0.5.15's own parsers and board_manager.defaults writer offline for a
    board and optional product amend, as `idf.py bmgr -b <board> [-a <amend>]` does, in a scratch
    project. Returns the CONFIG_ESP_BOARD_* symbols it enables (without the CONFIG_ prefix) and
    the device-level dependencies it writes into gen_bmgr_codes/idf_component.yml."""
    generators = gate.load_generators()
    if generators is None:
        raise unittest.SkipTest("PyYAML is required to run Board Manager's generator")
    generator_class, _ = generators
    board_dir = next(gate.BOARDS.glob(f"*/{board}"))
    with tempfile.TemporaryDirectory(prefix="rodak-bmgr-deps-") as work, \
            contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()):
        logging.disable(logging.CRITICAL)
        try:
            generator = generator_class(gate.BMGR_ROOT, project_dir=work,
                                        amend_dir=str(amend_dir) if amend_dir else None)
            if not generator.resolve_amend_path(str(board_dir)):
                raise AssertionError(f"Board Manager rejected board {board}")
            peripherals, names, peripheral_types = generator.process_peripherals(
                str(board_dir / "board_peripherals.yaml"))
            device_types, device_subtypes = generator.process_devices(
                str(board_dir / "board_devices.yaml"), peripherals, names, str(board_dir))
            defaults = Path(work) / "board_manager.defaults"
            generator.sdkconfig_manager.generate_board_manager_defaults(
                board_path=str(board_dir), project_path=work, board_name=board,
                chip_name=gate.BOARD_CHIPS[board], output_file=str(defaults),
                device_types=device_types, peripheral_types=peripheral_types,
                device_subtypes=device_subtypes)
            symbols = {line[len("CONFIG_"):-len("=y")] for line in defaults.read_text(encoding="utf-8").splitlines()
                       if line.startswith("CONFIG_ESP_BOARD_") and line.endswith("=y")}
            device_dependencies = generator.dependency_manager.extract_device_dependencies(
                str(board_dir / "board_devices.yaml"), amend_plan=generator.amend_plan)
        finally:
            logging.disable(logging.NOTSET)
    return symbols, device_dependencies


_RULE_TARGET_EQ = re.compile(r'^target == "?([a-z0-9]+)"?$')
_RULE_TARGET_IN = re.compile(r"^target (not in|in) \[([^\]]*)\]$")
_RULE_CONFIG = re.compile(r"^\$CONFIG\{([A-Z0-9_]+)\} == True$")
_RULE_IDF_AT_LEAST = re.compile(r"^idf_version >=(\d+)\.(\d+)$")
IDF_VERSION = (6, 0)


class _MissingKconfig(Exception):
    """Component Manager 3.0.3 if_parser: a $CONFIG key absent from sdkconfig.json."""


def _rule_holds(expression: str, target: str, configs: set[str] | None) -> bool:
    """The component manager rule forms the build's manifests and lock use. Any other form fails
    rather than being guessed, so a new conditional dependency cannot slip past the model.
    `configs=None` is the cold first pass, before Kconfig has ever been generated."""
    expression = expression.strip().strip('"')
    if match := _RULE_TARGET_EQ.match(expression):
        return target == match.group(1)
    if match := _RULE_TARGET_IN.match(expression):
        listed = {t.strip().strip('"') for t in match.group(2).split(",")}
        return (target in listed) == (match.group(1) == "in")
    if match := _RULE_CONFIG.match(expression):
        if configs is None:
            raise _MissingKconfig(match.group(1))
        return match.group(1) in configs
    if match := _RULE_IDF_AT_LEAST.match(expression):
        return IDF_VERSION >= (int(match.group(1)), int(match.group(2)))
    raise AssertionError(f"unmodelled component manager rule '{expression}'")


def _dependency_selected(spec, target: str, configs: set[str] | None) -> bool:
    # 'rules' must all hold; 'matches' selects the dependency when any of them holds. A missing
    # Kconfig key skips the whole dependency for that pass (models.py meet_optional_dependencies).
    if not isinstance(spec, dict):
        return True
    rules = [r["if"] for r in spec.get("rules", [])]
    matches = [m["if"] for m in spec.get("matches", [])]
    try:
        if not all(_rule_holds(r, target, configs) for r in rules):
            return False
        return not matches or any(_rule_holds(m, target, configs) for m in matches)
    except _MissingKconfig:
        return False


# Git-ignored Board Manager output. Its manifest on disk belongs to whichever board was generated
# last, so the selected board's edges come only from the fresh `device_dependencies`.
GENERATED_COMPONENT_DIRS = frozenset({"gen_bmgr_codes"})


def _resolved_component_closure(features: list[str], board_configs: set[str] | None,
                                device_dependencies: dict, target: str,
                                manifest_overrides: dict[str, str] | None = None,
                                components_dir: Path | None = None) -> set[str]:
    """Build components that the root project discovers for a recipe, closed over every local
    manifest and the pinned dependencies.lock, with each conditional dependency evaluated against
    the selected board's generated Board Manager configuration (None: the cold first pass).
    `manifest_overrides` maps a component directory name to replacement manifest text, and
    `components_dir` replaces the checkout's components/ directory."""
    import yaml  # noqa: PLC0415

    lock = yaml.safe_load((REPO_ROOT / "dependencies.lock").read_text(encoding="utf-8"))["dependencies"]

    def lock_key(name: str) -> str:
        for candidate in (name, f"espressif/{name}", name.split("/")[-1]):
            if candidate in lock:
                return candidate
        raise AssertionError(f"dependency '{name}' is not pinned in dependencies.lock")

    def component_name(key: str) -> str:
        return key if lock[key]["source"]["type"] == "local" else key.replace("/", "__")

    roots = [path for path in (components_dir or REPO_ROOT / "components").iterdir()
             if (path / "CMakeLists.txt").is_file() and path.name not in GENERATED_COMPONENT_DIRS]
    for feature in features:
        roots.extend(REPO_ROOT / "rodakos_modules" / module for module in STAGE_A_MODULE_DIRS[feature])
    selected = {path.name for path in roots} | {"gen_bmgr_codes", "main"}
    pending: list[tuple[str, object]] = list(device_dependencies.items())
    for root in roots:
        manifest = root / "idf_component.yml"
        if manifest_overrides and root.name in manifest_overrides:
            text = manifest_overrides[root.name]
        elif manifest.is_file():
            text = manifest.read_text(encoding="utf-8")
        else:
            continue
        pending.extend((yaml.safe_load(text) or {}).get("dependencies", {}).items())
    visited: set[str] = set()
    while pending:
        name, spec = pending.pop()
        if name == "idf" or not _dependency_selected(spec, target, board_configs):
            continue
        key = lock_key(name)
        if key in visited:
            continue
        visited.add(key)
        selected.add(component_name(key))
        pending.extend((dep["name"], dep) for dep in lock[key].get("dependencies", []))
    return selected


class BoardBackedProbeDependencyTests(unittest.TestCase):
    """The probes' BUILD_COMPONENTS come from the board too: Board Manager turns each declared
    device into CONFIG_ESP_BOARD_DEV_*_SUPPORT, and esp_board_manager's manifest pulls managed
    components on those symbols whether or not the device is initialised. This regression feeds
    that real generation through the pinned dependency graph into the unmodified root gate."""

    BOARD_MEDIA = ("ESP_BOARD_DEV_CAMERA_SUPPORT", "ESP_BOARD_DEV_AUDIO_CODEC_SUPPORT",
                   "ESP_BOARD_DEV_FS_FAT_SUPPORT")
    MEDIA_COMPONENTS = ("espressif__esp_video", "espressif__esp_codec_dev", "espressif__esp_cam_sensor",
                        "espressif__usb_host_uvc", "espressif__esp-sr", "espressif__esp_tinyusb",
                        "rodakos_audio", "rodakos_camera", "rodakos_storage", "rodakos_voice", "quirc")

    @classmethod
    def setUpClass(cls):
        cls.gate = _import_post_project_gate()
        cls.generated = {}

    def generation(self, board: str) -> tuple[set[str], dict]:
        if board not in self.generated:
            self.generated[board] = _generate_board_manager_inputs(self.gate, board)
        return self.generated[board]

    def closure(self, features: list[str], board: str) -> list[str]:
        configs, device_dependencies = self.generation(board)
        resolved = _resolved_component_closure(features, configs, device_dependencies,
                                               self.gate.BOARD_CHIPS[board])
        return sorted(resolved | set(self.gate.CORE))

    def run_gate(self, harness, product: Path, board: str, components: list[str]):
        config = self.gate.resolved_config(
            components, adc="ESP_BOARD_PERIPH_ADC_SUPPORT" in self.generation(board)[0],
            # Both probes take the compact product defaults, which resolve the CJK leaf off.
            CONFIG_RODAKOS_UI_CJK_FONT="")
        return harness.run(product=product, components=components, config=config,
                           metadata=self.gate.generate_board_metadata(board))

    def test_probe_board_generates_no_media_devices(self):
        configs, device_dependencies = self.generation(PROBE_BOARD)
        self.assertIn("ESP_BOARD_DEV_BUTTON_SUPPORT", configs)
        self.assertIn("ESP_BOARD_DEV_LED_STRIP_SUPPORT", configs)
        for symbol in self.BOARD_MEDIA:
            self.assertNotIn(symbol, configs)
        self.assertEqual(device_dependencies, {})
        # The board that used to back the probes declares all three, init_skip notwithstanding.
        bigsmart, bigsmart_dependencies = self.generation("rymcu_bigsmart")
        for symbol in self.BOARD_MEDIA:
            self.assertIn(symbol, bigsmart)
        self.assertIn("esp_io_expander_pca9557", bigsmart_dependencies)

    def test_board_manager_manifest_pulls_media_on_generated_symbols(self):
        manifest = (REPO_ROOT / "components/esp_board_manager/idf_component.yml").read_text(encoding="utf-8")
        for package, symbol in (("espressif/esp_video", "ESP_BOARD_DEV_CAMERA_SUPPORT"),
                                ("espressif/esp_codec_dev", "ESP_BOARD_DEV_AUDIO_CODEC_SUPPORT")):
            with self.subTest(package=package):
                block = manifest[manifest.index(f"  {package}:"):]
                self.assertIn(f"$CONFIG{{{symbol}}} == True", block[: block.index("version:")])

    def test_probe_recipes_resolve_no_media_and_pass_the_root_gate(self):
        if shutil.which("cmake") is None:
            self.skipTest("cmake is required to run the root Stage A gate")
        with tempfile.TemporaryDirectory(prefix="rodak-probe-board-") as tmp:
            harness = _probe_gate_harness(self.gate, Path(tmp) / "root")
            for name, expected in CiLinkProbeFixtureTests.PROBES.items():
                with self.subTest(probe=name):
                    # Generated for the board and features the fixture itself names.
                    path = FIXTURES / name / "product.json"
                    manifest = json.loads(path.read_text(encoding="utf-8"))
                    spec = generate_product_compose.load_and_validate_product(path, repo_root=REPO_ROOT)
                    components = self.closure(spec["features"], manifest["board"])
                    for component in self.gate.components_for(expected["features"]):
                        self.assertIn(component, components)
                    for component in self.MEDIA_COMPONENTS:
                        self.assertNotIn(component, components)
                    self.assertIn("espressif__button", components)
                    self.assertIn("espressif__led_strip", components)
                    code, output = self.run_gate(harness, path, manifest["board"], components)
                    self.assertEqual(code, 0, output)
                    self.assertIn(self.gate.PASS_MARKER, output)

    def test_same_recipes_on_bigsmart_are_rejected_for_board_media(self):
        if shutil.which("cmake") is None:
            self.skipTest("cmake is required to run the root Stage A gate")
        with tempfile.TemporaryDirectory(prefix="rodak-probe-bigsmart-") as tmp:
            harness = _probe_gate_harness(self.gate, Path(tmp) / "root")
            for name, expected in CiLinkProbeFixtureTests.PROBES.items():
                with self.subTest(probe=name):
                    manifest = json.loads((FIXTURES / name / "product.json").read_text(encoding="utf-8"))
                    manifest["board"] = "rymcu_bigsmart"
                    path = _write_manifest(Path(tmp), name, manifest)
                    components = self.closure(expected["features"], "rymcu_bigsmart")
                    for component in ("espressif__esp_video", "espressif__esp_codec_dev",
                                      "esp_io_expander_pca9557"):
                        self.assertIn(component, components)
                    # A features-only graph misses exactly what the board adds.
                    self.assertNotIn("espressif__esp_video", self.gate.components_for(expected["features"]))
                    code, output = self.run_gate(harness, path, "rymcu_bigsmart", components)
                    self.assertNotEqual(code, 0, output)
                    self.assertNotIn(self.gate.PASS_MARKER, output)
                    self.assertIn("disabled feature 'camera' still pulled component 'espressif__esp_video' "
                                  "into BUILD_COMPONENTS", self.gate.flat(output))

    def test_unmodelled_rule_forms_fail_closed(self):
        self.assertFalse(_dependency_selected(
            {"matches": [{"if": "$CONFIG{ESP_BOARD_DEV_LCD_TOUCH_SUPPORT} == True"}]}, "esp32s3", None))
        self.assertTrue(_rule_holds('"target == esp32s3"', "esp32s3", set()))
        self.assertFalse(_rule_holds('target not in ["linux", "esp32s3"]', "esp32s3", set()))
        self.assertTrue(_rule_holds("$CONFIG{ESP_BOARD_DEV_CAMERA_SUPPORT} == True", "esp32s3",
                                    {"ESP_BOARD_DEV_CAMERA_SUPPORT"}))
        with self.assertRaisesRegex(AssertionError, "unmodelled component manager rule"):
            _rule_holds("$CONFIG{ESP_BOARD_DEV_CAMERA_SUPPORT} != False", "esp32s3", set())


BOARD_DEVICE_COMPONENTS = ("esp_io_expander_pca9557", "espressif__esp_lcd_touch_gt911")


class BoardDeviceDependencyGraphTests(unittest.TestCase):
    """PCA9557 and GT911 follow the selected board's generated devices, on the cold first
    component-manager pass and on the configured pass alike: BigSmart keeps both, while the
    touch-free S3 boards, the PSRAM node, env_display_node and the CI probes resolve neither,
    and neither is ever reached through the ui feature alone."""

    @classmethod
    def setUpClass(cls):
        cls.gate = _import_post_project_gate()
        cls.generated = {}

    def generation(self, board: str, amend: str | None = None) -> tuple[set[str], dict]:
        key = (board, amend)
        if key not in self.generated:
            self.generated[key] = _generate_board_manager_inputs(
                self.gate, board, REPO_ROOT / amend if amend else None)
        return self.generated[key]

    def targets(self):
        """(label, board, amend, features) for every target the firmware CI builds."""
        targets = [("rymcu_bigsmart", "rymcu_bigsmart", None,
                    rodak_paths.load_board_manifest("rymcu_bigsmart")["features"])]
        for board in ("rymcu_esp32_devkitc", "rymcu_esp32c3_devkitm_1", "rymcu_esp32s3_devkitc_1"):
            targets.append((board, board, None, rodak_paths.load_board_manifest(board)["features"]))
        for product in ("esp32s3_devkitc_psram_node", "esp32_oled_button_node", "env_display_node"):
            manifest = json.loads((REPO_ROOT / "products" / product / "product.json").read_text(encoding="utf-8"))
            targets.append((product, manifest["board"], manifest.get("amend_dir"), manifest["features"]))
        for name in CiLinkProbeFixtureTests.PROBES:
            manifest = json.loads((FIXTURES / name / "product.json").read_text(encoding="utf-8"))
            targets.append((name, manifest["board"], manifest.get("amend_dir"), manifest["features"]))
        return targets

    def closure(self, board, amend, features, *, cold=False, overrides=None, components_dir=None):
        configs, device_dependencies = self.generation(board, amend)
        return _resolved_component_closure(features, None if cold else configs, device_dependencies,
                                           self.gate.BOARD_CHIPS[board], manifest_overrides=overrides,
                                           components_dir=components_dir)

    def stale_components(self, tmp: Path, board: str = "rymcu_bigsmart") -> Path:
        """A copy of components/ whose git-ignored gen_bmgr_codes still holds `board`'s generated
        CMakeLists.txt and idf_component.yml, as a checkout does after building that board."""
        import yaml  # noqa: PLC0415

        components = tmp / "components"
        for source in (REPO_ROOT / "components").iterdir():
            if source.name in GENERATED_COMPONENT_DIRS or not (source / "CMakeLists.txt").is_file():
                continue
            (components / source.name).mkdir(parents=True)
            for name in ("CMakeLists.txt", "idf_component.yml"):
                if (source / name).is_file():
                    shutil.copyfile(source / name, components / source.name / name)
        stale = components / "gen_bmgr_codes"
        stale.mkdir()
        (stale / "CMakeLists.txt").write_text(
            'idf_component_register(SRCS "gen_board_info.c" INCLUDE_DIRS "." REQUIRES esp_board_manager)\n',
            encoding="utf-8")
        _, device_dependencies = self.generation(board)
        (stale / "idf_component.yml").write_text(
            yaml.dump({"dependencies": dict(device_dependencies)}, default_flow_style=False, sort_keys=False),
            encoding="utf-8")
        return components

    def test_stale_bigsmart_generation_never_reaches_another_target(self):
        try:
            import yaml  # noqa: PLC0415
        except ImportError:
            self.skipTest("PyYAML is required to run Board Manager's generator")

        with tempfile.TemporaryDirectory(prefix="rodak-stale-bmgr-") as tmp:
            components = self.stale_components(Path(tmp))
            stale = yaml.safe_load((components / "gen_bmgr_codes/idf_component.yml").read_text(encoding="utf-8"))
            self.assertIn("esp_io_expander_pca9557", stale["dependencies"])
            self.assertIn("espressif/esp_lcd_touch_gt911", stale["dependencies"])
            labels = [label for label, *_ in self.targets()]
            self.assertIn("esp32_oled_button_node", labels)
            for label, board, amend, features in self.targets():
                for cold in (True, False):
                    with self.subTest(target=label, cold=cold):
                        fresh = self.closure(board, amend, features, cold=cold)
                        isolated = self.closure(board, amend, features, cold=cold, components_dir=components)
                        self.assertEqual(isolated, fresh)
                        self.assertIn("gen_bmgr_codes", isolated)
                        if board != "rymcu_bigsmart":
                            for name in BOARD_DEVICE_COMPONENTS:
                                self.assertNotIn(name, isolated)
                        # Control: reading the stale manifest as a root leaks BigSmart's devices.
                        with mock.patch.dict(globals(), GENERATED_COMPONENT_DIRS=frozenset()):
                            leaked = self.closure(board, amend, features, cold=cold, components_dir=components)
                        for name in BOARD_DEVICE_COMPONENTS:
                            self.assertIn(name, leaked)

    def test_board_devices_follow_the_board_on_cold_and_configured_passes(self):
        for label, board, amend, features in self.targets():
            for cold in (True, False):
                with self.subTest(target=label, cold=cold):
                    components = self.closure(board, amend, features, cold=cold)
                    expected = BOARD_DEVICE_COMPONENTS if board == "rymcu_bigsmart" else ()
                    for name in BOARD_DEVICE_COMPONENTS:
                        self.assertEqual(name in components, name in expected, sorted(components))
                    for name in ("rodakos_hal_boards", "esp_board_manager", "gen_bmgr_codes"):
                        self.assertIn(name, components)

    def test_generated_edges_alone_carry_bigsmart_through_the_cold_pass(self):
        configs, device_dependencies = self.generation("rymcu_bigsmart")
        self.assertIn("ESP_BOARD_DEV_LCD_TOUCH_SUPPORT", configs)
        self.assertEqual(device_dependencies["espressif/esp_lcd_touch_gt911"], "*")
        self.assertIn("override_path", device_dependencies["esp_io_expander_pca9557"])
        features = rodak_paths.load_board_manifest("rymcu_bigsmart")["features"]
        stripped = {name: spec for name, spec in device_dependencies.items()
                    if name not in ("espressif/esp_lcd_touch_gt911", "esp_io_expander_pca9557")}
        with tempfile.TemporaryDirectory(prefix="rodak-stale-bmgr-") as tmp:
            # A stale BigSmart gen_bmgr_codes on disk must not stand in for the stripped edges either.
            for components_dir in (None, self.stale_components(Path(tmp))):
                with self.subTest(stale=components_dir is not None):
                    cold = _resolved_component_closure(features, None, device_dependencies, "esp32s3",
                                                       components_dir=components_dir)
                    without = _resolved_component_closure(features, None, stripped, "esp32s3",
                                                          components_dir=components_dir)
                    for name in BOARD_DEVICE_COMPONENTS:
                        self.assertIn(name, cold)
                        # The HAL pin is Kconfig-conditioned, so it never substitutes for the generated edge.
                        self.assertNotIn(name, without)
                    self.assertIn("gen_bmgr_codes", without)

    def test_ui_feature_alone_never_reaches_board_devices(self):
        configs, device_dependencies = self.generation("rymcu_esp32s3_devkitc_1")
        self.assertNotIn("ESP_BOARD_DEV_LCD_TOUCH_SUPPORT", configs)
        for features in (["ui"], ["ui", "apps"], ["ui", "apps", "appearance", "motion", "jpeg_alloc", "rtc"]):
            with self.subTest(features=features):
                components = _resolved_component_closure(features, configs, device_dependencies, "esp32s3")
                self.assertIn("lvgl__lvgl", components)
                for name in BOARD_DEVICE_COMPONENTS:
                    self.assertNotIn(name, components)

    def test_reverted_manifests_leak_board_devices_into_touch_free_targets(self):
        """The pre-A2 manifests are realistic negative controls: each reverted edge reappears."""
        hal_ungated = ('dependencies:\n  espressif/esp_lcd_touch_gt911:\n    version: "1.2.0~3"\n'
                       '    rules:\n      - if: "target == esp32s3"\n')
        hal_pca = ('dependencies:\n  esp_io_expander_pca9557:\n    override_path: '
                   'boards/rymcu/rymcu_bigsmart/components/esp_io_expander_pca9557\n'
                   '    rules:\n      - if: "target == esp32s3"\n')
        ui_gt911 = ((REPO_ROOT / "rodakos_modules/rodakos_ui/idf_component.yml").read_text(encoding="utf-8")
                    .replace("dependencies:\n", 'dependencies:\n  espressif/esp_lcd_touch_gt911:\n'
                             '    version: "1.2.0~3"\n    rules:\n      - if: "target == esp32s3"\n', 1))
        cases = (
            ("esp32s3_devkitc_psram_node", "rymcu_esp32s3_devkitc_1", None, ["iot_kit"],
             {"rodakos_hal_boards": hal_ungated}, "espressif__esp_lcd_touch_gt911"),
            ("env_display_node", "rymcu_esp32s3_devkitc_1", "products/env_display_node/amend", ["iot_kit", "ui"],
             {"rodakos_ui": ui_gt911}, "espressif__esp_lcd_touch_gt911"),
            ("rymcu_esp32s3_devkitc_1", "rymcu_esp32s3_devkitc_1", None, ["iot_kit"],
             {"rodakos_hal_boards": hal_pca}, "esp_io_expander_pca9557"),
        )
        for label, board, amend, features, overrides, leaked in cases:
            for cold in (True, False):
                with self.subTest(target=label, cold=cold, leaked=leaked):
                    self.assertNotIn(leaked, self.closure(board, amend, features, cold=cold))
                    self.assertIn(leaked, self.closure(board, amend, features, cold=cold, overrides=overrides))


if __name__ == "__main__":
    unittest.main()
