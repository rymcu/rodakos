"""Drive the root CMakeLists.txt post-project consistency gate in CMake script mode.

The unmodified root file runs against a stand-in project.cmake that hands back an exact
BUILD_COMPONENTS list, an SDKCONFIG_CMAKE written in kconfgen's write_cmake form (bool n is
"", a symbol whose dependencies are unmet is not written) and a gen_bmgr_codes COMPONENT_DIR
holding gen_board_metadata.yaml in the form Board Manager's BoardMetadataGenerator writes. Every
case therefore checks what the gate reads after project(), not the features asked for or a
Kconfig default. When PyYAML is importable, the Board Manager and product generators themselves
also produce the inputs for the review cases.
"""
from __future__ import annotations

import argparse
import contextlib
import importlib
import io
import json
import logging
import os
import re
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
CMAKE = shutil.which("cmake") or "cmake"
BOARDS = ROOT / "components" / "rodakos_hal_boards" / "boards"
ENV_PRODUCT = ROOT / "products" / "env_display_node"
PSRAM_PRODUCT = ROOT / "products" / "esp32s3_devkitc_psram_node"
BMGR_ROOT = ROOT / "components" / "esp_board_manager"

CORE = ("rodakos_core", "rodakos_cloud", "rodak_ota_state", "rodakos_hal_boards", "esp_board_manager",
        "gen_bmgr_codes", "espressif__mqtt", "espressif__cjson", "esp_adc", "main")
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
    "": ("rodakos_core", "rodakos_cloud", "rodak_ota_state", "rodakos_hal_boards", "esp_board_manager", "main"),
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
BOARD_CHIPS = {json.loads(path.read_text(encoding="utf-8"))["board"]:
               json.loads(path.read_text(encoding="utf-8"))["chip"] for path in BOARDS.glob("*/*/board.json")}
# BigSmart's board_peripherals.yaml battery ADC channels, as Board Manager metadata lists them.
BATTERY_PERIPHERALS = (("adc_battery_charge", "adc", "oneshot"), ("adc_battery_voltage", "adc", "oneshot"))
GENERIC_ADC = (("adc_light_sensor", "adc", "oneshot"),)
DEFAULT = object()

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
    if(comp STREQUAL "gen_bmgr_codes" AND prop STREQUAL "COMPONENT_DIR")
        set(${out_var} "${FAKE_BMGR_DIR}" PARENT_SCOPE)
    else()
        set(${out_var} "${comp}_${prop}" PARENT_SCOPE)
    endif()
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


def metadata_text(board, peripherals=(), *, chip=None, version="1"):
    """gen_board_metadata.yaml as BoardMetadataGenerator writes it: devices first, then each
    peripheral with its type, role and io."""
    lines = [f"version: {version}", f"board: {board}", f"chip: {chip or BOARD_CHIPS[board]}", "",
             "devices:", "  boot_button:", "    type: button", "    sub_type: gpio", "    peripherals:",
             "    - gpio_boot_button", "", "peripherals:", "  gpio_boot_button:", "    type: gpio",
             "    role: io", "    io:", "      pin: 0"]
    for channel, (name, kind, role) in enumerate(peripherals):
        lines += ["", f"  {name}:", f"    type: {kind}", f"    role: {role}", "    io:",
                  f"      channel_id: {channel + 3}"]
    return "\n".join(lines) + "\n"


def board_metadata(board):
    return metadata_text(board, BATTERY_PERIPHERALS if board == "rymcu_bigsmart" else ())


def load_generators():
    """The Board Manager metadata generator and the product compose loader, unmodified."""
    try:
        importlib.import_module("yaml")
    except ImportError:
        return None
    for path in (BMGR_ROOT, ROOT / "tools"):
        if str(path) not in sys.path:
            sys.path.insert(0, str(path))
    bmgr = importlib.import_module("gen_bmgr_config_codes")
    compose = importlib.import_module("generate_product_compose")
    return bmgr.BoardConfigGenerator, compose.load_and_validate_product


