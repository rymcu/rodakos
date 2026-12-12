"""Unit and host-compilation tests for tools/generate_product_compose.py and StandardProductSpec."""

from __future__ import annotations

import json
import os
from pathlib import Path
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


if __name__ == "__main__":
    unittest.main()
