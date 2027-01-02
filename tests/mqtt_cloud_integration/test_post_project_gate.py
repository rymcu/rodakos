"""Drive the root CMakeLists.txt post-project consistency gate in CMake script mode.

The unmodified root file runs against a stand-in project.cmake that hands back an exact
BUILD_COMPONENTS list, an SDKCONFIG_CMAKE written in kconfgen's write_cmake form (bool n is
"", a symbol whose dependencies are unmet is not written) and a gen_bmgr_codes COMPONENT_DIR
holding gen_board_metadata.yaml in the form Board Manager's BoardMetadataGenerator writes. Every
case therefore checks what the gate reads after project(), not the features asked for or a
Kconfig default. The gate reads that metadata with the build's PYTHON, here this interpreter,
which must provide PyYAML or ruamel.yaml. When PyYAML is importable, the Board Manager and product
generators themselves also produce the inputs for the review cases.
"""
from __future__ import annotations

import argparse
import contextlib
import hashlib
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
    "miniapp": ("rodakos_miniapp",),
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
    "miniapp": ("rodakos_miniapp",),
}
BIGSMART_FULL = ("storage", "usb_msc", "jpeg_alloc", "ui", "appearance", "motion", "audio", "voice",
                 "camera", "rtc", "apps")
HEADLESS_BOARDS = ("rymcu_esp32_devkitc", "rymcu_esp32c3_devkitm_1", "rymcu_esp32s3_devkitc_1")
# rodakos_apps' Stage B app leaves (Kconfig.projbuild), all default y.
APP_LEAVES = tuple(f"CONFIG_RODAKOS_APP_{app}"
                   for app in ("ASSISTANT", "CALENDAR", "CAMERA", "CLOCK", "FILES", "GYRO",
                               "MESSAGES", "MUSIC", "PHOTOS", "RECORDER", "SMART", "SYSTEM_INFO",
                               "THEMES", "WOL"))
BOARD_CHIPS = {json.loads(path.read_text(encoding="utf-8"))["board"]:
               json.loads(path.read_text(encoding="utf-8"))["chip"] for path in BOARDS.glob("*/*/board.json")}
# BigSmart's board_peripherals.yaml battery ADC channels, as Board Manager metadata lists them.
BATTERY_PERIPHERALS = (("adc_battery_charge", "adc", "oneshot"), ("adc_battery_voltage", "adc", "oneshot"))
GENERIC_ADC = (("adc_light_sensor", "adc", "oneshot"),)
DEFAULT = object()

FAKE_PROJECT = r'''
set(PROJECT_DIR "${CMAKE_CURRENT_LIST_DIR}")
if(DEFINED FAKE_IDF_VERSION_MAJOR)
    set(IDF_VERSION_MAJOR "${FAKE_IDF_VERSION_MAJOR}")
else()
    set(IDF_VERSION_MAJOR 6)
endif()
if(DEFINED FAKE_IDF_VERSION_MINOR)
    set(IDF_VERSION_MINOR "${FAKE_IDF_VERSION_MINOR}")
else()
    set(IDF_VERSION_MINOR 0)
endif()
if(DEFINED FAKE_IDF_VERSION_PATCH)
    set(IDF_VERSION_PATCH "${FAKE_IDF_VERSION_PATCH}")
else()
    set(IDF_VERSION_PATCH 2)
endif()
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
        set(${out_var} "${FAKE_PYTHON}" PARENT_SCOPE)
    endif()
endfunction()
function(idf_component_get_property out_var comp prop)
    if(comp STREQUAL "gen_bmgr_codes" AND prop STREQUAL "COMPONENT_DIR")
        set(${out_var} "${FAKE_BMGR_DIR}" PARENT_SCOPE)
    else()
        set(${out_var} "${comp}_${prop}" PARENT_SCOPE)
    endif()
endfunction()
function(target_compile_definitions target)
    string(JOIN "|" _definitions ${ARGN})
    message(STATUS "RODAK_FAKE_DEFINE ${target}|${_definitions}")
endfunction()
function(target_compile_options)
endfunction()
function(set_property)
endfunction()
function(add_custom_command)
    if("POST_BUILD" IN_LIST ARGV AND "${PROJECT_DIR}/tools/check_dma_reserve.py" IN_LIST ARGV)
        message(STATUS "RODAK_FAKE_DMA_GUARD")
    endif()
endfunction()
'''
OVERLAY_STUBS = {
    "lodepng_patch.cmake": "function(rodak_apply_lodepng_patch)\nendfunction()\n",
    "cjson_patch.cmake": "function(rodak_apply_cjson_patch)\nendfunction()\n",
    "rom_tjpgd_guard.cmake": (
        'function(rodak_register_rom_tjpgd_guard)\n'
        '    message(STATUS "RODAK_FAKE_ROM_TJPGD_GUARD")\n'
        'endfunction()\n'
    ),
}
PASS_MARKER = "RODAK_POST_PROJECT_GATE_PASSED"
ROM_TJPGD_GUARD_MARKER = "RODAK_FAKE_ROM_TJPGD_GUARD"
DEFINE_MARKER = "RODAK_FAKE_DEFINE "
# The private compile condition the Standard runtime injects its BatteryMonitor under.
STANDARD_PROVIDER = "main_COMPONENT_LIB|PRIVATE|RODAK_STANDARD_BATTERY_PROVIDER=1"


def main_definitions(output):
    """Every compile definition the gate placed on main's component library, as target|scope|items."""
    found = []
    for line in output.splitlines():
        at = line.find(DEFINE_MARKER)
        if at >= 0 and line[at + len(DEFINE_MARKER):].startswith("main_"):
            found.append(line[at + len(DEFINE_MARKER):].strip())
    return found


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
    if "rodakos_cloud" in components:
        values.update({"CONFIG_RODAKOS_CLOUD_LAN_ONBOARDING": "y",
                       "CONFIG_RODAKOS_CLOUD_SERIAL_PROVISIONING": "y"})
    if "rodakos_iot_kit" in components:
        values.update({"CONFIG_RODAKOS_IOT_DRIVER_AHT20": "y", "CONFIG_RODAKOS_IOT_DRIVER_SHT3X": "y",
                       "CONFIG_RODAKOS_IOT_DRIVER_RELAY": "y", "CONFIG_RODAKOS_IOT_DRIVER_SSD1306": "y",
                       "CONFIG_RODAKOS_IOT_ACTUATOR_HUB": "y", "CONFIG_RODAKOS_IOT_STATUS_LED": "y",
                       "CONFIG_RODAKOS_IOT_SENSOR_POLL_INTERVAL_MS": "10000",
                       "CONFIG_RODAKOS_IOT_SENSOR_MIN_NOTIFY_INTERVAL_MS": "2000"})
    if "rodakos_storage" in components:
        values.update({"CONFIG_RODAKOS_STORAGE_OTA_SD_RECOVERY": "y",
                       "CONFIG_RODAKOS_STORAGE_WEB_FILES": "y"})
    if "rodakos_ui" in components:
        values.update({"CONFIG_RODAKOS_UI_CJK_FONT": "y", "CONFIG_RODAKOS_UI_LUNAR_FONT": "y",
                       "CONFIG_RODAKOS_UI_BOOT_LOGO_FONT": "y", "CONFIG_RODAKOS_UI_ICON_FONT": "y",
                       "CONFIG_RODAKOS_UI_LARGE_ICON_FONT": "y"})
    if "rodakos_audio" in components:
        values.update({"CONFIG_RODAKOS_AUDIO_MUSIC_PLAYER": "y",
                       "CONFIG_RODAKOS_AUDIO_RECORDER": "y"})
    if "rodakos_camera" in components:
        values.update({"CONFIG_RODAKOS_CAMERA_SETUP_QR": "y",
                       "CONFIG_RODAKOS_CAMERA_CALIBRATION": "y"})
    if "rodakos_voice" in components:
        values.update({"CONFIG_RODAKOS_WAKE_AEC": "y", "CONFIG_RODAKOS_WAKE_AGC": "y",
                       "CONFIG_RODAKOS_WAKE_CHIME": "y",
                       "CONFIG_RODAKOS_VOICE_LOCAL_WAKE": "y",
                       "CONFIG_RODAKOS_VOICE_DIAGNOSTICS": "y",
                       "CONFIG_RODAKOS_VOICE_DUAL_MIC_DUCK": "y"})
    if "rodakos_apps" in components:
        values.update({symbol: "y" for symbol in APP_LEAVES})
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


