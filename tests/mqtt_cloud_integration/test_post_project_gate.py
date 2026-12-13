"""Drive the root CMakeLists.txt post-project consistency gate in CMake script mode.

The unmodified root file runs against a stand-in project.cmake that hands back an exact
BUILD_COMPONENTS list and an SDKCONFIG_CMAKE written in kconfgen's write_cmake form (bool n is
"", a symbol whose dependencies are unmet is not written). Every case therefore checks what the
gate reads after project(), not the features asked for or a Kconfig default.
"""
from __future__ import annotations

import argparse
import json
import os
import re
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
CMAKE = shutil.which("cmake") or "cmake"
BOARDS = ROOT / "components" / "rodakos_hal_boards" / "boards"
ENV_PRODUCT = ROOT / "products" / "env_display_node"
PSRAM_PRODUCT = ROOT / "products" / "esp32s3_devkitc_psram_node"

CORE = ("rodakos_core", "rodakos_cloud", "rodak_ota_state", "rodakos_hal_boards", "esp_board_manager",
        "espressif__mqtt", "espressif__cjson", "esp_adc", "main")
FEATURE_COMPONENTS = {
    "iot_kit": ("rodakos_iot_kit",),
    "storage": ("rodakos_storage",),
    "usb_msc": ("rodakos_usb_msc", "espressif__esp_tinyusb", "espressif__tinyusb"),
    "jpeg_alloc": ("rodakos_jpeg_alloc", "espressif__esp_new_jpeg"),
    "ui": ("rodakos_ui", "rodakos_fonts", "lvgl__lvgl", "espressif__esp_lvgl_port"),
    "appearance": ("rodak_appearance",),
    "motion": (),
    "audio": ("rodakos_audio",),
    "voice": ("rodakos_voice", "espressif__esp-sr"),
    "camera": ("rodakos_camera", "quirc", "espressif__esp_video"),
    "rtc": ("rodakos_rtc", "esp_peer", "espressif__esp_libsrtp"),
    "apps": ("rodakos_apps",),
}
# The components the gate requires for each feature; a subset of what the feature resolves.
REQUIRED = {
    "": ("rodakos_core", "rodakos_cloud", "rodak_ota_state", "esp_board_manager", "main"),
    "iot_kit": ("rodakos_iot_kit",),
    "storage": ("rodakos_storage",),
    "usb_msc": ("rodakos_usb_msc",),
    "jpeg_alloc": ("rodakos_jpeg_alloc",),
    "ui": ("rodakos_ui", "rodakos_fonts", "lvgl__lvgl", "espressif__esp_lvgl_port"),
    "appearance": ("rodak_appearance",),
    "motion": ("rodakos_ui",),
    "audio": ("rodakos_audio",),
    "voice": ("rodakos_voice",),
    "camera": ("rodakos_camera", "quirc"),
    "rtc": ("rodakos_rtc", "esp_peer"),
    "apps": ("rodakos_apps",),
}
BIGSMART_FULL = ("storage", "usb_msc", "jpeg_alloc", "ui", "appearance", "motion", "audio", "voice",
                 "camera", "rtc", "apps")
HEADLESS_BOARDS = ("rymcu_esp32_devkitc", "rymcu_esp32c3_devkitm_1", "rymcu_esp32s3_devkitc_1")

FAKE_PROJECT = r'''
set(PROJECT_DIR "${CMAKE_CURRENT_LIST_DIR}")
function(idf_build_set_property prop val)
endfunction()
macro(project name)
endmacro()
function(idf_build_get_property out_var prop)
    if(prop STREQUAL "BUILD_COMPONENTS")
        set(${out_var} "${FAKE_BUILD_COMPONENTS}" PARENT_SCOPE)
    elseif(prop STREQUAL "SDKCONFIG_CMAKE")
        set(${out_var} "${FAKE_SDKCONFIG_CMAKE}" PARENT_SCOPE)
    elseif(prop STREQUAL "PYTHON")
        set(${out_var} "python3" PARENT_SCOPE)
    endif()
endfunction()
function(idf_component_get_property out_var comp prop)
    set(${out_var} "${comp}_${prop}" PARENT_SCOPE)
endfunction()
function(target_compile_definitions)
endfunction()
function(target_compile_options)
endfunction()
'''
OVERLAY_STUBS = {
    "lodepng_patch.cmake": "function(rodak_apply_lodepng_patch)\nendfunction()\n",
    "cjson_patch.cmake": "function(rodak_apply_cjson_patch)\nendfunction()\n",
}
PASS_MARKER = "RODAK_POST_PROJECT_GATE_PASSED"