def generate_board_metadata(board, amend_dir=None):
    """Run Board Manager's own peripheral/device parsing and metadata writer for a board and an
    optional amendment, as `idf.py bmgr -b <board> [-a <amend>]` does before writing the file."""
    generator_class, _ = load_generators()
    board_dir = next(BOARDS.glob(f"*/{board}"))
    with tempfile.TemporaryDirectory(prefix="rodak-bmgr-meta-") as work, \
            contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()):
        logging.disable(logging.CRITICAL)
        try:
            generator = generator_class(BMGR_ROOT, project_dir=work,
                                        amend_dir=str(amend_dir) if amend_dir else None)
            if not generator.resolve_amend_path(str(board_dir)):
                raise AssertionError(f"Board Manager rejected amendment {amend_dir}")
            peripherals, names, _ = generator.process_peripherals(str(board_dir / "board_peripherals.yaml"))
            generator.process_devices(str(board_dir / "board_devices.yaml"), peripherals, names)
            output = Path(work) / "gen_board_metadata.yaml"
            generator.write_board_metadata(board, BOARD_CHIPS[board], str(output))
            return output.read_text(encoding="utf-8")
        finally:
            logging.disable(logging.NOTSET)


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
            sdkconfig_text=None, sdkconfig_path=None, metadata=DEFAULT, amend_stamp="none", amend_hash=None):
        """metadata is the generated gen_board_metadata.yaml text (None: not generated); by default
        the selected board's own. amend_stamp is gen_bmgr_codes/.rodakos_amend_hash (None: absent)."""
        self.count += 1
        sdkconfig = self.work / f"sdkconfig-{self.count}.cmake"
        sdkconfig.write_text(sdkconfig_text if sdkconfig_text is not None else sdkconfig_cmake_text(config),
                             encoding="utf-8")
        bmgr_dir = self.work / f"gen_bmgr_codes-{self.count}"
        bmgr_dir.mkdir()
        if metadata is DEFAULT:
            selected = board or "rymcu_bigsmart"
            if product is not None:
                selected = json.loads(Path(product).read_text(encoding="utf-8"))["board"]
            metadata = board_metadata(selected)
        if metadata is not None:
            (bmgr_dir / "gen_board_metadata.yaml").write_text(metadata, encoding="utf-8")
        if amend_stamp is not None:
            (bmgr_dir / ".rodakos_amend_hash").write_text(amend_stamp + "\n", encoding="utf-8")
        definitions = {
            "PROJECT_ROOT": self.project.as_posix(),
            "FAKE_BUILD_COMPONENTS": ";".join(components),
            "FAKE_SDKCONFIG_CMAKE": sdkconfig_path if sdkconfig_path is not None else sdkconfig.as_posix(),
            "FAKE_BMGR_DIR": bmgr_dir.as_posix(),
        }
        if amend_hash is not None:
            definitions["RODAKOS_AMEND_HASH"] = amend_hash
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

    # ---- product features: one effective set ----------------------------------------------

    def review_product(self, name, **changes):
        """The reviewed manifest: iot_kit+ui and only compact_display declared, so the generator
        derives status_led and temp_humidity_sensor from 'iot_kit'."""
        return self.harness.product(name, features=["iot_kit", "ui"],
                                    capabilities={"compact_display": True}, **changes)

    def test_product_feature_override_cannot_mask_manifest_capabilities(self):
        path, _ = self.review_product("override-ui-only")
        ui_only = components_for(("ui",))
        self.assert_rejected("RODAKOS_FEATURES 'ui' conflicts with product 'env_display_node' features "
                             "'iot_kit,ui'; edit product.json instead",
                             product=path, features=("ui",), components=ui_only,
                             config=resolved_config(ui_only, adc=False))
        # A superset is just as different from what the generated ComposeStandard describes.
        full = components_for(("iot_kit", "ui", "storage"))
        self.assert_rejected("conflicts with product 'env_display_node' features 'iot_kit,ui'",
                             product=path, features=("iot_kit", "ui", "storage"), components=full,
                             config=resolved_config(full, adc=False))
        # Without the override the manifest's own iot_kit must resolve, so a ui-only graph fails.
        self.assert_rejected("feature 'iot_kit' did not resolve required component 'rodakos_iot_kit'",
                             product=path, components=ui_only, config=resolved_config(ui_only, adc=False))

    def test_equivalent_product_feature_override_passes(self):
        path, _ = self.review_product("override-same-set")
        components = components_for(("iot_kit", "ui"))
        for features in (("iot_kit", "ui"), ("ui", "iot_kit")):
            with self.subTest(features=features):
                self.assert_passes(product=path, features=features, components=components,
                                   config=resolved_config(components, adc=False))

    def test_generator_derives_the_capabilities_the_gate_checks(self):
        generators = load_generators()
        if generators is None:
            self.skipTest("PyYAML is required to run tools/generate_product_compose.py")
        _, load_product = generators
        path, _ = self.review_product("generator-review")
        spec = load_product(path, repo_root=ROOT)
        self.assertEqual(spec["features"], ["iot_kit", "ui"])
        self.assertTrue(spec["capabilities"]["status_led"])
        self.assertTrue(spec["capabilities"]["temp_humidity_sensor"])
        self.assertTrue(spec["capabilities"]["compact_display"])
        # The derived sensor claim is checked against the resolved drivers of that same set.
        components = components_for(spec["features"])
        self.assert_rejected("capability 'temp_humidity_sensor' requires at least one resolved",
                             product=path, components=components,
                             config=resolved_config(components, adc=False,
                                                    CONFIG_RODAKOS_IOT_DRIVER_AHT20="",
                                                    CONFIG_RODAKOS_IOT_DRIVER_SHT3X=""))
        self.assert_passes(product=path, components=components, config=resolved_config(components, adc=False))

    # ---- battery: the exact Board Manager peripheral BatteryMonitor reads --------------------

    BATTERY_CAPS = {"status_led": True, "temp_humidity_sensor": True, "board_buttons": True,
                    "compact_display": True, "battery": True}

    def test_battery_needs_the_voltage_adc_peripheral_not_generic_adc(self):
        # Hybrid product on the S3 DevKitC with a generic oneshot ADC: Kconfig resolves Board
        # Manager ADC and the battery leaf to y, yet BatteryMonitor finds no adc_battery_voltage.
        path, _ = self.harness.product("generic-adc", capabilities=self.BATTERY_CAPS)
        components = components_for(("iot_kit", "ui"))
        config = resolved_config(components, adc=True)
        self.assert_rejected("capability 'battery' needs Board Manager peripheral 'adc_battery_voltage' "
                             "as a oneshot ADC, metadata lacks 'periph=adc_battery_voltage'",
                             product=path, components=components, config=config,
                             metadata=metadata_text("rymcu_esp32s3_devkitc_1", GENERIC_ADC))

    def test_battery_peripheral_shape_is_exact(self):
        path, _ = self.harness.product("battery-shape", board="rymcu_bigsmart", capabilities=self.BATTERY_CAPS)
        components = components_for(("iot_kit", "ui"))
        config = resolved_config(components, adc=True)
        voltage_continuous = (("adc_battery_voltage", "adc", "continuous"),)
        charge_gpio = (("adc_battery_charge", "gpio", "io"), ("adc_battery_voltage", "adc", "oneshot"))
        cases = (
            ("adc_battery_voltage.role=oneshot", metadata_text("rymcu_bigsmart", voltage_continuous)),
            ("adc_battery_charge.type=adc", metadata_text("rymcu_bigsmart", charge_gpio)),
            # Indented under another section, the name is not a Board Manager peripheral.
            ("periph=adc_battery_voltage",
             metadata_text("rymcu_bigsmart").replace(
                 "devices:\n", "devices:\n  adc_battery_voltage:\n    type: adc\n    role: oneshot\n", 1)),
        )
        for missing, metadata in cases:
            with self.subTest(missing=missing):
                self.assert_rejected(f"metadata lacks '{missing}'", product=path, components=components,
                                     config=config, metadata=metadata)
        # Charge reporting is optional: voltage alone is a supported recipe.
        self.assert_passes(product=path, components=components, config=config,
                           metadata=metadata_text("rymcu_bigsmart", BATTERY_PERIPHERALS[1:]))

    def test_battery_metadata_must_describe_the_effective_board(self):
        path, _ = self.harness.product("battery-identity", board="rymcu_bigsmart", capabilities=self.BATTERY_CAPS)
        components = components_for(("iot_kit", "ui"))
        config = resolved_config(components, adc=True)
        cases = (
            ("does not declare 'board=rymcu_bigsmart'",
             metadata_text("rymcu_esp32s3_devkitc_1", BATTERY_PERIPHERALS)),
            ("does not declare 'chip=esp32s3'", metadata_text("rymcu_bigsmart", BATTERY_PERIPHERALS, chip="esp32c3")),
            ("does not declare 'version=1'", metadata_text("rymcu_bigsmart", BATTERY_PERIPHERALS, version="2")),
            # A ';' in a value must not split into a matching list item.
            ("does not declare 'board=rymcu_bigsmart'",
             metadata_text("rymcu_bigsmart", BATTERY_PERIPHERALS).replace(
                 "board: rymcu_bigsmart", "board: other;board=rymcu_bigsmart")),
        )
        for fragment, metadata in cases:
            with self.subTest(fragment=fragment):
                self.assert_rejected(fragment, product=path, components=components, config=config,
                                     metadata=metadata)

    def test_battery_metadata_input_must_exist(self):
        path, _ = self.harness.product("battery-input", board="rymcu_bigsmart", capabilities=self.BATTERY_CAPS)
        components = components_for(("iot_kit", "ui"))
        config = resolved_config(components, adc=True)
        self.assert_rejected("needs the generated Board Manager metadata", product=path, components=components,
                             config=config, metadata=None)
        no_gen = components_for(("iot_kit", "ui"), drop=("gen_bmgr_codes",))
        self.assert_rejected("needs the generated Board Manager component 'gen_bmgr_codes' in BUILD_COMPONENTS",
                             product=path, components=no_gen, config=resolved_config(no_gen, adc=True))
        # The full BigSmart recipe claims battery without a product manifest.
        full = components_for(BIGSMART_FULL)
        self.assert_rejected("needs the generated Board Manager metadata", board="rymcu_bigsmart",
                             components=full, config=resolved_config(full, adc=True), metadata=None)

    def test_battery_metadata_must_come_from_the_product_amendment(self):
        components = components_for(("iot_kit", "ui"))
        config = resolved_config(components, adc=True)
        metadata = metadata_text("rymcu_bigsmart", BATTERY_PERIPHERALS)
        plain, _ = self.harness.product("battery-no-amend", board="rymcu_bigsmart", capabilities=self.BATTERY_CAPS)
        # Metadata generated with some amendment does not describe a product that declares none.
        self.assert_rejected("generated with amendment 'abc123', expected 'none'", product=plain,
                             components=components, config=config, metadata=metadata, amend_stamp="abc123")
        self.assert_rejected("generated with amendment '', expected 'none'", product=plain,
                             components=components, config=config, metadata=metadata, amend_stamp=None)
        self.assert_rejected("product declares no amend_dir but RODAKOS_AMEND_HASH is 'abc123'", product=plain,
                             components=components, config=config, metadata=metadata,
                             amend_stamp="abc123", amend_hash="abc123")
        amended, _ = self.harness.product("battery-amend", board="rymcu_bigsmart", capabilities=self.BATTERY_CAPS,
                                          amend_dir="products/battery/amend")
        for amend_hash in (None, "none"):
            with self.subTest(amend_hash=amend_hash):
                self.assert_rejected("cannot tell whether amendment 'products/battery/amend' generated",
                                     product=amended, components=components, config=config, metadata=metadata,
                                     amend_stamp="none", amend_hash=amend_hash)
        self.assert_rejected("generated with amendment 'old', expected 'new'", product=amended,
                             components=components, config=config, metadata=metadata,
                             amend_stamp="old", amend_hash="new")
        self.assert_passes(product=amended, components=components, config=config, metadata=metadata,
                           amend_stamp="new", amend_hash="new")

    def test_generated_metadata_decides_battery_support(self):
        generators = load_generators()
        if generators is None:
            self.skipTest("PyYAML is required to run Board Manager's metadata generator")
        components = components_for(("iot_kit", "ui"))
        config = resolved_config(components, adc=True)
        # Supported recipe: BigSmart's own board_peripherals.yaml, as Board Manager generates it.
        bigsmart = generate_board_metadata("rymcu_bigsmart")
        path, _ = self.harness.product("generated-bigsmart", board="rymcu_bigsmart", capabilities=self.BATTERY_CAPS)
        self.assert_passes(product=path, components=components, config=config, metadata=bigsmart)
        # The Env amendment plus a generic oneshot ADC, generated through the same amend plan.
        with tempfile.TemporaryDirectory(prefix="rodak-generic-adc-amend-") as work:
            amend = Path(work) / "amend"
            shutil.copytree(ENV_PRODUCT / "amend", amend)
            with (amend / "peripherals_amend.yaml").open("a", encoding="utf-8") as handle:
                handle.write("\n  - name: adc_light_sensor\n    type: adc\n    role: oneshot\n    config:\n"
                             "      unit_id: ADC_UNIT_1\n      atten: ADC_ATTEN_DB_12\n"
                             "      bit_width: ADC_BITWIDTH_DEFAULT\n      channel_id: 3\n"
                             "      clk_src: ADC_RTC_CLK_SRC_DEFAULT\n      ulp_mode: ADC_ULP_MODE_DISABLE\n")
            generic = generate_board_metadata("rymcu_esp32s3_devkitc_1", amend)
        self.assertIn("  adc_light_sensor:\n    type: adc\n    role: oneshot\n", generic)
        self.assertNotIn("adc_battery_voltage", generic)
        hybrid, _ = self.harness.product("generated-generic-adc", capabilities=self.BATTERY_CAPS,
                                         amend_dir="products/env_display_node/amend")
        self.assert_rejected("needs Board Manager peripheral 'adc_battery_voltage'", product=hybrid,
                             components=components, config=config, metadata=generic,
                             amend_stamp="env", amend_hash="env")
        # The unmodified Env amendment declares no ADC at all.
        self.assertNotIn("type: adc", generate_board_metadata("rymcu_esp32s3_devkitc_1", ENV_PRODUCT / "amend"))

    # ---- mandatory core and forbidden IoT module ------------------------------------------

    def test_missing_mandatory_hal_component_is_rejected(self):
        components = components_for(("iot_kit",), drop=("rodakos_hal_boards",))
        self.assert_rejected("feature '' did not resolve required component 'rodakos_hal_boards'",
                             board="rymcu_esp32s3_devkitc_1", components=components,
                             config=resolved_config(components, adc=False))

    def test_iot_kit_from_extra_component_dirs_is_rejected(self):
        caps = {"status_led": False, "temp_humidity_sensor": False, "board_buttons": True,
                "compact_display": True, "battery": False}
        path, _ = self.harness.product("ui-extra-iot", features=["ui"], capabilities=caps,
                                       extra_component_dirs=[(ROOT / "rodakos_modules" / "rodakos_iot_kit").as_posix()])
        components = components_for(("ui",), add=("rodakos_iot_kit",))
        self.assert_rejected("disabled feature 'iot_kit' still pulled component 'rodakos_iot_kit' into BUILD_COMPONENTS",
                             product=path, components=components, config=resolved_config(components, adc=False))
        ui_only = components_for(("ui",))
        self.assert_passes(product=path, components=ui_only, config=resolved_config(ui_only, adc=False))

    def test_legal_transitive_components_pass(self):
        # voice and camera reach rodakos_audio, usb_msc reaches rodakos_storage; neither is forbidden.
        for features, extra in ((("voice",), ("rodakos_audio",)), (("camera",), ("rodakos_audio",)),
                                (("usb_msc",), ("rodakos_storage",))):
            with self.subTest(features=features):
                components = components_for(features, add=extra)
                self.assert_passes(board="rymcu_bigsmart", features=features, components=components,
                                   config=resolved_config(components, adc=True))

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
