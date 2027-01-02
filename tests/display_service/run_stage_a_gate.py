"""Drive the real Stage A CMake gates for the ui/appearance/motion and rtc peer split.

Every case evaluates unmodified copies of the root, rodakos_ui and rodakos_rtc CMakeLists.txt in
CMake script mode against a minimal ESP-IDF stand-in, so the FATAL_ERROR paths checked here are
the same ones a firmware configure runs. rodakos_ui is additionally expanded by ESP-IDF 6.0.2's own
component_get_requirements.cmake to check the REQUIRES/PRIV_REQUIRES the build graph is made from.
"""
from __future__ import annotations

import argparse
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
UI_DIR = ROOT / "rodakos_modules" / "rodakos_ui"
RTC_DIR = ROOT / "rodakos_modules" / "rodakos_rtc"
ENV_PRODUCT = ROOT / "products" / "env_display_node"
# rodakos_apps' Stage B app leaves (Kconfig.projbuild), all default y.
APP_LEAVES = ("ASSISTANT", "CALENDAR", "CAMERA", "CLOCK", "FILES", "GYRO",
              "MESSAGES", "MUSIC", "PHOTOS", "RECORDER", "SMART", "SYSTEM_INFO",
              "THEMES", "WOL")

FULL = ("storage", "usb_msc", "jpeg_alloc", "ui", "appearance", "motion", "audio", "voice",
        "camera", "rtc", "apps")
EXPECTED_FORBIDDEN = {
    "iot_kit": ("rodakos_iot_kit",),
    "ui": ("lvgl__lvgl", "espressif__esp_lvgl_port", "rodakos_ui", "rodakos_fonts"),
    "appearance": ("rodak_appearance",),
    "jpeg_alloc": ("espressif__esp_new_jpeg", "rodakos_jpeg_alloc"),
    "voice": ("espressif__esp-sr", "rodakos_voice"),
    "camera": ("espressif__esp_video", "rodakos_camera", "quirc"),
    "rtc": ("esp_peer", "espressif__esp_libsrtp", "rodakos_rtc"),
    "usb_msc": ("espressif__esp_tinyusb", "espressif__tinyusb", "rodakos_usb_msc"),
    "apps": ("rodakos_apps",),
    "miniapp": ("rodakos_miniapp",),
    # Allowed while any of the listed features consumes the module.
    "audio|voice": ("rodakos_audio",),
    "storage|usb_msc": ("rodakos_storage",),
}
# A valid feature set lacking each key; dependants are dropped so only the forbidden
# component, never the set itself, can make the gate fail.
WITHOUT = {
    "iot_kit": FULL,
    "ui": ("storage", "usb_msc", "jpeg_alloc", "audio", "voice", "camera", "rtc"),
    "appearance": tuple(f for f in FULL if f != "appearance"),
    # camera REQUIRES rodakos_jpeg_alloc, so it leaves with jpeg_alloc.
    "jpeg_alloc": ("storage", "usb_msc", "ui", "appearance", "motion", "audio", "voice", "apps"),
    "voice": tuple(f for f in FULL if f != "voice"),
    "camera": tuple(f for f in FULL if f != "camera"),
    "rtc": tuple(f for f in FULL if f != "rtc"),
    "usb_msc": tuple(f for f in FULL if f != "usb_msc"),
    "apps": tuple(f for f in FULL if f != "apps"),
    "miniapp": FULL,
    "audio|voice": tuple(f for f in FULL if f not in ("audio", "voice")),
    "storage|usb_msc": tuple(f for f in FULL if f not in ("storage", "usb_msc")),
}
# Components each Stage A feature legitimately adds to BUILD_COMPONENTS.
FEATURE_COMPONENTS = {
    "ui": ("lvgl__lvgl", "espressif__esp_lvgl_port", "rodakos_ui", "rodakos_fonts"),
    "appearance": ("rodak_appearance",),
    "jpeg_alloc": ("espressif__esp_new_jpeg", "rodakos_jpeg_alloc"),
    "voice": ("espressif__esp-sr", "rodakos_voice"),
    "camera": ("espressif__esp_video", "rodakos_camera", "quirc"),
    "rtc": ("esp_peer", "espressif__esp_libsrtp", "rodakos_rtc"),
    "usb_msc": ("espressif__esp_tinyusb", "espressif__tinyusb", "rodakos_usb_msc"),
    # The root post-project gate requires each enabled feature's own module to be resolved.
    "iot_kit": ("rodakos_iot_kit",),
    "storage": ("rodakos_storage",),
    "audio": ("rodakos_audio",),
    "apps": ("rodakos_apps",),
    "miniapp": ("rodakos_miniapp",),
}
CORE_COMPONENTS = ("rodakos_core", "rodakos_cloud", "rodak_ota_state", "rodakos_hal_boards",
                   "esp_board_manager", "gen_bmgr_codes", "espressif__mqtt", "espressif__cjson", "main")
# Boards whose Board Manager declares the battery ADC peripherals.
ADC_BOARDS = ("rymcu_bigsmart", "review_bigsmart_clone")
# gen_board_metadata.yaml peripherals in Board Manager's form for the BigSmart battery ADC channels.
BATTERY_METADATA = (
    "\n  adc_battery_charge:\n    type: adc\n    role: oneshot\n    io:\n      channel_id: 3\n"
    "\n  adc_battery_voltage:\n    type: adc\n    role: oneshot\n    io:\n      channel_id: 11\n")

# rodakos_ui sources at the pre-split baseline; the BigSmart recipe must still compile them all.
BASELINE_UI_SOURCES = {
    "phone_ui/boot_animation.cc", "phone_ui/lvgl_psram_alloc.c", "phone_ui/phone_components.cc",
    "phone_ui/phone_fonts.cc", "phone_ui/phone_screen.cc", "phone_ui/phone_theme.cc",
    "phone_ui/phone_ui.cc", "phone_ui/rodakos_layout.cc", "phone_ui/rodakos_list.cc",
    "phone_ui/rodakos_theme.cc", "phone_ui/soft_keyboard.cc", "phone_ui/theme_presets.cc",
    "rodakos_adapters/backlight_adapter.cc", "rodakos_adapters/qmi8658_motion_sensor.cc",
    "phone_os/appearance_service.cc", "phone_os/button_binding_service.cc",
    "phone_os/deferred_navigation.cc", "phone_os/input_router.cc", "phone_os/lunar_calendar.cc",
    "phone_os/motion_service.cc", "phone_os/phone_app_host.cc", "phone_os/phone_app_registry.cc",
    "phone_os/phone_navigation.cc", "phone_os/phone_shell.cc", "phone_os/phone_system.cc",
    "phone_os/phone_widget_alloc.cc", "phone_os/phone_widget_registry.cc",
    "phone_os/remote_input_controller.cc", "phone_os/voice_overlay_model.cc",
    "phone_ui/image_library.cc", "phone_ui/jpg/jpeg_to_image.c", "phone_os/display_service.cc",
}
# Pre-split rodakos_ui REQUIRES. The split keeps the union of public and private edges; only the
# QMI8658 I2C driver edge moves to PRIV_REQUIRES.
BASELINE_UI_REQUIRES = {
    "rodakos_core", "rodakos_cloud", "lvgl", "esp_lvgl_port", "esp_lcd", "rodak_appearance",
    "rodakos_fonts", "esp_board_manager", "esp_driver_i2c", "rodakos_jpeg_alloc", "esp_new_jpeg",
    "esp_psram",
}
UI_MOTION_PRIV_REQUIRES = {"esp_driver_i2c"}
BIGSMART_RECIPE = ("storage", "usb_msc", "jpeg_alloc", "ui", "audio", "voice", "camera", "rtc", "apps")
# Module directories each Stage A feature must add to EXTRA_COMPONENT_DIRS.
FEATURE_MODULE_DIRS = {
    "iot_kit": ("rodakos_iot_kit",), "storage": ("rodakos_storage",), "usb_msc": ("rodakos_usb_msc",),
    "jpeg_alloc": ("rodakos_jpeg_alloc",), "ui": ("rodakos_fonts", "rodakos_ui"),
    "appearance": ("rodak_appearance",), "motion": (), "audio": ("rodakos_audio",),
    "voice": ("rodakos_voice",), "camera": ("quirc", "rodakos_camera"), "rtc": ("esp_peer", "rodakos_rtc"),
    "apps": ("rodakos_apps",), "miniapp": ("rodakos_miniapp",),
}
APPEARANCE_SOURCES = {"phone_ui/boot_animation.cc", "phone_ui/theme_presets.cc", "phone_os/appearance_service.cc"}
MOTION_SOURCES = {"rodakos_adapters/qmi8658_motion_sensor.cc", "phone_os/motion_service.cc"}
SHELL_SOURCES = {
    "phone_os/button_binding_service.cc", "phone_os/deferred_navigation.cc", "phone_os/input_router.cc",
    "phone_os/lunar_calendar.cc", "phone_os/phone_app_host.cc", "phone_os/phone_app_registry.cc",
    "phone_os/phone_navigation.cc", "phone_os/phone_shell.cc", "phone_os/phone_system.cc",
    "phone_os/phone_widget_alloc.cc", "phone_os/phone_widget_registry.cc",
    "phone_os/remote_input_controller.cc", "phone_os/voice_overlay_model.cc", "phone_ui/soft_keyboard.cc",
}
JPEG_SOURCES = {"phone_ui/image_library.cc", "phone_ui/jpg/jpeg_to_image.c", "phone_os/display_service.cc"}

