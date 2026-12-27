"""Unit and integration tests for tools/configurator visual trimming and local build studio."""

from __future__ import annotations

import hashlib
import json
from pathlib import Path
import posixpath
import re
import shutil
import sys
import tempfile
import threading
import time
import unittest
from unittest.mock import patch
from urllib.error import HTTPError
from urllib.request import Request, urlopen

REPO_ROOT = Path(__file__).resolve().parents[2]
if str(REPO_ROOT) not in sys.path:
    sys.path.insert(0, str(REPO_ROOT))

from tools.configurator import builder, model, product_io, server  # noqa: E402


class ConfiguratorModelTests(unittest.TestCase):
    def test_discovers_boards_products_and_managed_pins(self) -> None:
        boards = {b["board"]: b for b in model.discover_boards(REPO_ROOT)}
        self.assertEqual(
            sorted(boards),
            [
                "rymcu_bigsmart",
                "rymcu_esp32_devkitc",
                "rymcu_esp32c3_devkitm_1",
                "rymcu_esp32s3_devkitc_1",
            ],
        )
        self.assertEqual(boards["rymcu_bigsmart"]["slot_capacity_bytes"], 0xD50000)
        self.assertTrue(boards["rymcu_bigsmart"]["has_battery_voltage_adc"])
        self.assertIn("appearance", boards["rymcu_bigsmart"]["effective_features"])
        self.assertIn("motion", boards["rymcu_bigsmart"]["effective_features"])

        self.assertEqual(boards["rymcu_esp32s3_devkitc_1"]["slot_capacity_bytes"], 0x1D0000)
        self.assertFalse(boards["rymcu_esp32s3_devkitc_1"]["has_battery_voltage_adc"])

        products = {p["product"]: p for p in model.discover_products(REPO_ROOT)}
        for expected_prod in (
            "env_display_node",
            "esp32_oled_button_node",
            "esp32s3_devkitc_psram_node",
        ):
            self.assertIn(expected_prod, products)

        self.assertFalse(products["env_display_node"]["stage_b"]["CONFIG_RODAKOS_UI_CJK_FONT"])
        self.assertFalse(products["env_display_node"]["stage_b"]["CONFIG_RODAKOS_IOT_DRIVER_RELAY"])

        pins = model.discover_managed_pins(REPO_ROOT)
        self.assertIn("lvgl/lvgl", pins)
        self.assertIn("espressif/esp-sr", pins)
        self.assertIn("espressif/mqtt", pins)

    def test_stage_a_chip_and_capability_validation_rules(self) -> None:
        # Valid compact display recipe on ESP32-S3
        ok = model.evaluate_recipe(
            {
                "mode": "product",
                "board": "rymcu_esp32s3_devkitc_1",
                "product": "demo_panel",
                "profile": "hybrid-aiot",
                "features": ["iot_kit", "ui"],
                "capabilities": {"compact_display": True, "temp_humidity_sensor": True},
                "stage_b": {"CONFIG_RODAKOS_UI_CJK_FONT": False},
            },
            repo_root=REPO_ROOT,
        )
        self.assertTrue(ok["valid"], ok["errors"])
        self.assertIn("espressif/esp-sr", ok["components"]["excluded_managed"])
        self.assertIn("lvgl/lvgl", ok["components"]["active_managed"])

        # Missing prerequisites: voice without audio, apps without ui, rtc display without jpeg_alloc
        for bad_features, expected_msg in (
            (["voice"], "'voice' requires 'audio'"),
            (["apps"], "'apps' requires 'ui'"),
            (["ui", "rtc"], "requires 'jpeg_alloc'"),
            (["rtc"], "'rtc' has no transport"),
            (["camera", "audio"], "'camera' requires 'jpeg_alloc'"),
            (["usb_msc"], "'usb_msc' requires 'storage'"),
            (["miniapp"], "'miniapp' requires 'ui' and 'apps'"),
            (["ui", "miniapp"], "'miniapp' requires 'apps'"),
        ):
            res = model.evaluate_recipe(
                {
                    "mode": "product",
                    "board": "rymcu_esp32s3_devkitc_1",
                    "product": "bad_recipe",
                    "features": bad_features,
                    "capabilities": {
                        "status_led": False,
                        "temp_humidity_sensor": False,
                        "board_buttons": False,
                    },
                },
                repo_root=REPO_ROOT,
            )
            self.assertFalse(res["valid"], bad_features)
            joined = " | ".join(e["message"] for e in res["errors"])
            self.assertIn(expected_msg, joined)

        # V2.3: Cross-chip 'ui' on esp32 & esp32c3 is valid; 'appearance' is valid on esp32 but rejected on esp32c3
        for cross_board in ("rymcu_esp32_devkitc", "rymcu_esp32c3_devkitm_1"):
            cross_ui = model.evaluate_recipe(
                {
                    "mode": "product",
                    "board": cross_board,
                    "product": "cross_chip_ui",
                    "profile": "hybrid-aiot",
                    "features": ["iot_kit", "ui"],
                    "capabilities": {"compact_display": True, "temp_humidity_sensor": True},
                    "stage_b": {
                        "CONFIG_RODAKOS_UI_CJK_FONT": False,
                        "CONFIG_RODAKOS_UI_ICON_FONT": False,
                        "CONFIG_RODAKOS_UI_LARGE_ICON_FONT": False,
                        "CONFIG_COMPILER_OPTIMIZATION_SIZE": True,
                    },
                },
                repo_root=REPO_ROOT,
            )
            self.assertTrue(cross_ui["valid"], (cross_board, cross_ui["errors"]))

        esp32_appearance_ok = model.evaluate_recipe(
            {
                "mode": "product",
                "board": "rymcu_esp32_devkitc",
                "product": "esp32_theme_panel",
                "profile": "hybrid-aiot",
                "features": ["ui", "appearance"],
                "capabilities": {"compact_display": True},
            },
            repo_root=REPO_ROOT,
        )
        self.assertTrue(esp32_appearance_ok["valid"], esp32_appearance_ok["errors"])

        c3_appearance_bad = model.evaluate_recipe(
            {
                "mode": "product",
                "board": "rymcu_esp32c3_devkitm_1",
                "product": "c3_theme_bad",
                "profile": "hybrid-aiot",
                "features": ["ui", "appearance"],
            },
            repo_root=REPO_ROOT,
        )
        self.assertFalse(c3_appearance_bad["valid"])
        self.assertTrue(any("supports PSRAM" in e["message"] for e in c3_appearance_bad["errors"]))

        # V2.3: 'camera' requires only 'jpeg_alloc' (decoupled from 'audio')
        silent_cam = model.evaluate_recipe(
            {
                "mode": "product",
                "board": "rymcu_esp32s3_devkitc_1",
                "product": "silent_camera_node",
                "features": ["jpeg_alloc", "camera"],
                "capabilities": {"status_led": False, "temp_humidity_sensor": False},
            },
            repo_root=REPO_ROOT,
        )
        self.assertTrue(silent_cam["valid"], silent_cam["errors"])
        self.assertNotIn("rodakos_audio", silent_cam["components"]["active_rodakos"])

        # V2.3 Stage B Camera cross-leaf gate: CALIBRATION=y requires SETUP_QR=y
        cam_cal_bad = model.evaluate_recipe(
            {
                "mode": "product",
                "board": "rymcu_esp32s3_devkitc_1",
                "product": "bad_cam_cal",
                "features": ["jpeg_alloc", "camera"],
                "stage_b": {
                    "CONFIG_RODAKOS_CAMERA_SETUP_QR": False,
                    "CONFIG_RODAKOS_CAMERA_CALIBRATION": True,
                },
            },
            repo_root=REPO_ROOT,
        )
        self.assertFalse(cam_cal_bad["valid"])
        self.assertTrue(
            any("CONFIG_RODAKOS_CAMERA_SETUP_QR=y" in e["message"] for e in cam_cal_bad["errors"])
        )

        # Chip gate: audio on esp32c3 must fail
        c3_bad = model.evaluate_recipe(
            {
                "mode": "product",
                "board": "rymcu_esp32c3_devkitm_1",
                "product": "c3_audio_bad",
                "features": ["iot_kit", "audio"],
            },
            repo_root=REPO_ROOT,
        )
        self.assertFalse(c3_bad["valid"])
        self.assertTrue(any("PSRAM" in e["message"] for e in c3_bad["errors"]))

        # Capability Stage B gates: temp_humidity_sensor, status_led, and relay_actuator
        no_sensor_drv = model.evaluate_recipe(
            {
                "mode": "product",
                "board": "rymcu_esp32_devkitc",
                "product": "sensor_no_drv",
                "features": ["iot_kit"],
                "capabilities": {"temp_humidity_sensor": True},
                "stage_b": {
                    "CONFIG_RODAKOS_IOT_DRIVER_AHT20": False,
                    "CONFIG_RODAKOS_IOT_DRIVER_SHT3X": False,
                },
            },
            repo_root=REPO_ROOT,
        )
        self.assertFalse(no_sensor_drv["valid"])
        self.assertTrue(any("AHT20" in e["message"] for e in no_sensor_drv["errors"]))

        no_status_led_drv = model.evaluate_recipe(
            {
                "mode": "product",
                "board": "rymcu_esp32c3_devkitm_1",
                "product": "no_status_led_leaf",
                "features": ["iot_kit"],
                "capabilities": {"status_led": True, "temp_humidity_sensor": False},
                "stage_b": {"CONFIG_RODAKOS_IOT_STATUS_LED": False},
            },
            repo_root=REPO_ROOT,
        )
        self.assertFalse(no_status_led_drv["valid"])
        self.assertTrue(
            any("CONFIG_RODAKOS_IOT_STATUS_LED" in e["message"] for e in no_status_led_drv["errors"])
        )

        no_actuator_hub = model.evaluate_recipe(
            {
                "mode": "product",
                "board": "rymcu_esp32c3_devkitm_1",
                "product": "relay_without_hub",
                "features": ["iot_kit"],
                "capabilities": {"relay_actuator": True, "status_led": False, "temp_humidity_sensor": False},
                "stage_b": {
                    "CONFIG_RODAKOS_IOT_DRIVER_RELAY": True,
                    "CONFIG_RODAKOS_IOT_ACTUATOR_HUB": False,
                },
            },
            repo_root=REPO_ROOT,
        )
        self.assertFalse(no_actuator_hub["valid"])
        self.assertTrue(
            any("CONFIG_RODAKOS_IOT_ACTUATOR_HUB" in e["message"] for e in no_actuator_hub["errors"])
        )

        # Battery capability gate: fails without adc_battery_voltage, succeeds on headless-aiot with amend adc_battery_voltage
        bad_battery = model.evaluate_recipe(
            {
                "mode": "product",
                "board": "rymcu_esp32s3_devkitc_1",
                "product": "bad_bat",
                "profile": "hybrid-aiot",
                "features": ["iot_kit"],
                "capabilities": {"battery": True},
            },
            repo_root=REPO_ROOT,
        )
        self.assertFalse(bad_battery["valid"])
        self.assertTrue(any("adc_battery_voltage" in e["message"] for e in bad_battery["errors"]))

        amend_battery_ok = model.evaluate_recipe(
            {
                "mode": "product",
                "board": "rymcu_esp32c3_devkitm_1",
                "product": "c3_battery_sensor",
                "profile": "headless-aiot",
                "features": ["iot_kit"],
                "capabilities": {"battery": True, "status_led": True, "temp_humidity_sensor": True},
                "peripherals": {
                    "custom_buses": [
                        {
                            "kind": "adc",
                            "name": "adc_battery_voltage",
                            "pin": 2,
                            "atten": "ADC_ATTEN_DB_12",
                        }
                    ]
                },
            },
            repo_root=REPO_ROOT,
        )
        self.assertTrue(amend_battery_ok["valid"], amend_battery_ok["errors"])
        self.assertTrue(amend_battery_ok["board"]["effective_has_adc"])
        self.assertTrue(amend_battery_ok["stage_b"]["CONFIG_RODAKOS_BATTERY_ADC"])

        # V2.3 new Standard capabilities: sd_storage, audio_output, motion_sensor
        for cap_key, needed_feat, ok_feats in (
            ("sd_storage", "storage", ["iot_kit", "storage"]),
            ("audio_output", "audio", ["iot_kit", "audio"]),
            ("motion_sensor", "motion", ["iot_kit", "ui", "motion"]),
        ):
            missing_cap = model.evaluate_recipe(
                {
                    "mode": "product",
                    "board": "rymcu_esp32s3_devkitc_1",
                    "product": f"bad_{cap_key}",
                    "features": ["iot_kit"],
                    "capabilities": {cap_key: True},
                },
                repo_root=REPO_ROOT,
            )
            self.assertFalse(missing_cap["valid"], cap_key)
            self.assertTrue(
                any(needed_feat in e["message"] for e in missing_cap["errors"]),
                missing_cap["errors"],
            )

            valid_cap = model.evaluate_recipe(
                {
                    "mode": "product",
                    "board": "rymcu_esp32s3_devkitc_1",
                    "product": f"ok_{cap_key}",
                    "features": ok_feats,
                    "capabilities": {cap_key: True},
                },
                repo_root=REPO_ROOT,
            )
            self.assertTrue(valid_cap["valid"], (cap_key, valid_cap["errors"]))

    def test_phone_apps_matrix_matches_app_features_contract(self) -> None:
        # Full BigSmart -> 16 apps
        big = model.evaluate_recipe(
            {"mode": "board", "board": "rymcu_bigsmart"},
            repo_root=REPO_ROOT,
        )
        self.assertTrue(big["valid"])
        self.assertEqual(big["phone_apps"]["active_count"], 16)

        # BigSmart with SYSTEM_INFO=n -> 15 apps
        big_15 = model.evaluate_recipe(
            {
                "mode": "board",
                "board": "rymcu_bigsmart",
                "stage_b": {"CONFIG_RODAKOS_APP_SYSTEM_INFO": False},
            },
            repo_root=REPO_ROOT,
        )
        self.assertEqual(big_15["phone_apps"]["active_count"], 15)

        # Minimal ui + apps -> 8 base apps; turning all 6 base app leaves off -> 2 apps (Home, Settings)
        mid_8 = model.resolve_phone_apps(["ui", "apps"], {})
        self.assertEqual(mid_8["active_count"], 8)

        mid_2 = model.resolve_phone_apps(
            ["ui", "apps"],
            {
                "CONFIG_RODAKOS_APP_CALENDAR": False,
                "CONFIG_RODAKOS_APP_CLOCK": False,
                "CONFIG_RODAKOS_APP_MESSAGES": False,
                "CONFIG_RODAKOS_APP_SMART": False,
                "CONFIG_RODAKOS_APP_SYSTEM_INFO": False,
                "CONFIG_RODAKOS_APP_WOL": False,
            },
        )
        self.assertEqual(mid_2["active_count"], 2)
        active_ids = [a["id"] for a in mid_2["apps"] if a["active"]]
        self.assertEqual(active_ids, ["home", "settings"])

        # V2.3: All 14 non-core built-in apps can be trimmed via Stage B even when all 12 Stage A features are on
        all_14_app_keys = {
            app["stage_b"]: False for app in model.PHONE_APPS_SPEC if app["stage_b"] is not None
        }
        self.assertEqual(len(all_14_app_keys), 14)
        big_core_only = model.evaluate_recipe(
            {
                "mode": "board",
                "board": "rymcu_bigsmart",
                "stage_b": all_14_app_keys,
            },
            repo_root=REPO_ROOT,
        )
        self.assertEqual(big_core_only["phone_apps"]["active_count"], 2)

        # V2.3: CameraApp compiles without Stage A 'audio'; Music/Recorder apps also respect AUDIO_MUSIC_PLAYER / AUDIO_RECORDER
        silent_cam_apps = model.resolve_phone_apps(
            ["ui", "apps", "storage", "jpeg_alloc", "camera"],
            {},
        )
        silent_active_ids = {a["id"] for a in silent_cam_apps["apps"] if a["active"]}
        self.assertIn("camera", silent_active_ids)
        self.assertNotIn("music", silent_active_ids)

        audio_trimmed_apps = model.resolve_phone_apps(
            ["ui", "apps", "storage", "audio"],
            {
                "CONFIG_RODAKOS_AUDIO_MUSIC_PLAYER": False,
                "CONFIG_RODAKOS_AUDIO_RECORDER": True,
            },
        )
        audio_active_ids = {a["id"] for a in audio_trimmed_apps["apps"] if a["active"]}
        self.assertNotIn("music", audio_active_ids)
        self.assertIn("recorder", audio_active_ids)

        # V2.3: CONFIG_RODAKOS_VOICE_LOCAL_WAKE=n omits ~2.1 MiB srmodels.bin and CONFIG_MODEL_IN_FLASH=y
        ptt_voice = model.evaluate_recipe(
            {
                "mode": "product",
                "board": "rymcu_esp32s3_devkitc_1",
                "product": "ptt_voice_node",
                "features": ["audio", "voice"],
                "stage_b": {
                    "CONFIG_RODAKOS_VOICE_LOCAL_WAKE": False,
                    "CONFIG_RODAKOS_VOICE_DIAGNOSTICS": False,
                },
            },
            repo_root=REPO_ROOT,
        )
        self.assertTrue(ptt_voice["valid"], ptt_voice["errors"])
        self.assertIn(
            "CONFIG_RODAKOS_VOICE_LOCAL_WAKE=n",
            ptt_voice["preview"]["sdkconfig_defaults_user"],
        )
        self.assertNotIn(
            "CONFIG_MODEL_IN_FLASH=y",
            ptt_voice["preview"]["sdkconfig_defaults_user"],
        )

        # N8R2 Quad PSRAM (SPIRAM=y, OCT=False) vs N8R8 Octal PSRAM (SPIRAM=y, OCT=True)
        n8r2_ev = model.evaluate_recipe(
            {
                "mode": "product",
                "board": "rymcu_esp32s3_devkitc_1",
                "product": "s3_n8r2_node",
                "features": ["iot_kit"],
                "stage_b": {"CONFIG_SPIRAM": True, "CONFIG_SPIRAM_MODE_OCT": False},
            },
            repo_root=REPO_ROOT,
        )
        self.assertIn("CONFIG_SPIRAM=y", n8r2_ev["preview"]["sdkconfig_defaults_user"])
        self.assertIn("CONFIG_SPIRAM_MODE_QUAD=y", n8r2_ev["preview"]["sdkconfig_defaults_user"])
        self.assertNotIn("CONFIG_SPIRAM_MODE_OCT", n8r2_ev["preview"]["sdkconfig_defaults_user"])

        n8r8_ev = model.evaluate_recipe(
            {
                "mode": "product",
                "board": "rymcu_esp32s3_devkitc_1",
                "product": "s3_n8r8_node",
                "features": ["iot_kit"],
                "stage_b": {"CONFIG_SPIRAM": True, "CONFIG_SPIRAM_MODE_OCT": True},
            },
            repo_root=REPO_ROOT,
        )
        self.assertIn("CONFIG_SPIRAM_MODE_OCT=y", n8r8_ev["preview"]["sdkconfig_defaults_user"])
        self.assertNotIn("CONFIG_SPIRAM_MODE_QUAD", n8r8_ev["preview"]["sdkconfig_defaults_user"])
        for wake_leaf in (
            "CONFIG_RODAKOS_WAKE_AEC",
            "CONFIG_RODAKOS_WAKE_AGC",
            "CONFIG_RODAKOS_WAKE_CHIME",
        ):
            self.assertFalse(ptt_voice["stage_b"][wake_leaf])
            self.assertNotIn(wake_leaf, ptt_voice["preview"]["sdkconfig_defaults_user"])

    def test_module_spec_variants_8m_16m_partitions_and_psram_gpio_drc(self) -> None:
        # 1. Validate 8 MiB and 16 MiB Direct A/B partition CSV hex alignment & slot capacities
        for csv_name, expected_slot_bytes, max_flash_bytes in (
            ("partitions_8m_ab.csv", 0x3D0000, 0x800000),
            ("partitions_16m_ab.csv", 0x7D0000, 0x1000000),
        ):
            csv_path = REPO_ROOT / csv_name
            self.assertTrue(csv_path.is_file(), csv_name)
            slot_info = model.parse_partition_app_slot(csv_path)
            self.assertEqual(slot_info["slot_name"], "ota_0 / ota_1")
            self.assertEqual(slot_info["slot_capacity_bytes"], expected_slot_bytes)
            prev_end = 0
            for part in slot_info["partitions"]:
                self.assertEqual(part["offset"] % 0x1000, 0)
                self.assertEqual(part["size"] % 0x1000, 0)
                if part["type"] == "app":
                    self.assertEqual(part["offset"] % 0x10000, 0)
                self.assertGreaterEqual(part["offset"], prev_end)
                prev_end = part["offset"] + part["size"]
            self.assertLessEqual(prev_end, max_flash_bytes)

        # 2. N8R2 (8MB Flash + 2MB Quad PSRAM): 3.81 MiB slot fits full CJK UI + apps, GPIO35 is FREE
        n8r2_ui = model.evaluate_recipe(
            {
                "mode": "product",
                "board": "rymcu_esp32s3_devkitc_1",
                "product": "s3_n8r2_panel",
                "profile": "phone-os",
                "features": ["iot_kit", "ui", "apps"],
                "module_spec": {"flash_mb": 8, "psram_mode": "quad"},
                "peripherals": {
                    "buttons": [{"name": "side_key", "pin": 35, "active_level": 0, "pull_up": True}],
                },
            },
            repo_root=REPO_ROOT,
        )
        self.assertTrue(n8r2_ui["valid"], n8r2_ui["errors"])
        self.assertEqual(n8r2_ui["module_spec"]["preset_id"], "n8r2")
        self.assertEqual(n8r2_ui["module_spec"]["code"], "N8R2")
        self.assertEqual(n8r2_ui["budget"]["partition_file"], "partitions_8m_ab.csv")
        self.assertEqual(n8r2_ui["budget"]["slot_capacity_bytes"], 0x3D0000)
        self.assertGreater(n8r2_ui["budget"]["estimated_remaining_bytes"], 500_000)
        n8r2_kconfig = n8r2_ui["preview"]["sdkconfig_defaults_user"]
        self.assertIn("CONFIG_ESPTOOLPY_FLASHSIZE_8MB=y", n8r2_kconfig)
        self.assertIn('CONFIG_PARTITION_TABLE_CUSTOM_FILENAME="partitions_8m_ab.csv"', n8r2_kconfig)
        self.assertIn("CONFIG_SPIRAM=y", n8r2_kconfig)
        self.assertIn("CONFIG_SPIRAM_MODE_QUAD=y", n8r2_kconfig)

        # 3. Switching the same GPIO35 button recipe to N8R8 (8-line Octal PSRAM) flags Octal PSRAM conflict
        n8r8_pin_conflict = model.evaluate_recipe(
            {
                "mode": "product",
                "board": "rymcu_esp32s3_devkitc_1",
                "product": "s3_n8r8_conflict",
                "features": ["iot_kit"],
                "module_spec": {"flash_mb": 8, "psram_mode": "octal"},
                "peripherals": {
                    "buttons": [{"name": "side_key", "pin": 35, "active_level": 0, "pull_up": True}],
                },
            },
            repo_root=REPO_ROOT,
        )
        self.assertFalse(n8r8_pin_conflict["valid"])
        self.assertTrue(
            any("Octal SPI PSRAM" in e["message"] for e in n8r8_pin_conflict["errors"]),
            n8r8_pin_conflict["errors"],
        )

        # 4. N16R8 (16MB Direct A/B + Octal PSRAM) resolves to partitions_16m_ab.csv (0x7D0000)
        n16r8_ev = model.evaluate_recipe(
            {
                "mode": "product",
                "board": "rymcu_esp32s3_devkitc_1",
                "product": "s3_n16r8_voice",
                "features": ["audio", "voice"],
                "module_spec": {"flash_mb": 16, "psram_mode": "octal"},
            },
            repo_root=REPO_ROOT,
        )
        self.assertTrue(n16r8_ev["valid"], n16r8_ev["errors"])
        self.assertEqual(n16r8_ev["module_spec"]["code"], "N16R8")
        self.assertEqual(n16r8_ev["budget"]["partition_file"], "partitions_16m_ab.csv")
        self.assertEqual(n16r8_ev["budget"]["slot_capacity_bytes"], 0x7D0000)

        # 5. Persistence & discover_products round-trip for N8R2 keeps product.json schema clean
        with tempfile.TemporaryDirectory(prefix="rodak-n8r2-roundtrip-") as tmp:
            fake_repo = Path(tmp)
            for pcsv in ("partitions_4m_ab.csv", "partitions_8m_ab.csv", "partitions_16m_ab.csv"):
                shutil.copyfile(REPO_ROOT / pcsv, fake_repo / pcsv)
            shutil.copyfile(
                REPO_ROOT / "sdkconfig.defaults.headless",
                fake_repo / "sdkconfig.defaults.headless",
            )
            shutil.copytree(
                REPO_ROOT / "components" / "rodakos_hal_boards",
                fake_repo / "components" / "rodakos_hal_boards",
            )
            saved = product_io.save_declarative_product(
                {
                    "mode": "product",
                    "board": "rymcu_esp32s3_devkitc_1",
                    "product": "n8r2_custom_node",
                    "features": ["iot_kit"],
                    "module_spec": {"flash_mb": 8, "psram_mode": "quad"},
                },
                repo_root=fake_repo,
            )
            self.assertTrue(saved["saved"])
            discovered = {p["product"]: p for p in model.discover_products(fake_repo)}
            self.assertEqual(
                discovered["n8r2_custom_node"]["module_spec"],
                {"flash_mb": 8, "psram_mode": "quad"},
            )

    def test_flash_budget_estimator_aligns_with_v23_empirical_baselines(self) -> None:
        # Exact V2.3 ESP-IDF 6.0.2 static build baselines for flagship & 3 headless DevKits
        for board_id, expected_bytes in (
            ("rymcu_bigsmart", 7_616_112),
            ("rymcu_esp32_devkitc", 1_472_832),
            ("rymcu_esp32c3_devkitm_1", 1_608_112),
            ("rymcu_esp32s3_devkitc_1", 1_485_184),
        ):
            bev = model.evaluate_recipe(
                {"mode": "board", "board": board_id},
                repo_root=REPO_ROOT,
            )
            self.assertEqual(bev["budget"]["estimated_image_bytes"], expected_bytes, board_id)

        products = {p["product"]: p for p in model.discover_products(REPO_ROOT)}
        psram_prod = products["esp32s3_devkitc_psram_node"]
        psram_ev = model.evaluate_recipe(
            {
                "mode": "product",
                "board": psram_prod["board"],
                "product": psram_prod["product"],
                "profile": psram_prod["profile"],
                "features": psram_prod["features"],
                "capabilities": psram_prod["capabilities"],
                "stage_b": psram_prod["stage_b"],
            },
            repo_root=REPO_ROOT,
        )
        self.assertEqual(psram_ev["budget"]["estimated_image_bytes"], 1_496_400)

        env_prod = products["env_display_node"]
        env_4m_stage_b = {
            **env_prod["stage_b"],
            "CONFIG_SPIRAM": False,
            "CONFIG_SPIRAM_MODE_OCT": False,
        }
        env_4m_module = {"flash_mb": 4, "psram_mode": "none"}
        env_ev = model.evaluate_recipe(
            {
                "mode": "product",
                "board": env_prod["board"],
                "product": env_prod["product"],
                "profile": "hybrid-aiot",
                "features": env_prod["features"],
                "capabilities": env_prod["capabilities"],
                "module_spec": env_4m_module,
                "stage_b": env_4m_stage_b,
            },
            repo_root=REPO_ROOT,
        )
        # V2.3 4 MiB no-PSRAM env_display_node measured 1,718,688 B on ESP-IDF 6.0.2
        self.assertEqual(env_ev["budget"]["estimated_image_bytes"], 1_718_688)
        self.assertLess(env_ev["budget"]["estimated_image_bytes"], 1_740_800)
        self.assertEqual(env_ev["budget"]["estimated_remaining_bytes"], 181_856)

        # With the 3 new V2.3 leaves kept ON, it increases by their exact Stage B deltas (+17,715 B)
        v22_equiv_ev = model.evaluate_recipe(
            {
                "mode": "product",
                "board": env_prod["board"],
                "product": env_prod["product"],
                "profile": "hybrid-aiot",
                "features": env_prod["features"],
                "capabilities": env_prod["capabilities"],
                "module_spec": env_4m_module,
                "stage_b": {
                    **env_4m_stage_b,
                    "CONFIG_RODAKOS_UI_ICON_FONT": True,
                    "CONFIG_RODAKOS_UI_LARGE_ICON_FONT": True,
                    "CONFIG_RODAKOS_IOT_ACTUATOR_HUB": True,
                },
            },
            repo_root=REPO_ROOT,
        )
        self.assertAlmostEqual(
            v22_equiv_ev["budget"]["estimated_image_bytes"], 1_740_800, delta=6_000
        )

        # Turning CJK font back ON on 4 MiB env_display_node must forecast an ota_0 slot overflow
        cjk_on_ev = model.evaluate_recipe(
            {
                "mode": "product",
                "board": env_prod["board"],
                "product": env_prod["product"],
                "profile": "hybrid-aiot",
                "features": env_prod["features"],
                "capabilities": env_prod["capabilities"],
                "module_spec": env_4m_module,
                "stage_b": {**env_4m_stage_b, "CONFIG_RODAKOS_UI_CJK_FONT": True},
            },
            repo_root=REPO_ROOT,
        )
        self.assertLess(cjk_on_ev["budget"]["estimated_remaining_bytes"], 0)
        self.assertTrue(
            any("Overflow" in w["stage"] for w in cjk_on_ev["warnings"]),
            cjk_on_ev["warnings"],
        )

    def test_peripheral_reverse_parse_gpio_drc_and_i2c_conflicts(self) -> None:
        products = {p["product"]: p for p in model.discover_products(REPO_ROOT)}

        # 1. Shipped OLED button node reverse-parses its amend/ YAML cleanly
        oled_p = products["esp32_oled_button_node"]["peripherals"]
        self.assertEqual(oled_p["display"]["kind"], "ssd1306_oled")
        self.assertEqual(oled_p["display"]["oled"]["i2c_addr"], "0x3C")
        self.assertEqual(len(oled_p["buttons"]), 1)
        self.assertEqual(oled_p["buttons"][0]["pin"], 4)

        # 2. Shipped Env Display node reverse-parses SPI ST7789 + backlight amend/ YAML cleanly
        env_p = products["env_display_node"]["peripherals"]
        self.assertEqual(env_p["display"]["kind"], "spi_lcd")
        self.assertEqual(env_p["display"]["spi_lcd"]["mosi"], 11)
        self.assertEqual(env_p["display"]["spi_lcd"]["backlight_pin"], 15)

        # 3. SPI Flash forbidden pin (GPIO6 on ESP32) must fail
        flash_bad = model.evaluate_recipe(
            {
                "mode": "product",
                "board": "rymcu_esp32_devkitc",
                "product": "bad_flash_pin",
                "features": ["iot_kit"],
                "peripherals": {
                    "buttons": [{"name": "btn1", "pin": 6, "active_level": 0, "pull_up": True}],
                },
            },
            repo_root=REPO_ROOT,
        )
        self.assertFalse(flash_bad["valid"])
        self.assertTrue(any("SPI Flash" in e["message"] for e in flash_bad["errors"]))

        # 4. Input-only pin (GPIO34 on ESP32) driving a relay output must fail; input button warns
        input_only_out = model.evaluate_recipe(
            {
                "mode": "product",
                "board": "rymcu_esp32_devkitc",
                "product": "bad_relay_pin",
                "features": ["iot_kit"],
                "capabilities": {"relay_actuator": True},
                "peripherals": {
                    "relays": [{"name": "relay_1", "pin": 34, "active_high": True}],
                },
            },
            repo_root=REPO_ROOT,
        )
        self.assertFalse(input_only_out["valid"])
        self.assertTrue(any("input-only" in e["message"] for e in input_only_out["errors"]))

        input_only_btn = model.evaluate_recipe(
            {
                "mode": "product",
                "board": "rymcu_esp32_devkitc",
                "product": "warn_btn_pin",
                "features": ["iot_kit"],
                "peripherals": {
                    "buttons": [{"name": "btn_in", "pin": 35, "active_level": 0, "pull_up": True}],
                },
            },
            repo_root=REPO_ROOT,
        )
        self.assertTrue(input_only_btn["valid"], input_only_btn["errors"])
        self.assertTrue(any("pull-up" in w["message"] for w in input_only_btn["warnings"]))

        # 5. Duplicate GPIO collision with base board boot_button (GPIO0) must fail
        pin_clash = model.evaluate_recipe(
            {
                "mode": "product",
                "board": "rymcu_esp32s3_devkitc_1",
                "product": "clash_pin",
                "features": ["iot_kit"],
                "peripherals": {
                    "buttons": [{"name": "user_btn", "pin": 0, "active_level": 0}],
                },
            },
            repo_root=REPO_ROOT,
        )
        self.assertFalse(pin_clash["valid"])
        self.assertTrue(any("GPIO0 is assigned to multiple" in e["message"] for e in pin_clash["errors"]))

        # 6. I2C 7-bit address collision (OLED at 0x38 vs AHT20 at 0x38) must fail
        i2c_clash = model.evaluate_recipe(
            {
                "mode": "product",
                "board": "rymcu_esp32_devkitc",
                "product": "clash_i2c",
                "features": ["iot_kit"],
                "peripherals": {
                    "display": {
                        "kind": "ssd1306_oled",
                        "oled": {"name": "oled_display", "controller": "ssd1306", "i2c_addr": "0x38"},
                    }
                },
            },
            repo_root=REPO_ROOT,
        )
        self.assertFalse(i2c_clash["valid"])
        self.assertTrue(any("0X38" in e["message"].upper() for e in i2c_clash["errors"]))

    def test_peripheral_amend_files_and_starter_code_generation(self) -> None:
        with tempfile.TemporaryDirectory(prefix="rodak-periph-save-") as tmp:
            fake_repo = Path(tmp)
            shutil.copyfile(REPO_ROOT / "partitions_4m_ab.csv", fake_repo / "partitions_4m_ab.csv")
            shutil.copyfile(
                REPO_ROOT / "sdkconfig.defaults.headless",
                fake_repo / "sdkconfig.defaults.headless",
            )
            shutil.copytree(
                REPO_ROOT / "components" / "rodakos_hal_boards",
                fake_repo / "components" / "rodakos_hal_boards",
            )

            draft = {
                "mode": "product",
                "board": "rymcu_esp32s3_devkitc_1",
                "product": "custom_lcd_relay",
                "profile": "hybrid-aiot",
                "features": ["iot_kit", "ui"],
                "capabilities": {
                    "status_led": True,
                    "temp_humidity_sensor": True,
                    "board_buttons": True,
                    "compact_display": True,
                    "battery": False,
                    "relay_actuator": True,
                },
                "stage_b": {"CONFIG_RODAKOS_UI_CJK_FONT": False},
                "peripherals": {
                    "display": {
                        "kind": "spi_lcd",
                        "spi_lcd": {
                            "spi_host": "SPI3_HOST",
                            "width": 240,
                            "height": 240,
                            "mosi": 11,
                            "sclk": 12,
                            "cs": 10,
                            "dc": 13,
                            "rst": 14,
                            "pclk_mhz": 40,
                            "backlight_enabled": True,
                            "backlight_pin": 15,
                            "backlight_percent": 80,
                        },
                    },
                    "buttons": [{"name": "page_btn", "pin": 4, "active_level": 0, "pull_up": True}],
                    "relays": [{"name": "pump", "pin": 5, "active_high": False, "initial_on": False}],
                },
                "peripherals_dirty": True,
            }
            saved = product_io.save_declarative_product(draft, repo_root=fake_repo)
            self.assertTrue(saved["saved"])
            amend_dir = fake_repo / "products" / "custom_lcd_relay" / "amend"
            self.assertTrue((amend_dir / "board_amend.yaml").is_file())
            self.assertTrue((amend_dir / "peripherals_amend.yaml").is_file())
            self.assertTrue((amend_dir / "devices_amend.yaml").is_file())
            self.assertTrue((amend_dir / "setup_panel.c").is_file())
            # Active-low relay with initial_on=False must pre-latch default_level: 1
            periph_yaml = (amend_dir / "peripherals_amend.yaml").read_text(encoding="utf-8")
            self.assertIn("gpio_relay_pump", periph_yaml)
            self.assertIn("default_level: 1", periph_yaml)
            app_cc = (
                fake_repo / "products" / "custom_lcd_relay" / "main" / "app_main.cc"
            ).read_text(encoding="utf-8")
            self.assertIn("CompactDisplaySession", app_cc)
            self.assertIn("GpioRelayDriver g_relay_pump(5, false);", app_cc)

    def test_generic_custom_peripheral_builder_and_lossless_yaml(self) -> None:
        # 1. Valid UART + ADC1 + LEDC PWM + `type: custom` devices + `requires` + raw RMT YAML
        ev = model.evaluate_recipe(
            {
                "mode": "product",
                "board": "rymcu_esp32s3_devkitc_1",
                "product": "env_multi_probe",
                "features": ["iot_kit"],
                "requires": ["esp_adc", "esp_driver_uart"],
                "extra_component_dirs": ["products/env_multi_probe/components"],
                "peripherals": {
                    "custom_buses": [
                        {
                            "kind": "uart",
                            "name": "uart_pm25",
                            "uart_num": 1,
                            "tx_pin": 16,
                            "rx_pin": 17,
                            "baud_rate": 9600,
                            "uart_mode": "UART_MODE_UART",
                        },
                        {
                            "kind": "adc",
                            "name": "adc_light",
                            "pin": 3,  # ESP32-S3 GPIO3 -> ADC_UNIT_1 CH2
                            "atten": "ADC_ATTEN_DB_12",
                        },
                        {
                            "kind": "ledc",
                            "name": "pwm_fan",
                            "pin": 6,
                            "freq_hz": 25000,
                            "channel": 1,
                            "timer": 1,
                            "duty_resolution": "LEDC_TIMER_10_BIT",
                        },
                    ],
                    "custom_devices": [
                        {
                            "name": "pm25_sensor",
                            "chip": "pms7003",
                            "init_skip": True,
                            "i2c_addr": "",
                            "peripherals": ["uart_pm25"],
                            "params": [
                                {"key": "sample_ms", "type": "int", "value": 2000},
                                {"key": "scale", "type": "float", "value": 1.25},
                                {"key": "passive_mode", "type": "bool", "value": False},
                                {"key": "cmd_header", "type": "hex", "value": "0x42"},
                                {"key": "unit_label", "type": "string", "value": "ug/m3"},
                            ],
                        },
                        {
                            "name": "env_bme280",
                            "chip": "bme280",
                            "init_skip": True,
                            "i2c_addr": "0x76",
                            "peripherals": ["i2c_master"],
                            "params": [{"key": "oversampling", "type": "int", "value": 4}],
                        },
                    ],
                    "extra_peripherals_yaml": (
                        "- name: rmt_ir_tx\n"
                        "  type: rmt\n"
                        "  config:\n"
                        "    gpio_num: 7\n"
                    ),
                },
            },
            repo_root=REPO_ROOT,
        )
        self.assertTrue(ev["valid"], ev["errors"])
        amend_files = ev["preview"]["amend_files"]
        self.assertIn("unit_id: ADC_UNIT_1", amend_files["peripherals_amend.yaml"])
        self.assertIn("channel_id: 2  # GPIO3", amend_files["peripherals_amend.yaml"])
        self.assertIn("uart_num: UART_NUM_1", amend_files["peripherals_amend.yaml"])
        self.assertIn("name: rmt_ir_tx", amend_files["peripherals_amend.yaml"])
        self.assertIn("name: pm25_sensor", amend_files["devices_amend.yaml"])
        self.assertIn("i2c_addr: 0x76", amend_files["devices_amend.yaml"])
        self.assertIn('unit_label: "ug/m3"', amend_files["devices_amend.yaml"])
        self.assertIn("dev_custom_pm25_sensor_config_t", ev["preview"]["custom_cpp_preview"])
        self.assertIn("GetUartPm25Handle", ev["preview"]["custom_cpp_preview"])
        self.assertIn("GetAdcLightHandle", ev["preview"]["custom_cpp_preview"])
        self.assertEqual(ev["preview"]["manifest_object"]["requires"], ["esp_adc", "esp_driver_uart"])
        self.assertEqual(
            ev["preview"]["manifest_object"]["extra_component_dirs"],
            ["products/env_multi_probe/components"],
        )

        # 2. Invalid non-ADC pin (GPIO21 on ESP32-S3) and unknown peripheral binding must fail
        bad_adc = model.evaluate_recipe(
            {
                "mode": "product",
                "board": "rymcu_esp32s3_devkitc_1",
                "product": "bad_adc_node",
                "features": ["iot_kit"],
                "requires": ["rodakos_ui"],  # guarded by unselected Stage A 'ui'
                "peripherals": {
                    "custom_buses": [{"kind": "adc", "name": "adc_bad", "pin": 21}],
                    "custom_devices": [
                        {
                            "name": "orphan_dev",
                            "chip": "custom",
                            "i2c_addr": "0x38",  # collides with AHT20 @ 0x38
                            "peripherals": ["nonexistent_bus"],
                            "params": [],
                        }
                    ],
                },
            },
            repo_root=REPO_ROOT,
        )
        self.assertFalse(bad_adc["valid"])
        err_blob = " | ".join(e["message"] for e in bad_adc["errors"])
        self.assertIn("not an ADC-capable analog pin", err_blob)
        self.assertIn("unknown peripheral 'nonexistent_bus'", err_blob)
        self.assertIn("0X38", err_blob.upper())
        self.assertIn("requires Stage A feature 'ui'", err_blob)

        # 3. Round-trip reverse-parse of custom buses, custom devices, and raw RMT YAML
        with tempfile.TemporaryDirectory(prefix="rodak-custom-roundtrip-") as tmp:
            amend_dir = Path(tmp) / "amend"
            amend_dir.mkdir(parents=True)
            for fname, content in amend_files.items():
                (amend_dir / fname).write_text(content, encoding="utf-8")
            (amend_dir / "custom_hook.c").write_text("/* hook */\n", encoding="utf-8")
            (amend_dir / "board_amend.yaml").write_text(
                amend_files["board_amend.yaml"] + "  - custom_hook.c\n",
                encoding="utf-8",
            )
            boards = {b["board"]: b for b in model.discover_boards(REPO_ROOT)}
            parsed = model.peripherals.parse_existing_amend_dir(
                amend_dir, boards["rymcu_esp32s3_devkitc_1"]["base_hardware"]
            )
            self.assertEqual(len(parsed["custom_buses"]), 3)
            self.assertEqual(len(parsed["custom_devices"]), 2)
            self.assertIn("rmt_ir_tx", parsed["extra_peripherals_yaml"])
            self.assertIn("custom_hook.c", parsed["extra_apply_files"])

    def test_profile_inference_mismatch_warnings_and_starter_templates(self) -> None:
        self.assertEqual(model.infer_profile_for_features(["iot_kit"]), "headless-aiot")
        self.assertEqual(model.infer_profile_for_features(["iot_kit", "ui"]), "hybrid-aiot")
        self.assertEqual(model.infer_profile_for_features(["iot_kit", "ui", "apps"]), "phone-os")

        # Omitted profile auto-infers from features and generates matching starter app_main.cc
        inferred_phone = model.evaluate_recipe(
            {
                "mode": "product",
                "board": "rymcu_esp32s3_devkitc_1",
                "product": "s3_phone_demo",
                "features": ["iot_kit", "ui", "apps"],
                "module_spec": {"flash_mb": 8, "psram_mode": "quad"},
            },
            repo_root=REPO_ROOT,
        )
        self.assertTrue(inferred_phone["valid"], inferred_phone["errors"])
        self.assertEqual(inferred_phone["profile"], "phone-os")
        self.assertIn("RegisterRodakBuiltInApps", inferred_phone["preview"]["app_main_cc"])
        self.assertFalse(
            any(w["stage"] == "Profile Mismatch" for w in inferred_phone["warnings"]),
            inferred_phone["warnings"],
        )

        inferred_hybrid = model.evaluate_recipe(
            {
                "mode": "product",
                "board": "rymcu_esp32s3_devkitc_1",
                "product": "s3_compact_demo",
                "features": ["iot_kit", "ui"],
                "capabilities": {"compact_display": True},
                "module_spec": {"flash_mb": 8, "psram_mode": "quad"},
            },
            repo_root=REPO_ROOT,
        )
        self.assertEqual(inferred_hybrid["profile"], "hybrid-aiot")
        self.assertIn("RODAK_STANDARD_HAS_COMPACT_DISPLAY", inferred_hybrid["preview"]["app_main_cc"])
        self.assertIn("EspLvglCompactDisplayPortOps", inferred_hybrid["preview"]["app_main_cc"])

        # Explicit mismatched profiles (e.g. when user disables auto-deps) emit Profile Mismatch warnings
        for explicit_profile, feats in (
            ("headless-aiot", ["iot_kit", "ui"]),
            ("hybrid-aiot", ["iot_kit"]),
            ("hybrid-aiot", ["iot_kit", "ui", "apps"]),
            ("phone-os", ["iot_kit", "ui"]),
        ):
            mismatch_ev = model.evaluate_recipe(
                {
                    "mode": "product",
                    "board": "rymcu_esp32s3_devkitc_1",
                    "product": "mismatch_probe",
                    "profile": explicit_profile,
                    "features": feats,
                    "module_spec": {"flash_mb": 8, "psram_mode": "quad"},
                },
                repo_root=REPO_ROOT,
            )
            self.assertTrue(
                any(w["stage"] == "Profile Mismatch" for w in mismatch_ev["warnings"]),
                (explicit_profile, feats, mismatch_ev["warnings"]),
            )