def components_for(features, *, drop=(), add=()):
    selected = list(CORE)
    for feature in features:
        selected.extend(FEATURE_COMPONENTS[feature])
    selected.extend(add)
    return [c for c in dict.fromkeys(selected) if c not in drop]


def resolved_config(components, *, adc, **overrides):
    """What Kconfig resolves when every visible RodakOS leaf keeps its default y."""
    values = {"CONFIG_ESP_BOARD_PERIPH_ADC_SUPPORT": "y" if adc else ""}
    if adc:
        values["CONFIG_RODAKOS_BATTERY_ADC"] = "y"
    if "rodakos_iot_kit" in components:
        values.update({"CONFIG_RODAKOS_IOT_DRIVER_AHT20": "y", "CONFIG_RODAKOS_IOT_DRIVER_SHT3X": "y",
                       "CONFIG_RODAKOS_IOT_DRIVER_RELAY": "y",
                       "CONFIG_RODAKOS_IOT_SENSOR_POLL_INTERVAL_MS": "10000",
                       "CONFIG_RODAKOS_IOT_SENSOR_MIN_NOTIFY_INTERVAL_MS": "2000"})
    if "rodakos_ui" in components:
        values["CONFIG_RODAKOS_UI_CJK_FONT"] = "y"
    if "rodakos_voice" in components:
        values.update({"CONFIG_RODAKOS_WAKE_AEC": "y", "CONFIG_RODAKOS_WAKE_AGC": "y",
                       "CONFIG_RODAKOS_WAKE_CHIME": "y"})
    for name, value in overrides.items():
        if value is None:
            values.pop(name, None)
        else:
            values[name] = value
    return values


def sdkconfig_cmake_text(values, *, configs_list=True):
    lines = ['set(CONFIG_SOC_ADC_SUPPORTED "y")']
    lines.extend(f'set({name} "{value}")' for name, value in values.items())
    if configs_list:
        lines.append("set(CONFIGS_LIST CONFIG_SOC_ADC_SUPPORTED;" + ";".join(values) + ")")
    return "\n".join(lines) + "\n"


def flat(text):
    return " ".join(text.split())