FAKE_PROJECT = r'''
set(PROJECT_DIR "${CMAKE_CURRENT_LIST_DIR}")
string(REPLACE ";" "," _rodak_extra_dirs "${EXTRA_COMPONENT_DIRS}")
string(REPLACE ";" "," _rodak_excluded "${EXCLUDE_COMPONENTS}")
file(APPEND "${REPORT}" "extra_dirs|${_rodak_extra_dirs}\nexclude|${_rodak_excluded}\n")
function(idf_build_set_property prop val)
    file(APPEND "${REPORT}" "build_prop|${prop}|${val}\n")
endfunction()
macro(project name)
endmacro()
function(idf_build_get_property out_var prop)
    if(prop STREQUAL "BUILD_COMPONENTS")
        # project() also builds each module the root discovered, as main requires them.
        set(_rodak_resolved "${FAKE_BUILD_COMPONENTS}")
        foreach(_rodak_dir IN LISTS EXTRA_COMPONENT_DIRS)
            get_filename_component(_rodak_module "${_rodak_dir}" NAME)
            if(NOT _rodak_module IN_LIST _rodak_resolved)
                list(APPEND _rodak_resolved "${_rodak_module}")
            endif()
        endforeach()
        set(${out_var} "${_rodak_resolved}" PARENT_SCOPE)
    elseif(prop STREQUAL "PYTHON")
        set(${out_var} "${FAKE_PYTHON}" PARENT_SCOPE)
    elseif(prop STREQUAL "SDKCONFIG_CMAKE")
        set(${out_var} "${FAKE_SDKCONFIG_CMAKE}" PARENT_SCOPE)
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
COMPONENT_HARNESS = r'''
cmake_minimum_required(VERSION 3.16)
if(EARLY)
    set(CMAKE_BUILD_EARLY_EXPANSION 1)
endif()
if(LV_CUSTOM_MALLOC)
    set(CONFIG_LV_USE_CUSTOM_MALLOC y)
endif()
# Resolved Kconfig values, as NAME=value records; an empty value is a bool resolved off.
foreach(_rodak_config IN LISTS CONFIGS)
    string(REGEX MATCH "^([A-Z0-9_]+)=(.*)$" _rodak_match "${_rodak_config}")
    set(${CMAKE_MATCH_1} "${CMAKE_MATCH_2}")
endforeach()
file(WRITE "${REPORT}" "")
function(idf_build_get_property out_var prop)
    if(prop STREQUAL "RODAKOS_FEATURES_CSV")
        set(${out_var} "${FEATURES}" PARENT_SCOPE)
    else()
        set(${out_var} "NOTFOUND" PARENT_SCOPE)
    endif()
endfunction()
function(idf_component_register)
    cmake_parse_arguments(ARG "" "" "SRCS;INCLUDE_DIRS;REQUIRES;PRIV_REQUIRES" ${ARGN})
    string(REPLACE ";" "," srcs "${ARG_SRCS}")
    string(REPLACE ";" "," reqs "${ARG_REQUIRES}")
    string(REPLACE ";" "," priv "${ARG_PRIV_REQUIRES}")
    file(APPEND "${REPORT}" "srcs|${srcs}\nrequires|${reqs}\npriv_requires|${priv}\n")
    set(COMPONENT_LIB "__idf_${COMPONENT_NAME}" PARENT_SCOPE)
endfunction()
function(target_link_libraries target scope)
    file(APPEND "${REPORT}" "link|${target}|${scope}|${ARGN}\n")
endfunction()
function(target_compile_definitions target scope)
    string(REPLACE ";" "," defs "${ARGN}")
    file(APPEND "${REPORT}" "defines|${defs}\n")