class ProductPersistenceAndSecurityTests(unittest.TestCase):
    def test_save_declarative_product_and_preserve_existing_sources(self) -> None:
        with tempfile.TemporaryDirectory(prefix="rodak-studio-save-") as tmp:
            fake_repo = Path(tmp)
            # Copy minimal board & partition metadata needed for isolated repo validation
            shutil.copyfile(REPO_ROOT / "partitions_4m_ab.csv", fake_repo / "partitions_4m_ab.csv")
            shutil.copyfile(
                REPO_ROOT / "sdkconfig.defaults.headless",
                fake_repo / "sdkconfig.defaults.headless",
            )
            src_boards = REPO_ROOT / "components" / "rodakos_hal_boards"
            dst_boards = fake_repo / "components" / "rodakos_hal_boards"
            shutil.copytree(src_boards, dst_boards)

            draft = {
                "mode": "product",
                "board": "rymcu_esp32s3_devkitc_1",
                "product": "custom_rtc_screen",
                "profile": "hybrid-aiot",
                "features": ["jpeg_alloc", "ui", "rtc"],
                "capabilities": {
                    "status_led": False,
                    "temp_humidity_sensor": False,
                    "board_buttons": True,
                    "compact_display": True,
                    "battery": False,
                    "relay_actuator": False,
                },
                "stage_b": {
                    "CONFIG_RODAKOS_UI_CJK_FONT": False,
                    "CONFIG_COMPILER_OPTIMIZATION_SIZE": True,
                },
            }
            saved = product_io.save_declarative_product(draft, repo_root=fake_repo)
            self.assertTrue(saved["saved"])
            self.assertTrue(saved["is_new"])

            defaults_text = (fake_repo / saved["defaults_path"]).read_text(encoding="utf-8")
            self.assertIn("CONFIG_RODAKOS_UI_CJK_FONT=n", defaults_text)
            self.assertIn("CONFIG_MBEDTLS_SSL_DTLS_SRTP=y", defaults_text)

            app_main = fake_repo / "products" / "custom_rtc_screen" / "main" / "app_main.cc"
            self.assertTrue(app_main.is_file())
            custom_marker = "// User custom business logic preserved\n" + app_main.read_text(
                encoding="utf-8"
            )
            app_main.write_text(custom_marker, encoding="utf-8")

            # Re-saving configuration must not overwrite existing user C++ source
            saved_again = product_io.save_declarative_product(draft, repo_root=fake_repo)
            self.assertFalse(saved_again["is_new"])
            self.assertEqual(saved_again["created_source_files"], [])
            self.assertIn("User custom business logic preserved", app_main.read_text(encoding="utf-8"))

            # Reject path traversal IDs
            for bad_id in ("../escape", "Upper_Case", "a/b", "9starts_digit"):
                with self.assertRaises(ValueError):
                    product_io.save_declarative_product(
                        {**draft, "product": bad_id}, repo_root=fake_repo
                    )

    def test_inspect_build_artifacts_computes_slot_metrics_and_guidance(self) -> None:
        ev = model.evaluate_recipe(
            {"mode": "board", "board": "rymcu_bigsmart"},
            repo_root=REPO_ROOT,
        )
        with tempfile.TemporaryDirectory(prefix="rodak-art-") as tmp:
            bdir = Path(tmp)
            payload = b"RODAKOS_TEST_BIN" * 1024
            (bdir / "rodakos.bin").write_bytes(payload)
            (bdir / "project_description.json").write_text(
                json.dumps(
                    {
                        "project_version": "0.1.7",
                        "idf_ver": "v6.0.2",
                        "target": "esp32s3",
                        "build_components": [
                            "rodakos_core",
                            "rodakos_cloud",
                            "rodakos_ui",
                            "lvgl__lvgl",
                            "",
                        ],
                    }
                ),
                encoding="utf-8",
            )
            report = builder.inspect_build_artifacts(bdir, ev, repo_root=REPO_ROOT)
            self.assertTrue(report["bin_exists"])
            self.assertEqual(report["image_size_bytes"], len(payload))
            self.assertEqual(report["sha256"], hashlib.sha256(payload).hexdigest())
            self.assertEqual(report["build_components_count"], 4)
            self.assertIn("Do NOT run root 'idf.py flash'", report["flash_guidance"]["warning"])

    def test_preview_and_validate_do_not_save_product(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            for pattern in ("partitions_*.csv", "sdkconfig.defaults*"):
                for path in REPO_ROOT.glob(pattern):
                    shutil.copyfile(path, root / path.name)
            for folder in ("components/rodakos_hal_boards", "products/env_display_node"):
                shutil.copytree(REPO_ROOT / folder, root / folder)
            product = root / "products/env_display_node"

            def snapshot():
                return {p: p.read_bytes() for p in product.rglob("*") if p.is_file()}

            original = snapshot()
            draft = dict(model.discover_products(root)[0], mode="product", device_name="Studio Lab")
            with self.assertRaisesRegex(ValueError, "Product ID"):
                product_io.preview_product_changes({**draft, "product": ""}, repo_root=root)
            preview = product_io.preview_product_changes(draft, repo_root=root)
            self.assertIn("Studio Lab", str(preview["changes"]))
            ev = model.evaluate_recipe(draft, repo_root=root)
            cmd, _ = builder.BuildManager(root)._build_powershell_script("validate", draft, ev)
            self.assertIn("-ValidateOnly", cmd)
            self.assertIn("_studio_validation", cmd)
            self.assertEqual(snapshot(), original)
            product_io.save_declarative_product(draft, repo_root=root)
            saved = json.loads((product / "product.json").read_text(encoding="utf-8"))
            self.assertEqual(saved["product_key"], "rymcu-esp32s3-env-display-node")
            self.assertEqual(saved["device_name"], "Studio Lab")
            self.assertEqual(product_io.preview_product_changes(draft, repo_root=root)["changes"], [])

            target = root / "build/env_display_node"
            target.mkdir()
            (target / "rodakos.bin").write_bytes(b"unknown build")
            manager = builder.BuildManager(root)
            options = {"port": "COM99", "flash_mode": "PreserveNvs"}
            with patch.object(threading.Thread, "start") as start:
                with self.assertRaisesRegex(ValueError, "重新编译"):
                    manager.start_job(action="flash", draft=draft, flash_options=options)
                with self.assertRaisesRegex(ValueError, "已被替换"):
                    manager.start_job(
                        action="flash", draft=draft,
                        flash_options={**options, "expected_sha256": "old digest", "flash_mode": "VerifyOnly"},
                    )
                start.assert_not_called()

    def test_artifact_requires_matching_recipe_and_binary(self) -> None:
        product = next(p for p in model.discover_products(REPO_ROOT) if p["product"] == "env_display_node")
        draft = dict(product, mode="product")
        ev = model.evaluate_recipe(draft, repo_root=REPO_ROOT)
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            folder = builder.resolve_evaluation_build_dir(ev, root)
            folder.mkdir(parents=True)
            image = folder / "rodakos.bin"
            image.write_bytes(b"test firmware")
            report = builder.inspect_build_artifacts(folder, ev, root)
            self.assertFalse(report["recipe_matches"])
            builder.record_build_recipe(folder, ev, report["sha256"])
            self.assertTrue(builder.inspect_build_artifacts(folder, ev, root)["recipe_matches"])
            rewired = json.loads(json.dumps(draft["peripherals"]))
            rewired["display"]["spi_lcd"]["cs"] = 4
            for changes in (
                {"device_name": "Changed"},
                {"peripherals": rewired, "peripherals_dirty": True},
                {"module_spec": {"flash_mb": 8, "psram_mode": "quad"}},
                {"stage_b": {**draft["stage_b"], "CONFIG_RODAKOS_UI_CJK_FONT": True}},
            ):
                changed = model.evaluate_recipe({**draft, **changes}, repo_root=REPO_ROOT)
                self.assertFalse(builder.inspect_build_artifacts(folder, changed, root)["recipe_matches"])
            image.write_bytes(b"replaced")
            self.assertFalse(builder.inspect_build_artifacts(folder, ev, root)["recipe_matches"])

    def test_powershell_build_scripts_cover_product_ephemeral_and_board_modes(self) -> None:
        with tempfile.TemporaryDirectory(prefix="rodak-studio-ps-") as tmp:
            fake_repo = Path(tmp)
            shutil.copyfile(REPO_ROOT / "partitions_4m_ab.csv", fake_repo / "partitions_4m_ab.csv")
            shutil.copyfile(REPO_ROOT / "partitions_16m.csv", fake_repo / "partitions_16m.csv")
            shutil.copyfile(REPO_ROOT / "sdkconfig.defaults", fake_repo / "sdkconfig.defaults")
            shutil.copyfile(
                REPO_ROOT / "sdkconfig.defaults.headless",
                fake_repo / "sdkconfig.defaults.headless",
            )
            shutil.copytree(
                REPO_ROOT / "components" / "rodakos_hal_boards",
                fake_repo / "components" / "rodakos_hal_boards",
            )

            mgr = builder.BuildManager(repo_root=fake_repo)

            # 1. Declarative product full build script
            prod_draft = {
                "mode": "product",
                "board": "rymcu_esp32s3_devkitc_1",
                "product": "sensor_alpha",
                "features": ["iot_kit"],
            }
            prod_ev = model.evaluate_recipe(prod_draft, repo_root=fake_repo)
            ps_prod, prod_bdir = mgr._build_powershell_script("build", prod_draft, prod_ev)
            self.assertIn("activate_idf.ps1 -Version v6.0.2", ps_prod)
            self.assertIn("build_rodakos.ps1 -Product 'sensor_alpha'", ps_prod)
            self.assertEqual(prod_bdir, fake_repo / "build" / "sensor_alpha")

            # 2. Ephemeral isolated recipe build script (does not touch products/)
            eph_draft = {
                "mode": "ephemeral",
                "board": "rymcu_esp32s3_devkitc_1",
                "product": "temp_trimmed",
                "features": ["iot_kit"],
            }
            eph_ev = model.evaluate_recipe(eph_draft, repo_root=fake_repo)
            ps_eph, eph_bdir = mgr._build_powershell_script("build", eph_draft, eph_ev)
            self.assertFalse((fake_repo / "products" / "temp_trimmed").exists())
            self.assertTrue((fake_repo / "build" / "_studio_recipes" / "temp_trimmed" / "product.json").is_file())
            self.assertIn("RODAKOS_PRODUCT_JSON=", ps_eph)
            self.assertEqual(eph_bdir, (fake_repo / "build" / "studio_temp_trimmed").resolve())

            # 3. Board mode with custom Stage B override (uses native -UserDefaults without regex/backtick patching)
            brd_draft = {
                "mode": "board",
                "board": "rymcu_bigsmart",
                "stage_b": {"CONFIG_RODAKOS_APP_SYSTEM_INFO": False},
            }
            brd_ev = model.evaluate_recipe(brd_draft, repo_root=fake_repo)
            ps_brd, brd_bdir = mgr._build_powershell_script("build", brd_draft, brd_ev)
            self.assertIn("sdkconfig.defaults.studio", ps_brd)
            self.assertIn("-UserDefaults", ps_brd)
            self.assertIn("CONFIG_RODAKOS_APP_SYSTEM_INFO=n", ps_brd)
            self.assertNotIn("`n", ps_brd)
            self.assertEqual(brd_bdir, (fake_repo / "build" / "rymcu_bigsmart").resolve())


class StudioHttpServerIntegrationTests(unittest.TestCase):
    def test_http_endpoints_csrf_guard_and_validate_job(self) -> None:
        httpd = server.create_server(host="127.0.0.1", port=0, repo_root=REPO_ROOT)
        port = httpd.server_address[1]
        base_url = f"http://127.0.0.1:{port}"
        thread = threading.Thread(target=httpd.serve_forever, daemon=True)
        thread.start()
        try:
            # 1. Static index & path traversal block
            with urlopen(f"{base_url}/", timeout=5) as resp:
                html = resp.read().decode("utf-8")
                self.assertIn("RodakOS Trim &amp; Build Studio", html)

            with self.assertRaises(HTTPError) as ctx:
                urlopen(f"{base_url}/../../CMakeLists.txt", timeout=5)
            self.assertEqual(ctx.exception.code, 404)

            # 2. Bootstrap catalog
            with urlopen(f"{base_url}/api/bootstrap", timeout=5) as resp:
                boot = json.loads(resp.read().decode("utf-8"))
                self.assertEqual(len(boot["boards"]), 4)
                self.assertGreaterEqual(len(boot["products"]), 3)

            # 3. Cross-origin POST must be rejected with 403
            evil_req = Request(
                f"{base_url}/api/evaluate",
                data=b"{}",
                headers={
                    "Content-Type": "application/json",
                    "Origin": "https://attacker.example.com",
                },
                method="POST",
            )
            with self.assertRaises(HTTPError) as csrf_ctx:
                urlopen(evil_req, timeout=5)
            self.assertEqual(csrf_ctx.exception.code, 403)

            # 4. Valid same-origin POST /api/evaluate
            eval_req = Request(
                f"{base_url}/api/evaluate",
                data=json.dumps(
                    {
                        "mode": "board",
                        "board": "rymcu_esp32s3_devkitc_1",
                    }
                ).encode("utf-8"),
                headers={
                    "Content-Type": "application/json",
                    "Origin": base_url,
                },
                method="POST",
            )
            with urlopen(eval_req, timeout=5) as resp:
                ev = json.loads(resp.read().decode("utf-8"))
                self.assertTrue(ev["valid"])

            # 5. If PowerShell is available on host, run a real local 'validate' job end-to-end
            if boot["idf_environment"]["powershell_path"]:
                start_req = Request(
                    f"{base_url}/api/build/start",
                    data=json.dumps(
                        {
                            "action": "validate",
                            "draft": {"mode": "board", "board": "rymcu_esp32s3_devkitc_1"},
                        }
                    ).encode("utf-8"),
                    headers={"Content-Type": "application/json"},
                    method="POST",
                )
                with urlopen(start_req, timeout=5) as resp:
                    started = json.loads(resp.read().decode("utf-8"))
                    self.assertIn(started["state"], ("running", "succeeded"))

                deadline = time.time() + 15.0
                final_status = None
                while time.time() < deadline:
                    with urlopen(f"{base_url}/api/build/status", timeout=5) as resp:
                        st = json.loads(resp.read().decode("utf-8"))
                    if st["state"] != "running":
                        final_status = st
                        break
                    time.sleep(0.25)
                self.assertIsNotNone(final_status)
                assert final_status is not None
                self.assertEqual(final_status["state"], "succeeded", final_status)
                joined_logs = "\n".join(item["line"] for item in final_status["logs"])
                self.assertIn("Validated board 'rymcu_esp32s3_devkitc_1'", joined_logs)

            # 6. Verify 3D board metadata & binary GLB endpoints serve valid glTF 2.0 assets
            with urlopen(f"{base_url}/models/boards_3d_meta.json", timeout=5) as resp:
                meta3d = json.loads(resp.read().decode("utf-8"))
            self.assertEqual(len(meta3d["rymcu_esp32c3_devkitm_1"]["pins"]), 30)
            self.assertEqual(len(meta3d["rymcu_esp32_devkitc"]["pins"]), 38)
            self.assertEqual(len(meta3d["rymcu_esp32s3_devkitc_1"]["pins"]), 44)
            for bid, info in meta3d.items():
                with urlopen(f"{base_url}{info['model_url']}", timeout=5) as resp:
                    magic = resp.read(4)
                    self.assertEqual(magic, b"glTF", f"Invalid GLB header for {bid}")

            # 7. Verify GET /api/ports & bootstrap serial_ports schema
            self.assertIn("serial_ports", boot)
            self.assertIn("ports", boot["serial_ports"])
            with urlopen(f"{base_url}/api/ports", timeout=5) as resp:
                ports_payload = json.loads(resp.read().decode("utf-8"))
            self.assertIn("count", ports_payload)
            self.assertIsInstance(ports_payload["ports"], list)
        finally:
            httpd.shutdown()
            httpd.server_close()

    def test_vendored_threejs_modules_resolve_transitively_without_node_modules(self) -> None:
        comment_re = re.compile(r"//[^\n]*|/\*[\s\S]*?\*/")
        stmt_re = re.compile(
            r"\b(?:import|export)\s+(?:[\s\S]*?\s+from\s+)?['\"]([^'\"]+)['\"]"
            r"|\bimport\s*\(\s*['\"]([^'\"]+)['\"]\s*\)"
        )
        importmap_re = re.compile(
            r'<script\s+type="importmap">\s*(\{[\s\S]*?\})\s*</script>'
        )

        with tempfile.TemporaryDirectory(prefix="rodak-zero-node-modules-") as tmp:
            empty_repo = Path(tmp)
            self.assertFalse((empty_repo / "site" / "node_modules").exists())
            httpd = server.create_server(host="127.0.0.1", port=0, repo_root=empty_repo)
            port = httpd.server_address[1]
            base_url = f"http://127.0.0.1:{port}"
            thread = threading.Thread(target=httpd.serve_forever, daemon=True)
            thread.start()
            try:
                with urlopen(f"{base_url}/", timeout=5) as resp:
                    html = resp.read().decode("utf-8")
                match = importmap_re.search(html)
                self.assertIsNotNone(match)
                assert match is not None
                imports_map: dict[str, str] = json.loads(match.group(1))["imports"]

                with urlopen(f"{base_url}/vendor/three/LICENSE", timeout=5) as lic_resp:
                    self.assertIn("MIT", lic_resp.read().decode("utf-8"))

                def resolve_spec(importer_url_path: str, spec: str) -> str:
                    if spec in imports_map:
                        return imports_map[spec]
                    for prefix, mapped in imports_map.items():
                        if prefix.endswith("/") and spec.startswith(prefix):
                            return mapped + spec[len(prefix) :]
                    if spec.startswith("/"):
                        return spec
                    if spec.startswith("."):
                        base_dir = posixpath.dirname(importer_url_path)
                        return posixpath.normpath(posixpath.join(base_dir, spec))
                    self.fail(f"Unmapped bare import specifier '{spec}' in {importer_url_path}")

                visited: set[str] = set()
                queue = ["/board3d.js"]
                while queue:
                    url_path = queue.pop(0)
                    if url_path in visited:
                        continue
                    visited.add(url_path)
                    with urlopen(f"{base_url}{url_path}", timeout=5) as mod_resp:
                        self.assertEqual(mod_resp.status, 200)
                        self.assertIn(
                            "application/javascript",
                            mod_resp.headers.get("Content-Type", ""),
                        )
                        if url_path.startswith("/vendor/"):
                            self.assertEqual(
                                mod_resp.headers.get("Cache-Control"),
                                "public, max-age=3600",
                            )
                        source = mod_resp.read().decode("utf-8")
                    clean_source = comment_re.sub("", source)
                    for m in stmt_re.finditer(clean_source):
                        spec = m.group(1) or m.group(2)
                        dep_path = resolve_spec(url_path, spec)
                        if dep_path not in visited:
                            queue.append(dep_path)

                self.assertEqual(
                    visited,
                    {
                        "/board3d.js",
                        "/vendor/three/build/three.module.js",
                        "/vendor/three/build/three.core.js",
                        "/vendor/three/examples/jsm/controls/OrbitControls.js",
                        "/vendor/three/examples/jsm/loaders/GLTFLoader.js",
                        "/vendor/three/examples/jsm/environments/RoomEnvironment.js",
                        "/vendor/three/examples/jsm/utils/BufferGeometryUtils.js",
                        "/vendor/three/examples/jsm/utils/SkeletonUtils.js",
                    },
                )
            finally:
                httpd.shutdown()
                httpd.server_close()

    def test_flash_options_validation_and_script_generation(self) -> None:
        # Reject missing port or injection strings
        for bad_port in ("", "COM6; whoami", "COM9999", "../ttyUSB0", "ttyUSB0"):
            with self.assertRaises(ValueError):
                builder.validate_flash_options(
                    {"port": bad_port, "flash_mode": "PreserveNvs"},
                    is_recovery_layout=False,
                )

        # SignedBundle rejected on Direct A/B, accepted on 16 MiB Recovery layout
        with self.assertRaises(ValueError):
            builder.validate_flash_options(
                {"port": "COM8", "flash_mode": "SignedBundle"},
                is_recovery_layout=False,
            )
        signed_ok = builder.validate_flash_options(
            {"port": "COM6", "flash_mode": "SignedBundle"},
            is_recovery_layout=True,
        )
        self.assertEqual(signed_ok["port"], "COM6")
        self.assertEqual(signed_ok["flash_mode"], "SignedBundle")

        # EraseAll requires explicit erase_confirmed=True
        with self.assertRaises(ValueError):
            builder.validate_flash_options(
                {"port": "COM8", "flash_mode": "EraseAll"},
                is_recovery_layout=False,
            )
        erase_ok = builder.validate_flash_options(
            {"port": "/dev/ttyUSB0", "flash_mode": "EraseAll", "erase_confirmed": True},
            is_recovery_layout=True,
        )
        self.assertEqual(erase_ok["flash_mode"], "EraseAll")
        self.assertTrue(erase_ok["erase_confirmed"])

        # Verify generated PowerShell flash lines never write BigSmart to 0x20000 or erase without SignedBundle
        mgr = builder.BuildManager(repo_root=REPO_ROOT)
        big_eval = model.evaluate_recipe(
            {"mode": "board", "board": "rymcu_bigsmart"},
            repo_root=REPO_ROOT,
        )
        self.assertTrue(big_eval["valid"])
        big_art = builder.inspect_build_artifacts(
            REPO_ROOT / "build" / "rymcu_bigsmart",
            big_eval,
            repo_root=REPO_ROOT,
        )
        self.assertTrue(big_art["has_recovery_slot"])
        self.assertIn("SignedBundle", big_art["supported_flash_modes"])

        big_erase_lines = mgr._build_flash_invocation_lines(
            REPO_ROOT / "build" / "rymcu_bigsmart",
            erase_ok,
            is_recovery_layout=True,
        )
        self.assertIn("-Mode 'SignedBundle' -Erase -DevelopmentPackage", big_erase_lines[0])

        s3_eval = model.evaluate_recipe(
            {"mode": "board", "board": "rymcu_esp32s3_devkitc_1"},
            repo_root=REPO_ROOT,
        )
        s3_art = builder.inspect_build_artifacts(
            REPO_ROOT / "build" / "rymcu_esp32s3_devkitc_1",
            s3_eval,
            repo_root=REPO_ROOT,
        )
        self.assertFalse(s3_art["has_recovery_slot"])
        self.assertNotIn("SignedBundle", s3_art["supported_flash_modes"])

        inc_opts = builder.validate_flash_options(
            {"port": "COM8", "flash_mode": "PreserveNvs", "verify_boot": True, "capture_seconds": 35},
            is_recovery_layout=False,
        )
        inc_lines = mgr._build_flash_invocation_lines(
            REPO_ROOT / "build" / "rymcu_esp32s3_devkitc_1",
            inc_opts,
            is_recovery_layout=False,
        )
        self.assertIn(".\\flash_rodakos.ps1", inc_lines[0])
        self.assertIn("-Mode 'PreserveNvs' -VerifyBoot -CaptureSeconds 35", inc_lines[0])

    def test_capture_first_boot_profiles(self) -> None:
        sys.path.insert(0, str(REPO_ROOT / "tools"))
        import capture_first_boot  # noqa: PLC0415

        std_ok_log = "\n".join(
            [
                "I (600) RodakOS: Starting RodakOS Standard Product with Board Manager HAL",
                "I (800) RodakOS: Board manager initialized",
                "I (1100) OtaUpdate: Local boot confirmation complete",
                "I (1200) RodakOS: RodakOS started successfully",
            ]
        )
        failure, missing = capture_first_boot.validate_log(std_ok_log, profile="standard")
        self.assertIsNone(failure)
        self.assertEqual(missing, [])

        # Default phone-os profile still requires full BigSmart markers
        failure_def, missing_def = capture_first_boot.validate_log(std_ok_log)
        self.assertIsNone(failure_def)
        self.assertGreater(len(missing_def), 0)


if __name__ == "__main__":
    unittest.main()