class Harness:
    def __init__(self, work: Path, root_cmake: Path):
        self.work = work
        self.project = work / "project"
        self.project.mkdir(parents=True)
        shutil.copyfile(root_cmake, self.project / "CMakeLists.txt")
        for name in ("sdkconfig.defaults", "sdkconfig.defaults.headless"):
            shutil.copyfile(ROOT / name, self.project / name)
        for board_json in BOARDS.glob("*/*/board.json"):
            target = self.project / board_json.relative_to(ROOT)
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(board_json, target)
        for module in (ROOT / "rodakos_modules").iterdir():
            if module.is_dir():
                (self.project / "rodakos_modules" / module.name).mkdir(parents=True)
        (self.project / "cmake").mkdir()
        for overlay in (ROOT / "cmake").glob("*.cmake"):
            (self.project / "cmake" / overlay.name).write_text(OVERLAY_STUBS.get(overlay.name, ""),
                                                               encoding="utf-8")
        fake_idf = work / "fake_idf" / "tools" / "cmake"
        fake_idf.mkdir(parents=True)
        (fake_idf / "project.cmake").write_text(FAKE_PROJECT, encoding="utf-8")
        self.idf_path = work / "fake_idf"
        self.runner = work / "run_root.cmake"
        self.runner.write_text(
            'set(CMAKE_BINARY_DIR "${PROJECT_ROOT}/build")\n'
            'include("${PROJECT_ROOT}/CMakeLists.txt")\n'
            f'message(STATUS "{PASS_MARKER}")\n', encoding="utf-8")
        self.products = work / "products"
        self.count = 0

    def product(self, name, base=ENV_PRODUCT, **changes):
        manifest = json.loads((base / "product.json").read_text(encoding="utf-8"))
        manifest.pop("sdkconfig_defaults_user", None)
        manifest.pop("amend_dir", None)
        capabilities = changes.pop("capabilities", None)
        if capabilities is not None:
            manifest["capabilities"] = capabilities
        manifest.update(changes)
        directory = self.products / f"{name}-{self.count}"
        directory.mkdir(parents=True)
        path = directory / "product.json"
        path.write_text(json.dumps(manifest), encoding="utf-8")
        return path, manifest

    def run(self, *, components, config, board=None, features=None, product=None,
            sdkconfig_text=None, sdkconfig_path=None):
        self.count += 1
        sdkconfig = self.work / f"sdkconfig-{self.count}.cmake"
        sdkconfig.write_text(sdkconfig_text if sdkconfig_text is not None else sdkconfig_cmake_text(config),
                             encoding="utf-8")
        definitions = {
            "PROJECT_ROOT": self.project.as_posix(),
            "FAKE_BUILD_COMPONENTS": ";".join(components),
            "FAKE_SDKCONFIG_CMAKE": sdkconfig_path if sdkconfig_path is not None else sdkconfig.as_posix(),
        }
        if board is not None:
            definitions["RODAKOS_BOARD"] = board
        if features is not None:
            definitions["RODAKOS_FEATURES"] = ",".join(features)
        if product is not None:
            definitions["RODAKOS_PRODUCT_JSON"] = Path(product).as_posix()
        command = [CMAKE, *(f"-D{key}={value}" for key, value in definitions.items()), "-P",
                   self.runner.as_posix()]
        env = dict(os.environ, IDF_PATH=self.idf_path.as_posix())
        result = subprocess.run(command, cwd=self.project, capture_output=True, text=True, timeout=60,
                                env=env)
        return result.returncode, result.stdout + result.stderr