endfunction()
set(COMPONENT_NAME "${NAME}")
set(IDF_TARGET esp32s3)
include("${COMPONENT}/CMakeLists.txt")
'''


class GateFailure(AssertionError):
    pass


def check(condition, message):
    if not condition:
        raise GateFailure(message)


class Harness:
    def __init__(self, work: Path, root_cmake: Path):
        self.work = work
        self.project = work / "project"
        self.project.mkdir()
        shutil.copyfile(root_cmake, self.project / "CMakeLists.txt")
        for name in ("sdkconfig.defaults", "sdkconfig.defaults.headless"):
            shutil.copyfile(ROOT / name, self.project / name)
        boards = ROOT / "components" / "rodakos_hal_boards" / "boards"
        for board_json in boards.glob("*/*/board.json"):
            target = self.project / board_json.relative_to(ROOT)
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(board_json, target)
        # Empty stand-ins: the root only tests IS_DIRECTORY and an optional sdkconfig.defaults.
        for module in (ROOT / "rodakos_modules").iterdir():
            if module.is_dir():
                (self.project / "rodakos_modules" / module.name).mkdir(parents=True)
        cmake_dir = self.project / "cmake"
        cmake_dir.mkdir()
        for overlay in (ROOT / "cmake").glob("*.cmake"):
            (cmake_dir / overlay.name).write_text(OVERLAY_STUBS.get(overlay.name, ""), encoding="utf-8")
        fake_idf = work / "fake_idf" / "tools" / "cmake"
        fake_idf.mkdir(parents=True)
        (fake_idf / "project.cmake").write_text(FAKE_PROJECT, encoding="utf-8")
        self.idf_path = work / "fake_idf"
        self.runner = work / "run_root.cmake"
        self.runner.write_text(
            'file(WRITE "${REPORT}" "")\n'
            'set(CMAKE_BINARY_DIR "${PROJECT_ROOT}/build")\n'
            'include("${PROJECT_ROOT}/CMakeLists.txt")\n', encoding="utf-8")
        self.component_runner = work / "run_component.cmake"
        self.component_runner.write_text(COMPONENT_HARNESS, encoding="utf-8")
        self.report = work / "report.txt"
        self.count = 0

    def _cmake(self, definitions, script, env=None):
        self.count += 1
        if self.report.exists():
            self.report.unlink()
        command = ["cmake", *[f"-D{key}={value}" for key, value in definitions.items()], "-P", str(script)]
        # The root file includes cmake/*.cmake by relative path, as project() would from its dir.
        result = subprocess.run(command, cwd=self.project, capture_output=True, text=True, timeout=60, env=env)
        return result.returncode, result.stdout + result.stderr

    def add_board(self, template, name, features):
        """Clone a real board.json under a new name with its own feature recipe."""
        source = ROOT / "components" / "rodakos_hal_boards" / "boards" / "rymcu" / template / "board.json"
        data = json.loads(source.read_text(encoding="utf-8"))
        data["board"] = name
        data["features"] = list(features)
        target = self.project / "components" / "rodakos_hal_boards" / "boards" / "review" / name / "board.json"
        target.parent.mkdir(parents=True)
        target.write_text(json.dumps(data), encoding="utf-8")

    def root(self, board, features, build_components, product_json=None, sdkconfig=None,
             idf_target=None, env_target=None):
        """sdkconfig maps CONFIG_* names to resolved values; by default it is what Kconfig resolves
        for the given components, board ADC peripherals and product sdkconfig_defaults_user.
        idf_target is an IDF_TARGET already in the CMake cache and env_target one exported by the
        shell, as a build directory or terminal left on another board would carry them."""
        env = dict(os.environ, IDF_PATH=self.idf_path.as_posix())
        env.pop("IDF_TARGET", None)
        if env_target is not None:
            env["IDF_TARGET"] = env_target
        if sdkconfig is None:
            sdkconfig = resolved_sdkconfig(build_components, board, product_json)
        sdkconfig_cmake = self.work / "sdkconfig.cmake"
        sdkconfig_cmake.write_text(sdkconfig_cmake_text(sdkconfig), encoding="utf-8")
        bmgr_dir = self.work / "gen_bmgr_codes"
        bmgr_dir.mkdir(exist_ok=True)
        (bmgr_dir / "gen_board_metadata.yaml").write_text(board_metadata(board, product_json), encoding="utf-8")
        (bmgr_dir / ".rodakos_amend_hash").write_text("none\n", encoding="utf-8")
        definitions = {
            "PROJECT_ROOT": self.project.as_posix(), "REPORT": self.report.as_posix(),
            "FAKE_BUILD_COMPONENTS": ";".join(build_components),
            "FAKE_SDKCONFIG_CMAKE": sdkconfig_cmake.as_posix(),
            "FAKE_BMGR_DIR": bmgr_dir.as_posix(),
            # The gate reads the battery metadata with the build's PYTHON.
            "FAKE_PYTHON": Path(sys.executable).as_posix(),
        }
        if board is not None:
            definitions["RODAKOS_BOARD"] = board
        if product_json is not None:
            definitions["RODAKOS_PRODUCT_JSON"] = Path(product_json).as_posix()
        if features is not None:
            definitions["RODAKOS_FEATURES"] = ",".join(features)
        if idf_target is not None:
            definitions["IDF_TARGET"] = idf_target
        code, output = self._cmake(definitions, self.runner, env)
        lines = self.report.read_text(encoding="utf-8").splitlines() if self.report.exists() else []
        return code, output, lines

    def component(self, directory, name, features, early=True, custom_malloc=True, configs=None):
        definitions = {
            "REPORT": self.report.as_posix(), "COMPONENT": directory.as_posix(), "NAME": name,
            "FEATURES": ",".join(features), "EARLY": "1" if early else "0",
            "LV_CUSTOM_MALLOC": "1" if custom_malloc else "0",
            "CONFIGS": ";".join(f"{key}={value}" for key, value in (configs or {}).items()),
        }
        code, output = self._cmake(definitions, self.component_runner)
        record = {"srcs": set(), "requires": set(), "priv_requires": set(), "link": [], "defines": set()}
        if code == 0:
            for line in self.report.read_text(encoding="utf-8").splitlines():
                kind, _, value = line.partition("|")
                if kind in ("srcs", "requires", "priv_requires", "defines"):
                    record[kind] = {item for item in value.split(",") if item}
                elif kind == "link":
                    record["link"].append(value)
        return code, output, record


def sdkconfig_cmake_text(values):
    """The kconfgen write_cmake form: bool n is "", and an invisible symbol is not written."""
    lines = [f'set({name} "{value}")' for name, value in values.items()]
    lines.append(f'set(CONFIGS_LIST {";".join(values)})')
    return "\n".join(lines) + "\n"


def board_metadata(board, product_json=None):
    """gen_board_metadata.yaml as Board Manager generates it for the selected board."""
    if product_json is not None:
        board = json.loads(Path(product_json).read_text(encoding="utf-8"))["board"]
    board = board or "rymcu_bigsmart"
    chip = "esp32s3"
    for board_json in (ROOT / "components" / "rodakos_hal_boards" / "boards").glob("*/*/board.json"):
        data = json.loads(board_json.read_text(encoding="utf-8"))
        if data["board"] == board:
            chip = data["chip"]
    text = (f"version: 1\nboard: {board}\nchip: {chip}\n\ndevices:\n  boot_button:\n    type: button\n"
            "\nperipherals:\n  gpio_boot_button:\n    type: gpio\n    role: io\n")
    return text + (BATTERY_METADATA if board in ADC_BOARDS else "")


def resolved_sdkconfig(build_components, board, product_json=None):
    manifest = None
    if product_json is not None:
        manifest = json.loads(Path(product_json).read_text(encoding="utf-8"))
        board = manifest["board"]
    adc = board in ADC_BOARDS
    values = {"CONFIG_ESP_BOARD_PERIPH_ADC_SUPPORT": "y" if adc else ""}
    if adc:
        values["CONFIG_RODAKOS_BATTERY_ADC"] = "y"
    if "rodakos_cloud" in build_components:
        for channel in ("LAN_ONBOARDING", "SERIAL_PROVISIONING"):
            values[f"CONFIG_RODAKOS_CLOUD_{channel}"] = "y"
    if "rodakos_iot_kit" in build_components:
        for driver in ("AHT20", "SHT3X", "RELAY", "SSD1306"):
            values[f"CONFIG_RODAKOS_IOT_DRIVER_{driver}"] = "y"
        values["CONFIG_RODAKOS_IOT_ACTUATOR_HUB"] = "y"
        values["CONFIG_RODAKOS_IOT_STATUS_LED"] = "y"
    if "rodakos_storage" in build_components:
        values["CONFIG_RODAKOS_STORAGE_OTA_SD_RECOVERY"] = "y"
        values["CONFIG_RODAKOS_STORAGE_WEB_FILES"] = "y"
    if "rodakos_ui" in build_components:
        for font in ("CJK", "LUNAR", "BOOT_LOGO", "ICON", "LARGE_ICON"):
            values[f"CONFIG_RODAKOS_UI_{font}_FONT"] = "y"
    if "rodakos_audio" in build_components:
        values["CONFIG_RODAKOS_AUDIO_MUSIC_PLAYER"] = "y"
        values["CONFIG_RODAKOS_AUDIO_RECORDER"] = "y"
    if "rodakos_camera" in build_components:
        values["CONFIG_RODAKOS_CAMERA_SETUP_QR"] = "y"
        values["CONFIG_RODAKOS_CAMERA_CALIBRATION"] = "y"
    if "rodakos_voice" in build_components:
        for option in ("AEC", "AGC", "CHIME"):
            values[f"CONFIG_RODAKOS_WAKE_{option}"] = "y"
        values["CONFIG_RODAKOS_VOICE_LOCAL_WAKE"] = "y"
        values["CONFIG_RODAKOS_VOICE_DIAGNOSTICS"] = "y"
    if "rodakos_apps" in build_components:
        for app in APP_LEAVES:
            values[f"CONFIG_RODAKOS_APP_{app}"] = "y"
    user = manifest.get("sdkconfig_defaults_user") if manifest else None
    path = Path(product_json).parent / Path(user).name if user else None
    if path is not None and path.is_file():
        for line in path.read_text(encoding="utf-8").splitlines():
            match = re.match(r"^(CONFIG_[A-Z0-9_]+)=([yn])$", line.strip())
            if match and match.group(1) in values:
                values[match.group(1)] = "y" if match.group(2) == "y" else ""
    return values


def components_for(features):
    selected = list(CORE_COMPONENTS)
    for feature in features:
        selected.extend(FEATURE_COMPONENTS.get(feature, ()))
    return selected


def parse_root_rules(text):
    block = re.search(r"set\(_rodak_forbidden_when_disabled\n(.*?)\n\)", text, re.S)
    check(block is not None, "root forbidden-component table not found")
    rules = {}
    for entry in re.findall(r'"([^"]*)"', block.group(1)):
        feature, _, components = entry.partition(":")
        rules[feature] = tuple(components.split("|"))
    return rules


def flat(output):
    return " ".join(output.split())


def root_cases(harness, results, first_only=False):
    """Inject each forbidden component of each disabled feature into BUILD_COMPONENTS.

    With first_only, the gate under test is a mutation that reproduces the original
    ';'-split table, so only each rule's first component may be detected.
    """
    missed = []
    for feature, components in EXPECTED_FORBIDDEN.items():
        features = WITHOUT[feature]
        allowed = components_for(features)
        for index, component in enumerate(components):
            check(component not in allowed, f"fixture for '{feature}' already contains '{component}'")
            code, output, _ = harness.root("rymcu_bigsmart", features, allowed + [component])
            message = (f"disabled feature '{feature}' still pulled component '{component}' "
                       "into BUILD_COMPONENTS")
            detected = code != 0 and message in flat(output)
            if not first_only:
                check(detected, f"gate missed {feature}/{component}:\n{output}")
                results.append({"case": "forbidden-negative", "feature": feature, "component": component})
            elif index == 0:
                check(detected, f"first-only mutation lost the first component {feature}/{component}")
            else:
                # Another rule may still reject it (rodak_appearance under 'appearance'); what the
                # mutation loses is this feature's own rule for the component.
                check(not detected, f"first-only mutation still checked {feature}/{component}")
                check(code == 0 or "Stage A violation" in flat(output),
                      f"first-only mutation failed for an unrelated reason:\n{output}")
                missed.append(f"{feature}/{component}")
        code, output, _ = harness.root("rymcu_bigsmart", features, allowed)
        check(code == 0, f"valid set without '{feature}' was rejected:\n{output}")
        if not first_only:
            results.append({"case": "forbidden-positive", "feature": feature})
    return missed


def report_value(lines, kind):
    values = [line[len(kind) + 1:] for line in lines if line.startswith(kind + "|")]
    check(len(values) == 1, f"expected one '{kind}' record: {lines}")
    return [item for item in values[0].split(",") if item]


def check_discovery(harness, lines, features, extra=()):
    """EXTRA_COMPONENT_DIRS as the root hands it to project(), in feature order."""
    expected = []
    for feature in features:
        for module in FEATURE_MODULE_DIRS[feature]:
            path = (harness.project / "rodakos_modules" / module).as_posix()
            if path not in expected:
                expected.append(path)
    expected.extend(Path(item).as_posix() for item in extra)
    actual = report_value(lines, "extra_dirs")
    check(actual == expected, f"EXTRA_COMPONENT_DIRS for {features}:\n  {actual}\n  expected {expected}")


def run_recipe_scope(harness, results):
    """appearance/motion are added only to the exact BigSmart default non-product recipe."""
    light = ("iot_kit", "ui")
    harness.add_board("rymcu_esp32s3_devkitc_1", "review_s3_ui_recipe", light)
    harness.add_board("rymcu_bigsmart", "review_bigsmart_clone", BIGSMART_RECIPE)
    cases = (
        ("non-bigsmart-default-recipe-light", "review_s3_ui_recipe", None, None, light),
        ("bigsmart-recipe-clone-exact", "review_bigsmart_clone", None, None, BIGSMART_RECIPE),
        ("bigsmart-explicit-override-exact", "rymcu_bigsmart", BIGSMART_RECIPE, None, BIGSMART_RECIPE),
        ("bigsmart-explicit-light-exact", "rymcu_bigsmart", ("jpeg_alloc", "ui"), None, ("jpeg_alloc", "ui")),
    )
    for name, board, features, product, expected in cases:
        code, output, lines = harness.root(board, features, components_for(expected), product)
        check(code == 0, f"{name}:\n{output}")
        check(report_value(lines, "build_prop|RODAKOS_FEATURES_CSV") == list(expected),
              f"{name} was not kept exact: {lines}")
        check_discovery(harness, lines, expected)
        results.append({"case": name})

    product_dir = harness.work / "products"
    for name, features in (("product-ui-exact", light), ("product-bigsmart-recipe-exact", BIGSMART_RECIPE)):
        directory = product_dir / name
        directory.mkdir(parents=True)
        manifest = json.loads((ENV_PRODUCT / "product.json").read_text(encoding="utf-8"))
        manifest.pop("sdkconfig_defaults_user", None)
        manifest["features"] = list(features)
        if "iot_kit" not in features:
            # A product cannot claim the iot_kit LED and sensor it does not build.
            manifest["capabilities"].update(status_led=False, temp_humidity_sensor=False)
        if features == BIGSMART_RECIPE:
            manifest["board"] = "rymcu_bigsmart"
        (directory / "product.json").write_text(json.dumps(manifest), encoding="utf-8")
        code, output, lines = harness.root(None, None, components_for(features), directory / "product.json")
        check(code == 0, f"{name}:\n{output}")
        check(report_value(lines, "build_prop|RODAKOS_FEATURES_CSV") == list(features),
              f"{name} was not kept exact: {lines}")
        check_discovery(harness, lines, features)
        excluded = report_value(lines, "exclude")
        check("rodak_appearance" in excluded, f"{name} does not exclude rodak_appearance: {excluded}")
        results.append({"case": name})

    # The real Env product manifest stays light and never discovers rodak_appearance. Its
    # sdkconfig_defaults_user path is repository-relative, so it is placed at the same location.
    env_copy = harness.project / "products" / ENV_PRODUCT.name
    env_copy.mkdir(parents=True)
    for name in ("product.json", "sdkconfig.defaults.user"):
        shutil.copyfile(ENV_PRODUCT / name, env_copy / name)
    code, output, lines = harness.root(None, None, components_for(light), env_copy / "product.json")
    check(code == 0, output)
    check(report_value(lines, "build_prop|RODAKOS_FEATURES_CSV") == list(light), f"Env: {lines}")
    check_discovery(harness, lines, light)
    results.append({"case": "env-product-exact"})


def run_root_gate(harness, results):
    rules = parse_root_rules((harness.project / "CMakeLists.txt").read_text(encoding="utf-8"))
    check(rules == EXPECTED_FORBIDDEN, f"root forbidden table drifted: {rules}")
    root_cases(harness, results)

    code, output, lines = harness.root("rymcu_bigsmart", None, components_for(FULL))
    check(code == 0, output)
    check("build_prop|RODAKOS_FEATURES_CSV|" + ",".join(FULL) in lines, f"BigSmart recipe: {lines}")
    check_discovery(harness, lines, FULL)
    results.append({"case": "bigsmart-recipe-normalized"})
    run_recipe_scope(harness, results)

    # A valid state with neither UI nor camera, and no rtc transport to resolve.
    for board, features in (("rymcu_esp32s3_devkitc_1", None), ("rymcu_bigsmart", ("storage", "audio"))):
        expected = features or ("iot_kit",)
        code, output, lines = harness.root(board, features, components_for(expected))
        check(code == 0, f"no-ui/no-camera positive rejected on {board}:\n{output}")
        check("build_prop|RODAKOS_FEATURES_CSV|" + ",".join(expected) in lines, f"{board}: {lines}")
        results.append({"case": "no-ui-no-camera-positive", "board": board})

    display_only = ("jpeg_alloc", "ui", "rtc")
    code, output, lines = harness.root("rymcu_bigsmart", display_only, components_for(display_only))
    check(code == 0 and "build_prop|RODAKOS_FEATURES_CSV|jpeg_alloc,ui,rtc" in lines,
          f"display peer without camera rejected or normalized:\n{output}")
    results.append({"case": "rtc-display-without-camera-positive"})
    # camera REQUIRES rodakos_jpeg_alloc, so its smallest legal peer set needs no audio.
    camera_only = ("jpeg_alloc", "camera", "rtc")
    code, output, _ = harness.root("rymcu_bigsmart", camera_only, components_for(camera_only))
    check(code == 0, f"camera peer without ui/audio rejected:\n{output}")
    results.append({"case": "rtc-camera-without-ui-positive"})

    invalid = {
        ("ui", "rtc"): "select the display peer, which requires 'jpeg_alloc'",
        ("ui", "camera", "rtc"): "select the display peer, which requires 'jpeg_alloc'",
        ("rtc",): "'rtc' has no transport",
        ("storage", "jpeg_alloc", "rtc"): "'rtc' has no transport",
        ("appearance",): "'appearance' requires 'ui'",
        ("motion",): "'motion' requires 'ui'",
        ("apps",): "'apps' requires 'ui'",
        # A recipe that breaks several rules keeps the original diagnostic first.
        ("apps", "voice"): "'apps' requires 'ui'",
        ("usb_msc", "rtc"): "'rtc' has no transport",
        ("camera", "rtc"): "'camera' requires 'jpeg_alloc'",
        ("camera",): "'camera' requires 'jpeg_alloc'",
        ("audio", "camera"): "'camera' requires 'jpeg_alloc'",
        ("voice",): "'voice' requires 'audio'",
        ("usb_msc",): "'usb_msc' requires 'storage'",
        ("usb_msc", "voice"): "'usb_msc' requires 'storage'",
        ("miniapp",): "'miniapp' requires 'ui' and 'apps'",
        ("ui", "miniapp"): "'miniapp' requires 'apps'",
    }
    for features, message in invalid.items():
        code, output, _ = harness.root("rymcu_bigsmart", features, list(CORE_COMPONENTS))
        check(code != 0 and message in " ".join(output.split()),
              f"invalid Stage A set {features} was not rejected with '{message}':\n{output}")
        results.append({"case": "invalid-combination-negative", "features": list(features)})
    run_chip_gate(harness, results)


# ESP-IDF 6.0.2 soc_caps.h: esp32 has SPIRAM and no USB OTG, esp32s3 has both, esp32c3 neither.
# The hardware rule comes first; a chip that passes it is still refused unless it is esp32s3,
# because every gated module's idf_component.yml resolves its managed components only there and
# screen_jpeg_allocation.cc rejects any other target with #error.
CHIP_NEGATIVES = (
    ("rymcu_esp32_devkitc", ("storage", "usb_msc"), "'usb_msc' requires a chip with USB OTG; 'esp32'"),
    ("rymcu_esp32c3_devkitm_1", ("storage", "usb_msc"), "'usb_msc' requires a chip with USB OTG; 'esp32c3'"),
    ("rymcu_esp32c3_devkitm_1", ("jpeg_alloc",), "'jpeg_alloc' requires a chip that supports PSRAM; 'esp32c3'"),
    # audio is gated before voice; voice cannot be selected without it.
    ("rymcu_esp32c3_devkitm_1", ("audio", "voice"), "'audio' requires a chip that supports PSRAM; 'esp32c3'"),
    ("rymcu_esp32c3_devkitm_1", ("iot_kit", "storage", "audio"),
     "'audio' requires a chip that supports PSRAM; 'esp32c3'"),
    ("rymcu_esp32c3_devkitm_1", ("jpeg_alloc", "audio", "camera", "rtc"),
     "'jpeg_alloc' requires a chip that supports PSRAM; 'esp32c3'"),
    ("rymcu_esp32c3_devkitm_1", ("ui", "appearance"),
     "'appearance' requires a chip that supports PSRAM; 'esp32c3'"),
    ("rymcu_esp32c3_devkitm_1", ("ui", "apps", "miniapp"),
     "'miniapp' requires a chip that supports PSRAM; 'esp32c3'"),
    # PSRAM-capable esp32: its managed components and the JPEG allocator ABI are esp32s3-only.
    ("rymcu_esp32_devkitc", ("jpeg_alloc",), "'jpeg_alloc' is restricted to esp32s3"),
    ("rymcu_esp32_devkitc", ("iot_kit", "audio"), "'audio' is restricted to esp32s3"),
    ("rymcu_esp32_devkitc", ("iot_kit", "audio", "voice"), "'audio' is restricted to esp32s3"),
    ("rymcu_esp32_devkitc", ("iot_kit", "jpeg_alloc", "audio", "camera", "rtc"),
     "'jpeg_alloc' is restricted to esp32s3"),
    ("rymcu_esp32_devkitc", ("jpeg_alloc", "ui", "rtc"), "'jpeg_alloc' is restricted to esp32s3"),
    # The recipe rules are reported before a chip limit.
    ("rymcu_esp32c3_devkitm_1", ("usb_msc",), "'usb_msc' requires 'storage'"),
    ("rymcu_esp32c3_devkitm_1", ("ui", "rtc"), "select the display peer, which requires 'jpeg_alloc'"),
    ("rymcu_esp32_devkitc", ("voice",), "'voice' requires 'audio'"),
)
# esp32s3 boards without PSRAM still configure every gated module, as the no-PSRAM CI probes do;
# fitted PSRAM is a resolved sdkconfig fact, not a chip limit. storage stays legal on every chip.
CHIP_POSITIVES = (
    ("rymcu_esp32s3_devkitc_1", ("iot_kit", "storage", "usb_msc")),
    ("rymcu_esp32s3_devkitc_1", ("iot_kit", "jpeg_alloc", "ui", "rtc")),
    ("rymcu_esp32s3_devkitc_1", ("iot_kit", "jpeg_alloc", "audio", "camera", "rtc")),
    ("rymcu_esp32s3_devkitc_1", ("iot_kit", "audio", "voice")),
    ("rymcu_esp32_devkitc", ("iot_kit", "storage")),
    ("rymcu_esp32_devkitc", ("iot_kit", "ui")),
    ("rymcu_esp32_devkitc", ("iot_kit", "ui", "appearance")),
    ("rymcu_esp32_devkitc", ("iot_kit", "ui", "apps", "miniapp")),
    ("rymcu_esp32s3_devkitc_1", ("iot_kit", "ui", "apps", "miniapp")),
    ("rymcu_esp32c3_devkitm_1", ("iot_kit", "storage")),
    ("rymcu_esp32c3_devkitm_1", ("iot_kit", "ui")),
    ("rymcu_esp32s3_devkitc_1", ("iot_kit", "jpeg_alloc", "camera")),
)
# The six frozen PRE_PROJECT_NEGATIVE_CASES of firmware_ci.py with their root diagnostics.
FROZEN_DIAGNOSTICS = (
    (("apps",), "RodakOS Stage A feature 'apps' requires 'ui'"),
    (("iot_kit", "appearance"), "RodakOS Stage A feature 'appearance' requires 'ui'"),
    (("iot_kit", "motion"), "RodakOS Stage A feature 'motion' requires 'ui'"),
    (("ui", "rtc"), "RodakOS Stage A features 'ui' and 'rtc' select the display peer, which requires 'jpeg_alloc'"),
    (("jpeg_alloc", "rtc"), "RodakOS Stage A feature 'rtc' has no transport"),
    (("ui", "display"), "Unknown RodakOS Stage A feature 'display'"),
)
TARGET_MISMATCH = "does not match board"


def run_chip_gate(harness, results):
    for board, features, message in CHIP_NEGATIVES:
        code, output, _ = harness.root(board, features, list(CORE_COMPONENTS))
        check(code != 0 and message in flat(output),
              f"{board} {features} was not rejected with '{message}':\n{output}")
        results.append({"case": "chip-gate-negative", "board": board, "features": list(features)})
    for board, features in CHIP_POSITIVES:
        code, output, lines = harness.root(board, features, components_for(features))
        check(code == 0, f"{board} {features} was rejected:\n{output}")
        check(report_value(lines, "build_prop|RODAKOS_FEATURES_CSV") == list(features), f"{board}: {lines}")
        results.append({"case": "chip-gate-positive", "board": board, "features": list(features)})
    run_stale_target(harness, results)


def run_stale_target(harness, results):
    """The chip rules read the board's chip; a cached or exported IDF_TARGET from another board is
    refused, but only after every recipe and chip diagnostic."""
    c3, s3 = "rymcu_esp32c3_devkitm_1", "rymcu_esp32s3_devkitc_1"
    negatives = (
        # A stale esp32s3 cache must not let a C3 board take usb_msc, jpeg_alloc or audio.
        ("c3-board-s3-cache-usb", c3, ("storage", "usb_msc"), {"idf_target": "esp32s3"},
         "'usb_msc' requires a chip with USB OTG; 'esp32c3'"),
        ("c3-board-s3-cache-media", c3, ("jpeg_alloc", "audio", "camera", "rtc"), {"idf_target": "esp32s3"},
         "'jpeg_alloc' requires a chip that supports PSRAM; 'esp32c3'"),
        ("c3-board-s3-env-audio", c3, ("iot_kit", "audio"), {"env_target": "esp32s3"},
         "'audio' requires a chip that supports PSRAM; 'esp32c3'"),
        ("esp32-board-s3-cache-voice", "rymcu_esp32_devkitc", ("iot_kit", "audio", "voice"),
         {"idf_target": "esp32s3"}, "'audio' is restricted to esp32s3"),
        # A recipe that is legal on the board is still refused for the wrong chip.
        ("c3-board-s3-cache-legal", c3, ("iot_kit",), {"idf_target": "esp32s3"},
         "IDF_TARGET 'esp32s3' from the CMake cache does not match board 'rymcu_esp32c3_devkitm_1' chip 'esp32c3'"),
        ("s3-board-c3-cache-usb", s3, ("iot_kit", "storage", "usb_msc"), {"idf_target": "esp32c3"},
         "IDF_TARGET 'esp32c3' from the CMake cache does not match board 'rymcu_esp32s3_devkitc_1' chip 'esp32s3'"),
        ("bigsmart-c3-cache-recipe", "rymcu_bigsmart", None, {"idf_target": "esp32c3"},
         "IDF_TARGET 'esp32c3' from the CMake cache does not match board 'rymcu_bigsmart' chip 'esp32s3'"),
        ("s3-board-c3-env", s3, ("iot_kit",), {"env_target": "esp32c3"},
         "IDF_TARGET 'esp32c3' from the environment does not match board 'rymcu_esp32s3_devkitc_1' chip 'esp32s3'"),
        ("c3-board-s3-env", c3, ("iot_kit",), {"env_target": "esp32s3"},
         "IDF_TARGET 'esp32s3' from the environment does not match board 'rymcu_esp32c3_devkitm_1' chip 'esp32c3'"),
    )
    # The six frozen diagnostics keep their priority over a stale target in both directions.
    for board, target in ((c3, "esp32s3"), (s3, "esp32c3")):
        for features, message in FROZEN_DIAGNOSTICS:
            for targets in ({"idf_target": target}, {"env_target": target}):
                code, output, _ = harness.root(board, features, list(CORE_COMPONENTS), **targets)
                check(code != 0 and message in flat(output) and TARGET_MISMATCH not in flat(output),
                      f"frozen diagnostic lost priority to a stale target {board} {targets} {features}:\n{output}")
        results.append({"case": "stale-target-priority", "board": board})
    for name, board, features, targets, message in negatives:
        code, output, _ = harness.root(board, features, list(CORE_COMPONENTS), **targets)
        check(code != 0 and message in flat(output), f"stale target {name} was not rejected with '{message}':\n{output}")
        if TARGET_MISMATCH not in message:
            check(TARGET_MISMATCH not in flat(output), f"stale target {name} skipped the chip rule:\n{output}")
        results.append({"case": "stale-target-negative", "name": name})
    positives = (
        (c3, ("iot_kit",), {"idf_target": "esp32c3"}),
        (c3, ("iot_kit", "storage"), {"env_target": "esp32c3"}),
        (s3, ("iot_kit", "storage", "usb_msc"), {"idf_target": "esp32s3", "env_target": "esp32s3"}),
        ("rymcu_esp32_devkitc", ("iot_kit",), {"idf_target": "esp32"}),
        ("rymcu_bigsmart", None, {"idf_target": "esp32s3"}),
    )
    for board, features, targets in positives:
        expected = features or FULL
        code, output, lines = harness.root(board, features, components_for(expected), **targets)
        check(code == 0, f"matching target {board} {targets} was rejected:\n{output}")
        check(report_value(lines, "build_prop|RODAKOS_FEATURES_CSV") == list(expected), f"{board}: {lines}")
        results.append({"case": "matching-target-positive", "board": board, "targets": sorted(targets)})


def run_ui_component(harness, results, ui_dir=UI_DIR):
    code, output, full = harness.component(ui_dir, "rodakos_ui", FULL)
    check(code == 0, output)
    check(full["srcs"] == BASELINE_UI_SOURCES, f"BigSmart ui sources drifted: {full['srcs'] ^ BASELINE_UI_SOURCES}")
    for early in (True, False):
        code, output, full = harness.component(ui_dir, "rodakos_ui", FULL, early=early)
        check(code == 0, output)
        check(full["srcs"] == BASELINE_UI_SOURCES, f"BigSmart ui sources drifted (early={early})")
        check(full["requires"] == BASELINE_UI_REQUIRES - UI_MOTION_PRIV_REQUIRES,
              f"BigSmart ui public requires (early={early}): {full['requires'] ^ BASELINE_UI_REQUIRES}")
        check(full["priv_requires"] == UI_MOTION_PRIV_REQUIRES,
              f"BigSmart ui private requires (early={early}): {full['priv_requires']}")
        check(full["requires"] | full["priv_requires"] == BASELINE_UI_REQUIRES,
              f"BigSmart ui link graph drifted (early={early})")
        results.append({"case": "ui-bigsmart-equivalent", "early": early})

    light_features = ("iot_kit", "ui")
    for early in (True, False):
        code, output, light = harness.component(ui_dir, "rodakos_ui", light_features, early=early)
        check(code == 0, output)
        heavy = APPEARANCE_SOURCES | MOTION_SOURCES | SHELL_SOURCES | JPEG_SOURCES
        check(not light["srcs"] & heavy, f"light ui compiles {light['srcs'] & heavy}")
        check(light["srcs"] == BASELINE_UI_SOURCES - heavy, f"light ui sources: {light['srcs']}")
        for forbidden in ("rodak_appearance", "esp_driver_i2c", "rodakos_jpeg_alloc", "esp_new_jpeg"):
            check(forbidden not in light["requires"], f"light ui requires {forbidden}")
        check(not light["priv_requires"], f"light ui private requires {light['priv_requires']}")
        for required in ("lvgl", "esp_lvgl_port", "rodakos_fonts", "esp_lcd", "esp_board_manager"):
            check(required in light["requires"], f"light ui lost {required}")
        check(any(entry.endswith("|INTERFACE|-u lv_mem_init") for entry in light["link"]),
              f"light ui lost the lv_mem_init pull: {light['link']}")
        results.append({"case": "ui-light-layer", "early": early})
    code, output, _ = harness.component(ui_dir, "rodakos_ui", light_features, early=False, custom_malloc=False)
    check(code != 0 and "requires CONFIG_LV_USE_CUSTOM_MALLOC=y" in flat(output),
          f"light ui accepted a build without the custom LVGL allocator:\n{output}")
    results.append({"case": "ui-custom-malloc-negative"})

    for extra, sources, public, private in (
            ("motion", MOTION_SOURCES, set(), UI_MOTION_PRIV_REQUIRES),
            ("appearance", APPEARANCE_SOURCES, {"rodak_appearance"}, set())):
        for early in (True, False):
            code, output, record = harness.component(ui_dir, "rodakos_ui", ("ui", extra), early=early)
            check(code == 0, output)
            check(sources <= record["srcs"], f"{extra}: {record}")
            extra_public = record["requires"] - (BASELINE_UI_REQUIRES - {"rodak_appearance", "esp_driver_i2c",
                                                                         "rodakos_jpeg_alloc", "esp_new_jpeg"})
            check(extra_public == public, f"{extra} public requires (early={early}): {record['requires']}")
            check(record["priv_requires"] == private,
                  f"{extra} private requires (early={early}): {record['priv_requires']}")
            check(not record["srcs"] & ((MOTION_SOURCES | APPEARANCE_SOURCES) - sources),
                  f"{extra} compiled the other layer")
            results.append({"case": f"ui-{extra}-layer", "early": early})

    # Each rodakos_ui header the Env product includes must have its implementation in the light set.
    light = BASELINE_UI_SOURCES - (APPEARANCE_SOURCES | MOTION_SOURCES | SHELL_SOURCES | JPEG_SOURCES)
    product = json.loads((ENV_PRODUCT / "product.json").read_text(encoding="utf-8"))
    referenced = set()
    for relative in product["sources"]:
        text = (ENV_PRODUCT / relative).read_text(encoding="utf-8")
        for header in re.findall(r'#include "([^"]+\.h)"', text):
            if (UI_DIR / header).is_file():
                referenced.add(header)
    check(referenced, "Env product no longer includes any rodakos_ui header")
    for header in sorted(referenced):
        stem = header[:-2]
        implementations = [s for s in BASELINE_UI_SOURCES if s.rsplit(".", 1)[0] == stem]
        check(implementations and all(s in light for s in implementations),
              f"Env uses {header} but its implementation is outside the light ui layer")
    definitions = {
        "PhoneFontsInit": "phone_ui/phone_fonts.cc",
        "BacklightAdapter::Initialize": "rodakos_adapters/backlight_adapter.cc",
        "BacklightAdapter::SetBrightness": "rodakos_adapters/backlight_adapter.cc",
    }
    for symbol, source in definitions.items():
        check(source in light and re.search(rf"\b{re.escape(symbol)}\(", (UI_DIR / source).read_text(encoding="utf-8")),
              f"{symbol} is not defined in light source {source}")
    results.append({"case": "env-references-light-layer", "headers": sorted(referenced)})

    widget_sources = {"phone_os/phone_widget_registry.cc", "phone_os/phone_widget_alloc.cc"}
    check(widget_sources <= SHELL_SOURCES and widget_sources <= BASELINE_UI_SOURCES,
          "widget shell units missing from SHELL_SOURCES or BASELINE_UI_SOURCES")
    without_apps = tuple(f for f in FULL if f != "apps")
    for early in (True, False):
        code, output, no_apps = harness.component(ui_dir, "rodakos_ui", without_apps, early=early)
        check(code == 0, output)
        check(not no_apps["srcs"] & widget_sources,
              f"rodakos_ui without 'apps' still compiled widget shell sources: {no_apps['srcs'] & widget_sources}")
        check(no_apps["srcs"] == BASELINE_UI_SOURCES - SHELL_SOURCES,
              f"rodakos_ui without 'apps' sources drifted (early={early}): {no_apps['srcs']}")
        code, output, shell_only = harness.component(ui_dir, "rodakos_ui", ("ui", "apps"), early=early)
        check(code == 0, output)
        check(widget_sources <= shell_only["srcs"],
              f"rodakos_ui with ('ui', 'apps') omitted widget shell sources: {widget_sources - shell_only['srcs']}")
        check(shell_only["srcs"] == light | SHELL_SOURCES,
              f"rodakos_ui ('ui', 'apps') sources drifted (early={early}): {shell_only['srcs']}")
        results.append({"case": "ui-apps-widget-gate", "early": early})


def run_rtc_component(harness, results):
    camera_src, display_src = "phone_os/webrtc_camera_service.cc", "phone_os/webrtc_display_service.cc"
    cases = {
        FULL: ({camera_src, display_src}, {"rodakos_camera", "rodakos_ui"}, set()),
        (): ({camera_src, display_src}, {"rodakos_camera", "rodakos_ui"}, set()),
        ("jpeg_alloc", "audio", "camera", "rtc"): ({camera_src}, {"rodakos_camera"}, {"rodakos_ui"}),
        ("jpeg_alloc", "ui", "rtc"): ({display_src}, {"rodakos_ui"}, {"rodakos_camera"}),
        ("storage", "jpeg_alloc", "audio", "camera", "rtc"): ({camera_src}, {"rodakos_camera"}, {"rodakos_ui"}),
    }
    for features, (sources, present, absent) in cases.items():
        for early in (True, False):
            code, output, record = harness.component(RTC_DIR, "rodakos_rtc", features, early=early)
            check(code == 0, f"rtc {features}: {output}")
            check(record["srcs"] == sources, f"rtc {features} sources: {record['srcs']}")
            check(present <= record["requires"] and not absent & record["requires"],
                  f"rtc {features} requires: {record['requires']}")
            check({"esp_peer", "rodakos_core", "rodakos_cloud"} <= record["requires"], f"rtc {features}")
        results.append({"case": "rtc-peer-selection", "features": list(features)})
    for features, message in ((("ui", "rtc"), "requires 'jpeg_alloc'"),
                              (("ui", "camera", "rtc"), "requires 'jpeg_alloc'"),
                              (("rtc",), "no transport selected"),
                              (("storage", "rtc"), "no transport selected")):
        code, output, _ = harness.component(RTC_DIR, "rodakos_rtc", features)
        check(code != 0 and message in flat(output), f"rtc accepted {features}:\n{output}")
        results.append({"case": "rtc-invalid-negative", "features": list(features)})


APPS_DIR = ROOT / "rodakos_modules" / "rodakos_apps"
APP_LEAF_SOURCES = {
    "ASSISTANT": {"apps/assistant/assistant_app.cc"},
    "CALENDAR": {"apps/calendar/calendar_app.cc"},
    "CAMERA": {"apps/camera/camera_app.cc", "apps/camera/camera_calibration_page.cc"},
    "CLOCK": {"apps/clock/clock_app.cc"},
    "FILES": {"apps/file_manager/file_manager_app.cc"},
    "GYRO": {"apps/gyro/gyro_app.cc"},
    "MESSAGES": {"apps/messages/messages_app.cc"},
    "MUSIC": {"apps/music/music_app.cc"},
    "PHOTOS": {"apps/photos/photos_app.cc"},
    "RECORDER": {"apps/recorder/recorder_app.cc"},
    "SMART": {"apps/smart/smart_app.cc"},
    "SYSTEM_INFO": {"apps/system_info/system_info_app.cc"},
    "THEMES": {"apps/themes/themes_app.cc"},
    "WOL": {"apps/wol/wol_app.cc", "apps/wol/wol_device_codec.cc", "apps/wol/wol_device_store.cc"},
}
APPS_BASE_REQUIRES = {"rodakos_core", "rodakos_cloud", "rodakos_ui"}


def app_configs(off=(), missing=()):
    return {f"CONFIG_RODAKOS_APP_{app}": ("" if app in off else "y")
            for app in APP_LEAVES if app not in missing}


def run_apps_component(harness, results):
    """rodakos_apps trims its fourteen Stage B apps from SRCS only after Kconfig, never REQUIRES."""
    leaf_sources = set().union(*APP_LEAF_SOURCES.values())
    base_leaf_sources = set().union(*(APP_LEAF_SOURCES[a] for a in (
        "CALENDAR", "CLOCK", "MESSAGES", "SMART", "SYSTEM_INFO", "WOL")))
    for features in (("ui", "apps"), FULL):
        expected_present = base_leaf_sources if features == ("ui", "apps") else leaf_sources
        code, output, early = harness.component(APPS_DIR, "rodakos_apps", features, early=True)
        check(code == 0, f"apps early {features}: {output}")
        check(expected_present <= early["srcs"], f"apps early pass dropped {expected_present - early['srcs']}")
        # Early expansion ignores CONFIG: even every leaf resolved off keeps the same graph.
        code, output, early_off = harness.component(APPS_DIR, "rodakos_apps", features, early=True,
                                                    configs=app_configs(off=APP_LEAVES))
        check(code == 0 and early_off["srcs"] == early["srcs"] and early_off["requires"] == early["requires"]
              and early_off["defines"] == early["defines"], f"apps early pass read CONFIG for {features}")
        code, output, default = harness.component(APPS_DIR, "rodakos_apps", features, early=False,
                                                  configs=app_configs())
        check(code == 0, f"apps default {features}: {output}")
        check(default["srcs"] == early["srcs"] and default["requires"] == early["requires"],
              f"apps default {features} differs from early expansion")
        for app, sources in APP_LEAF_SOURCES.items():
            active_sources = sources & default["srcs"]
            code, output, record = harness.component(APPS_DIR, "rodakos_apps", features, early=False,
                                                     configs=app_configs(off=(app,)))
            check(code == 0, f"apps {app} off {features}: {output}")
            check(record["srcs"] == default["srcs"] - active_sources,
                  f"apps {app} off sources: {record['srcs'] ^ default['srcs']}")
            check(record["requires"] == default["requires"], f"apps {app} off changed REQUIRES")
            check(record["defines"] == default["defines"], f"apps {app} off changed compile definitions")
            results.append({"case": "apps-leaf-off", "features": list(features), "app": app})
        code, output, none = harness.component(APPS_DIR, "rodakos_apps", features, early=False,
                                               configs=app_configs(off=APP_LEAVES))
        check(code == 0 and none["srcs"] == default["srcs"] - leaf_sources, f"apps all off {features}: {output}")
        check("apps/built_in_apps.cc" in none["srcs"] and "apps/home/home_app.cc" in none["srcs"]
              and "apps/settings/settings_app.cc" in none["srcs"], "apps all off lost Home or Settings")
        check(none["requires"] == default["requires"], "apps all off changed REQUIRES")
        check(none["defines"] == default["defines"], "apps all off changed compile definitions")
        if features == ("ui", "apps"):
            check(default["requires"] == APPS_BASE_REQUIRES, f"mid apps REQUIRES: {default['requires']}")
        results.append({"case": "apps-all-off", "features": list(features)})
        # A configured pass without a leaf has not resolved this Kconfig; it must not read as off.
        for app in APP_LEAVES:
            code, output, _ = harness.component(APPS_DIR, "rodakos_apps", features, early=False,
                                                configs=app_configs(off=APP_LEAVES, missing=(app,)))
            check(code != 0 and f"CONFIG_RODAKOS_APP_{app} is missing from the resolved sdkconfig" in flat(output),
                  f"apps accepted a configured pass without CONFIG_RODAKOS_APP_{app}:\n{output}")
            results.append({"case": "apps-leaf-missing-negative", "features": list(features), "app": app})
    # Every listed leaf source exists, so an off case removes a real file rather than a stale name.
    for source in sorted(leaf_sources):
        check((APPS_DIR / source).is_file(), f"apps leaf source missing: {source}")


IDF_EARLY_PROPERTIES = r'''
set(IDF_PATH "@IDF_PATH@")
set(IDF_TARGET "@TARGET@")
set(RODAKOS_FEATURES_CSV "@FEATURES@")
set(__COMPONENT_REQUIRES_COMMON "")
set(__COMPONENT_TARGETS "___@NAME@")
'''
IDF_EARLY_COMPONENT = r'''
set(__component____@NAME@_COMPONENT_DIR "@DIR@")
set(__component____@NAME@_COMPONENT_NAME "@NAME@")
set(__component____@NAME@_COMPONENT_ALIAS "idf::@NAME@")
set(__component____@NAME@_COMPONENT_SOURCE "project_extra_components")
'''
# REQUIRES of each module at 0539871, in order. esp_psram stays only where the chip supports PSRAM.
PSRAM_TARGETS = ("esp32", "esp32s2", "esp32s3", "esp32p4")
BASELINE_MODULE_REQUIRES = {
    "rodakos_audio": ("rodakos_core", "rodakos_cloud", "espressif__esp_codec_dev",
                      "esp_board_manager", "esp_psram"),
    "rodakos_voice": ("rodakos_core", "rodakos_cloud", "rodakos_audio", "espressif__esp_websocket_client",
                      "espressif__esp-sr", "78__esp-opus", "78__esp-opus-encoder", "esp_psram"),
    "rodakos_camera": ("rodakos_core", "rodakos_cloud", "rodakos_jpeg_alloc", "quirc",
                       "esp_driver_pcnt", "esp_driver_i2c", "esp_board_manager", "esp_psram",
                       "esp_new_jpeg"),
    "rodakos_rtc": ("rodakos_core", "rodakos_cloud", "esp_peer", "esp_psram", "rodakos_camera"),
    "rodakos_jpeg_alloc": ("heap", "esp_psram", "esp_new_jpeg"),
}


def idf_early_requires(directory, idf_path, component_dir, name, target, features, index):
    """REQUIRES and PRIV_REQUIRES as ESP-IDF's component_get_requirements.cmake writes them."""
    script = Path(idf_path) / "tools" / "cmake" / "scripts" / "component_get_requirements.cmake"
    check(script.is_file(), f"ESP-IDF early-expansion script not found: {script}")
    build_props = directory / f"build_{index}.cmake"
    component_props = directory / f"component_{index}.cmake"
    output_file = directory / f"requires_{index}.cmake"
    build_props.write_text(IDF_EARLY_PROPERTIES.replace("@IDF_PATH@", Path(idf_path).as_posix())
                           .replace("@TARGET@", target).replace("@FEATURES@", ",".join(features))
                           .replace("@NAME@", name), encoding="utf-8")
    component_props.write_text(IDF_EARLY_COMPONENT.replace("@DIR@", Path(component_dir).as_posix())
                               .replace("@NAME@", name), encoding="utf-8")
    result = subprocess.run(
        ["cmake", f"-DBUILD_PROPERTIES_FILE={build_props.as_posix()}",
         f"-DCOMPONENT_PROPERTIES_FILE={component_props.as_posix()}",
         f"-DCOMPONENT_REQUIRES_FILE={output_file.as_posix()}", "-P", str(script)],
        cwd=directory, capture_output=True, text=True, timeout=60)
    check(result.returncode == 0, f"ESP-IDF early expansion {name} {target} {features}:\n{result.stdout}{result.stderr}")
    text = output_file.read_text(encoding="utf-8")
    found = {}
    for kind in ("REQUIRES", "PRIV_REQUIRES"):
        match = re.search(rf'__component_set_property\(___{re.escape(name)} {kind} "([^"]*)"\)', text)
        check(match is not None, f"ESP-IDF early expansion wrote no {kind}:\n{text}")
        found[kind] = [item for item in match.group(1).split(";") if item]
    return found


def run_psram_edges(work, idf_path, results, modules_root=ROOT / "rodakos_modules", name="idf-psram", runs=None):
    """esp_psram is required only on a PSRAM-capable chip; every other edge, and its order on the
    shipped esp32s3 graph, is unchanged. Returns the run count like run_idf_early_expansion."""
    directory = work / name
    directory.mkdir()
    runs = runs if runs is not None else [0]
    features = ("jpeg_alloc", "audio", "voice", "camera", "rtc")
    index = 0
    for module, baseline in BASELINE_MODULE_REQUIRES.items():
        for target in ("esp32s3", "esp32", "esp32c3"):
            runs[0] += 1
            index += 1
            found = idf_early_requires(directory, idf_path, modules_root / module, module, target, features, index)
            expected = [r for r in baseline if r != "esp_psram" or target in PSRAM_TARGETS]
            check(found["REQUIRES"] == expected,
                  f"{module} on {target} REQUIRES {found['REQUIRES']}, expected {expected}")
            check(not found["PRIV_REQUIRES"], f"{module} on {target} PRIV_REQUIRES {found['PRIV_REQUIRES']}")
            results.append({"case": "idf-early-psram-edge", "module": module, "target": target,
                            "esp_psram": "esp_psram" in found["REQUIRES"]})
    return runs


def run_idf_early_expansion(work, idf_path, results, ui_dir=UI_DIR, name="idf-early", runs=None):
    """Run ESP-IDF's own component_get_requirements.cmake, which writes the real REQUIRES and
    PRIV_REQUIRES that the build graph is created from before Kconfig exists.

    Returns a one-item list counting the script runs, so a run cut short by a failure still counts.
    """
    directory = work / name
    directory.mkdir()
    cases = {
        FULL: (BASELINE_UI_REQUIRES - UI_MOTION_PRIV_REQUIRES, UI_MOTION_PRIV_REQUIRES),
        ("iot_kit", "ui"): (BASELINE_UI_REQUIRES - {"rodak_appearance", "esp_driver_i2c", "rodakos_jpeg_alloc",
                                                    "esp_new_jpeg"}, set()),
        ("iot_kit", "ui", "motion"): (BASELINE_UI_REQUIRES - {"rodak_appearance", "esp_driver_i2c",
                                                              "rodakos_jpeg_alloc", "esp_new_jpeg"},
                                      UI_MOTION_PRIV_REQUIRES),
    }
    runs = runs if runs is not None else [0]
    for index, (features, (public, private)) in enumerate(cases.items()):
        runs[0] += 1
        found = {kind: set(items) for kind, items in
                 idf_early_requires(directory, idf_path, ui_dir, "rodakos_ui", "esp32s3", features, index).items()}
        check(found["REQUIRES"] == public, f"ESP-IDF REQUIRES {features}: {found['REQUIRES'] ^ public}")
        check(found["PRIV_REQUIRES"] == private, f"ESP-IDF PRIV_REQUIRES {features}: {found['PRIV_REQUIRES']}")
        results.append({"case": "idf-early-expansion-ui", "features": list(features),
                        "requires": sorted(found["REQUIRES"]), "privRequires": sorted(found["PRIV_REQUIRES"])})
    # rodakos_apps' Stage B app leaves exist only after Kconfig; ESP-IDF's own early expansion must
    # still see the Stage A graph and nothing else.
    runs[0] += 1
    found = idf_early_requires(directory, idf_path, APPS_DIR, "rodakos_apps", "esp32s3", ("ui", "apps"), "apps")
    check(set(found["REQUIRES"]) == APPS_BASE_REQUIRES and not found["PRIV_REQUIRES"],
          f"ESP-IDF rodakos_apps early REQUIRES: {found}")
    results.append({"case": "idf-early-expansion-apps", "requires": sorted(found["REQUIRES"])})
    return runs


def mutated_harness(work, name, before, after, drop=None):
    text = (ROOT / "CMakeLists.txt").read_text(encoding="utf-8")
    if drop is not None:
        check(text.count(drop) == 1, f"mutation boundary drifted: {name}")
        text = text.replace(drop, "", 1)
    check(text.count(before) == 1, f"mutation boundary drifted: {name}")
    directory = work / name
    directory.mkdir()
    source = directory / "CMakeLists.mutated.txt"
    source.write_text(text.replace(before, after, 1), encoding="utf-8")
    return Harness(directory, source)


def run_mutation_controls(work, idf_path, results):
    # 1. The original defect: rule components joined with ';'. The table guard must reject it
    # before any gate runs, even for a valid feature set.
    text = (ROOT / "CMakeLists.txt").read_text(encoding="utf-8")
    table = re.search(r"set\(_rodak_forbidden_when_disabled\n.*?\n\)", text, re.S).group(0)
    harness = mutated_harness(work, "semicolon-table", table, table.replace("|", ";"))
    code, output, _ = harness.root("rymcu_bigsmart", None, components_for(FULL))
    check(code != 0 and "Malformed Stage A forbidden-component rule" in flat(output),
          f"';'-joined rule table was accepted:\n{output}")
    results.append({"case": "semicolon-table-mutation-detected"})
    count = harness.count

    # 2. A gate that again checks only each rule's first component. The per-component negatives
    # must notice every later component going unchecked.
    harness = mutated_harness(
        work, "first-component-only",
        'string(REPLACE "|" ";" _rule_parts "${CMAKE_MATCH_2}")',
        'string(REPLACE "|" ";" _rule_parts "${CMAKE_MATCH_2}")\n    list(GET _rule_parts 0 _rule_parts)')
    missed = root_cases(harness, results, first_only=True)
    expected_missed = [f"{feature}/{component}" for feature, components in EXPECTED_FORBIDDEN.items()
                       for component in components[1:]]
    check(missed == expected_missed, f"first-only mutation coverage: {missed}")
    results.append({"case": "first-component-only-mutation-detected", "missedByMutation": missed})
    count += harness.count

    # 3. The reviewed compatibility rule that extended every board's default recipe containing 'ui'.
    harness = mutated_harness(work, "any-board-recipe", BIGSMART_ONLY_RULE, ANY_BOARD_RULE)
    expect_failure(lambda: run_recipe_scope(harness, []), "non-bigsmart-default-recipe-light was not kept exact",
                   "any-board recipe mutation")
    results.append({"case": "any-board-recipe-mutation-detected"})
    count += harness.count

    # 4. 'appearance' still accepted but no longer adds the rodak_appearance directory.
    harness = mutated_harness(work, "appearance-dir-dropped", APPEARANCE_DIR_RULE, APPEARANCE_DIR_DROPPED)
    expect_failure(lambda: run_root_gate(harness, []), "EXTRA_COMPONENT_DIRS for", "dropped appearance directory")
    results.append({"case": "appearance-discovery-mutation-detected"})
    count += harness.count

    # 5. The reviewed rodakos_ui that put the motion I2C edge in public REQUIRES.
    ui_text = (UI_DIR / "CMakeLists.txt").read_text(encoding="utf-8")
    check(ui_text.count(UI_PRIVATE_I2C) == 1, "rodakos_ui motion I2C edge drifted")
    mutated_ui = work / "ui-public-i2c" / "rodakos_ui"
    mutated_ui.mkdir(parents=True)
    (mutated_ui / "CMakeLists.txt").write_text(ui_text.replace(UI_PRIVATE_I2C, UI_PUBLIC_I2C), encoding="utf-8")
    harness = Harness(work / "ui-public-i2c", ROOT / "CMakeLists.txt")
    expect_failure(lambda: run_ui_component(harness, [], mutated_ui), "BigSmart ui public requires",
                   "public motion I2C mutation (component pass)")
    idf_runs = [0]
    expect_failure(lambda: run_idf_early_expansion(work, idf_path, [], mutated_ui, "idf-early-public-i2c", idf_runs),
                   "ESP-IDF REQUIRES", "public motion I2C mutation (ESP-IDF early expansion)")
    results.append({"case": "ui-public-i2c-mutation-detected"})
    count += harness.count

    # 6. A module prerequisite dropped from the root table, and one moved ahead of the rtc rules.
    for mutation, before, after, fragment in (
            ("voice-prereq-dropped", ' "voice:audio"', "", "'voice' requires 'audio'"),
            ("prereq-before-rtc", PREREQ_TABLE_LINE, "", "select the display peer")):
        if mutation == "prereq-before-rtc":
            harness = mutated_harness(work, mutation, RTC_GATE_START, PREREQ_RULE_BLOCK + RTC_GATE_START,
                                      drop=PREREQ_RULE_BLOCK)
        else:
            harness = mutated_harness(work, mutation, before, after)
        expect_failure(lambda: run_root_gate(harness, []), fragment, mutation)
        results.append({"case": f"{mutation}-mutation-detected"})
        count += harness.count

    # 7. esp_psram required again on every chip.
    mutated_modules = work / "psram-unconditional"
    for module in BASELINE_MODULE_REQUIRES:
        text = (ROOT / "rodakos_modules" / module / "CMakeLists.txt").read_text(encoding="utf-8")
        check(text.count(PSRAM_CONDITION) == 1, f"{module} esp_psram condition drifted")
        (mutated_modules / module).mkdir(parents=True)
        # ESP-IDF's early-expansion script leaves CMP0012 unset, so if(TRUE) would read a variable.
        (mutated_modules / module / "CMakeLists.txt").write_text(
            text.replace(PSRAM_CONDITION, "if(1)"), encoding="utf-8")
    expect_failure(lambda: run_psram_edges(work, idf_path, [], mutated_modules, "idf-psram-mutated", idf_runs),
                   "on esp32c3 REQUIRES", "unconditional esp_psram mutation")
    results.append({"case": "psram-unconditional-mutation-detected"})

    # 8. The reviewed gate that read a possibly stale IDF_TARGET instead of the board's chip, a
    # gate that accepts a stale cached target, one that checks it ahead of the frozen
    # diagnostics, and one that lets esp32 take the esp32s3-only modules again.
    text = (ROOT / "CMakeLists.txt").read_text(encoding="utf-8")
    chip_loop = text[text.index(CHIP_LOOP_START):text.index(CACHE_MISMATCH_BLOCK)]
    for mutation, before, after, drop, action, fragment in (
            ("chip-from-cached-target", chip_loop, chip_loop.replace("rodak_selected_target", "IDF_TARGET"),
             None, run_stale_target, "stale target c3-board-s3-cache-usb was not rejected"),
            ("stale-cache-accepted", CACHE_MISMATCH_BLOCK, "", None, run_stale_target,
             "stale target c3-board-s3-cache-legal was not rejected"),
            ("stale-target-first", UI_CHILD_GATE_START, CACHE_MISMATCH_BLOCK + UI_CHILD_GATE_START,
             CACHE_MISMATCH_BLOCK, run_stale_target, "frozen diagnostic lost priority"),
            ("esp32-media-accepted", S3_ONLY_RULE, "    if(0)\n", None, run_chip_gate,
             "is restricted to esp32s3")):
        harness = mutated_harness(work, mutation, before, after, drop=drop)
        expect_failure(lambda: action(harness, []), fragment, mutation)
        results.append({"case": f"{mutation}-mutation-detected"})
        count += harness.count
    return count + idf_runs[0]


BIGSMART_ONLY_RULE = (
    'if(rodak_features_from_board_recipe AND RODAKOS_BOARD STREQUAL "rymcu_bigsmart"\n'
    '        AND RODAKOS_FEATURES STREQUAL "storage;usb_msc;jpeg_alloc;ui;audio;voice;camera;rtc;apps")\n'
    '    set(RODAKOS_FEATURES "storage;usb_msc;jpeg_alloc;ui;appearance;motion;audio;voice;camera;rtc;apps")\n'
    'endif()')
ANY_BOARD_RULE = (
    'if(rodak_features_from_board_recipe AND "ui" IN_LIST RODAKOS_FEATURES)\n'
    '    list(FIND RODAKOS_FEATURES "ui" _rodak_ui_index)\n'
    '    math(EXPR _rodak_ui_index "${_rodak_ui_index} + 1")\n'
    '    foreach(_rodak_ui_split_feat IN ITEMS motion appearance)\n'
    '        if(NOT _rodak_ui_split_feat IN_LIST RODAKOS_FEATURES)\n'
    '            list(INSERT RODAKOS_FEATURES ${_rodak_ui_index} "${_rodak_ui_split_feat}")\n'
    '        endif()\n'
    '    endforeach()\n'
    'endif()')
APPEARANCE_DIR_RULE = '        list(APPEND rodak_feature_module_dirs "rodak_appearance")\n'
APPEARANCE_DIR_DROPPED = '        set(_rodak_appearance_selected ON)\n'
CHIP_LOOP_START = "foreach(_rodak_chip_feat IN LISTS _rodak_esp32s3_only_features)\n"
CACHE_MISMATCH_BLOCK = (
    'if(DEFINED IDF_TARGET AND NOT IDF_TARGET STREQUAL ""\n'
    '        AND NOT IDF_TARGET STREQUAL rodak_selected_target)\n'
    '    message(FATAL_ERROR\n'
    '        "IDF_TARGET \'${IDF_TARGET}\' from the CMake cache does not match board \'${RODAKOS_BOARD}\' "\n'
    '        "chip \'${rodak_selected_target}\'; clear the build directory and sdkconfig, or select the "\n'
    '        "board\'s chip")\n'
    'endif()\n')
UI_CHILD_GATE_START = "foreach(_rodak_ui_child IN ITEMS appearance motion apps)\n"
S3_ONLY_RULE = '    if(NOT rodak_selected_target STREQUAL "esp32s3")\n'
PSRAM_CONDITION = 'if(NOT DEFINED IDF_TARGET OR IDF_TARGET STREQUAL "" OR IDF_TARGET IN_LIST _rodak_psram_targets)'
RTC_GATE_START = 'if("rtc" IN_LIST RODAKOS_FEATURES)\n    if("ui" IN_LIST RODAKOS_FEATURES AND NOT "jpeg_alloc"'
PREREQ_TABLE_LINE = 'foreach(_rodak_prereq_rule IN ITEMS "usb_msc:storage" "voice:audio" "camera:jpeg_alloc" "miniapp:ui,apps")'


def _prereq_rule_block():
    text = (ROOT / "CMakeLists.txt").read_text(encoding="utf-8")
    start = text.index(PREREQ_TABLE_LINE)
    end = text.index("endforeach()\n", text.index("endforeach()\n", start) + 1) + len("endforeach()\n")
    return text[start:end]


PREREQ_RULE_BLOCK = _prereq_rule_block()
UI_PRIVATE_I2C = "    list(APPEND _rodak_ui_priv_requires esp_driver_i2c)"
UI_PUBLIC_I2C = "    list(APPEND _rodak_ui_requires esp_driver_i2c)"


def expect_failure(action, fragment, name):
    try:
        action()
    except GateFailure as error:
        check(fragment in str(error), f"{name} failed for an unexpected reason: {error}")
        return
    raise GateFailure(f"{name} was not detected")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path)
    parser.add_argument("--idf-path", default=os.environ.get("RODAKOS_IDF_PATH") or os.environ.get("IDF_PATH"),
                        help="ESP-IDF 6.0.2 tree whose early-expansion script is driven directly")
    args = parser.parse_args()
    check(args.idf_path, "an ESP-IDF 6.0.2 tree is required (--idf-path or RODAKOS_IDF_PATH)")
    check(shutil.which("cmake") is not None, "cmake is required")
    results = []
    with tempfile.TemporaryDirectory(prefix="rodak-stage-a-gate-") as temporary:
        work = Path(temporary)
        (work / "main").mkdir()
        harness = Harness(work / "main", ROOT / "CMakeLists.txt")
        run_root_gate(harness, results)
        run_ui_component(harness, results)
        run_rtc_component(harness, results)
        run_apps_component(harness, results)
        idf_runs = run_idf_early_expansion(work, args.idf_path, results)[0]
        idf_runs += run_psram_edges(work, args.idf_path, results)[0]
        invocations = harness.count + idf_runs + run_mutation_controls(work, args.idf_path, results)
    if args.output:
        args.output.mkdir(parents=True, exist_ok=True)
        (args.output / "stage-a-gate-results.json").write_text(json.dumps(results, indent=2) + "\n", encoding="utf-8")
    negatives = sum(1 for r in results if r["case"] == "forbidden-negative")
    print(f"{len(results)} Stage A gate cases passed ({negatives} forbidden-component negatives, "
          f"{invocations} CMake runs)")


if __name__ == "__main__":
    try:
        main()
    except GateFailure as error:
        print(f"Stage A gate check failed: {error}", file=sys.stderr)
        sys.exit(1)
