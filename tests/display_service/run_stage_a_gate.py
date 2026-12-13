"""Drive the real Stage A CMake gates for the ui/appearance/motion and rtc peer split.

Every case evaluates unmodified copies of the root, rodakos_ui and rodakos_rtc CMakeLists.txt in
CMake script mode against a minimal ESP-IDF stand-in, so the FATAL_ERROR paths checked here are
the same ones a firmware configure runs.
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

FULL = ("storage", "usb_msc", "jpeg_alloc", "ui", "appearance", "motion", "audio", "voice",
        "camera", "rtc", "apps")
EXPECTED_FORBIDDEN = {
    "ui": ("lvgl__lvgl", "espressif__esp_lvgl_port", "rodakos_ui", "rodak_appearance", "rodakos_fonts"),
    "appearance": ("rodak_appearance",),
    "jpeg_alloc": ("espressif__esp_new_jpeg", "rodakos_jpeg_alloc"),
    "voice": ("espressif__esp-sr", "rodakos_voice"),
    "camera": ("espressif__esp_video", "rodakos_camera", "quirc"),
    "rtc": ("esp_peer", "espressif__esp_libsrtp", "rodakos_rtc"),
    "usb_msc": ("espressif__esp_tinyusb", "espressif__tinyusb", "rodakos_usb_msc"),
}
# A valid feature set lacking each key; dependants are dropped so only the forbidden
# component, never the set itself, can make the gate fail.
WITHOUT = {
    "ui": ("storage", "usb_msc", "jpeg_alloc", "audio", "voice", "camera", "rtc"),
    "appearance": tuple(f for f in FULL if f != "appearance"),
    "jpeg_alloc": ("storage", "usb_msc", "ui", "appearance", "motion", "audio", "voice", "camera", "apps"),
    "voice": tuple(f for f in FULL if f != "voice"),
    "camera": tuple(f for f in FULL if f != "camera"),
    "rtc": tuple(f for f in FULL if f != "rtc"),
    "usb_msc": tuple(f for f in FULL if f != "usb_msc"),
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
}
CORE_COMPONENTS = ("rodakos_core", "rodakos_cloud", "espressif__mqtt", "espressif__cjson", "main")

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
    "phone_os/remote_input_controller.cc", "phone_os/voice_overlay_model.cc",
    "phone_ui/image_library.cc", "phone_ui/jpg/jpeg_to_image.c", "phone_os/display_service.cc",
}
BASELINE_UI_REQUIRES = {
    "rodakos_core", "rodakos_cloud", "lvgl", "esp_lvgl_port", "esp_lcd", "rodak_appearance",
    "rodakos_fonts", "esp_board_manager", "esp_driver_i2c", "rodakos_jpeg_alloc", "esp_new_jpeg",
    "esp_psram",
}
APPEARANCE_SOURCES = {"phone_ui/boot_animation.cc", "phone_ui/theme_presets.cc", "phone_os/appearance_service.cc"}
MOTION_SOURCES = {"rodakos_adapters/qmi8658_motion_sensor.cc", "phone_os/motion_service.cc"}
SHELL_SOURCES = {
    "phone_os/button_binding_service.cc", "phone_os/deferred_navigation.cc", "phone_os/input_router.cc",
    "phone_os/lunar_calendar.cc", "phone_os/phone_app_host.cc", "phone_os/phone_app_registry.cc",
    "phone_os/phone_navigation.cc", "phone_os/phone_shell.cc", "phone_os/phone_system.cc",
    "phone_os/remote_input_controller.cc", "phone_os/voice_overlay_model.cc",
}
JPEG_SOURCES = {"phone_ui/image_library.cc", "phone_ui/jpg/jpeg_to_image.c", "phone_os/display_service.cc"}

FAKE_PROJECT = r'''
set(PROJECT_DIR "${CMAKE_CURRENT_LIST_DIR}")
function(idf_build_set_property prop val)
    file(APPEND "${REPORT}" "build_prop|${prop}|${val}\n")
endfunction()
macro(project name)
endmacro()
function(idf_build_get_property out_var prop)
    if(prop STREQUAL "BUILD_COMPONENTS")
        set(${out_var} "${FAKE_BUILD_COMPONENTS}" PARENT_SCOPE)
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
COMPONENT_HARNESS = r'''
cmake_minimum_required(VERSION 3.16)
if(EARLY)
    set(CMAKE_BUILD_EARLY_EXPANSION 1)
endif()
if(LV_CUSTOM_MALLOC)
    set(CONFIG_LV_USE_CUSTOM_MALLOC y)
endif()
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
    file(APPEND "${REPORT}" "srcs|${srcs}\nrequires|${reqs}\n")
    set(COMPONENT_LIB "__idf_${COMPONENT_NAME}" PARENT_SCOPE)
endfunction()
function(target_link_libraries target scope)
    file(APPEND "${REPORT}" "link|${target}|${scope}|${ARGN}\n")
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

    def root(self, board, features, build_components):
        env = dict(os.environ, IDF_PATH=self.idf_path.as_posix())
        definitions = {
            "PROJECT_ROOT": self.project.as_posix(), "REPORT": self.report.as_posix(),
            "RODAKOS_BOARD": board, "FAKE_BUILD_COMPONENTS": ";".join(build_components),
        }
        if features is not None:
            definitions["RODAKOS_FEATURES"] = ",".join(features)
        code, output = self._cmake(definitions, self.runner, env)
        lines = self.report.read_text(encoding="utf-8").splitlines() if self.report.exists() else []
        return code, output, lines

    def component(self, directory, name, features, early=True, custom_malloc=True):
        definitions = {
            "REPORT": self.report.as_posix(), "COMPONENT": directory.as_posix(), "NAME": name,
            "FEATURES": ",".join(features), "EARLY": "1" if early else "0",
            "LV_CUSTOM_MALLOC": "1" if custom_malloc else "0",
        }
        code, output = self._cmake(definitions, self.component_runner)
        record = {"srcs": set(), "requires": set(), "link": []}
        if code == 0:
            for line in self.report.read_text(encoding="utf-8").splitlines():
                kind, _, value = line.partition("|")
                if kind in ("srcs", "requires"):
                    record[kind] = {item for item in value.split(",") if item}
                elif kind == "link":
                    record["link"].append(value)
        return code, output, record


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


def run_root_gate(harness, results):
    rules = parse_root_rules((harness.project / "CMakeLists.txt").read_text(encoding="utf-8"))
    check(rules == EXPECTED_FORBIDDEN, f"root forbidden table drifted: {rules}")
    root_cases(harness, results)

    code, output, lines = harness.root("rymcu_bigsmart", None, components_for(FULL))
    check(code == 0, output)
    check("build_prop|RODAKOS_FEATURES_CSV|" + ",".join(FULL) in lines, f"BigSmart recipe: {lines}")
    results.append({"case": "bigsmart-recipe-normalized"})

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
    camera_only = ("camera", "rtc")
    code, output, _ = harness.root("rymcu_bigsmart", camera_only, components_for(camera_only))
    check(code == 0, f"camera peer without ui rejected:\n{output}")
    results.append({"case": "rtc-camera-without-ui-positive"})

    invalid = {
        ("ui", "rtc"): "select the display peer, which requires 'jpeg_alloc'",
        ("ui", "camera", "rtc"): "select the display peer, which requires 'jpeg_alloc'",
        ("rtc",): "'rtc' has no transport",
        ("storage", "jpeg_alloc", "rtc"): "'rtc' has no transport",
        ("appearance",): "'appearance' requires 'ui'",
        ("motion",): "'motion' requires 'ui'",
        ("apps",): "'apps' requires 'ui'",
    }
    for features, message in invalid.items():
        code, output, _ = harness.root("rymcu_bigsmart", features, list(CORE_COMPONENTS))
        check(code != 0 and message in " ".join(output.split()),
              f"invalid Stage A set {features} was not rejected with '{message}':\n{output}")
        results.append({"case": "invalid-combination-negative", "features": list(features)})


def run_ui_component(harness, results):
    code, output, full = harness.component(UI_DIR, "rodakos_ui", FULL)
    check(code == 0, output)
    check(full["srcs"] == BASELINE_UI_SOURCES, f"BigSmart ui sources drifted: {full['srcs'] ^ BASELINE_UI_SOURCES}")
    check(full["requires"] == BASELINE_UI_REQUIRES,
          f"BigSmart ui requires drifted: {full['requires'] ^ BASELINE_UI_REQUIRES}")
    results.append({"case": "ui-bigsmart-equivalent"})

    light_features = ("iot_kit", "ui")
    for early in (True, False):
        code, output, light = harness.component(UI_DIR, "rodakos_ui", light_features, early=early)
        check(code == 0, output)
        heavy = APPEARANCE_SOURCES | MOTION_SOURCES | SHELL_SOURCES | JPEG_SOURCES
        check(not light["srcs"] & heavy, f"light ui compiles {light['srcs'] & heavy}")
        check(light["srcs"] == BASELINE_UI_SOURCES - heavy, f"light ui sources: {light['srcs']}")
        for forbidden in ("rodak_appearance", "esp_driver_i2c", "rodakos_jpeg_alloc", "esp_new_jpeg"):
            check(forbidden not in light["requires"], f"light ui requires {forbidden}")
        for required in ("lvgl", "esp_lvgl_port", "rodakos_fonts", "esp_lcd", "esp_board_manager"):
            check(required in light["requires"], f"light ui lost {required}")
        check(any(entry.endswith("|INTERFACE|-u lv_mem_init") for entry in light["link"]),
              f"light ui lost the lv_mem_init pull: {light['link']}")
        results.append({"case": "ui-light-layer", "early": early})
    code, output, _ = harness.component(UI_DIR, "rodakos_ui", light_features, early=False, custom_malloc=False)
    check(code != 0 and "requires CONFIG_LV_USE_CUSTOM_MALLOC=y" in flat(output),
          f"light ui accepted a build without the custom LVGL allocator:\n{output}")
    results.append({"case": "ui-custom-malloc-negative"})

    for extra, sources, requirement, absent in (
            ("motion", MOTION_SOURCES, "esp_driver_i2c", "rodak_appearance"),
            ("appearance", APPEARANCE_SOURCES, "rodak_appearance", "esp_driver_i2c")):
        code, output, record = harness.component(UI_DIR, "rodakos_ui", ("ui", extra))
        check(code == 0, output)
        check(sources <= record["srcs"] and requirement in record["requires"], f"{extra}: {record}")
        check(absent not in record["requires"], f"{extra} pulled {absent}")
        check(not record["srcs"] & ((MOTION_SOURCES | APPEARANCE_SOURCES) - sources),
              f"{extra} compiled the other layer")
        results.append({"case": f"ui-{extra}-layer"})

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


def run_rtc_component(harness, results):
    camera_src, display_src = "phone_os/webrtc_camera_service.cc", "phone_os/webrtc_display_service.cc"
    cases = {
        FULL: ({camera_src, display_src}, {"rodakos_camera", "rodakos_ui"}, set()),
        (): ({camera_src, display_src}, {"rodakos_camera", "rodakos_ui"}, set()),
        ("camera", "rtc"): ({camera_src}, {"rodakos_camera"}, {"rodakos_ui"}),
        ("jpeg_alloc", "ui", "rtc"): ({display_src}, {"rodakos_ui"}, {"rodakos_camera"}),
        ("storage", "jpeg_alloc", "camera", "rtc"): ({camera_src}, {"rodakos_camera"}, {"rodakos_ui"}),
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


def mutated_harness(work, name, before, after):
    text = (ROOT / "CMakeLists.txt").read_text(encoding="utf-8")
    check(text.count(before) == 1, f"mutation boundary drifted: {name}")
    directory = work / name
    directory.mkdir()
    source = directory / "CMakeLists.mutated.txt"
    source.write_text(text.replace(before, after, 1), encoding="utf-8")
    return Harness(directory, source)


def run_mutation_controls(work, results):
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
    return count + harness.count


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path)
    args = parser.parse_args()
    check(shutil.which("cmake") is not None, "cmake is required")
    results = []
    with tempfile.TemporaryDirectory(prefix="rodak-stage-a-gate-") as temporary:
        work = Path(temporary)
        (work / "main").mkdir()
        harness = Harness(work / "main", ROOT / "CMakeLists.txt")
        run_root_gate(harness, results)
        run_ui_component(harness, results)
        run_rtc_component(harness, results)
        invocations = harness.count + run_mutation_controls(work, results)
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