def compute_amend_hash(amend_dir: Path) -> str:
    amend_root = Path(amend_dir).resolve()
    files = sorted((p for p in amend_root.rglob("*") if p.is_file()), key=lambda p: str(p).casefold())
    listing = "".join(
        f"{p.relative_to(amend_root).as_posix()}:{hashlib.sha256(p.read_bytes()).hexdigest()}{os.linesep}"
        for p in files
    )
    return hashlib.sha256(listing.encode("utf-8")).hexdigest()


def make_amend(parent, name, peripheral=None, *, base=ENV_PRODUCT / "amend"):
    """A copy of the Env amendment, optionally adding a oneshot ADC peripheral as the review did."""
    target = Path(parent) / name
    shutil.copytree(base, target)
    if peripheral is not None:
        with (target / "peripherals_amend.yaml").open("a", encoding="utf-8", newline="\n") as out:
            out.write(f"\n  - name: {peripheral}\n    type: adc\n    role: oneshot\n    config:\n"
                      "      unit_id: ADC_UNIT_1\n      atten: ADC_ATTEN_DB_12\n"
                      "      bit_width: ADC_BITWIDTH_DEFAULT\n      channel_id: 3\n"
                      "      ulp_mode: ADC_ULP_MODE_DISABLE\n")
    return target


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
            sdkconfig_text=None, sdkconfig_path=None, metadata=DEFAULT, amend_stamp="none", amend_hash="none",
            extra=None):
        """metadata is the generated gen_board_metadata.yaml text (None: not generated); by default
        the selected board's own. amend_stamp is gen_bmgr_codes/.rodakos_amend_hash and amend_hash
        the RODAKOS_AMEND_HASH that generate_board_config.ps1 pins, both 'none' without an
        amendment (None: absent)."""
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
            "FAKE_PYTHON": Path(sys.executable).as_posix(),
        }
        if amend_hash is not None:
            definitions["RODAKOS_AMEND_HASH"] = amend_hash
        definitions.update(extra or {})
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
        shutil.copytree(ENV_PRODUCT / "amend", env_copy / "amend")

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
        for features in (("jpeg_alloc", "ui"), ("jpeg_alloc", "ui", "rtc"), ("jpeg_alloc", "audio", "camera", "rtc"),
                         ("storage", "audio")):
            with self.subTest(features=features):
                components = components_for(features)
                self.assert_passes(board="rymcu_bigsmart", features=features, components=components,
                                   config=resolved_config(components, adc=True))

    # ---- required components ---------------------------------------------------------------

    def test_each_required_component_is_checked(self):
        for feature, required in REQUIRED.items():
            if feature == "miniapp":
                features = ("ui", "apps", "miniapp")
            elif feature in ("",) + BIGSMART_FULL:
                features = BIGSMART_FULL
            else:
                features = ("iot_kit",)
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
        self.assert_rejected("capability 'relay_actuator' requires resolved CONFIG_RODAKOS_IOT_ACTUATOR_HUB=y",
                             product=path, components=components,
                             config=resolved_config(components, adc=False,
                                                    CONFIG_RODAKOS_IOT_ACTUATOR_HUB=""))
        ui_only = components_for(("ui",))
        path, _ = self.harness.product("relay-no-kit", capabilities=caps, features=["ui"])
        self.assert_rejected("capability 'relay_actuator' requires component 'rodakos_iot_kit'",
                             product=path, components=ui_only, config=resolved_config(ui_only, adc=False))

    def test_v23_capabilities_require_their_backing_modules_and_leaves(self):
        iot_components = components_for(("iot_kit",))
        self.assert_rejected("capability 'status_led' requires resolved CONFIG_RODAKOS_IOT_STATUS_LED=y",
                             product=self.psram_json, components=iot_components,
                             config=resolved_config(iot_components, adc=False,
                                                    CONFIG_RODAKOS_IOT_STATUS_LED=""))
        sd_path, _ = self.harness.product("sd-no-storage", base=PSRAM_PRODUCT,
                                          capabilities={"sd_storage": True})
        self.assert_rejected("capability 'sd_storage' requires component 'rodakos_storage'",
                             product=sd_path, components=iot_components,
                             config=resolved_config(iot_components, adc=False))
        sd_ok, _ = self.harness.product("sd-with-storage", base=PSRAM_PRODUCT,
                                        features=["iot_kit", "storage"],
                                        capabilities={"sd_storage": True})
        storage_components = components_for(("iot_kit", "storage"))
        self.assert_passes(product=sd_ok, components=storage_components,
                           config=resolved_config(storage_components, adc=False))

        audio_path, _ = self.harness.product("audio-no-mod", base=PSRAM_PRODUCT,
                                             capabilities={"audio_output": True})
        self.assert_rejected("capability 'audio_output' requires component 'rodakos_audio'",
                             product=audio_path, components=iot_components,
                             config=resolved_config(iot_components, adc=False))
        audio_ok, _ = self.harness.product("audio-with-mod", base=PSRAM_PRODUCT,
                                           features=["iot_kit", "audio"],
                                           capabilities={"audio_output": True})
        audio_components = components_for(("iot_kit", "audio"))
        self.assert_passes(product=audio_ok, components=audio_components,
                           config=resolved_config(audio_components, adc=False))

        ui_components = components_for(("iot_kit", "ui"))
        motion_no_feat, _ = self.harness.product("motion-ui-only",
                                                 capabilities={"compact_display": True, "motion_sensor": True})
        self.assert_rejected("capability 'motion_sensor' requires Stage A feature 'motion'",
                             product=motion_no_feat, components=ui_components,
                             config=resolved_config(ui_components, adc=False))
        motion_ok, _ = self.harness.product("motion-with-feat", features=["iot_kit", "ui", "motion"],
                                            capabilities={"compact_display": True, "motion_sensor": True})
        motion_components = components_for(("iot_kit", "ui", "motion"))
        self.assert_passes(product=motion_ok, components=motion_components,
                           config=resolved_config(motion_components, adc=False))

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

    def test_battery_is_supported_on_headless_profile_and_injects_standard_provider(self):
        components = components_for(("iot_kit",))
        path, _ = self.harness.product("battery-headless", base=PSRAM_PRODUCT, board="rymcu_bigsmart",
                                       capabilities={"battery": True})
        self.assertEqual(
            self.definitions_after_pass(product=path, components=components,
                                        config=resolved_config(components, adc=True)),
            [STANDARD_PROVIDER],
        )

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
            # A quoted '1' is a string, not the version number the generator writes.
            ("does not declare 'version=1'", metadata_text("rymcu_bigsmart", BATTERY_PERIPHERALS, version="'1'")),
            # A ';' in a value must not split into a matching list item.
            ("does not declare 'board=rymcu_bigsmart'",
             metadata_text("rymcu_bigsmart", BATTERY_PERIPHERALS).replace(
                 "board: rymcu_bigsmart", "board: other;board=rymcu_bigsmart")),
        )
        for fragment, metadata in cases:
            with self.subTest(fragment=fragment):
                self.assert_rejected(fragment, product=path, components=components, config=config,
                                     metadata=metadata)

    def test_battery_metadata_rejects_repeated_or_conflicting_fields(self):
        """YAML keeps the last of repeated keys, so any repeat could make the gate and the parser
        disagree. Each case keeps a correct value somewhere a set-membership check would accept."""
        path, _ = self.harness.product("battery-repeats", board="rymcu_bigsmart", capabilities=self.BATTERY_CAPS)
        components = components_for(("iot_kit", "ui"))
        config = resolved_config(components, adc=True)
        base = metadata_text("rymcu_bigsmart", BATTERY_PERIPHERALS)
        voltage = "  adc_battery_voltage:\n    type: adc\n    role: oneshot\n"
        self.assertIn(voltage, base)
        cases = {
            "chip after correct chip": base.replace("chip: esp32s3\n", "chip: esp32s3\nchip: esp32c3\n", 1),
            "same chip twice": base.replace("chip: esp32s3\n", "chip: esp32s3\nchip: esp32s3\n", 1),
            "board before correct board": base.replace("board: rymcu_bigsmart\n",
                                                       "board: rymcu_esp32s3_devkitc_1\nboard: rymcu_bigsmart\n", 1),
            "version twice": base.replace("version: 1\n", "version: 1\nversion: 2\n", 1),
            "peripherals section twice": base + "\nperipherals:\n  adc_battery_voltage:\n    type: gpio\n",
            "repeated voltage entry with gpio type": base.replace(
                voltage, voltage + "    io:\n      channel_id: 4\n\n  adc_battery_voltage:\n    type: gpio\n    role: io\n", 1),
            "repeated identical voltage entry": base.replace(voltage, voltage + "\n" + voltage, 1),
            "type repeated inside the entry": base.replace(voltage, voltage.replace(
                "    role: oneshot\n", "    role: oneshot\n    type: gpio\n"), 1),
            "role repeated before the matching role": base.replace(voltage, voltage.replace(
                "    role: oneshot\n", "    role: continuous\n    role: oneshot\n"), 1),
        }
        for name, metadata in cases.items():
            with self.subTest(case=name):
                self.assert_rejected("which YAML would read as its last value", product=path, components=components,
                                     config=config, metadata=metadata)
        # A quoted key spells the same key, so it repeats as well.
        self.assert_rejected("which YAML would read as its last value", product=path, components=components,
                             config=config, metadata=base.replace(
                                 "chip: esp32s3\n", "chip: esp32s3\n'chip': esp32c3\n", 1))
        # A merge key can override a field without repeating it, and invalid YAML cannot be read.
        invalid = {
            "merge key": base.replace(voltage, "  adc_battery_voltage:\n    <<: {type: gpio}\n    role: oneshot\n", 1),
            "tab indentation": base.replace(voltage, voltage.replace("    type: adc", "\ttype: adc"), 1),
            "undefined alias": base.replace(voltage, voltage.replace("type: adc", "type: *t"), 1),
            "second document": base + "...\nchip: esp32c3\n",
        }
        for name, metadata in invalid.items():
            with self.subTest(case=name):
                self.assert_rejected("Board Manager metadata", product=path, components=components, config=config,
                                     metadata=metadata)
        self.assert_passes(product=path, components=components, config=config, metadata=base)

    def test_valid_yaml_spellings_of_generated_metadata_pass(self):
        """SafeDumper quotes a key or scalar that would otherwise read as another type, and a YAML
        reader gives each spelling the same value, so the gate must accept them all."""
        path, _ = self.harness.product("battery-spellings", board="rymcu_bigsmart", capabilities=self.BATTERY_CAPS)
        components = components_for(("iot_kit", "ui"))
        config = resolved_config(components, adc=True)
        base = metadata_text("rymcu_bigsmart", BATTERY_PERIPHERALS)
        voltage = "  adc_battery_voltage:\n    type: adc\n    role: oneshot\n"
        self.assertIn(voltage + "    io:\n      channel_id: 4\n", base)
        spellings = {
            "quoted identity": base.replace("board: rymcu_bigsmart\n", "'board': 'rymcu_bigsmart'\n", 1).replace(
                "chip: esp32s3\n", '"chip": "esp32s3"\n', 1),
            "quoted peripheral keys": base.replace(voltage, "  'adc_battery_voltage':\n    'type': \"adc\"\n"
                                                   "    role: 'oneshot'\n", 1),
            "quoted other values": base.replace("      pin: 0\n", "      pin: '0'\n      label: '*'\n", 1),
            "flow mapping": base.replace(voltage + "    io:\n      channel_id: 4\n",
                                         "  adc_battery_voltage: {type: adc, role: oneshot, io: {channel_id: 4}}\n", 1),
            "comment": base.replace("chip: esp32s3\n", "chip: esp32s3 # generated\n", 1),
            "CRLF line ends": base.replace("\n", "\r\n"),
        }
        for name, metadata in spellings.items():
            with self.subTest(case=name):
                self.assert_passes(product=path, components=components, config=config, metadata=metadata)
        # A value spelled differently is still a different value.
        self.assert_rejected("does not declare 'chip=esp32s3'", product=path, components=components,
                             config=config, metadata=base.replace("chip: esp32s3\n", "chip: 'esp32c3'\n", 1))
        self.assert_rejected("metadata lacks 'adc_battery_voltage.role=oneshot'", product=path,
                             components=components, config=config,
                             metadata=base.replace(voltage + "    io:\n      channel_id: 4\n",
                                                   "  'adc_battery_voltage': {type: adc, role: io}\n", 1))

    def test_generated_metadata_with_repeated_fields_is_rejected(self):
        generators = load_generators()
        if generators is None:
            self.skipTest("PyYAML is required to run Board Manager's metadata generator")
        import yaml
        path, _ = self.harness.product("generated-repeats", board="rymcu_bigsmart", capabilities=self.BATTERY_CAPS)
        components = components_for(("iot_kit", "ui"))
        config = resolved_config(components, adc=True)
        real = generate_board_metadata("rymcu_bigsmart")
        self.assert_passes(product=path, components=components, config=config, metadata=real)
        voltage = "  adc_battery_voltage:\n    type: adc\n    role: oneshot\n"
        self.assertIn(voltage, real)
        chip_after = real.replace("chip: esp32s3\n", "chip: esp32s3\nchip: esp32c3\n", 1)
        self.assertEqual(yaml.safe_load(chip_after)["chip"], "esp32c3")
        # A later entry of the same name supplies only name/type fragments of a different peripheral.
        conflicting = real.replace(voltage, voltage + "\n  adc_battery_voltage:\n    type: gpio\n    role: io\n", 1)
        self.assertEqual(yaml.safe_load(conflicting)["peripherals"]["adc_battery_voltage"]["type"], "gpio")
        for name, metadata in (("chip after correct chip", chip_after), ("conflicting voltage entry", conflicting)):
            with self.subTest(case=name):
                self.assert_rejected("which YAML would read as its last value", product=path,
                                     components=components, config=config, metadata=metadata)

    def test_battery_metadata_needs_a_structured_reader(self):
        """The build's PYTHON without PyYAML or ruamel.yaml cannot read the metadata, so the claim
        fails instead of falling back to a weaker reader."""
        path, _ = self.harness.product("battery-no-reader", board="rymcu_bigsmart", capabilities=self.BATTERY_CAPS)
        components = components_for(("iot_kit", "ui"))
        bare = self.harness.work / "bare-python"
        subprocess.run([sys.executable, "-m", "venv", "--without-pip", str(bare)], check=True,
                       capture_output=True, timeout=120)
        python = next(p for p in (bare / "Scripts" / "python.exe", bare / "bin" / "python") if p.exists())
        definitions = {"FAKE_PYTHON": python.as_posix()}
        self.assert_rejected("neither PyYAML nor ruamel.yaml is importable", product=path, components=components,
                             config=resolved_config(components, adc=True), extra=definitions)
        self.assert_rejected("needs the build PYTHON to read the Board Manager metadata", product=path,
                             components=components, config=resolved_config(components, adc=True),
                             extra={"FAKE_PYTHON": ""})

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

    def test_declarative_battery_validates_confined_amendments_and_rejects_escapes(self):
        """A product without amend_dir needs explicit 'none' records; a product with amend_dir must
        have a confined amendment tree (no symlinks or escaping apply items) matching both records."""
        components = components_for(("iot_kit", "ui"))
        config = resolved_config(components, adc=True)
        metadata = metadata_text("rymcu_bigsmart", BATTERY_PERIPHERALS)
        plain, _ = self.harness.product("battery-no-amend", board="rymcu_bigsmart", capabilities=self.BATTERY_CAPS)
        self.assert_passes(product=plain, components=components, config=config, metadata=metadata,
                           amend_stamp="none", amend_hash="none")
        # The generation used an amendment, or its 'none' proof is missing or blank.
        for cache_hash in ("abc123", None, ""):
            with self.subTest(amend_hash=cache_hash):
                self.assert_rejected(f"RODAKOS_AMEND_HASH is '{cache_hash or ''}', not 'none'", product=plain,
                                     components=components, config=config, metadata=metadata,
                                     amend_stamp="none", amend_hash=cache_hash)
        for stamp in ("abc123", None, ""):
            with self.subTest(amend_stamp=stamp):
                self.assert_rejected(f"generated with amendment '{stamp or ''}', expected 'none'", product=plain,
                                     components=components, config=config, metadata=metadata,
                                     amend_stamp=stamp, amend_hash="none")
        # Blank or non-string amend_dir values are rejected.
        for bad_amend in ("", " ", None, 7):
            with self.subTest(amend_dir=bad_amend):
                amended, _ = self.harness.product("battery-bad-amend", board="rymcu_bigsmart",
                                                  capabilities=self.BATTERY_CAPS, amend_dir=bad_amend)
                self.assert_rejected("capability 'battery' requires a", product=amended, components=components,
                                     config=config, metadata=metadata, amend_stamp="none", amend_hash="none")
        # Missing amend_dir / board_amend.yaml is rejected.
        missing_amend, _ = self.harness.product("battery-missing-amend", board="rymcu_bigsmart",
                                                capabilities=self.BATTERY_CAPS, amend_dir="products/no_such_amend")
        self.assert_rejected("is missing board_amend.yaml", product=missing_amend, components=components,
                             config=config, metadata=metadata, amend_stamp="none", amend_hash="none")
        # A confined amend_dir passes when both records match its directory hash, and fails on mismatch.
        work = Path(tempfile.mkdtemp(prefix="confined-amend-", dir=self.harness.work))
        confined = make_amend(work, "confined", "adc_battery_voltage")
        confined_hash = compute_amend_hash(confined)
        confined_prod, _ = self.harness.product("battery-confined-amend", board="rymcu_bigsmart",
                                                capabilities=self.BATTERY_CAPS, amend_dir=confined.as_posix())
        self.assertEqual(
            self.definitions_after_pass(product=confined_prod, components=components, config=config,
                                        metadata=metadata, amend_stamp=confined_hash, amend_hash=confined_hash),
            [STANDARD_PROVIDER],
        )
        self.assert_rejected(f"RODAKOS_AMEND_HASH is 'none', expected '{confined_hash}'",
                             product=confined_prod, components=components, config=config,
                             metadata=metadata, amend_stamp=confined_hash, amend_hash="none")
        self.assert_rejected(f"generated with amendment 'none', expected '{confined_hash}'",
                             product=confined_prod, components=components, config=config,
                             metadata=metadata, amend_stamp="none", amend_hash=confined_hash)
        # Escaping apply items in board_amend.yaml are rejected even when hashes match.
        (work / "outside.yaml").write_text("peripherals: []\n", encoding="utf-8")
        escaped = make_amend(work, "escaped", "adc_battery_voltage")
        with (escaped / "board_amend.yaml").open("a", encoding="utf-8", newline="\n") as out:
            out.write("  - ../outside.yaml\n")
        escaped_hash = compute_amend_hash(escaped)
        escaped_prod, _ = self.harness.product("battery-escaped-amend", board="rymcu_bigsmart",
                                               capabilities=self.BATTERY_CAPS, amend_dir=escaped.as_posix())
        self.assert_rejected("escapes amend_dir", product=escaped_prod, components=components,
                             config=config, metadata=metadata, amend_stamp=escaped_hash, amend_hash=escaped_hash)
        if hasattr(os, "symlink"):
            symlink_amend = make_amend(work, "symlink-amend", "adc_battery_voltage")
            try:
                os.symlink(work / "outside.yaml", symlink_amend / "linked.yaml")
            except OSError:
                pass
            else:
                sym_hash = compute_amend_hash(symlink_amend)
                sym_prod, _ = self.harness.product("battery-symlink-amend", board="rymcu_bigsmart",
                                                   capabilities=self.BATTERY_CAPS, amend_dir=symlink_amend.as_posix())
                self.assert_rejected("contains symbolic link", product=sym_prod, components=components,
                                     config=config, metadata=metadata, amend_stamp=sym_hash, amend_hash=sym_hash)
        # The shipped BigSmart recipe has no manifest; its two records only have to agree.
        full = components_for(BIGSMART_FULL)
        self.assert_passes(board="rymcu_bigsmart", components=full, config=resolved_config(full, adc=True),
                           amend_stamp="none", amend_hash=None)
        self.assert_rejected("generated with amendment 'abc123', expected 'none'", board="rymcu_bigsmart",
                             components=full, config=resolved_config(full, adc=True), amend_stamp="abc123",
                             amend_hash="none")

    # ---- battery: the Standard runtime provider follows only a validated claim ---------------

    def definitions_after_pass(self, harness=None, **kwargs):
        code, output = (harness or self.harness).run(**kwargs)
        self.assertEqual(code, 0, output)
        self.assertIn(PASS_MARKER, output)
        return main_definitions(output)

    def test_validated_battery_claim_defines_the_standard_provider_on_main_only(self):
        components = components_for(("iot_kit", "ui"))
        config = resolved_config(components, adc=True)
        path, _ = self.harness.product("standard-provider", board="rymcu_bigsmart", capabilities=self.BATTERY_CAPS)
        for name, metadata in (("voltage and charge", metadata_text("rymcu_bigsmart", BATTERY_PERIPHERALS)),
                               ("voltage only", metadata_text("rymcu_bigsmart", BATTERY_PERIPHERALS[1:]))):
            with self.subTest(metadata=name):
                self.assertEqual(self.definitions_after_pass(product=path, components=components, config=config,
                                                             metadata=metadata), [STANDARD_PROVIDER])

    def test_recipes_without_a_validated_claim_define_no_standard_provider(self):
        env_components = components_for(("iot_kit", "ui"))
        psram_components = components_for(("iot_kit",))
        adc_on = resolved_config(env_components, adc=True)
        self.assertEqual(adc_on["CONFIG_RODAKOS_BATTERY_ADC"], "y")
        unclaimed, _ = self.harness.product("adc-on-unclaimed", board="rymcu_bigsmart", capabilities={
            **self.BATTERY_CAPS, "battery": False})
        default_off, _ = self.harness.product("adc-on-default", board="rymcu_bigsmart")
        full = components_for(BIGSMART_FULL)
        cases = {
            "env_display_node": dict(product=self.env_json, components=env_components,
                                     config=resolved_config(env_components, adc=False, CONFIG_RODAKOS_UI_CJK_FONT="")),
            "esp32s3_devkitc_psram_node": dict(product=self.psram_json, components=psram_components,
                                               config=resolved_config(psram_components, adc=False)),
            # Board Manager ADC and the leaf resolve on and the battery peripherals exist, yet
            # nothing claims battery: generic ADC is not a claim.
            "explicit battery=false with ADC and leaf on": dict(
                product=unclaimed, components=env_components, config=adc_on,
                metadata=metadata_text("rymcu_bigsmart", BATTERY_PERIPHERALS)),
            "default battery with ADC and leaf on": dict(
                product=default_off, components=env_components, config=adc_on,
                metadata=metadata_text("rymcu_bigsmart", BATTERY_PERIPHERALS)),
            # BigSmart claims battery without a manifest; main.cc injects its own monitor.
            "BigSmart board recipe": dict(board="rymcu_bigsmart", components=full,
                                          config=resolved_config(full, adc=True)),
        }
        for board in HEADLESS_BOARDS:
            cases[board] = dict(board=board, components=psram_components,
                                config=resolved_config(psram_components, adc=False))
        for name, kwargs in cases.items():
            with self.subTest(recipe=name):
                self.assertEqual(self.definitions_after_pass(**kwargs), [])

    def test_rejected_battery_claims_define_no_standard_provider(self):
        components = components_for(("iot_kit", "ui"))
        config = resolved_config(components, adc=True)
        metadata = metadata_text("rymcu_bigsmart", BATTERY_PERIPHERALS)
        claimed, _ = self.harness.product("rejected-claim", board="rymcu_bigsmart", capabilities=self.BATTERY_CAPS)
        amended, _ = self.harness.product("rejected-amend", board="rymcu_bigsmart", capabilities=self.BATTERY_CAPS,
                                          amend_dir="products/env_display_node/amend")
        missing_amend, _ = self.harness.product("rejected-missing-amend", base=PSRAM_PRODUCT, board="rymcu_bigsmart",
                                                capabilities={"battery": True}, amend_dir="products/no_amend")
        kit = components_for(("iot_kit",))
        cases = {
            "leaf off": dict(product=claimed, components=components, metadata=metadata,
                             config=resolved_config(components, adc=True, CONFIG_RODAKOS_BATTERY_ADC="")),
            "generic ADC only": dict(product=claimed, components=components, config=config,
                                     metadata=metadata_text("rymcu_esp32s3_devkitc_1", GENERIC_ADC)),
            "missing metadata": dict(product=claimed, components=components, config=config, metadata=None),
            "wrong board identity": dict(product=claimed, components=components, config=config,
                                         metadata=metadata_text("rymcu_esp32s3_devkitc_1", BATTERY_PERIPHERALS)),
            "continuous voltage ADC": dict(product=claimed, components=components, config=config,
                                           metadata=metadata_text("rymcu_bigsmart",
                                                                  (("adc_battery_voltage", "adc", "continuous"),))),
            "amendment hash none": dict(product=amended, components=components, config=config, metadata=metadata),
            "amend hash": dict(product=claimed, components=components, config=config, metadata=metadata,
                               amend_hash="abc123"),
            "missing amend dir": dict(product=missing_amend, components=kit, config=resolved_config(kit, adc=True)),
        }
        for name, kwargs in cases.items():
            with self.subTest(case=name):
                code, output = self.harness.run(**kwargs)
                self.assertNotEqual(code, 0, output)
                self.assertNotIn(PASS_MARKER, output)
                self.assertEqual(main_definitions(output), [])

    def test_amended_products_without_battery_keep_their_amendment(self):
        """Env's normal amendment stays valid: the support limit applies to a battery claim only."""
        env_components = components_for(("iot_kit", "ui"))
        env_config = resolved_config(env_components, adc=False, CONFIG_RODAKOS_UI_CJK_FONT="")
        for stamp in ("none", "0123abcd", None):
            with self.subTest(amend_record=stamp):
                self.assert_passes(product=self.env_json, components=env_components, config=env_config,
                                   amend_stamp=stamp, amend_hash=stamp)
        # The same amendment with an ADC board and resolved leaf, but no battery claim.
        path, _ = self.harness.product("amended-adc-no-battery", board="rymcu_bigsmart",
                                       amend_dir="products/env_display_node/amend")
        self.assert_passes(product=path, components=env_components, config=resolved_config(env_components, adc=True),
                           amend_stamp="0123abcd", amend_hash="0123abcd")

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
        # The Env amendment plus a generic oneshot ADC, generated through the same amend plan, passes
        # confined-amendment hashing and is rejected because metadata lacks adc_battery_voltage.
        work = Path(tempfile.mkdtemp(prefix="generic-adc-", dir=self.harness.work))
        amend = make_amend(work, "amend", "adc_light_sensor")
        generic = generate_board_metadata("rymcu_esp32s3_devkitc_1", amend)
        generic_hash = compute_amend_hash(amend)
        self.assertIn("  adc_light_sensor:\n    type: adc\n    role: oneshot\n", generic)
        self.assertNotIn("adc_battery_voltage", generic)
        hybrid, _ = self.harness.product("generated-generic-adc", capabilities=self.BATTERY_CAPS,
                                         amend_dir=amend.as_posix())
        self.assert_rejected("needs Board Manager peripheral 'adc_battery_voltage'", product=hybrid,
                             components=components, config=config, metadata=generic,
                             amend_stamp=generic_hash, amend_hash=generic_hash)
        # A confined amendment that adds adc_battery_voltage is accepted when its records match.
        battery_amend = make_amend(work, "battery-amend", "adc_battery_voltage")
        amended = generate_board_metadata("rymcu_esp32s3_devkitc_1", battery_amend)
        battery_amend_hash = compute_amend_hash(battery_amend)
        self.assertIn("  adc_battery_voltage:\n    type: adc\n    role: oneshot\n", amended)
        amended_product, _ = self.harness.product("generated-battery-amend", capabilities=self.BATTERY_CAPS,
                                                  amend_dir=battery_amend.as_posix())
        self.assertEqual(
            self.definitions_after_pass(product=amended_product, components=components, config=config,
                                        metadata=amended, amend_stamp=battery_amend_hash,
                                        amend_hash=battery_amend_hash),
            [STANDARD_PROVIDER],
        )
        self.assert_rejected(f"RODAKOS_AMEND_HASH is '0123abcd', expected '{battery_amend_hash}'",
                             product=amended_product, components=components, config=config, metadata=amended,
                             amend_stamp="0123abcd", amend_hash="0123abcd")
        # Generated with that amendment while the manifest declares none: the records give it away.
        undeclared, _ = self.harness.product("generated-undeclared-amend", capabilities=self.BATTERY_CAPS)
        self.assert_rejected("RODAKOS_AMEND_HASH is '0123abcd', not 'none'", product=undeclared,
                             components=components, config=config, metadata=amended,
                             amend_stamp="0123abcd", amend_hash="0123abcd")
        self.assert_rejected("generated with amendment '0123abcd', expected 'none'", product=undeclared,
                             components=components, config=config, metadata=amended,
                             amend_stamp="0123abcd", amend_hash="none")
        # Every real generated metadata passes the reader: each board without an amendment reaches
        # the peripheral check, not a structure error.
        for board in BOARD_CHIPS:
            with self.subTest(board=board):
                real_metadata = generate_board_metadata(board)
                product, _ = self.harness.product(f"generated-{board}", board=board,
                                                  capabilities=self.BATTERY_CAPS)
                if board == "rymcu_bigsmart":
                    self.assert_passes(product=product, components=components, config=config,
                                       metadata=real_metadata)
                else:
                    self.assert_rejected("needs Board Manager peripheral 'adc_battery_voltage'",
                                         product=product, components=components, config=config,
                                         metadata=real_metadata)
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

    def test_disabled_modules_from_extra_component_dirs_are_rejected(self):
        """A ui-only product that injects each optional module through extra_component_dirs, as the
        real compose generator accepts."""
        caps = {"status_led": False, "temp_humidity_sensor": False, "board_buttons": True,
                "compact_display": True, "battery": False}
        cases = (("rodakos_apps", "disabled feature 'apps'"),
                 ("rodakos_audio", "disabled feature 'audio|voice'"),
                 ("rodakos_storage", "disabled feature 'storage|usb_msc'"),
                 ("rodakos_iot_kit", "disabled feature 'iot_kit'"))
        ui_only = components_for(("ui",))
        for module, owner in cases:
            with self.subTest(module=module):
                path, _ = self.harness.product(f"ui-extra-{module}", features=["ui"], capabilities=caps,
                                               extra_component_dirs=[(ROOT / "rodakos_modules" / module).as_posix()])
                components = components_for(("ui",), add=(module,))
                self.assert_rejected(f"{owner} still pulled component '{module}' into BUILD_COMPONENTS",
                                     product=path, components=components, config=resolved_config(components, adc=False))
                self.assert_passes(product=path, components=ui_only, config=resolved_config(ui_only, adc=False))
        # The same modules leaking into a board recipe without their consumers.
        for features, module, owner in ((("storage", "audio"), "rodakos_apps", "'apps'"),
                                        (("jpeg_alloc", "ui"), "rodakos_audio", "'audio|voice'"),
                                        (("jpeg_alloc", "camera"), "rodakos_audio", "'audio|voice'"),
                                        (("jpeg_alloc", "ui"), "rodakos_storage", "'storage|usb_msc'")):
            with self.subTest(features=features, module=module):
                components = components_for(features, add=(module,))
                self.assert_rejected(f"disabled feature {owner} still pulled component '{module}'",
                                     board="rymcu_bigsmart", features=features, components=components,
                                     config=resolved_config(components, adc=True))

    def test_legal_transitive_components_pass(self):
        # The root Stage A gate now rejects voice, camera and usb_msc without their prerequisite
        # features, so these sets name them explicitly; the shared modules are still not forbidden.
        for features, extra in ((("audio", "voice"), ("rodakos_audio",)),
                                (("jpeg_alloc", "camera"), ()),
                                (("storage", "usb_msc"), ("rodakos_storage",)), (("audio",), ()), (("storage",), ()),
                                (("ui", "apps"), ()), (("storage", "ui", "apps", "audio"), ())):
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

    def test_ssd1306_leaf_is_owned_and_required_by_iot_kit(self):
        components = components_for(("iot_kit",))
        self.assert_rejected("is built but 'CONFIG_RODAKOS_IOT_DRIVER_SSD1306' is not in the resolved sdkconfig",
                             product=self.psram_json, components=components,
                             config=resolved_config(components, adc=False,
                                                    CONFIG_RODAKOS_IOT_DRIVER_SSD1306=None))
        storage = components_for(("storage",))
        self.assert_rejected("'CONFIG_RODAKOS_IOT_DRIVER_SSD1306' is resolved but its component 'rodakos_iot_kit'",
                             board="rymcu_bigsmart", features=("storage",), components=storage,
                             config=resolved_config(storage, adc=True, CONFIG_RODAKOS_IOT_DRIVER_SSD1306=""))
        # Present but disabled is a resolved leaf, not a missing one; no capability claims it.
        self.assert_passes(product=self.psram_json, components=components,
                           config=resolved_config(components, adc=False,
                                                  CONFIG_RODAKOS_IOT_DRIVER_SSD1306=""))
        env_components = components_for(("iot_kit", "ui"))
        self.assert_passes(product=self.env_json, components=env_components,
                           config=resolved_config(env_components, adc=False, CONFIG_RODAKOS_UI_CJK_FONT="",
                                                  CONFIG_RODAKOS_IOT_DRIVER_SSD1306="",
                                                  CONFIG_RODAKOS_IOT_DRIVER_RELAY=""))

    def test_font_leaves_are_owned_and_required_by_ui(self):
        env_components = components_for(("iot_kit", "ui"))
        iot = components_for(("iot_kit",))
        for symbol in ("CONFIG_RODAKOS_UI_LUNAR_FONT", "CONFIG_RODAKOS_UI_BOOT_LOGO_FONT",
                       "CONFIG_RODAKOS_UI_ICON_FONT", "CONFIG_RODAKOS_UI_LARGE_ICON_FONT"):
            with self.subTest(symbol=symbol):
                self.assert_rejected(f"component 'rodakos_ui' is built but '{symbol}' is not in the resolved sdkconfig",
                                     product=self.env_json, components=env_components,
                                     config=resolved_config(env_components, adc=False, CONFIG_RODAKOS_UI_CJK_FONT="",
                                                            **{symbol: None}))
                self.assert_rejected(f"'{symbol}' is resolved but its component 'rodakos_ui' is not in BUILD_COMPONENTS",
                                     board="rymcu_esp32s3_devkitc_1", components=iot,
                                     config=resolved_config(iot, adc=False, **{symbol: ""}))
        # Env resolves every font leaf off and still builds rodakos_ui.
        self.assert_passes(product=self.env_json, components=env_components,
                           config=resolved_config(env_components, adc=False, CONFIG_RODAKOS_UI_CJK_FONT="",
                                                  CONFIG_RODAKOS_UI_LUNAR_FONT="",
                                                  CONFIG_RODAKOS_UI_BOOT_LOGO_FONT="",
                                                  CONFIG_RODAKOS_UI_ICON_FONT="",
                                                  CONFIG_RODAKOS_UI_LARGE_ICON_FONT="",
                                                  CONFIG_RODAKOS_IOT_DRIVER_SSD1306="",
                                                  CONFIG_RODAKOS_IOT_DRIVER_RELAY="",
                                                  CONFIG_RODAKOS_IOT_ACTUATOR_HUB=""))

    def test_media_and_storage_leaves_are_owned_by_their_modules(self):
        full = components_for(BIGSMART_FULL)
        iot = components_for(("iot_kit",))
        owned = (
            ("rodakos_storage", "CONFIG_RODAKOS_STORAGE_OTA_SD_RECOVERY"),
            ("rodakos_storage", "CONFIG_RODAKOS_STORAGE_WEB_FILES"),
            ("rodakos_audio", "CONFIG_RODAKOS_AUDIO_MUSIC_PLAYER"),
            ("rodakos_audio", "CONFIG_RODAKOS_AUDIO_RECORDER"),
            ("rodakos_camera", "CONFIG_RODAKOS_CAMERA_SETUP_QR"),
            ("rodakos_camera", "CONFIG_RODAKOS_CAMERA_CALIBRATION"),
            ("rodakos_voice", "CONFIG_RODAKOS_VOICE_LOCAL_WAKE"),
            ("rodakos_voice", "CONFIG_RODAKOS_VOICE_DIAGNOSTICS"),
            ("rodakos_voice", "CONFIG_RODAKOS_VOICE_DUAL_MIC_DUCK"),
        )
        for owner, symbol in owned:
            with self.subTest(owner=owner, symbol=symbol):
                self.assert_rejected(f"component '{owner}' is built but '{symbol}' is not in the resolved sdkconfig",
                                     board="rymcu_bigsmart", components=full,
                                     config=resolved_config(full, adc=True, **{symbol: None}))
                self.assert_rejected(f"'{symbol}' is resolved but its component '{owner}' is not in BUILD_COMPONENTS",
                                     board="rymcu_esp32s3_devkitc_1", components=iot,
                                     config=resolved_config(iot, adc=False, **{symbol: ""}))
                self.assert_passes(board="rymcu_bigsmart", components=full,
                                   config=resolved_config(full, adc=True, **{symbol: ""}))

    def test_cloud_channel_leaves_are_owned_and_required_by_cloud(self):
        channels = ("CONFIG_RODAKOS_CLOUD_LAN_ONBOARDING", "CONFIG_RODAKOS_CLOUD_SERIAL_PROVISIONING")
        full = components_for(BIGSMART_FULL)
        iot = components_for(("iot_kit",))
        for symbol in channels:
            with self.subTest(symbol=symbol):
                self.assert_rejected(f"component 'rodakos_cloud' is built but '{symbol}' is not in the resolved "
                                     "sdkconfig", board="rymcu_bigsmart", components=full,
                                     config=resolved_config(full, adc=True, **{symbol: None}))
                self.assert_rejected(f"component 'rodakos_cloud' is built but '{symbol}' is not in the resolved "
                                     "sdkconfig", product=self.psram_json, components=iot,
                                     config=resolved_config(iot, adc=False, **{symbol: None}))
        # Both channels are independent; every on/off combination is a resolved leaf, not a missing one.
        for lan, serial in (("y", "y"), ("y", ""), ("", "y"), ("", "")):
            overrides = dict(zip(channels, (lan, serial)))
            with self.subTest(lan=lan, serial=serial):
                self.assert_passes(board="rymcu_bigsmart", components=full,
                                   config=resolved_config(full, adc=True, **overrides))
                for board in HEADLESS_BOARDS:
                    headless = components_for(("iot_kit",))
                    self.assert_passes(board=board, components=headless,
                                       config=resolved_config(headless, adc=False, **overrides))
                self.assert_passes(product=self.psram_json, components=iot,
                                   config=resolved_config(iot, adc=False, **overrides))

    def test_wake_leaves_are_owned_and_required_by_voice(self):
        full = components_for(BIGSMART_FULL)
        no_voice = components_for(("storage", "audio"))
        for symbol in ("CONFIG_RODAKOS_WAKE_AEC", "CONFIG_RODAKOS_WAKE_AGC", "CONFIG_RODAKOS_WAKE_CHIME"):
            with self.subTest(symbol=symbol):
                self.assert_rejected(f"component 'rodakos_voice' is built but '{symbol}' is not in the resolved "
                                     "sdkconfig", board="rymcu_bigsmart", components=full,
                                     config=resolved_config(full, adc=True, **{symbol: None}))
                self.assert_rejected(f"'{symbol}' is resolved but its component 'rodakos_voice'",
                                     board="rymcu_bigsmart", features=("storage", "audio"), components=no_voice,
                                     config=resolved_config(no_voice, adc=True, **{symbol: ""}))
        # Resolved off is a resolved leaf, not a missing one.
        self.assert_passes(board="rymcu_bigsmart", components=full,
                           config=resolved_config(full, adc=True, CONFIG_RODAKOS_WAKE_AEC="",
                                                  CONFIG_RODAKOS_WAKE_AGC="", CONFIG_RODAKOS_WAKE_CHIME=""))

    def test_app_leaves_are_owned_and_required_by_apps(self):
        full = components_for(BIGSMART_FULL)
        mid = components_for(("ui", "apps"))
        env_components = components_for(("iot_kit", "ui"))
        for symbol in APP_LEAVES:
            with self.subTest(symbol=symbol):
                # A built rodakos_apps that did not resolve one leaf must not read it as disabled.
                self.assert_rejected(f"component 'rodakos_apps' is built but '{symbol}' is not in the resolved "
                                     "sdkconfig", board="rymcu_bigsmart", components=full,
                                     config=resolved_config(full, adc=True, **{symbol: None}))
                self.assert_rejected(f"component 'rodakos_apps' is built but '{symbol}' is not in the resolved "
                                     "sdkconfig", board="rymcu_bigsmart", features=("ui", "apps"), components=mid,
                                     config=resolved_config(mid, adc=True, **{symbol: None}))
                # An orphan leaf is stale whether it resolved on or off.
                for value in ("y", ""):
                    self.assert_rejected(f"'{symbol}' is resolved but its component 'rodakos_apps' is not in "
                                         "BUILD_COMPONENTS", product=self.env_json, components=env_components,
                                         config=resolved_config(env_components, adc=False,
                                                                CONFIG_RODAKOS_UI_CJK_FONT="", **{symbol: value}))
                # Each leaf resolved off alone is a deliberate trim, on the full and the mid recipe.
                self.assert_passes(board="rymcu_bigsmart", components=full,
                                   config=resolved_config(full, adc=True, **{symbol: ""}))
                self.assert_passes(board="rymcu_bigsmart", features=("ui", "apps"), components=mid,
                                   config=resolved_config(mid, adc=True, **{symbol: ""}))
        all_off = {symbol: "" for symbol in APP_LEAVES}
        self.assert_passes(board="rymcu_bigsmart", components=full,
                           config=resolved_config(full, adc=True, **all_off))
        self.assert_passes(board="rymcu_bigsmart", features=("ui", "apps"), components=mid,
                           config=resolved_config(mid, adc=True, **all_off))
        # A missing leaf still fails when every other leaf resolved off.
        self.assert_rejected("component 'rodakos_apps' is built but 'CONFIG_RODAKOS_APP_WOL' is not in the resolved "
                             "sdkconfig", board="rymcu_bigsmart", features=("ui", "apps"), components=mid,
                             config=resolved_config(mid, adc=True, **{**all_off, "CONFIG_RODAKOS_APP_WOL": None}))
        # A similarly named symbol outside the six still has no owner.
        self.assert_rejected("Resolved 'CONFIG_RODAKOS_APPS_FUTURE' has no Stage B Kconfig owner rule",
                             board="rymcu_bigsmart", components=full,
                             config=resolved_config(full, adc=True, CONFIG_RODAKOS_APPS_FUTURE="y"))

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

    def test_cloud_channel_symbols_need_their_owner_rule(self):
        rule = ('    "CONFIG_RODAKOS_CLOUD_:rodakos_cloud:CONFIG_RODAKOS_CLOUD_LAN_ONBOARDING|'
                'CONFIG_RODAKOS_CLOUD_SERIAL_PROVISIONING"\n')
        components = components_for(("iot_kit",))
        with tempfile.TemporaryDirectory(prefix="rodak-pp-cloud-owner-") as work:
            harness = self.mutated_harness(work, rule, "")
            code, output = harness.run(board="rymcu_esp32s3_devkitc_1", components=components,
                                       config=resolved_config(components, adc=False))
            self.assertNotEqual(code, 0, output)
            self.assertIn("Resolved 'CONFIG_RODAKOS_CLOUD_LAN_ONBOARDING' has no Stage B Kconfig owner rule",
                          flat(output))
        # Without the required-symbol list, a cloud build missing a channel would read as disabled.
        with tempfile.TemporaryDirectory(prefix="rodak-pp-cloud-required-") as work:
            harness = self.mutated_harness(work, rule, '    "CONFIG_RODAKOS_CLOUD_:rodakos_cloud:"\n')
            code, output = harness.run(board="rymcu_esp32s3_devkitc_1", components=components,
                                       config=resolved_config(components, adc=False,
                                                              CONFIG_RODAKOS_CLOUD_SERIAL_PROVISIONING=None))
            self.assertEqual(code, 0, output)

    def test_app_symbols_need_their_owner_rule(self):
        rule = ('    "CONFIG_RODAKOS_APP_:rodakos_apps:' + "|".join(APP_LEAVES) + '"\n')
        mid = components_for(("ui", "apps"))
        with tempfile.TemporaryDirectory(prefix="rodak-pp-app-owner-") as work:
            harness = self.mutated_harness(work, rule, "")
            code, output = harness.run(board="rymcu_bigsmart", features=("ui", "apps"), components=mid,
                                       config=resolved_config(mid, adc=True))
            self.assertNotEqual(code, 0, output)
            self.assertIn("Resolved 'CONFIG_RODAKOS_APP_ASSISTANT' has no Stage B Kconfig owner rule", flat(output))
        # Without the required-symbol list, an apps build missing a leaf would read as disabled.
        with tempfile.TemporaryDirectory(prefix="rodak-pp-app-required-") as work:
            harness = self.mutated_harness(work, rule, '    "CONFIG_RODAKOS_APP_:rodakos_apps:"\n')
            code, output = harness.run(board="rymcu_bigsmart", features=("ui", "apps"), components=mid,
                                       config=resolved_config(mid, adc=True, CONFIG_RODAKOS_APP_SMART=None))
            self.assertEqual(code, 0, output)

    def provider_definitions(self, harness, **kwargs):
        code, output = harness.run(**kwargs)
        self.assertEqual(code, 0, output)
        self.assertIn(PASS_MARKER, output)
        return main_definitions(output)

    def test_standard_provider_checks_catch_a_misplaced_definition(self):
        """Mutated gates that define the provider for the board recipe, or before the checks, are
        caught by the absence assertions above."""
        anchor = '    if(NOT rodak_selected_product_json STREQUAL "")\n        idf_component_get_property(_rodak_main_lib'
        early = 'if("battery" IN_LIST rodak_claimed_capabilities)\n    if(NOT "gen_bmgr_codes"'
        full = components_for(BIGSMART_FULL)
        env_components = components_for(("iot_kit", "ui"))
        with tempfile.TemporaryDirectory(prefix="rodak-pp-provider-") as work:
            harness = self.mutated_harness(work, anchor, anchor.replace(
                'if(NOT rodak_selected_product_json STREQUAL "")', "if(TRUE)"))
            self.assertEqual(self.provider_definitions(harness, board="rymcu_bigsmart", components=full,
                                                       config=resolved_config(full, adc=True)),
                             [STANDARD_PROVIDER])
        with tempfile.TemporaryDirectory(prefix="rodak-pp-provider-early-") as work:
            harness = self.mutated_harness(work, early, early.replace(
                'if("battery" IN_LIST rodak_claimed_capabilities)\n',
                'idf_component_get_property(_rodak_main_lib main COMPONENT_LIB)\n'
                'target_compile_definitions(${_rodak_main_lib} PRIVATE RODAK_STANDARD_BATTERY_PROVIDER=1)\n'
                'if("battery" IN_LIST rodak_claimed_capabilities)\n', 1))
            path, _ = harness.product("early-provider", board="rymcu_bigsmart", capabilities={
                **PostProjectGateTests.BATTERY_CAPS, "battery": False})
            self.assertEqual(self.provider_definitions(harness, product=path, components=env_components,
                                                       config=resolved_config(env_components, adc=True)),
                             [STANDARD_PROVIDER])
            # A claim the battery block then rejects still leaves the early definition behind.
            claimed, _ = harness.product("early-provider-no-metadata", board="rymcu_bigsmart",
                                         capabilities=PostProjectGateTests.BATTERY_CAPS)
            code, output = harness.run(product=claimed, components=env_components,
                                       config=resolved_config(env_components, adc=True), metadata=None)
            self.assertNotEqual(code, 0, output)
            self.assertEqual(main_definitions(output), [STANDARD_PROVIDER])

    def mutated_harness(self, work, before, after, *more):
        text = (ROOT / "CMakeLists.txt").read_text(encoding="utf-8")
        pairs = [(before, after), *zip(more[::2], more[1::2])]
        for old, new in pairs:
            self.assertEqual(text.count(old), 1, old)
            text = text.replace(old, new, 1)
        mutated = Path(work) / "CMakeLists.txt"
        mutated.write_text(text, encoding="utf-8")
        return Harness(Path(work) / "h", mutated)

    def test_gate_without_amend_dir_check_accepts_an_amended_battery_product(self):
        # Without the manifest check, records that claim 'none' would stand in for the amendment.
        with tempfile.TemporaryDirectory(prefix="rodak-pp-amend-") as work:
            harness = self.mutated_harness(work, "        if(NOT _rodak_pj_amend_err)\n", "        if(FALSE)\n")
            amend = make_amend(work, "battery-amend", "adc_battery_voltage")
            path, _ = harness.product("mutated-amend", board="rymcu_bigsmart", amend_dir=amend.as_posix(),
                                      capabilities={"battery": True, "compact_display": True})
            components = components_for(("iot_kit", "ui"))
            code, output = harness.run(product=path, components=components,
                                       config=resolved_config(components, adc=True),
                                       metadata=metadata_text("rymcu_bigsmart", BATTERY_PERIPHERALS))
            self.assertEqual(code, 0, output)

    def test_gate_without_repeat_check_accepts_a_repeated_chip(self):
        with tempfile.TemporaryDirectory(prefix="rodak-pp-repeat-") as work:
            # Off in both backends, so the control holds whichever one this interpreter selects.
            harness = self.mutated_harness(work, "            if key in seen:\n", "            if False:\n",
                                           "    parser.allow_duplicate_keys = False\n",
                                           "    parser.allow_duplicate_keys = True\n")
            components = components_for(BIGSMART_FULL)
            # The same value twice: whichever repeat a backend keeps, only the repeat check refuses it.
            metadata = metadata_text("rymcu_bigsmart", BATTERY_PERIPHERALS).replace(
                "chip: esp32s3\n", "chip: esp32s3\nchip: esp32s3\n", 1)
            code, output = harness.run(board="rymcu_bigsmart", components=components,
                                       config=resolved_config(components, adc=True), metadata=metadata)
            self.assertEqual(code, 0, output)

    def test_single_feature_forbidden_rule_misses_shared_modules(self):
        # Without the shared-consumer rules a ui-only graph may carry rodakos_audio.
        with tempfile.TemporaryDirectory(prefix="rodak-pp-shared-") as work:
            harness = self.mutated_harness(work, '    "audio|voice:rodakos_audio"\n', "")
            components = components_for(("jpeg_alloc", "ui"), add=("rodakos_audio",))
            code, output = harness.run(board="rymcu_bigsmart", features=("jpeg_alloc", "ui"), components=components,
                                       config=resolved_config(components, adc=True))
            self.assertEqual(code, 0, output)

    def test_idf_602_rejects_cross_signed_certificate_bundle_verify(self):
        components = components_for(BIGSMART_FULL)
        cross_on = resolved_config(
            components,
            adc=True,
            CONFIG_MBEDTLS_CERTIFICATE_BUNDLE_CROSS_SIGNED_VERIFY="y",
        )
        cross_off = resolved_config(
            components,
            adc=True,
            CONFIG_MBEDTLS_CERTIFICATE_BUNDLE_CROSS_SIGNED_VERIFY="",
        )
        with tempfile.TemporaryDirectory(prefix="rodak-pp-tls-cross-") as work:
            harness = Harness(Path(work) / "h", ROOT / "CMakeLists.txt")
            code, output = harness.run(board="rymcu_bigsmart", components=components, config=cross_on)
            self.assertNotEqual(code, 0, output)
            self.assertNotIn(PASS_MARKER, output)
            self.assertIn(
                "CONFIG_MBEDTLS_CERTIFICATE_BUNDLE_CROSS_SIGNED_VERIFY=y requires ESP-IDF v6.0.3 or later",
                flat(output),
            )

            # Disabled on 6.0.2 passes.
            code_off, out_off = harness.run(board="rymcu_bigsmart", components=components, config=cross_off)
            self.assertEqual(code_off, 0, out_off)
            self.assertIn(PASS_MARKER, out_off)

            # Enabled on 6.0.3 passes.
            code_603, out_603 = harness.run(
                board="rymcu_bigsmart",
                components=components,
                config=cross_on,
                extra={"FAKE_IDF_VERSION_PATCH": "3"},
            )
            self.assertEqual(code_603, 0, out_603)
            self.assertIn(PASS_MARKER, out_603)

        # Negative mutation control: removing the version gate accepts 6.0.2 + y.
        with tempfile.TemporaryDirectory(prefix="rodak-pp-tls-cross-mut-") as work:
            harness = self.mutated_harness(
                work,
                'AND _rodak_idf_version VERSION_LESS "6.0.3"',
                "AND FALSE",
            )
            code, output = harness.run(board="rymcu_bigsmart", components=components, config=cross_on)
            self.assertEqual(code, 0, output)

    def test_dma_reserve_guard_requires_a_positive_idf_reservation(self):
        components = components_for(BIGSMART_FULL)
        with tempfile.TemporaryDirectory(prefix="rodak-pp-dma-") as work:
            harness = Harness(Path(work) / "h", ROOT / "CMakeLists.txt")
            for reserve in ("", "0", "65536"):
                config = resolved_config(components, adc=True, CONFIG_SPIRAM_MALLOC_RESERVE_INTERNAL=reserve)
                code, output = harness.run(board="rymcu_bigsmart", components=components, config=config)
                self.assertEqual(code, 0, output)
                self.assertEqual("RODAK_FAKE_DMA_GUARD" in output, reserve == "65536", output)

    def test_rom_tjpgd_guard_registers_only_when_ui_and_lv_tjpgd_are_enabled(self):
        components = components_for(BIGSMART_FULL)
        kit = components_for(("iot_kit",))
        with tempfile.TemporaryDirectory(prefix="rodak-pp-tjpgd-guard-") as work:
            harness = Harness(Path(work) / "h", ROOT / "CMakeLists.txt")
            code_on, out_on = harness.run(
                board="rymcu_bigsmart",
                components=components,
                config=resolved_config(components, adc=True, CONFIG_LV_USE_TJPGD="y"),
            )
            self.assertEqual(code_on, 0, out_on)
            self.assertIn(ROM_TJPGD_GUARD_MARKER, out_on)

            code_off, out_off = harness.run(
                board="rymcu_bigsmart",
                components=components,
                config=resolved_config(components, adc=True, CONFIG_LV_USE_TJPGD=""),
            )
            self.assertEqual(code_off, 0, out_off)
            self.assertNotIn(ROM_TJPGD_GUARD_MARKER, out_off)

            code_hl, out_hl = harness.run(
                board="rymcu_esp32s3_devkitc_1",
                components=kit,
                config=resolved_config(kit, adc=False),
            )
            self.assertEqual(code_hl, 0, out_hl)
            self.assertNotIn(ROM_TJPGD_GUARD_MARKER, out_hl)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cmake", default=CMAKE)
    args, test_args = parser.parse_known_args()
    CMAKE = args.cmake
    unittest.main(argv=[__file__, *test_args])