class PostProjectGateTests(unittest.TestCase):
    temporary: tempfile.TemporaryDirectory
    harness: Harness

    @classmethod
    def setUpClass(cls):
        cls.temporary = tempfile.TemporaryDirectory(prefix="rodak-post-project-")
        cls.harness = Harness(Path(cls.temporary.name) / "main", ROOT / "CMakeLists.txt")
        env_copy = cls.harness.project / "products" / ENV_PRODUCT.name
        env_copy.mkdir(parents=True)
        for name in ("product.json", "sdkconfig.defaults.user"):
            shutil.copyfile(ENV_PRODUCT / name, env_copy / name)
        psram_copy = cls.harness.project / "products" / PSRAM_PRODUCT.name
        psram_copy.mkdir(parents=True)
        for name in ("product.json", "sdkconfig.defaults.user"):
            shutil.copyfile(PSRAM_PRODUCT / name, psram_copy / name)
        cls.env_json = env_copy / "product.json"
        cls.psram_json = psram_copy / "product.json"

    @classmethod
    def tearDownClass(cls):
        cls.temporary.cleanup()

    def assert_passes(self, **kwargs):
        code, output = self.harness.run(**kwargs)
        self.assertEqual(code, 0, output)
        self.assertIn(PASS_MARKER, output)

    def assert_rejected(self, fragment, **kwargs):
        code, output = self.harness.run(**kwargs)
        self.assertNotEqual(code, 0, f"accepted, expected '{fragment}':\n{output}")
        self.assertNotIn(PASS_MARKER, output)
        self.assertIn(fragment, flat(output))

    # ---- positives -------------------------------------------------------------------------

    def test_bigsmart_default_recipe_passes(self):
        components = components_for(BIGSMART_FULL)
        self.assert_passes(board="rymcu_bigsmart", components=components,
                           config=resolved_config(components, adc=True))

    def test_headless_boards_pass_with_their_resolved_leaves(self):
        for board in HEADLESS_BOARDS:
            with self.subTest(board=board):
                components = components_for(("iot_kit",))
                self.assert_passes(board=board, components=components,
                                   config=resolved_config(components, adc=False))

    def test_real_products_pass(self):
        env_components = components_for(("iot_kit", "ui"))
        # Env resolves CJK off through its sdkconfig.defaults.user; ui is still built.
        self.assert_passes(product=self.env_json, components=env_components,
                           config=resolved_config(env_components, adc=False,
                                                  CONFIG_RODAKOS_UI_CJK_FONT=""))
        psram_components = components_for(("iot_kit",))
        self.assert_passes(product=self.psram_json, components=psram_components,
                           config=resolved_config(psram_components, adc=False))

    def test_deliberate_leaf_off_cases_pass(self):
        components = components_for(("iot_kit",))
        # One sensor driver is enough for the temp/humidity claim; relay is not claimed.
        for off in ("CONFIG_RODAKOS_IOT_DRIVER_AHT20", "CONFIG_RODAKOS_IOT_DRIVER_SHT3X"):
            with self.subTest(off=off):
                self.assert_passes(product=self.psram_json, components=components,
                                   config=resolved_config(components, adc=False, **{off: "",
                                                          "CONFIG_RODAKOS_IOT_DRIVER_RELAY": ""}))
        # No sensor claimed: both sensor drivers may resolve off.
        path, _ = self.harness.product("no-sensor", base=PSRAM_PRODUCT, capabilities={
            "status_led": True, "temp_humidity_sensor": False, "board_buttons": True,
            "compact_display": False, "battery": False})
        self.assert_passes(product=path, components=components, config=resolved_config(
            components, adc=False, CONFIG_RODAKOS_IOT_DRIVER_AHT20="",
            CONFIG_RODAKOS_IOT_DRIVER_SHT3X="", CONFIG_RODAKOS_IOT_DRIVER_RELAY=""))
        # A product on an ADC board that does not claim battery may resolve the leaf off.
        bigsmart_components = components_for(("iot_kit", "ui"))
        path, _ = self.harness.product("bigsmart-no-battery", board="rymcu_bigsmart")
        self.assert_passes(product=path, components=bigsmart_components, config=resolved_config(
            bigsmart_components, adc=True, CONFIG_RODAKOS_BATTERY_ADC=""))

    def test_claimed_relay_and_battery_pass_with_their_leaves(self):
        components = components_for(("iot_kit", "ui"))
        path, _ = self.harness.product("relay-battery", board="rymcu_bigsmart", capabilities={
            "status_led": True, "temp_humidity_sensor": True, "board_buttons": True,
            "compact_display": True, "battery": True, "relay_actuator": True})
        self.assert_passes(product=path, components=components,
                           config=resolved_config(components, adc=True))

    def test_trimmed_bigsmart_recipes_pass(self):
        for features in (("jpeg_alloc", "ui"), ("jpeg_alloc", "ui", "rtc"), ("camera", "rtc"),
                         ("storage", "audio")):
            with self.subTest(features=features):
                components = components_for(features)
                self.assert_passes(board="rymcu_bigsmart", features=features, components=components,
                                   config=resolved_config(components, adc=True))

    # ---- required components ---------------------------------------------------------------

    def test_each_required_component_is_checked(self):
        for feature, required in REQUIRED.items():
            features = BIGSMART_FULL if feature in ("",) + BIGSMART_FULL else ("iot_kit",)
            board = "rymcu_bigsmart" if features == BIGSMART_FULL else "rymcu_esp32s3_devkitc_1"
            for component in required:
                # The table is checked in order, so a component two enabled features require
                # ('motion' is compiled inside rodakos_ui) is reported by the first of them.
                owner = next(f for f, parts in REQUIRED.items()
                             if component in parts and (f == "" or f in features))
                with self.subTest(feature=feature, component=component):
                    components = components_for(features, drop=(component,))
                    self.assert_rejected(
                        f"feature '{owner}' did not resolve required component '{component}'",
                        board=board, features=features, components=components,
                        config=resolved_config(components, adc=board == "rymcu_bigsmart"))

    def test_required_table_covers_every_stage_a_feature(self):
        text = (ROOT / "CMakeLists.txt").read_text(encoding="utf-8")
        block = re.search(r"set\(_rodak_required_when_enabled\n(.*?)\n\)", text, re.S)
        self.assertIsNotNone(block)
        rules = {}
        for entry in re.findall(r'"([^"]*)"', block.group(1)):
            feature, _, parts = entry.partition(":")
            rules[feature] = tuple(parts.split("|"))
        self.assertEqual(rules, REQUIRED)

    # ---- capabilities against resolved leaves ---------------------------------------------

    def test_compact_display_requires_ui_components(self):
        components = components_for(("iot_kit",))
        path, _ = self.harness.product("display-without-ui", features=["iot_kit"])
        self.assert_rejected("capability 'compact_display' requires component 'rodakos_ui'",
                             product=path, components=components,
                             config=resolved_config(components, adc=False))

    def test_sensor_requires_one_resolved_driver(self):
        components = components_for(("iot_kit",))
        self.assert_rejected(
            "capability 'temp_humidity_sensor' requires at least one resolved "
            "CONFIG_RODAKOS_IOT_DRIVER_AHT20 or CONFIG_RODAKOS_IOT_DRIVER_SHT3X=y",
            product=self.psram_json, components=components,
            config=resolved_config(components, adc=False, CONFIG_RODAKOS_IOT_DRIVER_AHT20="",
                                   CONFIG_RODAKOS_IOT_DRIVER_SHT3X=""))
        # The default headless recipe claims the sensor too.
        self.assert_rejected(
            "capability 'temp_humidity_sensor' requires at least one resolved",
            board="rymcu_esp32c3_devkitm_1", components=components,
            config=resolved_config(components, adc=False, CONFIG_RODAKOS_IOT_DRIVER_AHT20="",
                                   CONFIG_RODAKOS_IOT_DRIVER_SHT3X=""))

    def test_capability_default_follows_the_generator(self):
        # temp_humidity_sensor defaults to on with iot_kit, as generate_product_compose.py does.
        components = components_for(("iot_kit",))
        path, _ = self.harness.product("sensor-default", base=PSRAM_PRODUCT, capabilities={})
        self.assert_rejected("capability 'temp_humidity_sensor' requires at least one resolved",
                             product=path, components=components,
                             config=resolved_config(components, adc=False,
                                                    CONFIG_RODAKOS_IOT_DRIVER_AHT20="",
                                                    CONFIG_RODAKOS_IOT_DRIVER_SHT3X=""))

    def test_relay_requires_iot_kit_and_resolved_relay(self):
        caps = {"status_led": False, "temp_humidity_sensor": False, "board_buttons": True,
                "compact_display": True, "battery": False, "relay_actuator": True}
        components = components_for(("iot_kit", "ui"))
        path, _ = self.harness.product("relay-off", capabilities=caps)
        self.assert_rejected("capability 'relay_actuator' requires resolved CONFIG_RODAKOS_IOT_DRIVER_RELAY=y",
                             product=path, components=components,
                             config=resolved_config(components, adc=False,
                                                    CONFIG_RODAKOS_IOT_DRIVER_RELAY=""))
        ui_only = components_for(("ui",))
        path, _ = self.harness.product("relay-no-kit", capabilities=caps, features=["ui"])
        self.assert_rejected("capability 'relay_actuator' requires component 'rodakos_iot_kit'",
                             product=path, components=ui_only, config=resolved_config(ui_only, adc=False))

    def test_battery_requires_resolved_adc_leaf(self):
        caps = {"status_led": True, "temp_humidity_sensor": True, "board_buttons": True,
                "compact_display": True, "battery": True}
        components = components_for(("iot_kit", "ui"))
        # Board without Board Manager ADC: the leaf is invisible and absent from sdkconfig.cmake.
        path, _ = self.harness.product("battery-no-adc", capabilities=caps)
        self.assert_rejected("capability 'battery' requires resolved CONFIG_RODAKOS_BATTERY_ADC=y",
                             product=path, components=components,
                             config=resolved_config(components, adc=False))
        # ADC board with the leaf resolved off.
        path, _ = self.harness.product("battery-leaf-off", capabilities=caps, board="rymcu_bigsmart")
        self.assert_rejected("capability 'battery' requires resolved CONFIG_RODAKOS_BATTERY_ADC=y",
                             product=path, components=components,
                             config=resolved_config(components, adc=True, CONFIG_RODAKOS_BATTERY_ADC=""))
        # The full BigSmart main.cc reads the injected BatteryMonitor, so it always claims battery.
        full = components_for(BIGSMART_FULL)
        self.assert_rejected("capability 'battery' requires resolved CONFIG_RODAKOS_BATTERY_ADC=y",
                             board="rymcu_bigsmart", components=full,
                             config=resolved_config(full, adc=True, CONFIG_RODAKOS_BATTERY_ADC=""))

    def test_battery_has_no_provider_on_headless_profile(self):
        components = components_for(("iot_kit",))
        path, _ = self.harness.product("battery-headless", base=PSRAM_PRODUCT, board="rymcu_bigsmart",
                                       capabilities={"battery": True})
        self.assert_rejected("capability 'battery' has no provider on profile 'headless-aiot'",
                             product=path, components=components,
                             config=resolved_config(components, adc=True))

    def test_non_boolean_capability_is_rejected(self):
        components = components_for(("iot_kit", "ui"))
        path, _ = self.harness.product("string-cap", capabilities={"battery": "false"})
        self.assert_rejected("capability 'battery' must be a JSON boolean, got STRING",
                             product=path, components=components,
                             config=resolved_config(components, adc=False))

    # ---- resolved Stage B symbols against components ---------------------------------------

    def test_cjk_without_ui_is_rejected(self):
        components = components_for(("iot_kit",))
        self.assert_rejected("'CONFIG_RODAKOS_UI_CJK_FONT' is resolved but its component 'rodakos_ui' "
                             "is not in BUILD_COMPONENTS",
                             board="rymcu_esp32s3_devkitc_1", components=components,
                             config=resolved_config(components, adc=False, CONFIG_RODAKOS_UI_CJK_FONT=""))

    def test_stale_iot_and_voice_symbols_are_rejected(self):
        components = components_for(("storage", "audio"))
        for symbol in ("CONFIG_RODAKOS_IOT_DRIVER_RELAY", "CONFIG_RODAKOS_WAKE_AEC"):
            with self.subTest(symbol=symbol):
                self.assert_rejected(f"'{symbol}' is resolved but its component",
                                     board="rymcu_bigsmart", features=("storage", "audio"),
                                     components=components,
                                     config=resolved_config(components, adc=True, **{symbol: "y"}))

    def test_built_component_must_resolve_its_leaves(self):
        components = components_for(("iot_kit", "ui"))
        for symbol in ("CONFIG_RODAKOS_IOT_DRIVER_SHT3X", "CONFIG_RODAKOS_UI_CJK_FONT"):
            with self.subTest(symbol=symbol):
                self.assert_rejected(f"is built but '{symbol}' is not in the resolved sdkconfig",
                                     product=self.env_json, components=components,
                                     config=resolved_config(components, adc=False, **{symbol: None}))

    def test_battery_leaf_follows_board_manager_adc(self):
        components = components_for(BIGSMART_FULL)
        self.assert_rejected("Board Manager ADC is on but CONFIG_RODAKOS_BATTERY_ADC is not in the resolved",
                             board="rymcu_bigsmart", components=components,
                             config=resolved_config(components, adc=True, CONFIG_RODAKOS_BATTERY_ADC=None))
        headless = components_for(("iot_kit",))
        self.assert_rejected("CONFIG_RODAKOS_BATTERY_ADC is resolved on without CONFIG_ESP_BOARD_PERIPH_ADC_SUPPORT",
                             board="rymcu_esp32_devkitc", components=headless,
                             config=resolved_config(headless, adc=False, CONFIG_RODAKOS_BATTERY_ADC="y"))

    def test_unowned_rodakos_symbol_is_rejected(self):
        components = components_for(("iot_kit",))
        self.assert_rejected("Resolved 'CONFIG_RODAKOS_FUTURE_LEAF' has no Stage B Kconfig owner rule",
                             board="rymcu_esp32s3_devkitc_1", components=components,
                             config=resolved_config(components, adc=False, CONFIG_RODAKOS_FUTURE_LEAF="y"))

    # ---- resolved input must exist --------------------------------------------------------

    def test_missing_resolved_sdkconfig_is_fatal(self):
        components = components_for(("iot_kit",))
        for path in ("", (self.harness.work / "missing.cmake").as_posix()):
            with self.subTest(path=path):
                self.assert_rejected("Post-project gate needs the resolved SDKCONFIG_CMAKE",
                                     board="rymcu_esp32s3_devkitc_1", components=components,
                                     config={}, sdkconfig_path=path)
        self.assert_rejected("declares no CONFIGS_LIST", board="rymcu_esp32s3_devkitc_1",
                             components=components,
                             sdkconfig_text=sdkconfig_cmake_text(resolved_config(components, adc=False),
                                                                 configs_list=False), config={})

    def test_resolved_values_win_over_kconfig_defaults(self):
        # Every leaf above defaults to y; only the written value decides. A variable left in the
        # caller from an earlier include must not stand in for a missing value either.
        components = components_for(("iot_kit",))
        text = ('set(CONFIG_RODAKOS_IOT_DRIVER_AHT20 "y")\nset(CONFIG_RODAKOS_IOT_DRIVER_SHT3X "y")\n'
                + sdkconfig_cmake_text(resolved_config(components, adc=False,
                                                       CONFIG_RODAKOS_IOT_DRIVER_AHT20="",
                                                       CONFIG_RODAKOS_IOT_DRIVER_SHT3X="")))
        self.assert_rejected("capability 'temp_humidity_sensor' requires at least one resolved",
                             board="rymcu_esp32s3_devkitc_1", components=components,
                             sdkconfig_text=text, config={})


class MutationControls(unittest.TestCase):
    """The tables keep their records whole; a ';' split must be refused, not skipped."""

    TABLES = ("_rodak_required_when_enabled", "_rodak_kconfig_owners", "_rodak_capability_requirements")

    def test_semicolon_split_tables_are_refused(self):
        text = (ROOT / "CMakeLists.txt").read_text(encoding="utf-8")
        messages = {
            "_rodak_required_when_enabled": "Malformed Stage A required-component rule",
            "_rodak_kconfig_owners": "Malformed Stage B Kconfig owner rule",
            "_rodak_capability_requirements": "Malformed product capability rule",
        }
        for table in self.TABLES:
            with self.subTest(table=table), tempfile.TemporaryDirectory(prefix="rodak-pp-mut-") as work:
                block = re.search(rf"set\({table}\n.*?\n\)", text, re.S).group(0)
                self.assertIn("|", block)
                mutated = Path(work) / "CMakeLists.txt"
                mutated.write_text(text.replace(block, block.replace("|", ";"), 1), encoding="utf-8")
                harness = Harness(Path(work) / "h", mutated)
                components = components_for(("iot_kit",))
                code, output = harness.run(board="rymcu_esp32s3_devkitc_1", components=components,
                                           config=resolved_config(components, adc=False))
                self.assertNotEqual(code, 0, output)
                self.assertIn(messages[table], flat(output))

    def test_first_component_only_gate_misses_later_components(self):
        # Proves the per-component negatives above can tell a whole-rule check from a first-only one.
        text = (ROOT / "CMakeLists.txt").read_text(encoding="utf-8")
        boundary = 'string(REPLACE "|" ";" _required_parts "${CMAKE_MATCH_2}")'
        self.assertEqual(text.count(boundary), 1)
        with tempfile.TemporaryDirectory(prefix="rodak-pp-first-") as work:
            mutated = Path(work) / "CMakeLists.txt"
            mutated.write_text(text.replace(boundary, boundary + "\n    list(GET _required_parts 0 _required_parts)"),
                               encoding="utf-8")
            harness = Harness(Path(work) / "h", mutated)
            components = components_for(BIGSMART_FULL, drop=("rodakos_fonts",))
            code, output = harness.run(board="rymcu_bigsmart", components=components,
                                       config=resolved_config(components, adc=True))
            self.assertEqual(code, 0, output)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cmake", default=CMAKE)
    args, test_args = parser.parse_known_args()
    CMAKE = args.cmake
    unittest.main(argv=[__file__, *test_args])
