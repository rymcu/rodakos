"""Offline regressions for firmware CI input validation."""

import copy
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import re
import shlex
import shutil
import stat
import struct
import subprocess
import sys
import tempfile
import textwrap
from types import SimpleNamespace
import unittest
from unittest.mock import patch

import yaml


SCRIPT = Path(__file__).with_name("firmware_ci.py")
SPEC = importlib.util.spec_from_file_location("firmware_ci", SCRIPT)
firmware_ci = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(firmware_ci)


class RegistrySourceTests(unittest.TestCase):
    def test_both_reviewed_registry_spellings_are_accepted(self):
        for url in ("https://components.espressif.com", "https://components.espressif.com/"):
            with self.subTest(url=url):
                firmware_ci.validate_registry_source("fixture/component", {"registry_url": url})

    def test_every_service_entry_in_actual_lock_is_accepted_without_rewriting(self):
        path = firmware_ci.ROOT / "dependencies.lock"
        original = path.read_bytes()
        lock = yaml.safe_load(original)
        count = 0
        for name, entry in lock["dependencies"].items():
            if entry["source"]["type"] == "service":
                with self.subTest(component=name):
                    firmware_ci.validate_registry_source(name, entry["source"])
                count += 1
        self.assertGreater(count, 0)
        self.assertEqual(path.read_bytes(), original)

    def test_unreviewed_or_malformed_registry_values_are_rejected(self):
        values = (
            "http://components.espressif.com/",
            "https://components.espressif.com.evil.example/",
            "https://mirror.example/",
            "https://components.espressif.com:443/",
            "https://user@components.espressif.com/",
            "https://components.espressif.com@evil.example/",
            "https://components.espressif.com/api/",
            "https://components.espressif.com//",
            "https://components.espressif.com/../",
            "https://components.espressif.com/?query=1",
            "https://components.espressif.com/#fragment",
            "https://components.espressif.com\\",
            "https://COMPONENTS.ESPRESSIF.COM/",
            " https://components.espressif.com/",
            "https://components.espressif.com/\n",
            "", None, [], {}
        )
        for value in values:
            with self.subTest(value=value):
                with self.assertRaisesRegex(RuntimeError, "Unreviewed component Registry"):
                    firmware_ci.validate_registry_source("fixture/component", {"registry_url": value})
        for source in ({}, None):
            with self.subTest(source=source):
                with self.assertRaisesRegex(RuntimeError, "Unreviewed component Registry"):
                    firmware_ci.validate_registry_source("fixture/component", source)


class LockedGraphTests(unittest.TestCase):
    def setUp(self):
        self.lock = yaml.safe_load((firmware_ci.ROOT / "dependencies.lock").read_bytes())

    def test_actual_manager_solver_rejects_new_usb_version_with_all_locked_constraints(self):
        from idf_component_manager.version_solver.helper import PackageSource
        from idf_component_manager.version_solver.mixology.package import Package
        from idf_component_tools import ComponentManagerSettings
        from idf_component_tools.manifest import SolvedComponent
        from idf_component_tools.utils import HashedComponentVersion

        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "constraints.txt"
            path.write_text(firmware_ci.locked_component_constraints(self.lock), encoding="utf-8")
            with patch.dict(os.environ, {"IDF_COMPONENT_CONSTRAINT_FILES": str(path),
                                         "IDF_COMPONENT_CONSTRAINTS": ""}):
                constraints = ComponentManagerSettings().constraints
                services = {name: entry for name, entry in self.lock["dependencies"].items()
                            if entry["source"]["type"] == "service"}
                self.assertEqual(set(constraints), set(services))
                for name, entry in services.items():
                    self.assertEqual(constraints[name].min, HashedComponentVersion(entry["version"]))
                    self.assertEqual(constraints[name].max, HashedComponentVersion(entry["version"]))
                component = SolvedComponent(name="espressif/usb", **services["espressif/usb"])
                package = Package(component.name, component.source)
                solver = PackageSource()
                solver.add(package, "1.5.0")
                solver.add(package, "1.6.0")
                self.assertEqual(solver.versions_for(package), [HashedComponentVersion("1.5.0")])

    def test_only_manifest_hash_may_change(self):
        current = copy.deepcopy(self.lock)
        current["manifest_hash"] = "different-platform-manifest"
        with tempfile.TemporaryDirectory() as directory:
            firmware_ci.verify_dependency_graph(self.lock, current, Path(directory))
            self.assertEqual(json.loads((Path(directory) / "resolved-lock.json").read_text()), current)

    def test_graph_drift_is_rejected_with_original_and_changed_evidence(self):
        changes = (
            lambda lock: lock["dependencies"]["espressif/usb"].update(version="1.6.0"),
            lambda lock: lock["dependencies"]["espressif/usb"].update(component_hash="changed"),
            lambda lock: lock["dependencies"]["espressif/usb"]["source"].update(registry_url="https://mirror.example/"),
            lambda lock: lock["dependencies"]["cmake_utilities"]["source"].update(path="components/other"),
            lambda lock: lock["dependencies"].pop("cmake_utilities"),
            lambda lock: lock["dependencies"]["espressif/usb"].update(dependencies=[]),
            lambda lock: lock["direct_dependencies"].pop(),
            lambda lock: lock.update(target="esp32"),
        )
        for index, change in enumerate(changes):
            with self.subTest(change=index), tempfile.TemporaryDirectory() as directory:
                current = copy.deepcopy(self.lock)
                change(current)
                output = Path(directory)
                with self.assertRaisesRegex(RuntimeError, "Dependency graph drifted"), patch("builtins.print"):
                    firmware_ci.verify_dependency_graph(self.lock, current, output)
                self.assertEqual(json.loads((output / "source-lock.json").read_text()), self.lock)
                self.assertEqual(json.loads((output / "resolved-lock.json").read_text()), current)
                self.assertTrue((output / "dependency-diff.txt").read_text().startswith("--- source-lock"))


class CameraTeardownEvidenceTests(unittest.TestCase):
    SOURCES = (
        "rodakos_modules/rodakos_camera/phone_os/camera-teardown-diagnostics.cc",
        "rodakos_modules/rodakos_camera/phone_os/camera_service.cc",
        "build/rodak_patches/camera_teardown/esp_video_device_common.c",
        "build/rodak_patches/camera_teardown/esp_cam_ctlr_dvp_cam.c",
    )
    HASH_INPUTS = (
        "rodakos_modules/rodakos_camera/phone_os/camera-teardown-diagnostics.cc",
        "rodakos_modules/rodakos_camera/phone_os/camera-teardown-diagnostics.h",
        "rodakos_modules/rodakos_camera/phone_os/camera_service.cc",
        "tools/check_camera_teardown_diagnostics.py",
        "tools/check_screen_jpeg_allocator.py",
        "tools/prepare_camera_teardown_patch.py",
        "patches/camera_teardown/2.3.0/provenance.json",
    )
    MANAGED = (
        "managed_components/espressif__esp_video/src/device/esp_video_device_common.c",
        "managed_components/espressif__esp_cam_sensor/src/driver_dvp/esp_cam_ctlr_dvp_cam.c",
    )

    def setUp(self):
        temporary = tempfile.TemporaryDirectory(prefix="camera ci fixture ")
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name).resolve()
        self.build = self.root / "build"
        self.output = self.root / "firmware-ci-results"
        self.output.mkdir()
        for source in set(self.SOURCES + self.HASH_INPUTS):
            path = self.root / source
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text("fixture source: " + source + "\n", encoding="utf-8")
        self.config = self.root / "sdkconfig"
        self.config.write_text('CONFIG_IDF_TARGET="esp32s3"\nCONFIG_IDF_TARGET_ESP32S3=y\n'
                               'CONFIG_STDATOMIC_S32C1I_SPIRAM_WORKAROUND=y\n', encoding="utf-8")
        self.elf = self.build / "rodakos.elf"
        self.elf.write_bytes(b"fixture final ELF bytes; strong ELF checker runs separately")
        self.report_path = self.build / "camera-teardown-linked.json"
        self.report = {
            "success": True, "camera_teardown_link_verified": True,
            "elf_sha256": firmware_ci.digest(self.elf),
            "sdkconfig_sha256": firmware_ci.digest(self.config),
            "target": "esp32s3", "idf_version": "6.0.2",
            "storage": {"address": 0x3FC88000, "size": 536},
            "recorder": {"address": 0x40370000, "size": 95},
            "generated_code": {"native_cas_count": 1, "calls": [], "backward_branches": []},
        }
        self.write_report(self.report)
        self.commands = [self.command(source, ["-mno-disable-hardware-atomics"] if index == 0
                                      else ["-mdisable-hardware-atomics"])
                         for index, source in enumerate(self.SOURCES)]
        root_patch = patch.object(firmware_ci, "ROOT", self.root)
        root_patch.start()
        self.addCleanup(root_patch.stop)

    def command(self, source, flags=()):
        return {"file": str(self.root / source), "directory": str(self.build),
                "command": shlex.join(["xtensa-esp32s3-elf-g++", *flags, "-c",
                                       (self.root / source).as_posix()])}

    def write_report(self, value):
        self.report_path.write_text(json.dumps(value), encoding="utf-8")

    def inspect(self, commands=None):
        return firmware_ci.inspect_camera_teardown(
            self.build, self.config, self.commands if commands is None else commands, self.output)

    def test_reviewed_sources_and_hashes_are_exported_without_changing_inputs(self):
        original = {source: (self.root / source).read_bytes() for source in set(self.SOURCES + self.HASH_INPUTS)}
        self.inspect()
        evidence = json.loads((self.output / "camera-teardown-build.json").read_text())
        self.assertEqual(evidence["schemaVersion"], 1)
        self.assertEqual(evidence["elfSha256"], firmware_ci.digest(self.elf))
        self.assertEqual(evidence["sdkconfigSha256"], firmware_ci.digest(self.config))
        self.assertEqual(evidence["linkedReportSha256"], firmware_ci.digest(self.report_path))
        self.assertEqual(evidence["sourceHashes"], {source: firmware_ci.digest(self.root / source)
                                                   for source in self.HASH_INPUTS})
        self.assertEqual(evidence["nativeAtomicTranslationUnit"], self.SOURCES[0])
        selected_path = self.output / "selected-camera-compile-commands.json"
        self.assertEqual(evidence["selectedCompileCommandsSha256"], firmware_ci.digest(selected_path))
        selected = json.loads(selected_path.read_text())
        self.assertEqual({entry["sourceRelative"] for entry in selected["entries"]}, set(self.SOURCES))
        self.assertEqual(len(selected["entries"]), 4)
        self.assertEqual(selected["responseFiles"], {})
        for source in self.SOURCES[2:]:
            self.assertEqual((self.output / "camera-generated" / Path(source).name).read_bytes(), original[source])
        self.assertEqual(original, {source: (self.root / source).read_bytes() for source in original})

    def test_relative_source_paths_are_resolved_from_the_compile_directory(self):
        commands = copy.deepcopy(self.commands)
        for entry in commands:
            entry["file"] = os.path.relpath(entry["file"], self.build)
        self.inspect(commands)

    def test_nested_build_response_files_are_expanded_and_recorded(self):
        inner = self.build / "inner flags.rsp"
        outer = self.build / "outer flags.rsp"
        inner.write_text("-mno-disable-hardware-atomics", encoding="utf-8")
        outer.write_text(shlex.join(["-mdisable-hardware-atomics", "@" + inner.as_posix()]), encoding="utf-8")
        commands = copy.deepcopy(self.commands)
        commands[0] = self.command(self.SOURCES[0], ["@" + outer.as_posix()])
        self.inspect(commands)
        selected = json.loads((self.output / "selected-camera-compile-commands.json").read_text())
        entry = next(item for item in selected["entries"] if item["sourceRelative"] == self.SOURCES[0])
        self.assertIn("-mno-disable-hardware-atomics", entry["expandedArguments"])
        self.assertFalse(any(item.startswith("@") for item in entry["expandedArguments"]))
        for response in (inner, outer):
            recorded = selected["responseFiles"][response.relative_to(self.root).as_posix()]
            self.assertEqual(recorded["sha256"], firmware_ci.digest(response))
            self.assertEqual(recorded["text"], response.read_text())

    def test_each_selected_source_must_be_compiled_exactly_once(self):
        for index, source in enumerate(self.SOURCES):
            for duplicate in (False, True):
                with self.subTest(source=source, duplicate=duplicate):
                    commands = copy.deepcopy(self.commands)
                    if duplicate:
                        commands.append(copy.deepcopy(commands[index]))
                    else:
                        commands.pop(index)
                    with self.assertRaises(RuntimeError):
                        self.inspect(commands)

    def test_original_managed_sources_cannot_be_compiled(self):
        for source in self.MANAGED:
            with self.subTest(source=source), self.assertRaises(RuntimeError):
                self.inspect(self.commands + [self.command(source)])

    def test_diagnostics_need_the_last_effective_native_atomic_flag(self):
        for flags in ([], ["-mdisable-hardware-atomics"],
                      ["-mno-disable-hardware-atomics", "-mdisable-hardware-atomics"]):
            with self.subTest(flags=flags):
                commands = copy.deepcopy(self.commands)
                commands[0] = self.command(self.SOURCES[0], flags)
                with self.assertRaises(RuntimeError):
                    self.inspect(commands)

    def test_other_selected_translation_units_cannot_enable_native_atomics(self):
        for index in range(1, len(self.SOURCES)):
            with self.subTest(source=self.SOURCES[index]):
                commands = copy.deepcopy(self.commands)
                commands[index] = self.command(self.SOURCES[index], ["-mno-disable-hardware-atomics"])
                with self.assertRaises(RuntimeError):
                    self.inspect(commands)

    def test_other_selected_translation_units_must_explicitly_disable_native_atomics(self):
        for index in range(1, len(self.SOURCES)):
            with self.subTest(source=self.SOURCES[index]):
                commands = copy.deepcopy(self.commands)
                commands[index] = self.command(self.SOURCES[index], [])
                with self.assertRaisesRegex(RuntimeError, "global atomic workaround"):
                    self.inspect(commands)

    def test_response_files_cannot_escape_build_or_be_missing(self):
        outside = self.root / "outside.rsp"
        outside.write_text("-mno-disable-hardware-atomics", encoding="utf-8")
        for response in (outside, self.build / "missing.rsp"):
            with self.subTest(response=response):
                commands = copy.deepcopy(self.commands)
                commands[0] = self.command(self.SOURCES[0], ["@" + response.as_posix()])
                with self.assertRaises(RuntimeError):
                    self.inspect(commands)

    def test_response_cycles_oversize_and_excessive_nesting_are_rejected(self):
        cyclic = self.build / "cycle.rsp"
        cyclic.write_text(shlex.join(["@" + cyclic.as_posix()]), encoding="utf-8")
        oversized = self.build / "oversized.rsp"
        oversized.write_text(" " * (64 * 1024 + 1), encoding="utf-8")
        nested = [self.build / f"depth-{index}.rsp" for index in range(6)]
        for index, response in enumerate(nested):
            response.write_text(shlex.join(["@" + nested[index + 1].as_posix()]) if index + 1 < len(nested)
                                else "-mno-disable-hardware-atomics", encoding="utf-8")
        for response in (cyclic, oversized, nested[0]):
            with self.subTest(response=response):
                commands = copy.deepcopy(self.commands)
                commands[0] = self.command(self.SOURCES[0], ["@" + response.as_posix()])
                with self.assertRaises(RuntimeError):
                    self.inspect(commands)

    def test_missing_linked_report_is_rejected(self):
        self.report_path.unlink()
        with self.assertRaises(RuntimeError):
            self.inspect()

    def test_failed_or_mismatched_linked_reports_are_rejected(self):
        for field, value in (("success", False), ("camera_teardown_link_verified", False),
                             ("elf_sha256", "0" * 64), ("sdkconfig_sha256", "0" * 64),
                             ("target", "esp32"), ("idf_version", "6.0.1")):
            with self.subTest(field=field):
                report = copy.deepcopy(self.report)
                report[field] = value
                self.write_report(report)
                with self.assertRaises(RuntimeError):
                    self.inspect()

    def test_report_storage_and_recorder_bounds_are_rejected(self):
        changes = (("storage", "size", 535), ("storage", "address", 0x3FC88001),
                   ("storage", "address", 0x3FC87FFC), ("storage", "address", 0x3FCFFFFC),
                   ("recorder", "address", 0x42000000), ("recorder", "size", 0),
                   ("recorder", "address", 0x403DFFFC))
        for section, field, value in changes:
            with self.subTest(section=section, field=field, value=value):
                report = copy.deepcopy(self.report)
                report[section][field] = value
                self.write_report(report)
                with self.assertRaises(RuntimeError):
                    self.inspect()

    def test_report_requires_one_cas_and_no_calls_or_backward_branches(self):
        for field, value in (("native_cas_count", 0), ("native_cas_count", 2),
                             ("calls", ["unexpected-call"]),
                             ("backward_branches", ["unexpected-loop"])):
            with self.subTest(field=field, value=value):
                report = copy.deepcopy(self.report)
                report["generated_code"][field] = value
                self.write_report(report)
                with self.assertRaises(RuntimeError):
                    self.inspect()

    def test_global_workaround_and_s3_config_must_remain_enabled(self):
        original = self.config.read_text()
        for line in original.splitlines():
            with self.subTest(line=line):
                self.config.write_text(original.replace(line + "\n", ""), encoding="utf-8")
                report = copy.deepcopy(self.report)
                report["sdkconfig_sha256"] = firmware_ci.digest(self.config)
                self.write_report(report)
                with self.assertRaises(RuntimeError):
                    self.inspect()



class HeadlessComponentExclusionTests(unittest.TestCase):
    VALID_COMPONENTS = [
        "freertos", "esp_wifi", "nvs_flash", "espressif__mqtt", "espressif__cjson",
        "espressif__mdns", "espressif__led_strip", "espressif__button",
        "rodak_ota_state", "rodakos_hal_boards", "esp_board_manager", "gen_bmgr_codes",
        "rodakos_core", "rodakos_cloud", "rodakos_iot_kit", "main",
    ]

    def test_clean_headless_component_list_is_accepted_on_all_three_boards(self):
        for board_name, _ in firmware_ci.HEADLESS_CI_BOARDS:
            with self.subTest(board=board_name):
                firmware_ci.verify_headless_build_components(list(self.VALID_COMPONENTS), board_name)

    def test_any_heavy_ui_voice_rtc_camera_or_usb_component_is_rejected(self):
        forbidden_samples = (
            "lvgl__lvgl",
            "espressif__esp_lvgl_port",
            "espressif__esp-sr",
            "esp_peer",
            "espressif__esp_video",
            "espressif__tinyusb",
            "espressif__esp_tinyusb",
        )
        for board_name, _ in firmware_ci.HEADLESS_CI_BOARDS:
            for forbidden in forbidden_samples:
                with self.subTest(board=board_name, forbidden=forbidden):
                    with self.assertRaisesRegex(RuntimeError, "forbidden heavy UI/media components"):
                        firmware_ci.verify_headless_build_components(
                            [*self.VALID_COMPONENTS, forbidden], board_name
                        )


def write_lock_subset(directory, keys):
    """The tracked lock reduced to `keys`, as the component manager writes an isolated build lock."""
    lock = yaml.safe_load((firmware_ci.ROOT / "dependencies.lock").read_bytes())
    lock["dependencies"] = {key: entry for key, entry in lock["dependencies"].items() if key in keys}
    path = Path(directory) / "dependencies.lock"
    path.write_text(yaml.safe_dump(lock, sort_keys=False), encoding="utf-8")
    return path


class BoardDeviceComponentTests(unittest.TestCase):
    """PCA9557 and GT911 belong to BigSmart's generated board devices, never to a Stage A feature."""

    def test_headless_boards_reject_board_devices_under_every_spelling(self):
        for board_name, _ in firmware_ci.HEADLESS_CI_BOARDS:
            for leaked in ("esp_io_expander_pca9557", "espressif__esp_lcd_touch_gt911", "esp_lcd_touch_gt911",
                           "idf::esp_io_expander_pca9557"):
                with self.subTest(board=board_name, leaked=leaked):
                    with self.assertRaisesRegex(RuntimeError, "pulled board device components"):
                        firmware_ci.verify_headless_build_components(
                            [*HeadlessComponentExclusionTests.VALID_COMPONENTS, leaked], board_name)

    def test_bigsmart_keeps_both_devices_and_other_boards_resolve_neither(self):
        names = ["rodakos_hal_boards", "esp_io_expander_pca9557", "espressif__esp_lcd_touch_gt911"]
        self.assertEqual(firmware_ci.board_device_problems("rymcu_bigsmart", names), [])
        self.assertEqual(firmware_ci.board_device_problems("rymcu_bigsmart", names[:2]),
                         ["board rymcu_bigsmart lacks board device component espressif__esp_lcd_touch_gt911"])
        self.assertEqual(firmware_ci.board_device_problems(firmware_ci.PROBE_BOARD, ["rodakos_hal_boards"]), [])
        self.assertEqual(
            firmware_ci.board_device_problems(firmware_ci.PROBE_BOARD, ["espressif/esp_lcd_touch_gt911"]),
            [f"board {firmware_ci.PROBE_BOARD} resolved board device component espressif__esp_lcd_touch_gt911 "
             "as ['espressif/esp_lcd_touch_gt911']"])

    PCA_REGISTRY_FORMS = ("espressif/esp_io_expander_pca9557", "espressif__esp_io_expander_pca9557",
                          "idf::espressif__esp_io_expander_pca9557")
    PCA_FORMS = ("esp_io_expander_pca9557", "idf::esp_io_expander_pca9557", *PCA_REGISTRY_FORMS)

    def test_every_pca9557_form_is_a_board_device_off_bigsmart(self):
        for leaked in self.PCA_FORMS:
            with self.subTest(leaked=leaked):
                self.assertEqual(
                    firmware_ci.board_device_problems(firmware_ci.PROBE_BOARD, ["rodakos_hal_boards", leaked]),
                    [f"board {firmware_ci.PROBE_BOARD} resolved board device component esp_io_expander_pca9557 "
                     f"as ['{leaked}']"])
                for board_name, _ in firmware_ci.HEADLESS_CI_BOARDS:
                    with self.assertRaisesRegex(RuntimeError, r"pulled board device components: "
                                                              r"\['esp_io_expander_pca9557'\]"):
                        firmware_ci.verify_headless_build_components(
                            [*HeadlessComponentExclusionTests.VALID_COMPONENTS, leaked], board_name)

    def test_registry_pca9557_cannot_stand_in_for_bigsmart_local_edge(self):
        gt911 = "espressif__esp_lcd_touch_gt911"
        for substitute in self.PCA_REGISTRY_FORMS:
            with self.subTest(substitute=substitute):
                self.assertEqual(
                    firmware_ci.board_device_problems("rymcu_bigsmart", ["rodakos_hal_boards", substitute, gt911]),
                    ["board rymcu_bigsmart lacks board device component esp_io_expander_pca9557",
                     "board rymcu_bigsmart resolved a Registry substitute for local board device component "
                     f"esp_io_expander_pca9557 as ['{substitute}']"])
                self.assertEqual(firmware_ci.board_device_problems(
                    "rymcu_bigsmart", ["esp_io_expander_pca9557", substitute, gt911]),
                    ["board rymcu_bigsmart resolved a Registry substitute for local board device component "
                     f"esp_io_expander_pca9557 as ['{substitute}']"])

    def test_unrelated_names_are_not_board_devices(self):
        names = ["rodakos_hal_boards", "espressif__esp_io_expander", "espressif__esp_io_expander_pca9554",
                 "esp_io_expander_pca9557x", "acme__esp_io_expander_pca9557", "espressif__esp_lcd_touch"]
        self.assertEqual(firmware_ci.board_device_problems(firmware_ci.PROBE_BOARD, names), [])
        self.assertEqual(firmware_ci.board_device_problems(
            "rymcu_bigsmart", [*names, "esp_io_expander_pca9557", "espressif__esp_lcd_touch_gt911"]), [])
        firmware_ci.verify_headless_build_components(
            [*HeadlessComponentExclusionTests.VALID_COMPONENTS, *names[1:]], firmware_ci.HEADLESS_CI_BOARDS[0][0])

    def test_tracked_lock_with_a_registry_pca9557_substitute_fails_bigsmart(self):
        lock = yaml.safe_load((firmware_ci.ROOT / "dependencies.lock").read_bytes())
        entry = lock["dependencies"].pop("esp_io_expander_pca9557")
        lock["dependencies"]["espressif/esp_io_expander_pca9557"] = entry
        with tempfile.TemporaryDirectory(prefix="bigsmart-pca-lock-") as tmp:
            path = Path(tmp) / "dependencies.lock"
            path.write_text(yaml.safe_dump(lock, sort_keys=False), encoding="utf-8")
            problems = firmware_ci.board_device_problems("rymcu_bigsmart", firmware_ci.locked_component_names(path))
        self.assertEqual(problems[0], "board rymcu_bigsmart lacks board device component esp_io_expander_pca9557")
        self.assertIn("Registry substitute for local board device component esp_io_expander_pca9557", problems[1])

    def test_board_devices_are_not_owned_by_any_stage_a_feature(self):
        for _, members in firmware_ci.STAGE_A_COMPONENT_RULES:
            for name in firmware_ci.BOARD_DEVICE_COMPONENTS:
                self.assertNotIn(name, members)
        for members in firmware_ci.TRIM_REQUIRED_COMPONENTS.values():
            for name in firmware_ci.BOARD_DEVICE_COMPONENTS:
                self.assertNotIn(name, members)

    def test_tracked_lock_holds_both_bigsmart_devices_and_stripping_either_is_reported(self):
        tracked = firmware_ci.ROOT / "dependencies.lock"
        names = firmware_ci.locked_component_names(tracked)
        self.assertEqual(firmware_ci.board_device_problems("rymcu_bigsmart", names), [])
        self.assertEqual(len(firmware_ci.board_device_problems(firmware_ci.PROBE_BOARD, names)), 2)
        keys = set(yaml.safe_load(tracked.read_bytes())["dependencies"])
        with tempfile.TemporaryDirectory(prefix="bigsmart-lock-") as tmp:
            for stripped, missing in (("esp_io_expander_pca9557", "esp_io_expander_pca9557"),
                                      ("espressif/esp_lcd_touch_gt911", "espressif__esp_lcd_touch_gt911")):
                with self.subTest(stripped=stripped):
                    path = write_lock_subset(tmp, keys - {stripped})
                    self.assertEqual(
                        firmware_ci.board_device_problems("rymcu_bigsmart", firmware_ci.locked_component_names(path)),
                        [f"board rymcu_bigsmart lacks board device component {missing}"])


class HeadlessIsolatedLockTests(unittest.TestCase):
    """The headless audit reads the build's own isolated lock, not only BUILD_COMPONENTS: a board
    device locked there was resolved by the component manager even if no target linked it."""

    CLEAN_KEYS = {"espressif/mqtt", "espressif/cjson", "espressif/button", "espressif/led_strip", "idf"}

    def setUp(self):
        tmp = tempfile.TemporaryDirectory(prefix="headless-iso-lock-")
        self.addCleanup(tmp.cleanup)
        self.tmp = Path(tmp.name)

    def headless_build(self, board_name, chip, lock_keys):
        build_dir = self.tmp / board_name
        build_dir.mkdir()
        firmware_ci.write_json(build_dir / "project_description.json", {
            "target": chip, "build_components": list(HeadlessComponentExclusionTests.VALID_COMPONENTS)})
        (build_dir / "CMakeCache.txt").write_text(
            "RODAKOS_HOME_HARDWARE_TEST_POPULATION:BOOL=OFF\nRODAKOS_RELEASE_TESTS:BOOL=OFF\n"
            "RODAKOS_QEMU_SMOKE:BOOL=OFF\n"
            "RODAK_OTA_FAULT_INJECTION_PHASE:STRING=\n", encoding="utf-8")
        (build_dir / "partition_table").mkdir()
        (build_dir / "partition_table/partition-table.bin").write_bytes(partition_table(PARTITIONS_4M))
        (build_dir / "rodakos.bin").write_bytes(b"\xe9 headless fixture image")
        if lock_keys is not None:
            write_lock_subset(build_dir, lock_keys)
        return build_dir

    def inspect(self, build_dir, board_name, chip):
        with patch.object(firmware_ci, "run", lambda *args, **kwargs: None):
            return firmware_ci.inspect_headless_build(build_dir, board_name, chip, self.tmp, self.tmp / "out")

    def targets(self):
        return [*firmware_ci.HEADLESS_CI_BOARDS, *((name, chip) for name, _, chip in firmware_ci.HEADLESS_CI_PRODUCTS)]

    def test_clean_isolated_lock_passes_every_headless_target(self):
        for name, chip in self.targets():
            with self.subTest(target=name):
                evidence = self.inspect(self.headless_build(name, chip, self.CLEAN_KEYS), name, chip)
                self.assertEqual(evidence["board"], name)

    def test_qemu_smoke_build_or_mislabeled_image_fails_normal_audit(self):
        name, chip = "rymcu_esp32s3_devkitc_1", "esp32s3"
        build = self.headless_build(name, chip, self.CLEAN_KEYS)
        cache = build / "CMakeCache.txt"
        normal = cache.read_text(encoding="utf-8")
        cache.write_text(normal.replace("RODAKOS_QEMU_SMOKE:BOOL=OFF", "RODAKOS_QEMU_SMOKE:BOOL=ON"),
                         encoding="utf-8")
        with self.assertRaisesRegex(RuntimeError, "Unexpected build flavor: RODAKOS_QEMU_SMOKE"):
            self.inspect(build, name, chip)
        cache.write_text(normal, encoding="utf-8")
        (build / "rodakos.bin").write_bytes(b"\xe9\x00RODAKOS_QEMU_SMOKE_METRICS rounds=%u\x00")
        with self.assertRaisesRegex(RuntimeError, "Test marker RODAKOS_QEMU_SMOKE_METRICS"):
            self.inspect(build, name, chip)

    @unittest.skipUnless(shutil.which("pwsh"), "PowerShell is not on PATH")
    def test_flash_dry_run_rejects_qemu_image_even_with_other_test_overrides(self):
        build = self.headless_build("rymcu_esp32s3_devkitc_1", "esp32s3", self.CLEAN_KEYS)
        (build / "rodakos.bin").write_bytes(b"\xe9\x00RODAKOS_QEMU_SMOKE_METRICS rounds=%u\x00")
        idf = self.tmp / "idf"
        for path in (build / "bootloader/bootloader.bin", build / "ota_data_initial.bin", build / "flasher_args.json",
                     idf / "tools/tools.json", idf / "components/partition_table/parttool.py"):
            path.parent.mkdir(parents=True, exist_ok=True)
            path.touch()
        (idf / "tools/cmake").mkdir()
        (idf / "tools/cmake/version.cmake").write_text(
            "set(IDF_VERSION_MAJOR 6)\nset(IDF_VERSION_MINOR 0)\nset(IDF_VERSION_PATCH 2)\n", encoding="utf-8")
        result = subprocess.run(
            ["pwsh", "-NoProfile", "-NonInteractive", "-File", firmware_ci.ROOT / "flash_rodakos.ps1",
             "-BuildDir", build, "-DryRun", "-AllowHomeHardwareTestPopulation", "-AllowReleaseFaultInjection"],
            env={**os.environ, "IDF_PATH": str(idf)}, capture_output=True, timeout=20)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn(b"RODAKOS_QEMU_SMOKE=OFF", result.stderr)

    def test_each_board_device_in_the_isolated_lock_fails_every_headless_target(self):
        for name, chip in self.targets():
            for leaked, spelled in (("esp_io_expander_pca9557", "esp_io_expander_pca9557"),
                                    ("espressif/esp_lcd_touch_gt911", "espressif/esp_lcd_touch_gt911")):
                with self.subTest(target=name, leaked=leaked):
                    build_dir = self.headless_build(f"{name}-{leaked.replace('/', '_')}", chip,
                                                    self.CLEAN_KEYS | {leaked})
                    with self.assertRaisesRegex(RuntimeError, rf"Headless board {re.escape(name)} locked board "
                                                              rf"device components: .*'{re.escape(spelled)}'"):
                        self.inspect(build_dir, name, chip)

    def test_registry_pca9557_in_the_isolated_lock_fails_every_headless_target(self):
        for name, chip in self.targets():
            with self.subTest(target=name):
                build_dir = self.headless_build(f"{name}-registry-pca", chip, self.CLEAN_KEYS)
                lock_path = build_dir / "dependencies.lock"
                lock = yaml.safe_load(lock_path.read_bytes())
                lock["dependencies"]["espressif/esp_io_expander_pca9557"] = {"source": {"type": "service"},
                                                                             "version": "0.1.0"}
                lock_path.write_text(yaml.safe_dump(lock, sort_keys=False), encoding="utf-8")
                with self.assertRaisesRegex(RuntimeError, rf"Headless board {re.escape(name)} locked board device "
                                                          r"components: .*'espressif/esp_io_expander_pca9557'"):
                    self.inspect(build_dir, name, chip)

    def test_missing_isolated_lock_fails_closed(self):
        name, chip = firmware_ci.HEADLESS_CI_BOARDS[0]
        with self.assertRaisesRegex(RuntimeError, f"Headless isolated dependencies.lock missing for {name}"):
            self.inspect(self.headless_build(name, chip, None), name, chip)


FIXTURES = firmware_ci.ROOT / "tests/product_compose/fixtures"
# Symbol spellings taken from the demangled real ESP-IDF 6.0.2 probe and Env ELFs.
SAMPLE_SYMBOLS = {
    "env_display_node": (
        "lv_init", "rodakos::ParseAht20Frame(unsigned char const*, unsigned int, rodakos::DecodedTempHumidity&)",
        "rodakos::ParseSht3xFrame(unsigned char const*, unsigned int, rodakos::DecodedTempHumidity&)"),
    "ci_mid_ui_apps_probe": (
        "RegisterRodakBuiltInApps(PhoneAppRegistry&)", "PhoneAppRegistry::Finalize()",
        "PhoneShell::RequestMode(PhoneShellMode)", "PhoneSystem::Start()",
        *(f"Register{name}App(PhoneAppRegistry&)" for name in firmware_ci.RETAINED_MID_APPS)),
    "ci_rtc_display_probe": (
        "rodakos::DisplayService::DisplayService(_lv_display_t*, rodakos::JpegEncodeGate*)",
        "rodakos::DisplayService::~DisplayService()",
        "rodakos::DisplayService::CaptureJpeg(std::vector<unsigned char, std::allocator<unsigned char> >&)",
        "rodakos::DisplayService::EncodeJpeg(unsigned char const*, unsigned int, int, int, "
        "std::vector<unsigned char, std::allocator<unsigned char> >&, rodakos::DisplayService::EncodeMetrics*)",
        "jpeg_enc_open", "rodakos::WebRtcDisplayService::WebRtcDisplayService(rodakos::DisplayService*)",
        "rodakos::WebRtcDisplayService::~WebRtcDisplayService()",
        "rodakos::WebRtcDisplayService::HandleRemoteMessage(esp_peer_msg_type_t, unsigned char const*, unsigned int)",
        *(f"{prefix}jpeg_calloc{suffix}" for prefix in ("", "__wrap_")
          for suffix in ("", "_inner", "_align", "_align_inner"))),
    "ci_miniapp_sandbox_probe": (
        "RegisterRodakBuiltInApps(PhoneAppRegistry&)", "PhoneAppRegistry::Finalize()",
        "PhoneShell::RequestMode(PhoneShellMode)", "PhoneSystem::Start()",
        "rodakos::MiniAppSandbox::LaunchFromSignedBundle(std::span<unsigned char const, 4294967295u>, "
        "rodakos::MiniAppSandboxConfig const&, _lv_obj_t*, std::__cxx11::basic_string<char, "
        "std::char_traits<char>, std::allocator<char> >&)",
        "rodakos::MiniAppSandbox::RequestEscapeTerminate()",
        "rodakos::MiniAppPhoneApp::OnCreate(PhoneAppContext&)",
        "rodakos::VerifyMiniAppPackage(std::span<unsigned char const, 4294967295u>, "
        "std::__cxx11::basic_string<char, std::char_traits<char>, std::allocator<char> > const&, "
        "std::__cxx11::basic_string<char, std::char_traits<char>, std::allocator<char> > const&, "
        "rodakos::VerifiedMiniAppPackage&, std::__cxx11::basic_string<char, "
        "std::char_traits<char>, std::allocator<char> >&)",
        "wasm_runtime_full_init",
        "wasm_runtime_terminate_exec_env",
        "esp_psram_get_size",
        *(f"Register{name}App(PhoneAppRegistry&)" for name in firmware_ci.RETAINED_MID_APPS)),
}
SDK_SAMPLE = ("freertos", "fatfs", "esp_driver_jpeg", "esp_hal_jpeg", "mbedtls", "esp_psram")
PARTITION_TYPES = {"app": 0, "data": 1}
PARTITION_SUBTYPES = {"nvs": 0x02, "ota": 0x00, "phy": 0x01, "coredump": 0x03, "ota_0": 0x10, "ota_1": 0x11}


def partition_rows_from_csv():
    rows = []
    for line in (firmware_ci.ROOT / "partitions_4m_ab.csv").read_text(encoding="utf-8").splitlines():
        if line.strip() and not line.lstrip().startswith("#"):
            name, kind, subtype, offset, size = [field.strip() for field in line.split(",")[:5]]
            rows.append((name, PARTITION_TYPES[kind], PARTITION_SUBTYPES[subtype], int(offset, 16), int(size, 16)))
    return rows


PARTITIONS_4M = partition_rows_from_csv()


def partition_table(rows):
    table = b"".join(struct.pack("<HBBII16sI", 0x50AA, kind, subtype, offset, size, name.encode(), 0)
                     for name, kind, subtype, offset, size in rows)
    return table + b"\xff" * 32


def app_records(rows):
    return firmware_ci.app_partition_records(partition_table(rows))


def stage_b_sources(features, components, config):
    """The Stage B leaf and rodakos_cloud units a real build of this resolved recipe compiles."""
    owners = {leaf: owner for _, owner, leaves in firmware_ci.STAGE_B_OWNERS for leaf in leaves}
    sources = list(firmware_ci.CLOUD_SHARED_UNITS)
    for leaf, (units, _) in firmware_ci.STAGE_B_LEAF_UNITS.items():
        if firmware_ci.stage_b_leaf_active(leaf, features, components, config, owners):
            sources.extend(units)
    for _, req_features, req_leaves, units, _ in firmware_ci.CROSS_COMPONENT_STAGE_B_UNITS:
        if (all(feature in features for feature in req_features)
                and all(config.get(leaf) == "y" and owners[leaf] in components for leaf in req_leaves)):
            sources.extend(units)
    for selectors, units, _ in firmware_ci.CLOUD_FEATURE_UNITS:
        if set(selectors) & set(features):
            sources.extend(units)
    return sources


def trim_facts(target):
    """Facts shaped like collect_trim_facts output for a passing build of `target`."""
    spec = firmware_ci.TRIM_TARGETS[target]
    features = set(spec["features"])
    components = [*firmware_ci.TRIM_CORE_COMPONENTS, *SDK_SAMPLE]
    for feature in features:
        components.extend(firmware_ci.TRIM_REQUIRED_COMPONENTS.get(feature, ()))
    components = sorted(set(components))
    sources = [spec["source"], "components/rodakos_core/phone_os/time_service.cc"]
    for gate, units, _ in firmware_ci.GATED_TRANSLATION_UNITS:
        if all(feature in features for feature in gate):
            sources.extend(units)
    cache = {"RODAKOS_BOARD": firmware_ci.PROBE_BOARD, "RODAKOS_AMEND_HASH": "none",
             "RODAKOS_RELEASE_TESTS": "OFF"}
    config = dict(spec["config_on"])
    config.update({key: "n" for key in spec["config_off"]})
    sources.extend(stage_b_sources(features, components, config))
    elf_sha = "e" * 64
    receipt = None
    if spec["jpeg_context"]:
        context, callers = spec["jpeg_context"]
        receipt = {"success": True, "allocator_link_verified": True, "mode": "linked-elf", "target": "esp32s3",
                   "idf_version_assertion": "6.0.2", "scope_context": context, "scope_callers": list(callers),
                   "elf_sha256": elf_sha, "retained_callers": {"jpeg_enc_open": {"jpeg_calloc_inner": 1}}}
    return {
        "manifest": json.loads((firmware_ci.ROOT / spec["manifest"]).read_text(encoding="utf-8")),
        "cache": dict(cache), "expected_cache": dict(cache),
        "gen_board": firmware_ci.PROBE_BOARD, "amend_stamp": "none",
        "config_defaults": ["/w/components/gen_bmgr_codes/board_manager.defaults",
                            "/w/sdkconfig.defaults.headless", "/w/" + spec["user_defaults"]],
        "components": components, "aliases": {name: f"idf::{name}" for name in components},
        "lock_names": ["idf", "espressif/cjson", "lvgl/lvgl"], "lock_services": {}, "root_lock_services": {},
        "sdkconfig": config, "sources": sources,
        "header_deps": [*sources, "/w/rodakos_modules/rodakos_ui/phone_ui/phone_ui.h",
                        "/idf/components/fatfs/src/ff.h"],
        "objects": [{"output": f"esp-idf/x/CMakeFiles/__idf_x.dir/{source}.obj", "source": source,
                     "deps": 3, "first_dep": source, "object": "present", "dep_state": "VALID"}
                    for source in sources],
        "dep_record_count": len(sources), "dep_malformed": [], "duplicate_objects": [],
        "symbols": {name: "T" for name in SAMPLE_SYMBOLS[target]},
        "app_partitions": app_records(PARTITIONS_4M),
        "image_bytes": 1_126_912, "elf_sha256": elf_sha, "jpeg_receipt": receipt,
    }


class TrimAuditTests(unittest.TestCase):
    def assert_trim_error(self, target, facts, fragment):
        with self.assertRaises(RuntimeError) as caught:
            firmware_ci.verify_trim_facts(target, firmware_ci.TRIM_TARGETS[target], facts)
        self.assertTrue(str(caught.exception).startswith(f"Trim audit {target}: "), caught.exception)
        self.assertIn(fragment, str(caught.exception))

    def test_passing_facts_are_accepted_for_every_trimmed_target(self):
        for target in firmware_ci.TRIM_TARGETS:
            with self.subTest(target=target):
                firmware_ci.verify_trim_facts(target, firmware_ci.TRIM_TARGETS[target], trim_facts(target))

    def test_sdk_transitive_fatfs_and_jpeg_driver_are_not_rodakos_storage_or_jpeg(self):
        for target, spec in firmware_ci.TRIM_TARGETS.items():
            forbidden = firmware_ci.forbidden_components(spec["features"])
            for name in SDK_SAMPLE:
                self.assertNotIn(name, forbidden)
            self.assertIn("rodakos_storage", forbidden)
            self.assertIn("rodak_appearance", forbidden)

    def test_forbidden_components_match_exact_names_and_known_aliases_only(self):
        spellings = (("rodakos_rtc", "rodakos_rtc"), ("espressif__esp_new_jpeg", "espressif/esp_new_jpeg"),
                     ("espressif__esp_new_jpeg", "idf::espressif__esp_new_jpeg"),
                     ("espressif__esp-sr", "esp-sr"), ("rodak_appearance", "idf::rodak_appearance"))
        for name, spelling in spellings:
            with self.subTest(spelling=spelling):
                facts = trim_facts("ci_mid_ui_apps_probe")
                if "/" in spelling:
                    facts["lock_names"].append(spelling)
                elif spelling.startswith("idf::"):
                    facts["aliases"]["main"] = spelling
                else:
                    facts["components"].append(spelling)
                self.assert_trim_error("ci_mid_ui_apps_probe", facts, f"forbidden component {name}")
        facts = trim_facts("ci_mid_ui_apps_probe")
        facts["components"] += ["rodakos_rtc_extra", "my_esp_peer_helper"]
        firmware_ci.verify_trim_facts("ci_mid_ui_apps_probe", firmware_ci.TRIM_TARGETS["ci_mid_ui_apps_probe"], facts)

    def test_required_components_and_unexpected_aliases_are_reported(self):
        facts = trim_facts("ci_rtc_display_probe")
        facts["components"].remove("esp_peer")
        self.assert_trim_error("ci_rtc_display_probe", facts, "BUILD_COMPONENTS lacks ['esp_peer']")
        facts = trim_facts("env_display_node")
        facts["aliases"]["rodakos_ui"] = "idf::rodakos_ui_shadow"
        self.assert_trim_error("env_display_node", facts, "unexpected aliases ['rodakos_ui']")

    def test_light_ui_rejects_appearance_qmi_and_phone_shell_units(self):
        for unit in ("rodakos_modules/rodakos_ui/phone_os/appearance_service.cc",
                     "rodakos_modules/rodakos_ui/rodakos_adapters/qmi8658_motion_sensor.cc",
                     "rodakos_modules/rodakos_ui/phone_os/phone_shell.cc"):
            for target in ("env_display_node", "ci_rtc_display_probe"):
                with self.subTest(unit=unit, target=target):
                    facts = trim_facts(target)
                    facts["sources"].append(unit)
                    self.assert_trim_error(target, facts, f"{unit} compiled 1 times, expected 0")

    def test_enabled_gate_units_must_compile_exactly_once(self):
        facts = trim_facts("ci_mid_ui_apps_probe")
        facts["sources"].remove("rodakos_modules/rodakos_ui/phone_os/phone_app_registry.cc")
        self.assert_trim_error("ci_mid_ui_apps_probe", facts, "phone_app_registry.cc compiled 0 times, expected 1")
        facts = trim_facts("ci_rtc_display_probe")
        facts["sources"].append("rodakos_modules/rodakos_ui/phone_os/display_service.cc")
        self.assert_trim_error("ci_rtc_display_probe", facts, "display_service.cc compiled 2 times, expected 1")
        facts = trim_facts("env_display_node")
        facts["sources"].append(facts["sources"][0])
        self.assert_trim_error("env_display_node", facts, "app_main.cc compiled 2 times, expected once")

    def test_header_aliases_and_disabled_module_paths_are_not_missed(self):
        leaks = ("C:\\w\\tests\\app_model\\fakes\\phone_os\\PHONE_SHELL.H",
                 "/w/tests/themes_ui/fakes/phone_os/appearance_service.h",
                 "/w/rodakos_modules/rodakos_ui/rodakos_adapters/qmi8658_motion_sensor.h",
                 "/w/rodakos_modules/rodak_appearance/include/theme_package.h",
                 "/w/rodakos_modules/rodakos_camera/phone_os/camera_service.h",
                 # Reproduced by the independent review on real Env facts.
                 "alias/staging/remote_input_controller.h", "alias/staging/jpeg_to_image.h",
                 "build/generated/qmi8658_motion_sensor.cc")
        for leak in leaks:
            with self.subTest(leak=leak):
                facts = trim_facts("env_display_node")
                facts["header_deps"].append(leak)
                self.assert_trim_error("env_display_node", facts, "disabled headers in compiled dependencies")

    def test_every_gated_header_of_a_disabled_gate_is_reported_under_an_alias_directory(self):
        for gate, units, headers in firmware_ci.GATED_TRANSLATION_UNITS:
            if not set(gate) & {"apps", "appearance", "motion", "jpeg_alloc"}:
                continue
            for name in (*headers, *(unit.rsplit("/", 1)[-1] for unit in units)):
                with self.subTest(gate=gate, name=name):
                    facts = trim_facts("env_display_node")
                    facts["header_deps"].append("/w/alias/staging/" + name.upper())
                    self.assert_trim_error("env_display_node", facts, "disabled headers in compiled dependencies")

    def test_gated_header_lists_cover_every_header_only_their_sources_include(self):
        # Shell-only headers reached by the real mid probe's Ninja deps and absent from the Env graph.
        shell = next(headers for gate, _, headers in firmware_ci.GATED_TRANSLATION_UNITS if gate == ("ui", "apps"))
        for name in ("remote_input_controller.h", "phone_services.h", "phone_app.h", "phone_app_context.h",
                     "touch_pointer_state.h", "lunar_calendar_data.inc", "voice_overlay_model.h",
                     "button_binding_service.h", "deferred_navigation.h", "lunar_calendar.h"):
            self.assertIn(name, shell)
        jpeg = next(headers for gate, _, headers in firmware_ci.GATED_TRANSLATION_UNITS
                    if gate == ("ui", "jpeg_alloc"))
        self.assertIn("jpeg_to_image.h", jpeg)
        for _, units, headers in firmware_ci.GATED_TRANSLATION_UNITS:
            for unit in units:
                stem = unit.rsplit("/", 1)[-1].rsplit(".", 1)[0]
                header = (firmware_ci.ROOT / unit).with_suffix(".h")
                if header.is_file():
                    self.assertIn(stem + ".h", headers, unit)

    def test_light_ui_headers_are_not_overmatched(self):
        facts = trim_facts("env_display_node")
        facts["header_deps"] += ["/w/rodakos_modules/rodakos_ui/phone_ui/phone_screen.h",
                                 "/w/rodakos_modules/rodakos_ui/phone_ui/rodakos_theme.h",
                                 "/w/rodakos_modules/rodakos_ui/rodakos_adapters/backlight_adapter.h",
                                 "/idf/components/esp_driver_jpeg/include/driver/jpeg_decode.h",
                                 "/w/products/env_display_node/my_phone_shell_notes.h"]
        firmware_ci.verify_trim_facts("env_display_node", firmware_ci.TRIM_TARGETS["env_display_node"], facts)

    def test_disabled_units_are_reported_at_any_path_and_enabled_ones_only_at_their_own(self):
        for unit in ("build/generated/qmi8658_motion_sensor.cc", "alias/PHONE_SHELL.CC",
                     "products/x/appearance_service.cc", "alias/jpg/jpeg_to_image.c"):
            with self.subTest(unit=unit):
                facts = trim_facts("env_display_node")
                facts["sources"].append(unit)
                self.assert_trim_error("env_display_node", facts, "compiled 1 times, expected 0")
        facts = trim_facts("ci_mid_ui_apps_probe")
        index = facts["sources"].index("rodakos_modules/rodakos_ui/phone_os/phone_shell.cc")
        facts["sources"][index] = "alias/phone_os/phone_shell.cc"
        self.assert_trim_error("ci_mid_ui_apps_probe", facts, "compiled from alias/phone_os/phone_shell.cc")

    def test_ninja_deps_must_cover_every_compiled_c_family_object(self):
        cases = {
            "ninja deps log has no dependency records": lambda f: f.update(header_deps=[], dep_record_count=0),
            "C/C++ objects have no ninja deps record": lambda f: f["objects"][0].update(deps=0, first_dep=None),
            "do not start at their compiled source": lambda f: f["objects"][0].update(first_dep="other.c"),
            "ninja deps log is malformed": lambda f: f.update(dep_malformed=["x.obj lists 1 of #deps 2"]),
            "has no C/C++ objects": lambda f: f.update(objects=[]),
            "not files of this build directory: ['esp-idf": lambda f: f["objects"][0].update(object="missing"),
            "(outside build)": lambda f: f["objects"][0].update(object="outside build"),
            "(unassociated)": lambda f: f["objects"][0].update(object="unassociated"),
            "records are not VALID for this build": lambda f: f["objects"][0].update(dep_state="STALE"),
            "(None)": lambda f: f["objects"][0].update(dep_state=None),
            "compiles several sources into one object":
                lambda f: f.update(duplicate_objects=["esp-idf/x/a.c.obj <- ['a.c', 'b.c']"]),
        }
        for fragment, mutate in cases.items():
            with self.subTest(fragment=fragment):
                facts = trim_facts("env_display_node")
                mutate(facts)
                self.assert_trim_error("env_display_node", facts, fragment)

    def test_assembly_objects_without_a_depfile_are_accepted(self):
        facts = trim_facts("env_display_node")
        facts["objects"].append({"output": "esp-idf/xtensa/CMakeFiles/__idf_xtensa.dir/xtensa_vectors.S.obj",
                                 "source": "/idf/components/xtensa/xtensa_vectors.S", "deps": 0, "first_dep": None,
                                 "object": "present", "dep_state": None})
        firmware_ci.verify_trim_facts("env_display_node", firmware_ci.TRIM_TARGETS["env_display_node"], facts)

    def test_elf_definitions_of_disabled_features_are_rejected(self):
        cases = (("env_display_node", "rodakos::AppearanceService::Start()"),
                 ("env_display_node", "rodakos::Qmi8658MotionSensor::Read()"),
                 ("env_display_node", "PhoneShell::RequestMode(PhoneShellMode)"),
                 ("ci_mid_ui_apps_probe", "rodakos::WebRtcDisplayService::Stop()"),
                 ("ci_mid_ui_apps_probe", "jpeg_enc_open"),
                 ("ci_mid_ui_apps_probe", "esp_psram_get_size"),
                 ("ci_rtc_display_probe", "RegisterRodakBuiltInApps(PhoneAppRegistry&)"),
                 ("ci_rtc_display_probe", "rodakos::WebRtcCameraService::Start()"))
        for target, symbol in cases:
            with self.subTest(target=target, symbol=symbol):
                facts = trim_facts(target)
                facts["symbols"][symbol] = "T"
                self.assert_trim_error(target, facts, "ELF defines forbidden")

    def test_required_definitions_and_exact_app_set(self):
        facts = trim_facts("ci_rtc_display_probe")
        del facts["symbols"]["rodakos::WebRtcDisplayService::~WebRtcDisplayService()"]
        self.assert_trim_error("ci_rtc_display_probe", facts, "ELF lacks a definition")
        facts = trim_facts("ci_mid_ui_apps_probe")
        del facts["symbols"]["RegisterWolApp(PhoneAppRegistry&)"]
        self.assert_trim_error("ci_mid_ui_apps_probe", facts, "registered apps")
        facts = trim_facts("ci_mid_ui_apps_probe")
        facts["symbols"]["RegisterThemesApp(PhoneAppRegistry&)"] = "T"
        self.assert_trim_error("ci_mid_ui_apps_probe", facts, "RegisterThemesApp")

    def test_sdkconfig_recipe_is_enforced(self):
        cases = (("ci_mid_ui_apps_probe", "CONFIG_SPIRAM", "y", "must be off"),
                 ("env_display_node", "CONFIG_RODAKOS_UI_CJK_FONT", "y", "must be off"),
                 ("ci_mid_ui_apps_probe", "CONFIG_MBEDTLS_SSL_DTLS_SRTP", "y", "must be off"),
                 ("ci_rtc_display_probe", "CONFIG_MBEDTLS_X509_CREATE_C", "n", "expected 'y'"),
                 ("env_display_node", "CONFIG_ESP_BOARD_DEV_DISPLAY_LCD_SUPPORT", "n", "expected 'y'"),
                 ("ci_rtc_display_probe", "CONFIG_PARTITION_TABLE_CUSTOM_FILENAME", '"partitions_16m.csv"',
                  "expected"))
        for target, key, value, fragment in cases:
            with self.subTest(target=target, key=key):
                facts = trim_facts(target)
                facts["sdkconfig"][key] = value
                self.assert_trim_error(target, facts, fragment)

    def test_both_4m_slots_are_checked_against_the_real_partition_capacity(self):
        facts = trim_facts("env_display_node")
        facts["image_bytes"] = firmware_ci.PARTITION_4M_OTA0_MAX_BYTES + 1
        self.assert_trim_error("env_display_node", facts, "exceeds ota_0")
        self.assert_trim_error("env_display_node", facts, "exceeds ota_1")

    def test_app_partition_set_must_be_exactly_the_approved_pair(self):
        rows = [row for row in PARTITIONS_4M]
        cases = {
            "unapproved app partition ota_2": rows + [("ota_2", 0, 0x12, 0x3D0000, 0x10000)],
            "unapproved app partition factory": rows + [("factory", 0, 0x00, 0x3D0000, 0x10000)],
            "unapproved app partition test": rows + [("test", 0, 0x20, 0x3D0000, 0x10000)],
            "unapproved app partition app_0x05": rows + [("odd", 0, 0x05, 0x3D0000, 0x10000)],
            "app partition ota_0 appears 2 times": rows + [("other", 0, 0x10, 0x3D0000, 0x1D0000)],
            "partition ota_1 is missing": [row for row in rows if row[0] != "ota_1"],
            "partition ota_0 is missing": [row for row in rows if row[0] != "ota_0"],
            "partition ota_0 is ota_0@0x30000": [(*row[:3], 0x30000, row[4]) if row[0] == "ota_0" else row
                                                 for row in rows],
            "partition ota_1 is ota_1@0x1f0000/0x1c0000": [(*row[:4], 0x1C0000) if row[0] == "ota_1" else row
                                                           for row in rows],
            "partition ota_1 is renamed@0x1f0000": [("renamed", *row[1:]) if row[0] == "ota_1" else row
                                                    for row in rows],
        }
        for fragment, table_rows in cases.items():
            with self.subTest(fragment=fragment):
                facts = trim_facts("env_display_node")
                facts["app_partitions"] = app_records(table_rows)
                self.assert_trim_error("env_display_node", facts, fragment)

    def test_non_app_partitions_keep_their_existing_handling(self):
        facts = trim_facts("env_display_node")
        facts["app_partitions"] = app_records(PARTITIONS_4M + [("extra", 1, 0x81, 0x3D0000, 0x10000)])
        firmware_ci.verify_trim_facts("env_display_node", firmware_ci.TRIM_TARGETS["env_display_node"], facts)

    def test_jpeg_receipt_must_be_the_display_context_for_this_elf(self):
        for key, value in (("scope_context", "full"), ("success", False), ("elf_sha256", "0" * 64),
                           ("scope_callers", ["DisplayService::EncodeJpeg", "CameraService::CaptureJpeg"]),
                           ("retained_callers", {})):
            with self.subTest(key=key):
                facts = trim_facts("ci_rtc_display_probe")
                facts["jpeg_receipt"][key] = value
                self.assert_trim_error("ci_rtc_display_probe", facts, "POST_BUILD JPEG receipt")
        facts = trim_facts("ci_rtc_display_probe")
        facts["jpeg_receipt"] = None
        self.assert_trim_error("ci_rtc_display_probe", facts, "POST_BUILD JPEG receipt")
        facts = trim_facts("env_display_node")
        facts["jpeg_receipt"] = {"success": True}
        self.assert_trim_error("env_display_node", facts, "without jpeg_alloc")

    def test_identity_and_isolation_drift_is_reported(self):
        facts = trim_facts("ci_rtc_display_probe")
        facts["cache"]["RODAKOS_RELEASE_TESTS"] = "ON"
        self.assert_trim_error("ci_rtc_display_probe", facts, "CMakeCache RODAKOS_RELEASE_TESTS")
        facts = trim_facts("ci_rtc_display_probe")
        facts["amend_stamp"] = "8f1f"
        self.assert_trim_error("ci_rtc_display_probe", facts, "Board Manager generated")
        facts = trim_facts("ci_mid_ui_apps_probe")
        facts["config_defaults"].append("/w/products/env_display_node/other.defaults")
        self.assert_trim_error("ci_mid_ui_apps_probe", facts, "last sdkconfig defaults layer")
        facts = trim_facts("ci_mid_ui_apps_probe")
        facts["lock_services"] = {"espressif/cjson": ("1.7.19", "a")}
        facts["root_lock_services"] = {"espressif/cjson": ("1.7.19", "b")}
        self.assert_trim_error("ci_mid_ui_apps_probe", facts, "differs from the tracked lock")

    def test_every_problem_is_reported_in_one_error(self):
        facts = trim_facts("ci_mid_ui_apps_probe")
        facts["components"].append("rodakos_rtc")
        facts["sdkconfig"]["CONFIG_SPIRAM"] = "y"
        facts["symbols"]["jpeg_enc_open"] = "T"
        with self.assertRaises(RuntimeError) as caught:
            firmware_ci.verify_trim_facts("ci_mid_ui_apps_probe",
                                          firmware_ci.TRIM_TARGETS["ci_mid_ui_apps_probe"], facts)
        for fragment in ("forbidden component rodakos_rtc", "CONFIG_SPIRAM", "jpeg_enc_open"):
            self.assertIn(fragment, str(caught.exception))

    def test_board_device_components_fail_every_trimmed_target(self):
        for target in firmware_ci.TRIM_TARGETS:
            for leaked, field in (("espressif__esp_lcd_touch_gt911", "components"),
                                  ("esp_io_expander_pca9557", "lock_names"),
                                  ("espressif__esp_io_expander_pca9557", "components"),
                                  ("espressif/esp_io_expander_pca9557", "lock_names")):
                with self.subTest(target=target, leaked=leaked):
                    facts = trim_facts(target)
                    facts[field] = [*facts[field], leaked]
                    if field == "components":
                        facts["aliases"][leaked] = f"idf::{leaked}"
                    device = "espressif__esp_lcd_touch_gt911" if "gt911" in leaked else "esp_io_expander_pca9557"
                    self.assert_trim_error(target, facts, f"resolved board device component {device}")

    def test_cross_recipe_negative_controls_need_content_failures(self):
        facts = {target: trim_facts(target) for target in firmware_ci.TRIM_TARGETS}
        results = firmware_ci.cross_negative_controls(facts)
        self.assertEqual(len(results), 12)
        for forbidden_sym in ("aot_load_from_sections", "jit_compile_module"):
            mutated = trim_facts("ci_miniapp_sandbox_probe")
            mutated["symbols"][forbidden_sym] = "T"
            self.assert_trim_error("ci_miniapp_sandbox_probe", mutated, "ELF defines forbidden")
        same = {target: trim_facts("ci_mid_ui_apps_probe") for target in ("ci_mid_ui_apps_probe", "copy")}
        with patch.dict(firmware_ci.TRIM_TARGETS, {"copy": firmware_ci.TRIM_TARGETS["ci_mid_ui_apps_probe"]}):
            with self.assertRaisesRegex(RuntimeError, "passed the"):
                firmware_ci.cross_negative_controls(same)


class StageBAuditTests(unittest.TestCase):
    """Mutations of resolved configuration, compiled sources and ELF definitions, independent of
    the passing facts: each one must be reported on the target it breaks."""

    def assert_trim_error(self, target, facts, fragment):
        with self.assertRaises(RuntimeError) as caught:
            firmware_ci.verify_trim_facts(target, firmware_ci.TRIM_TARGETS[target], facts)
        self.assertIn(fragment, str(caught.exception))

    def test_owner_table_restates_the_root_cmake_owner_rules(self):
        root = (firmware_ci.ROOT / "CMakeLists.txt").read_text(encoding="utf-8")
        table = root[root.index("set(_rodak_kconfig_owners"):]
        table = table[: table.index("\n)\n")]
        rules = {prefix: (owner, tuple(leaves.split("|")) if leaves else ())
                 for prefix, owner, leaves in re.findall(r'"(CONFIG_[A-Z0-9_]+):([a-z0-9_]+):([^"]*)"', table)}
        # Every root rule, the Board Manager ADC owner included, and nothing else.
        self.assertEqual(rules["CONFIG_ESP_BOARD_PERIPH_ADC_SUPPORT"],
                         ("esp_board_manager", ("CONFIG_ESP_BOARD_PERIPH_ADC_SUPPORT",)))
        self.assertEqual(rules, {prefix: (owner, leaves) for prefix, owner, leaves in firmware_ci.STAGE_B_OWNERS})
        self.assertEqual(len(rules), len(firmware_ci.STAGE_B_OWNERS))

    def test_leaf_units_restate_their_owner_cmake_gates(self):
        sources = {
            "rodakos_iot_kit": "rodakos_modules/rodakos_iot_kit/CMakeLists.txt",
            "rodakos_storage": "rodakos_modules/rodakos_storage/CMakeLists.txt",
            "rodakos_ui": "rodakos_modules/rodakos_fonts/CMakeLists.txt",
            "rodakos_audio": "rodakos_modules/rodakos_audio/CMakeLists.txt",
            "rodakos_camera": "rodakos_modules/rodakos_camera/CMakeLists.txt",
            "rodakos_voice": "rodakos_modules/rodakos_voice/CMakeLists.txt",
            "rodakos_apps": "rodakos_modules/rodakos_apps/CMakeLists.txt",
            "rodakos_cloud": "components/rodakos_cloud/CMakeLists.txt",
        }
        owners = {leaf: owner for _, owner, leaves in firmware_ci.STAGE_B_OWNERS for leaf in leaves}
        for leaf, (units, patterns) in firmware_ci.STAGE_B_LEAF_UNITS.items():
            with self.subTest(leaf=leaf):
                self.assertTrue(patterns)
                cmake = (firmware_ci.ROOT / sources[owners[leaf]]).read_text(encoding="utf-8")
                self.assertIn(leaf.removeprefix("CONFIG_RODAKOS_").split("_", 1)[1], cmake)
                for unit in units:
                    self.assertTrue((firmware_ci.ROOT / unit).is_file(), unit)
                    self.assertIn(unit.split("/", 2)[2], cmake)
        cloud = (firmware_ci.ROOT / "components/rodakos_cloud/CMakeLists.txt").read_text(encoding="utf-8")
        for selectors, units, _ in firmware_ci.CLOUD_FEATURE_UNITS:
            for unit in units:
                block = cloud[: cloud.index('"' + unit.rsplit("/", 2)[-2] + "/" + unit.rsplit("/", 1)[-1] + '"')]
                self.assertIn(f'"{selectors[0]}" IN_LIST _rodak_cloud_features', block.rsplit("if(", 1)[-1], unit)
        for unit in firmware_ci.CLOUD_SHARED_UNITS:
            self.assertIn('"' + unit.split("/", 2)[2] + '"', cloud[: cloud.index("# Leaf services whose")])

    def test_owner_missing_disabled_and_orphan_symbols_are_rejected(self):
        cases = (
            ("env_display_node", lambda f: f["sdkconfig"].pop("CONFIG_RODAKOS_IOT_DRIVER_SSD1306"),
             "Stage B owner rodakos_iot_kit is built but ['CONFIG_RODAKOS_IOT_DRIVER_SSD1306']"),
            ("ci_mid_ui_apps_probe", lambda f: f["sdkconfig"].pop("CONFIG_RODAKOS_APP_WOL"),
             "Stage B owner rodakos_apps is built but ['CONFIG_RODAKOS_APP_WOL']"),
            ("ci_rtc_display_probe", lambda f: f["sdkconfig"].pop("CONFIG_RODAKOS_UI_LUNAR_FONT"),
             "Stage B owner rodakos_ui is built but ['CONFIG_RODAKOS_UI_LUNAR_FONT']"),
            ("ci_rtc_display_probe", lambda f: f["sdkconfig"].pop("CONFIG_RODAKOS_CLOUD_SERIAL_PROVISIONING"),
             "Stage B owner rodakos_cloud is built but ['CONFIG_RODAKOS_CLOUD_SERIAL_PROVISIONING']"),
            ("ci_rtc_display_probe", lambda f: f["sdkconfig"].update(CONFIG_RODAKOS_APP_CLOCK="n"),
             "Stage B symbols ['CONFIG_RODAKOS_APP_CLOCK'] are resolved without their owner rodakos_apps"),
            ("ci_mid_ui_apps_probe", lambda f: f["sdkconfig"].update(CONFIG_RODAKOS_IOT_DRIVER_AHT20="n"),
             "are resolved without their owner rodakos_iot_kit"),
            ("env_display_node", lambda f: f["sdkconfig"].update(CONFIG_RODAKOS_WAKE_CHIME="y"),
             "are resolved without their owner rodakos_voice"),
            ("env_display_node", lambda f: f["sdkconfig"].update(CONFIG_RODAKOS_DISPLAY_EXTRA="y"),
             "resolved ['CONFIG_RODAKOS_DISPLAY_EXTRA'] have no Stage B owner"),
            ("env_display_node", lambda f: f["sdkconfig"].update(CONFIG_ESP_BOARD_PERIPH_ADC_SUPPORT="y"),
             "Board Manager ADC is on but CONFIG_RODAKOS_BATTERY_ADC is not resolved"),
            ("env_display_node", lambda f: f["sdkconfig"].update(CONFIG_RODAKOS_BATTERY_ADC="y"),
             "CONFIG_RODAKOS_BATTERY_ADC is on without CONFIG_ESP_BOARD_PERIPH_ADC_SUPPORT"),
            ("ci_mid_ui_apps_probe", lambda f: f["components"].remove("rodakos_apps"),
             "Stage B symbols ['CONFIG_RODAKOS_APP_ASSISTANT'"),
        )
        for target, mutate, fragment in cases:
            with self.subTest(target=target, fragment=fragment):
                facts = trim_facts(target)
                mutate(facts)
                self.assert_trim_error(target, facts, fragment)

    def test_every_default_y_app_leaf_is_enforced_with_its_unit_and_registration(self):
        for leaf, app in firmware_ci.APP_LEAF_APPS.items():
            units, _ = firmware_ci.STAGE_B_LEAF_UNITS[leaf]
            with self.subTest(leaf=leaf, mutation="leaf off"):
                facts = trim_facts("ci_mid_ui_apps_probe")
                facts["sdkconfig"][leaf] = "n"
                self.assert_trim_error("ci_mid_ui_apps_probe", facts, f"sdkconfig {leaf}='n', expected 'y'")
            with self.subTest(leaf=leaf, mutation="unit missing"):
                facts = trim_facts("ci_mid_ui_apps_probe")
                facts["sources"].remove(units[0])
                self.assert_trim_error("ci_mid_ui_apps_probe", facts, f"{units[0]} compiled 0 times, expected 1")
            with self.subTest(leaf=leaf, mutation="registration missing"):
                facts = trim_facts("ci_mid_ui_apps_probe")
                del facts["symbols"][f"Register{app}App(PhoneAppRegistry&)"]
                self.assert_trim_error("ci_mid_ui_apps_probe", facts, "registered base apps")

    def test_mid_registry_is_exactly_eight_and_follows_the_leaves(self):
        facts = trim_facts("ci_mid_ui_apps_probe")
        self.assertEqual(len(firmware_ci.TRIM_TARGETS["ci_mid_ui_apps_probe"]["apps"]), 8)
        facts["symbols"]["RegisterGyroApp(PhoneAppRegistry&)"] = "T"
        self.assert_trim_error("ci_mid_ui_apps_probe", facts, "registered apps")
        facts = trim_facts("ci_mid_ui_apps_probe")
        facts["symbols"]["RegisterHomeApp(PhoneAppRegistry&)"] = "U"
        self.assert_trim_error("ci_mid_ui_apps_probe", facts, "registered base apps")
        # The measured mid-min recipe: every base leaf n, only Home and Settings, nothing else.
        config = dict(trim_facts("ci_mid_ui_apps_probe")["sdkconfig"])
        config.update({leaf: "n" for leaf in firmware_ci.APP_LEAF_APPS})
        components = trim_facts("ci_mid_ui_apps_probe")["components"]
        dropped_units = {
            *(u for leaf, (units, _) in firmware_ci.STAGE_B_LEAF_UNITS.items()
              if leaf in firmware_ci.APP_LEAF_APPS for u in units),
            *(u for _, _, req_leaves, units, _ in firmware_ci.CROSS_COMPONENT_STAGE_B_UNITS
              if set(req_leaves) & set(firmware_ci.APP_LEAF_APPS) for u in units),
        }
        sources = [s for s in trim_facts("ci_mid_ui_apps_probe")["sources"] if s not in dropped_units]
        symbols = {"RegisterHomeApp(PhoneAppRegistry&)": "T", "RegisterSettingsApp(PhoneAppRegistry&)": "T",
                   "SoftKeyboard::Hide()": "T"}
        self.assertEqual(firmware_ci.stage_b_problems(("ui", "apps"), components, config, sources, symbols), [])
        for leftover in ("ClockApp::OnCreate()", "RegisterWolApp(PhoneAppRegistry&)",
                         "rodakos::WolDeviceStore::Load()", "SystemInfoApp::OnResume()"):
            with self.subTest(leftover=leftover):
                problems = firmware_ci.stage_b_problems(("ui", "apps"), components, config, sources,
                                                        {**symbols, leftover: "T"})
                self.assertTrue(any("without CONFIG_RODAKOS_APP_" in problem for problem in problems), problems)

    def test_no_app_or_keyboard_definition_without_rodakos_apps(self):
        for target in ("env_display_node", "ci_rtc_display_probe"):
            for symbol in ("CalendarApp::OnCreate()", "RegisterClockApp(PhoneAppRegistry&)", "WolApp::OnResume()",
                           "rodakos::WolDeviceStore::Save()", "SoftKeyboard::Hide()",
                           "rodakos::InboxService::GetView()", "rodakos::WakeOnLanService::Send() const",
                           "rodakos::BuildWakeOnLanPacket(std::array<unsigned char, 6u> const&)"):
                with self.subTest(target=target, symbol=symbol):
                    facts = trim_facts(target)
                    facts["symbols"][symbol] = "T"
                    self.assert_trim_error(target, facts, "ELF defines")
            for unit in ("rodakos_modules/rodakos_apps/apps/clock/clock_app.cc",
                         "rodakos_modules/rodakos_ui/phone_ui/soft_keyboard.cc",
                         "components/rodakos_cloud/phone_os/inbox_service.cc"):
                with self.subTest(target=target, unit=unit):
                    facts = trim_facts(target)
                    facts["sources"].append(unit)
                    self.assert_trim_error(target, facts, f"{unit} compiled 1 times, expected 0")
            with self.subTest(target=target, header="soft_keyboard.h"):
                facts = trim_facts(target)
                facts["header_deps"].append("/w/rodakos_modules/rodakos_ui/phone_ui/soft_keyboard.h")
                self.assert_trim_error(target, facts, "disabled headers in compiled dependencies")

    def test_mid_keeps_the_soft_keyboard_unit(self):
        facts = trim_facts("ci_mid_ui_apps_probe")
        facts["sources"].remove("rodakos_modules/rodakos_ui/phone_ui/soft_keyboard.cc")
        self.assert_trim_error("ci_mid_ui_apps_probe", facts, "soft_keyboard.cc compiled 0 times, expected 1")

    def test_env_defaults_drop_ssd1306_relay_and_the_lunar_and_logo_fonts(self):
        for leaf in ("CONFIG_RODAKOS_IOT_DRIVER_SSD1306", "CONFIG_RODAKOS_IOT_DRIVER_RELAY",
                     "CONFIG_RODAKOS_UI_LUNAR_FONT", "CONFIG_RODAKOS_UI_BOOT_LOGO_FONT"):
            with self.subTest(leaf=leaf, mutation="config"):
                facts = trim_facts("env_display_node")
                facts["sdkconfig"][leaf] = "y"
                self.assert_trim_error("env_display_node", facts, f"sdkconfig {leaf}='y' must be off")
            units, patterns = firmware_ci.STAGE_B_LEAF_UNITS[leaf]
            with self.subTest(leaf=leaf, mutation="unit"):
                facts = trim_facts("env_display_node")
                facts["sources"].append(units[-1])
                self.assert_trim_error("env_display_node", facts, f"{units[-1]} compiled 1 times, expected 0")
        for symbol in ("rodakos::GpioRelayDriver::Apply(bool)", "rodakos::Ssd1306I2cOled::Flush()",
                       "rodakos::Ssd1306OledCanvas::Clear()", "rodakos::Ssd1306DisplaySession::Open()",
                       "font_puhui_lunar_12_4", "font_edix_36_4", "font_puhui_16_4"):
            with self.subTest(symbol=symbol):
                facts = trim_facts("env_display_node")
                facts["symbols"][symbol] = "D"
                self.assert_trim_error("env_display_node", facts, "ELF defines")
        facts = trim_facts("env_display_node")
        facts["symbols"]["font_dsc"] = "d"
        firmware_ci.verify_trim_facts("env_display_node", firmware_ci.TRIM_TARGETS["env_display_node"], facts)

    def test_mid_shares_the_env_font_defaults_and_rtc_keeps_its_own(self):
        mid, rtc = firmware_ci.TRIM_TARGETS["ci_mid_ui_apps_probe"], firmware_ci.TRIM_TARGETS["ci_rtc_display_probe"]
        self.assertEqual(mid["user_defaults"], firmware_ci.TRIM_TARGETS["env_display_node"]["user_defaults"])
        env = (firmware_ci.ROOT / firmware_ci.ENV_USER_DEFAULTS).read_text(encoding="utf-8").splitlines()
        rtc_text = (firmware_ci.ROOT / rtc["user_defaults"]).read_text(encoding="utf-8").splitlines()
        for font in firmware_ci.ENV_OFF_FONTS:
            self.assertIn(f"{font}=n", env)
            self.assertIn(font, mid["config_off"])
            self.assertFalse(any(line.startswith(font) for line in rtc_text), font)
            self.assertEqual(rtc["config_on"][font], "y")
            with self.subTest(font=font, target="mid"):
                facts = trim_facts("ci_mid_ui_apps_probe")
                facts["sdkconfig"][font] = "y"
                self.assert_trim_error("ci_mid_ui_apps_probe", facts, "must be off")
            with self.subTest(font=font, target="rtc"):
                facts = trim_facts("ci_rtc_display_probe")
                facts["sdkconfig"][font] = "n"
                self.assert_trim_error("ci_rtc_display_probe", facts, f"sdkconfig {font}='n', expected 'y'")
            unit = firmware_ci.STAGE_B_LEAF_UNITS[font][0][0]
            with self.subTest(font=font, target="rtc unit"):
                facts = trim_facts("ci_rtc_display_probe")
                facts["sources"].remove(unit)
                self.assert_trim_error("ci_rtc_display_probe", facts, f"{unit} compiled 0 times, expected 1")

    def test_cross_feature_cloud_leaves_and_shared_units(self):
        cases = (
            ("env_display_node", "components/rodakos_cloud/phone_os/inbox_model.cc", "append", "expected 0"),
            ("env_display_node", "components/rodakos_cloud/phone_os/mqtt_stream_peer_commands.cc", "append",
             "expected 0"),
            ("ci_mid_ui_apps_probe", "components/rodakos_cloud/phone_os/wake_on_lan_packet.cc", "remove",
             "expected 1"),
            ("ci_mid_ui_apps_probe", "components/rodakos_cloud/phone_os/voice_assistant_transport.cc", "append",
             "expected 0"),
            ("ci_rtc_display_probe", "components/rodakos_cloud/phone_os/mqtt_stream_peer_commands.cc", "remove",
             "expected 1"),
            ("ci_rtc_display_probe", "components/rodakos_cloud/phone_os/realtime_voice_only.cc", "append",
             "expected 0"),
            ("env_display_node", "components/rodakos_cloud/phone_os/realtime_voice_contract.cc", "remove",
             "expected 1"),
            ("ci_mid_ui_apps_probe", "components/rodakos_cloud/phone_os/serial_provisioning_service.cc", "remove",
             "expected 1"),
            ("ci_rtc_display_probe", "components/rodakos_cloud/phone_os/mqtt_stream_handler.cc", "append",
             "compiled 2 times, expected 1"),
        )
        for target, unit, action, fragment in cases:
            with self.subTest(target=target, unit=unit, action=action):
                facts = trim_facts(target)
                getattr(facts["sources"], action)(unit)
                self.assert_trim_error(target, facts, fragment)
        facts = trim_facts("ci_mid_ui_apps_probe")
        facts["sources"][facts["sources"].index("components/rodakos_cloud/phone_os/inbox_service.cc")] = \
            "alias/phone_os/inbox_service.cc"
        self.assert_trim_error("ci_mid_ui_apps_probe", facts, "compiled from alias/phone_os/inbox_service.cc")
        for target, symbol in (
                ("env_display_node", "rodakos::BuildRealtimeVoiceWakeMessage(std::string const&)"),
                ("ci_mid_ui_apps_probe", "rodakos::NoopVoiceAssistantTransport::Start()"),
                ("ci_mid_ui_apps_probe", "rodakos::VoiceTransportFailureArbiter::Reset(unsigned long)"),
                ("env_display_node", "rodakos::MqttStreamHandler::SetCameraPeer(rodakos::MqttCameraStreamPeerBinding)"),
                ("ci_mid_ui_apps_probe", "rodakos::MqttStreamHandler::ExecutePeerCommand(x)"),
                ("ci_rtc_display_probe", "rodakos::InboxModel::CountUnread() const")):
            with self.subTest(target=target, symbol=symbol):
                facts = trim_facts(target)
                facts["symbols"][symbol] = "T"
                self.assert_trim_error(target, facts, "ELF defines")
        # Shared contract and handler definitions stay legal everywhere.
        facts = trim_facts("env_display_node")
        facts["symbols"].update({"rodakos::kRealtimeVoiceEventInputStart": "R",
                                 "rodakos::MqttStreamHandler::Handle(x)": "T"})
        firmware_ci.verify_trim_facts("env_display_node", firmware_ci.TRIM_TARGETS["env_display_node"], facts)

    def test_voice_builders_are_rejected_with_or_without_demangled_abi_tags(self):
        # nm -C on the real BigSmart ELF prints the std::string-returning builders with an ABI tag.
        real = ("rodakos::BuildRealtimeVoiceSessionOpenMessage[abi:cxx11](rodakos::RealtimeVoiceDescriptor const&, "
                "bool, unsigned long, unsigned long, bool)")
        builders = ("SessionOpen", "Input", "Wake", "PlaybackAbort", "Vad", "Mcp")
        variants = [real, *(f"rodakos::BuildRealtimeVoice{name}Message{tags}(std::string const&)"
                            for name in builders for tags in ("", "[abi:cxx11]", "[abi:cxx11][abi:v2]"))]
        lookalikes = {
            "rodakos::BuildRealtimeVoiceSessionOpenMessageForTest[abi:cxx11](bool)": "T",
            "rodakos::BuildRealtimeVoiceSessionOpenMessages[abi:cxx11](bool)": "T",
            "rodakos::BuildRealtimeVoiceStatusMessage[abi:cxx11](bool)": "T",
            "rodakos::BuildRealtimeVoiceWakeMessage[abi:cxx11]": "D",
            "rodakos::BuildRealtimeVoiceWakeMessage[cxx11](std::string const&)": "T",
            "rodakos::test::BuildRealtimeVoiceWakeMessage[abi:cxx11](std::string const&)": "T",
            "other::rodakos::BuildRealtimeVoiceMcpMessage[abi:cxx11](std::string const&)": "T",
            "rodakos::ParseRealtimeVoiceDescriptor(cJSON const*, rodakos::RealtimeVoiceDescriptor&)": "T",
            "rodakos::IsRealtimeVoiceVadStrategy(std::__cxx11::basic_string<char> const&)": "T",
            "rodakos::kRealtimeVoiceEventInputStart": "R",
        }
        for target in ("env_display_node", "ci_mid_ui_apps_probe", "ci_rtc_display_probe"):
            self.assertNotIn("voice", firmware_ci.TRIM_TARGETS[target]["features"])
            for symbol in variants:
                with self.subTest(target=target, symbol=symbol):
                    facts = trim_facts(target)
                    facts["symbols"][symbol] = "T"
                    self.assert_trim_error(target, facts, "ELF defines")
            with self.subTest(target=target, lookalikes=True):
                facts = trim_facts(target)
                facts["symbols"].update(lookalikes)
                firmware_ci.verify_trim_facts(target, firmware_ci.TRIM_TARGETS[target], facts)

    def test_default_lan_and_serial_channels_are_required_with_their_units(self):
        for target in firmware_ci.TRIM_TARGETS:
            for leaf in ("CONFIG_RODAKOS_CLOUD_LAN_ONBOARDING", "CONFIG_RODAKOS_CLOUD_SERIAL_PROVISIONING"):
                units, _ = firmware_ci.STAGE_B_LEAF_UNITS[leaf]
                with self.subTest(target=target, leaf=leaf, mutation="off"):
                    facts = trim_facts(target)
                    facts["sdkconfig"][leaf] = "n"
                    self.assert_trim_error(target, facts, f"sdkconfig {leaf}='n', expected 'y'")
                with self.subTest(target=target, leaf=leaf, mutation="unit"):
                    facts = trim_facts(target)
                    facts["sources"].remove(units[0])
                    self.assert_trim_error(target, facts, f"{units[0]} compiled 0 times, expected 1")
        # A recipe that trims a channel on purpose: its units and definitions must be gone with it.
        facts = trim_facts("env_display_node")
        components = facts["components"]
        config = {**facts["sdkconfig"], "CONFIG_RODAKOS_CLOUD_SERIAL_PROVISIONING": "n"}
        sources = [s for s in facts["sources"] if not s.endswith("serial_console_transport.cc")]
        self.assertEqual(firmware_ci.stage_b_problems(("iot_kit", "ui"), components, config, sources, {}), [])
        problems = firmware_ci.stage_b_problems(("iot_kit", "ui"), components, config, sources,
                                                {"rodakos::SerialConsoleTransport::Install(unsigned int)": "T"})
        self.assertTrue(any("without CONFIG_RODAKOS_CLOUD_SERIAL_PROVISIONING" in p for p in problems), problems)
        problems = firmware_ci.stage_b_problems(("iot_kit", "ui"), components, config, facts["sources"], {})
        self.assertTrue(any("serial_console_transport.cc compiled 1 times, expected 0" in p for p in problems))

    def test_wake_leaves_and_symbols_only_where_voice_is_owned(self):
        components = [*firmware_ci.TRIM_CORE_COMPONENTS, "rodakos_voice", "rodakos_audio"]
        config = {**firmware_ci.DEFAULT_CLOUD_CHANNELS, firmware_ci.BOARD_ADC: "n",
                  **{leaf: "y" for leaf in ("CONFIG_RODAKOS_WAKE_AEC", "CONFIG_RODAKOS_WAKE_AGC",
                                            "CONFIG_RODAKOS_WAKE_CHIME",
                                            "CONFIG_RODAKOS_VOICE_LOCAL_WAKE",
                                            "CONFIG_RODAKOS_VOICE_DIAGNOSTICS",
                                            "CONFIG_RODAKOS_VOICE_DUAL_MIC_DUCK",
                                            "CONFIG_RODAKOS_AUDIO_MUSIC_PLAYER",
                                            "CONFIG_RODAKOS_AUDIO_RECORDER")}}
        sources = stage_b_sources(("audio", "voice"), components, config)
        symbols = {"rodakos::VoiceWakeService::Start()": "T"}
        self.assertEqual(firmware_ci.stage_b_problems(("audio", "voice"), components, config, sources, symbols), [])
        off = {**config, "CONFIG_RODAKOS_VOICE_DIAGNOSTICS": "n", "CONFIG_RODAKOS_VOICE_DUAL_MIC_DUCK": "n"}
        trimmed = stage_b_sources(("audio", "voice"), components, off)
        self.assertEqual(firmware_ci.stage_b_problems(("audio", "voice"), components, off, trimmed, symbols), [])
        leaked_dual = {**symbols, "rodakos::VoiceDualMicSidechannel::Start(bool)": "T"}
        self.assertTrue(any("VOICE_DUAL_MIC_DUCK" in p for p in
                            firmware_ci.stage_b_problems(("audio", "voice"), components, off,
                                                         trimmed, leaked_dual)))
        for method in ("StartPlaybackDiagnostic", "RunPlaybackDiagnostic", "GetPlaybackDiagnostic",
                       "ReplayDiagnosticFrames", "RequestPlaybackDiagnosticStop", "ReplayCurrentLocked"):
            leaked = {**symbols, f"rodakos::VoiceAssistantService::{method}()": "T"}
            self.assertTrue(any("VOICE_DIAGNOSTICS" in p for p in
                                firmware_ci.stage_b_problems(("audio", "voice"), components, off,
                                                             trimmed, leaked)))
        missing = dict(config)
        del missing["CONFIG_RODAKOS_WAKE_AGC"]
        self.assertTrue(any("rodakos_voice is built but ['CONFIG_RODAKOS_WAKE_AGC']" in p for p in
                            firmware_ci.stage_b_problems(("audio", "voice"), components, missing, sources, symbols)))
        for target in firmware_ci.TRIM_TARGETS:
            with self.subTest(target=target):
                facts = trim_facts(target)
                facts["symbols"]["rodakos::VoiceWakeService::Start()"] = "T"
                self.assert_trim_error(target, facts, "VoiceWakeService")

    def test_linker_collected_enabled_leaves_are_not_rejected(self):
        # A leaf that is on requires its unit, never a definition: --gc-sections may drop it.
        for target in firmware_ci.TRIM_TARGETS:
            with self.subTest(target=target):
                facts = trim_facts(target)
                facts["symbols"] = {name: kind for name, kind in facts["symbols"].items()
                                    if not re.match(r"^(rodakos::(LanOnboardingService|SerialConsoleTransport|"
                                                    r"InboxService|WakeOnLanService)::|font_)", name)}
                firmware_ci.verify_trim_facts(target, firmware_ci.TRIM_TARGETS[target], facts)

    def test_bigsmart_default_keeps_every_stage_b_leaf_and_sixteen_apps(self):
        components = [*firmware_ci.TRIM_CORE_COMPONENTS, "rodakos_storage", "rodakos_ui", "rodakos_fonts",
                      "rodakos_apps", "rodakos_voice", "rodakos_audio", "rodakos_camera"]
        config = dict(firmware_ci.BIGSMART_STAGE_B, CONFIG_ESP_BOARD_PERIPH_ADC_SUPPORT="y")
        sources = [*firmware_ci.CLOUD_SHARED_UNITS,
                   *(unit for _, units, _ in firmware_ci.CLOUD_FEATURE_UNITS for unit in units),
                   *(unit for _, units, _ in firmware_ci.GATED_TRANSLATION_UNITS for unit in units),
                   *(unit for _, _, _, units, _ in firmware_ci.CROSS_COMPONENT_STAGE_B_UNITS for unit in units),
                   *(unit for leaf, (units, _) in firmware_ci.STAGE_B_LEAF_UNITS.items()
                     if not leaf.startswith("CONFIG_RODAKOS_IOT_") for unit in units)]
        symbols = {f"Register{app}App(PhoneAppRegistry&)": "T" for app in firmware_ci.BIGSMART_DEFAULT_APPS}
        symbols.update({"rodakos::VoiceWakeService::Start()": "T", "font_puhui_16_4": "D",
                        "font_puhui_lunar_12_4": "D", "font_edix_36_4": "D", "SoftKeyboard::Hide()": "T"})
        result = firmware_ci.verify_bigsmart_stage_b(components, config, sources, symbols)
        self.assertEqual(len(result["registeredApps"]), 16)
        mutations = {
            "CONFIG_RODAKOS_APP_SYSTEM_INFO='n'": lambda c, s, y: c.update(CONFIG_RODAKOS_APP_SYSTEM_INFO="n"),
            "CONFIG_RODAKOS_UI_CJK_FONT='n'": lambda c, s, y: c.update(CONFIG_RODAKOS_UI_CJK_FONT="n"),
            "CONFIG_RODAKOS_WAKE_CHIME=None": lambda c, s, y: c.pop("CONFIG_RODAKOS_WAKE_CHIME"),
            "CONFIG_RODAKOS_BATTERY_ADC=None": lambda c, s, y: c.pop("CONFIG_RODAKOS_BATTERY_ADC"),
            "are not the 16 default apps": lambda c, s, y: y.pop("RegisterThemesApp(PhoneAppRegistry&)"),
            "ELF lacks a definition matching ^font_edix_36_4$": lambda c, s, y: y.pop("font_edix_36_4"),
            "VoiceWakeService::Start": lambda c, s, y: y.pop("rodakos::VoiceWakeService::Start()"),
            "soft_keyboard.cc compiled 0 times": lambda c, s, y: s.remove(
                "rodakos_modules/rodakos_ui/phone_ui/soft_keyboard.cc"),
            "mqtt_stream_peer_commands.cc compiled 0 times": lambda c, s, y: s.remove(
                "components/rodakos_cloud/phone_os/mqtt_stream_peer_commands.cc"),
            "relay_gpio_driver.cc compiled 1 times, expected 0": lambda c, s, y: s.append(
                "rodakos_modules/rodakos_iot_kit/iot_kit/relay_gpio_driver.cc"),
        }
        for fragment, mutate in mutations.items():
            with self.subTest(fragment=fragment):
                c, s, y = dict(config), list(sources), dict(symbols)
                mutate(c, s, y)
                with self.assertRaises(RuntimeError) as caught:
                    firmware_ci.verify_bigsmart_stage_b(components, c, s, y)
                self.assertIn(fragment, str(caught.exception))
        # BigSmart's own Stage B text agrees with its resolved root sdkconfig on every audited leaf.
        root = firmware_ci.parse_sdkconfig((firmware_ci.ROOT / "sdkconfig").read_text(encoding="utf-8"))
        for leaf in ("CONFIG_RODAKOS_WAKE_AEC", "CONFIG_RODAKOS_WAKE_AGC", "CONFIG_RODAKOS_WAKE_CHIME",
                     firmware_ci.BOARD_ADC):
            self.assertEqual(root.get(leaf), "y", leaf)

    # Spellings of every kind of definition a C++ class leaves, as `nm -C --defined-only` prints them
    # for the real BigSmart ELF, including the mangled local clones it cannot demangle.
    @staticmethod
    def class_definitions(app):
        name = app + "App"
        return (f"{name}::OnCreate(PhoneAppContext&)", f"{name}::OnResume()", f"{name}::~{name}()",
                f"vtable for {name}", f"typeinfo for {name}", f"typeinfo name for {name}",
                f"non-virtual thunk to {name}::OnPause()", f"{name}::CreateUi()::{{lambda(_lv_event_t*)#1}}::_FUN("
                "_lv_event_t*)", f"_ZN{len(name)}{name}8ShowViewEv$part$0", f"_ZTV{len(name)}{name}",
                f"_GLOBAL__sub_I__ZN{len(name)}{name}C2Ev", f"Register{name}(PhoneAppRegistry&)")

    def test_no_built_in_app_class_definition_without_rodakos_apps(self):
        # Each definition alone, on both no-app targets, for all sixteen classes: Home and Settings
        # and the optional apps alike.
        apps_patterns = firmware_ci.FORBIDDEN_FEATURE_SYMBOLS["apps"]
        for target in ("env_display_node", "ci_rtc_display_probe"):
            for app in firmware_ci.BIGSMART_DEFAULT_APPS:
                for symbol in self.class_definitions(app):
                    with self.subTest(target=target, symbol=symbol):
                        facts = trim_facts(target)
                        facts["symbols"][symbol] = "T"
                        self.assert_trim_error(target, facts, f"ELF defines built-in {app}App")
        # The reviewed leaks pass every pre-existing apps check and fail only on the class rule.
        for symbol in ("HomeApp::OnCreate(PhoneAppContext&)", "SettingsApp::OnResume()", "vtable for CalendarApp"):
            self.assertFalse(any(re.search(pattern, symbol) for pattern in apps_patterns), symbol)
            self.assertIsNone(firmware_ci.APP_REGISTRATION.match(symbol))

    def test_app_class_rules_stop_at_the_class_name(self):
        lookalikes = ("rodakos::HomeAppIdMigration::Apply()", "rodakos::ApplyHomeAppIdMigrations(int)",
                      "rodakos::HomeLayoutStore::Load()", "MyHomeApp::Run()", "HomeApplet::Run()",
                      "rodakos::HomeApp::Run()", "SettingsAppearance::Get()", "vtable for SmartAppliance",
                      "typeinfo for rodakos::CalendarApp", "_ZN8HomeApps3RunEv", "_ZN7rodakos7HomeApp3RunEv",
                      "_ZN12CalendarAppX3RunEv", "settings_app_flag", "RegisterHomeApps()")
        for target in ("env_display_node", "ci_rtc_display_probe"):
            facts = trim_facts(target)
            facts["symbols"].update({symbol: "T" for symbol in lookalikes})
            firmware_ci.verify_trim_facts(target, firmware_ci.TRIM_TARGETS[target], facts)

    def test_mid_rejects_unregistered_and_trimmed_app_classes_but_not_linker_gc(self):
        target = "ci_mid_ui_apps_probe"
        # Retained classes may keep every definition, or lose all but their registration to --gc-sections.
        facts = trim_facts(target)
        for app in firmware_ci.RETAINED_MID_APPS:
            facts["symbols"].update({symbol: "T" for symbol in self.class_definitions(app)})
        firmware_ci.verify_trim_facts(target, firmware_ci.TRIM_TARGETS[target], facts)
        for app in sorted(set(firmware_ci.BIGSMART_DEFAULT_APPS) - set(firmware_ci.RETAINED_MID_APPS)):
            for symbol in (f"vtable for {app}App", f"{app}App::OnCreate(PhoneAppContext&)"):
                with self.subTest(app=app, symbol=symbol):
                    facts = trim_facts(target)
                    facts["symbols"][symbol] = "T"
                    self.assert_trim_error(target, facts, f"ELF defines built-in {app}App")
        # A trimmed base-app leaf leaves no vtable, typeinfo, thunk or mangled clone of its class.
        config = dict(trim_facts(target)["sdkconfig"])
        config.update({leaf: "n" for leaf in firmware_ci.APP_LEAF_APPS})
        components = trim_facts(target)["components"]
        dropped_units = {
            *(u for leaf, (units, _) in firmware_ci.STAGE_B_LEAF_UNITS.items()
              if leaf in firmware_ci.APP_LEAF_APPS for u in units),
            *(u for _, _, req_leaves, units, _ in firmware_ci.CROSS_COMPONENT_STAGE_B_UNITS
              if set(req_leaves) & set(firmware_ci.APP_LEAF_APPS) for u in units),
        }
        sources = [s for s in trim_facts(target)["sources"] if s not in dropped_units]
        kept = {"RegisterHomeApp(PhoneAppRegistry&)": "T", "RegisterSettingsApp(PhoneAppRegistry&)": "T",
                "vtable for HomeApp": "D", "vtable for SettingsApp": "D", "typeinfo for SettingsApp": "R"}
        self.assertEqual(firmware_ci.stage_b_problems(("ui", "apps"), components, config, sources, kept), [])
        for leaf, app in firmware_ci.APP_LEAF_APPS.items():
            for symbol in self.class_definitions(app)[3:11]:
                with self.subTest(leaf=leaf, symbol=symbol):
                    problems = firmware_ci.stage_b_problems(("ui", "apps"), components, config, sources,
                                                            {**kept, symbol: "D"})
                    self.assertTrue(any(f"without {leaf}" in problem for problem in problems), problems)

    def test_board_manager_adc_is_owned_and_resolved_explicitly(self):
        adc, battery = firmware_ci.BOARD_ADC, firmware_ci.BATTERY_ADC
        for target in firmware_ci.TRIM_TARGETS:
            with self.subTest(target=target, mutation="missing"):
                facts = trim_facts(target)
                del facts["sdkconfig"][adc]
                self.assert_trim_error(target, facts, f"Stage B owner esp_board_manager is built but ['{adc}']")
                # The owner rule alone catches it, independent of the recipe's pinned value.
                problems = firmware_ci.stage_b_problems(firmware_ci.TRIM_TARGETS[target]["features"],
                                                        facts["components"], facts["sdkconfig"], facts["sources"],
                                                        facts["symbols"])
                self.assertTrue(any("esp_board_manager is built" in problem for problem in problems), problems)
            for value in ("", "m", '"y"', "1"):
                with self.subTest(target=target, mutation=f"ADC {value!r}"):
                    facts = trim_facts(target)
                    facts["sdkconfig"][adc] = value
                    self.assert_trim_error(target, facts, "are not resolved as y or n")
            for value in ("n", "y"):
                with self.subTest(target=target, mutation=f"battery {value} without ADC"):
                    facts = trim_facts(target)
                    facts["sdkconfig"][battery] = value
                    self.assert_trim_error(target, facts, "CONFIG_RODAKOS_BATTERY_ADC")
            with self.subTest(target=target, mutation="ADC without its owner"):
                facts = trim_facts(target)
                facts["components"].remove("esp_board_manager")
                self.assert_trim_error(target, facts, "are resolved without their owner esp_board_manager")
        # The real Kconfig text: "# ... is not set" is an explicit n; deleting the line is not.
        facts = trim_facts("env_display_node")
        lines = [f"{key}={value}" for key, value in facts["sdkconfig"].items() if value != "n"]
        lines += [f"# {key} is not set" for key, value in facts["sdkconfig"].items() if value == "n"]
        facts["sdkconfig"] = firmware_ci.parse_sdkconfig("\n".join(lines))
        self.assertEqual(facts["sdkconfig"][adc], "n")
        firmware_ci.verify_trim_facts("env_display_node", firmware_ci.TRIM_TARGETS["env_display_node"], facts)
        facts["sdkconfig"] = firmware_ci.parse_sdkconfig("\n".join(line for line in lines if adc not in line))
        self.assert_trim_error("env_display_node", facts, "esp_board_manager is built")
        # With ADC y the battery leaf is visible: y and n both pair, absent does not.
        base = trim_facts("env_display_node")
        for value, ok in (("y", True), ("n", True), (None, False), ("", False)):
            with self.subTest(pairing=value):
                config = {**base["sdkconfig"], adc: "y"}
                if value is not None:
                    config[battery] = value
                problems = firmware_ci.stage_b_problems(("iot_kit", "ui"), base["components"], config,
                                                        base["sources"], base["symbols"])
                self.assertEqual(problems == [], ok, problems)

    def test_bigsmart_requires_board_manager_adc_and_battery_on(self):
        components = [*firmware_ci.TRIM_CORE_COMPONENTS, "rodakos_storage", "rodakos_ui", "rodakos_fonts",
                      "rodakos_apps", "rodakos_voice", "rodakos_audio", "rodakos_camera"]
        sources = [*firmware_ci.CLOUD_SHARED_UNITS,
                   *(unit for _, units, _ in firmware_ci.CLOUD_FEATURE_UNITS for unit in units),
                   *(unit for _, units, _ in firmware_ci.GATED_TRANSLATION_UNITS for unit in units),
                   *(unit for _, _, _, units, _ in firmware_ci.CROSS_COMPONENT_STAGE_B_UNITS for unit in units),
                   *(unit for leaf, (units, _) in firmware_ci.STAGE_B_LEAF_UNITS.items()
                     if not leaf.startswith("CONFIG_RODAKOS_IOT_") for unit in units)]
        symbols = {f"Register{app}App(PhoneAppRegistry&)": "T" for app in firmware_ci.BIGSMART_DEFAULT_APPS}
        symbols.update({"rodakos::VoiceWakeService::Start()": "T", "font_puhui_16_4": "D",
                        "font_puhui_lunar_12_4": "D", "font_edix_36_4": "D", "SoftKeyboard::Hide()": "T"})
        config = dict(firmware_ci.BIGSMART_STAGE_B)
        self.assertEqual((config[firmware_ci.BOARD_ADC], config[firmware_ci.BATTERY_ADC]), ("y", "y"))
        firmware_ci.verify_bigsmart_stage_b(components, config, sources, symbols)
        for mutate, fragment in ((lambda c: c.pop(firmware_ci.BOARD_ADC), "esp_board_manager is built"),
                                 (lambda c: c.update({firmware_ci.BOARD_ADC: "n"}), "ADC_SUPPORT='n', expected 'y'"),
                                 (lambda c: c.update({firmware_ci.BATTERY_ADC: "n"}), "BATTERY_ADC='n', expected")):
            with self.subTest(fragment=fragment):
                c = dict(config)
                mutate(c)
                with self.assertRaises(RuntimeError) as caught:
                    firmware_ci.verify_bigsmart_stage_b(components, c, sources, symbols)
                self.assertIn(fragment, str(caught.exception))


def _post_project_gate():
    gate_dir = firmware_ci.ROOT / "tests/mqtt_cloud_integration"
    if str(gate_dir) not in sys.path:
        sys.path.insert(0, str(gate_dir))
    import test_post_project_gate as gate  # noqa: PLC0415
    return gate


# The twelve CI table cases, pinned here rather than read back from firmware_ci.
CI_STAGE_A_CASE_NAMES = (
    "voice_without_audio", "camera_without_jpeg", "camera_with_audio_without_jpeg", "usb_msc_without_storage",
    "usb_msc_without_otg_c3", "usb_msc_without_otg_esp32", "audio_without_psram_c3", "appearance_without_psram_c3",
    "jpeg_alloc_not_esp32s3", "environment_target_mismatch", "priority_prerequisite_before_chip",
    "priority_chip_before_environment_target",
    "miniapp_without_ui_and_apps", "miniapp_without_apps", "miniapp_without_psram_c3")
IDF_PY_BUILD = "C:\\w\\rodakos\\build\\stage-a-negative\\case\\build"


def idf_py_failure(body, *, location="CMakeLists.txt:274 (message)", call_stack=(), width=76, crlf=False,
                   before=(), errors_after=()):
    """`idf.py reconfigure` output for a configure error, laid out as the real logs show it: CMake's
    wrapped two-space body and optional call stack, two blank lines, then the IDF and Board Manager
    lines (which repeat absolute paths) and CMake's closing status."""
    def block(text, where, stack):
        lines = [f"CMake Error at {where}:"]
        lines += textwrap.wrap(text, width=width, initial_indent="  ", subsequent_indent="  ",
                               break_long_words=False, break_on_hyphens=False)
        if stack:
            lines += ["Call Stack (most recent call first):", *(f"  {frame}" for frame in stack)]
        return lines + ["", ""]
    lines = [*before, *block(body, location, call_stack)]
    for text, where in errors_after:
        lines += block(text, where, ())
    lines += ["[Board Manager] Running global callback for tasks: reconfigure", "Executing action: reconfigure",
              f"Running cmake in directory {IDF_PY_BUILD}",
              f'Executing "cmake -G Ninja -B {IDF_PY_BUILD} -DPYTHON_DEPS_CHECKED=1 -DESP_PLATFORM=1 '
              f'-DRODAKOS_PRODUCT_JSON=C:/w/rodakos/build/stage-a-negative/case/product.json -DCCACHE_ENABLE=False '
              f'C:\\w\\rodakos"...', "-- Configuring incomplete, errors occurred!",
              f"cmake failed with exit code 1, output of the command is in the {IDF_PY_BUILD}\\log\\"
              f"idf_py_stderr_output_1 and {IDF_PY_BUILD}\\log\\idf_py_stdout_output_1"]
    return ("\r\n" if crlf else "\n").join(lines) + "\n"


class StageANegativeTableTests(unittest.TestCase):
    """The CI's own Stage A dependency, chip and target table, checked against the D2 fixture it
    must not change and against the unmodified root CMakeLists.txt."""

    def test_table_is_independent_of_the_d2_fixture(self):
        fixture = {case["name"]: case for case in json.loads(
            (FIXTURES / "invalid_recipes.json").read_text(encoding="utf-8"))}
        for name in ("voice_without_audio", "camera_without_jpeg", "camera_with_audio_without_jpeg",
                     "usb_msc_without_storage"):
            self.assertNotIn("root_gate", fixture[name])
            ci = next(case for case in firmware_ci.STAGE_A_CI_NEGATIVE_CASES if case["name"] == name)
            self.assertEqual(ci["features"], fixture[name]["features"])
        recipes = firmware_ci.stage_a_negative_recipes()
        self.assertEqual([r["name"] for r in recipes[:6]], list(firmware_ci.PRE_PROJECT_NEGATIVE_CASES))
        self.assertEqual(len(recipes), 6 + len(firmware_ci.STAGE_A_CI_NEGATIVE_CASES))
        self.assertEqual(len({r["name"] for r in recipes}), len(recipes))

    def test_boards_chips_and_features_are_real(self):
        boards = {json.loads(path.read_text(encoding="utf-8"))["board"]: json.loads(path.read_text(
            encoding="utf-8"))["chip"] for path in (firmware_ci.ROOT / firmware_ci.BOARD_COMPONENT).glob(
            "boards/*/*/board.json")}
        self.assertEqual(firmware_ci.CHIP_BOARDS, boards)
        for case in firmware_ci.STAGE_A_CI_NEGATIVE_CASES:
            with self.subTest(case=case["name"]):
                self.assertIn(case["board"], boards)
                self.assertTrue(set(case["features"]) <= set(firmware_ci.STAGE_A_FEATURES))
                if "idf_target" in case:
                    self.assertNotEqual(case["idf_target"], boards[case["board"]])

    def run_root(self, harness, gate, board, features, idf_target):
        manifest = harness.products / f"{board}-{'-'.join(features) or 'none'}-{harness.count}.json"
        manifest.parent.mkdir(parents=True, exist_ok=True)
        manifest.write_text(json.dumps({"product": "ci_invalid_recipe", "board": board, "features": features,
                                        "sources": ["main/app_main.cc"]}), encoding="utf-8")
        components = gate.components_for([f for f in features if f in firmware_ci.STAGE_A_FEATURES])
        with patch.dict(os.environ, {"IDF_TARGET": idf_target}):
            return harness.run(product=manifest, components=components,
                               config=gate.resolved_config(components, adc=False))

    def test_real_root_cmake_rejects_each_recipe_with_its_own_first_diagnostic(self):
        if shutil.which("cmake") is None:
            self.skipTest("cmake is required to run the root Stage A gate")
        gate = _post_project_gate()
        with tempfile.TemporaryDirectory(prefix="rodak-ci-stage-a-") as tmp:
            harness = gate.Harness(Path(tmp) / "root", firmware_ci.ROOT / "CMakeLists.txt")
            for case in firmware_ci.stage_a_negative_recipes():
                with self.subTest(case=case["name"]):
                    target = case.get("idf_target", firmware_ci.CHIP_BOARDS[case["board"]])
                    code, output = self.run_root(harness, gate, case["board"], case["features"], target)
                    self.assertNotEqual(code, 0, output)
                    self.assertNotIn(gate.PASS_MARKER, output)
                    self.assertIn(" ".join(case["root_gate"].split()), gate.flat(output))
                    self.assertEqual(gate.flat(output).count("CMake Error"), 1, output)
                    # The CI runner's own verdict on the real output: the one root message() body,
                    # equal to the expected text for the eleven CI cases.
                    self.assertIsNone(firmware_ci.root_gate_problem(code, output, case["root_gate"],
                                                                    exact=case["exact"]), output)
                    errors = firmware_ci.cmake_errors(output)
                    self.assertEqual(errors[0][:2], ("CMakeLists.txt", "message"), output)
                    if case["name"] in CI_STAGE_A_CASE_NAMES:
                        self.assertTrue(case["exact"])
                        self.assertEqual(errors[0][2], " ".join(case["root_gate"].split()), output)
                        # The real body under another recipe's expected text fails exactly.
                        other = next(c for c in firmware_ci.STAGE_A_CI_NEGATIVE_CASES
                                     if " ".join(c["root_gate"].split()) != errors[0][2])
                        self.assertIsNotNone(firmware_ci.root_gate_problem(code, output, other["root_gate"],
                                                                           exact=True))

    def test_repaired_recipes_pass_the_same_root_gate(self):
        """Each violation, repaired alone, configures: the table's failures come from its rules."""
        if shutil.which("cmake") is None:
            self.skipTest("cmake is required to run the root Stage A gate")
        gate = _post_project_gate()
        repaired = (
            (firmware_ci.PROBE_BOARD, ["audio", "voice"], "esp32s3"),
            (firmware_ci.PROBE_BOARD, ["audio", "jpeg_alloc", "camera"], "esp32s3"),
            (firmware_ci.PROBE_BOARD, ["storage", "usb_msc"], "esp32s3"),
            (firmware_ci.PROBE_BOARD, ["audio"], "esp32s3"),
            (firmware_ci.PROBE_BOARD, ["jpeg_alloc"], "esp32s3"),
            (firmware_ci.PROBE_BOARD, ["ui", "apps", "miniapp"], "esp32s3"),
            ("rymcu_esp32_devkitc", ["iot_kit"], "esp32"),
            ("rymcu_esp32c3_devkitm_1", ["iot_kit", "storage"], "esp32c3"),
        )
        with tempfile.TemporaryDirectory(prefix="rodak-ci-stage-a-ok-") as tmp:
            harness = gate.Harness(Path(tmp) / "root", firmware_ci.ROOT / "CMakeLists.txt")
            for board, features, target in repaired:
                with self.subTest(board=board, features=features):
                    code, output = self.run_root(harness, gate, board, features, target)
                    self.assertEqual(code, 0, output)
                    self.assertIn(gate.PASS_MARKER, output)

    def test_eleven_ci_cases_are_pinned_and_compared_exactly(self):
        recipes = firmware_ci.stage_a_negative_recipes()
        self.assertEqual(tuple(case["name"] for case in firmware_ci.STAGE_A_CI_NEGATIVE_CASES), CI_STAGE_A_CASE_NAMES)
        self.assertEqual([r["name"] for r in recipes],
                         [*firmware_ci.PRE_PROJECT_NEGATIVE_CASES, *CI_STAGE_A_CASE_NAMES])
        self.assertEqual({r["name"]: r["exact"] for r in recipes},
                         {**{name: False for name in firmware_ci.PRE_PROJECT_NEGATIVE_CASES},
                          **{name: True for name in CI_STAGE_A_CASE_NAMES}})
        # The two priority cases expect the earlier rule's exact text, not the later one.
        by_name = {r["name"]: r for r in recipes}
        self.assertEqual(by_name["priority_prerequisite_before_chip"]["root_gate"],
                         by_name["voice_without_audio"]["root_gate"])
        self.assertEqual(by_name["priority_chip_before_environment_target"]["root_gate"],
                         by_name["jpeg_alloc_not_esp32s3"]["root_gate"])

    def test_root_gate_verdict_reads_only_the_one_root_cmake_error_body(self):
        check = firmware_ci.root_gate_problem
        expected = next(c for c in firmware_ci.STAGE_A_CI_NEGATIVE_CASES
                        if c["name"] == "jpeg_alloc_not_esp32s3")["root_gate"]
        other = "RodakOS Stage A feature 'voice' requires 'audio'"
        stack = ("C:/w/rodakos/build/run_root.cmake:2 (include)",)
        idf_log = ("Executing action: reconfigure", "-- Found Git: /usr/bin/git (found version \"2.43.0\")")
        accepted = {
            "wrapped at 76": idf_py_failure(expected),
            "wrapped at 40": idf_py_failure(expected, width=40),
            "CRLF": idf_py_failure(expected, crlf=True),
            "call stack": idf_py_failure(expected, call_stack=stack),
            "IDF logs before": idf_py_failure(expected, before=idf_log),
            "paths after": idf_py_failure(expected) + "See also C:/w/rodakos/build/CMakeFiles/CMakeOutput.log\n",
        }
        for label, output in accepted.items():
            with self.subTest(accepted=label):
                self.assertIsNone(check(1, output, expected, exact=True))
        flat = " ".join(expected.split())
        rejected = {
            # The correct text in a status line while a different root fatal stops configure.
            "misleading status": (idf_py_failure(other, before=(f"-- {flat}",)), "the root CMake error is"),
            "wrong fatal": (idf_py_failure(other), "the root CMake error is"),
            "text only in trailing context": (idf_py_failure(other) + flat + "\n", "the root CMake error is"),
            "prefix only": (idf_py_failure(flat[: len(flat) // 2]), "the root CMake error is"),
            "extra suffix": (idf_py_failure(flat + "; unset it"), "the root CMake error is"),
            "extra prefix": (idf_py_failure("Post-project violation: " + flat), "the root CMake error is"),
            "non-root file": (idf_py_failure(expected, location="main/CMakeLists.txt:12 (message)"),
                              "not message() in the root CMakeLists.txt"),
            "nested root path": (idf_py_failure(expected, location="tools/CMakeLists.txt:3 (message)"),
                                 "not message() in the root CMakeLists.txt"),
            "IDF component error": (idf_py_failure(
                expected, location="/opt/esp/idf/tools/cmake/build.cmake:268 (message)",
                call_stack=("CMakeLists.txt:300 (include)",)), "not message() in the root CMakeLists.txt"),
            "not from message()": (idf_py_failure(expected, location="CMakeLists.txt:274 (include)"),
                                   "not message() in the root CMakeLists.txt"),
            "unlocated error": ("CMake Error: " + expected + "\n", "not message() in the root CMakeLists.txt"),
            "two errors": (idf_py_failure(expected, errors_after=((other, "CMakeLists.txt:243 (message)"),)),
                           "printed 2 CMake errors"),
            "no error": ("-- " + flat + "\n-- Configuring incomplete, errors occurred!\n",
                         "printed 0 CMake errors"),
        }
        for label, (output, reason) in rejected.items():
            with self.subTest(rejected=label):
                problem = check(1, output, expected, exact=True)
                self.assertIsNotNone(problem)
                self.assertIn(reason, problem)
                # The previous whole-output substring check would have let each wrong-body case pass.
                if label in ("misleading status", "text only in trailing context", "extra suffix", "extra prefix",
                             "non-root file", "two errors"):
                    self.assertIn(flat, " ".join(output.split()))
        self.assertEqual(check(0, idf_py_failure(expected), expected, exact=True), "configure exited 0")
        # The six D2 fragments stay contained in the root body; their text still has to be in it.
        legacy = next(r for r in firmware_ci.stage_a_negative_recipes() if r["name"] == "rtc_without_transport")
        full = ("RodakOS Stage A feature 'rtc' has no transport: add 'camera' for the camera peer or 'ui' and "
                "'jpeg_alloc' for the display peer")
        self.assertIsNone(check(1, idf_py_failure(full, location="CMakeLists.txt:226 (message)"),
                                legacy["root_gate"], exact=False))
        self.assertIsNotNone(check(1, idf_py_failure(other), legacy["root_gate"], exact=False))
        self.assertIsNotNone(check(1, idf_py_failure(other, before=(f"-- {full}",)), legacy["root_gate"],
                                   exact=False))
        self.assertIsNotNone(check(0, idf_py_failure(full), legacy["root_gate"], exact=False))

    def test_parser_reads_real_cmake_error_layout(self):
        output = ("-- Building for: Ninja\r\nCMake Error at sub/s.cmake:2 (message):\r\n"
                  "  RodakOS Stage A feature 'jpeg_alloc' is restricted to esp32s3, the only\r\n"
                  "  target its managed components\r\nCall Stack (most recent call first):\r\n"
                  "  sub/s.cmake:4 (f)\r\n  CMakeLists.txt:4 (include)\r\n\r\n\r\n"
                  "CMake Error: Could not create named generator Bogus\r\n\r\n"
                  "-- Configuring incomplete, errors occurred!\r\n")
        self.assertEqual(firmware_ci.cmake_errors(output), [
            ("sub/s.cmake", "message",
             "RodakOS Stage A feature 'jpeg_alloc' is restricted to esp32s3, the only target its managed components"),
            (None, None, "")])

    def test_body_keeps_every_indented_paragraph_of_one_fatal(self):
        """CMake prints message(FATAL_ERROR "a\\n\\nb") as indented paragraphs split by blank lines;
        a correct first paragraph followed by more indented text is not an exact match."""
        check = firmware_ci.root_gate_problem

        def output(paragraphs, *, gap=("", "", ""), stack=(), tail=(), crlf=False):
            lines = ["Executing action: reconfigure", "CMake Error at CMakeLists.txt:274 (message):"]
            for number, text in enumerate(paragraphs):
                if number:
                    lines += list(gap)
                lines += textwrap.wrap(text, width=40, initial_indent="  ", subsequent_indent="  ",
                                       break_long_words=False, break_on_hyphens=False)
            if stack:
                lines += ["Call Stack (most recent call first):", *(f"  {frame}" for frame in stack)]
            lines += ["", "", *tail, "-- Configuring incomplete, errors occurred!"]
            return ("\r\n" if crlf else "\n").join(lines) + "\n"

        extra = "Unexpected second paragraph that the root gate never prints."
        gaps = {"one blank": ("",), "three blanks": ("", "", ""), "whitespace-only": ("", "   ", "\t", "")}
        stack = ("C:/w/rodakos/build/run_root.cmake:2 (include)",)
        tail = ("See also C:/w/rodakos/build/CMakeFiles/CMakeOutput.log",)
        for case in firmware_ci.STAGE_A_CI_NEGATIVE_CASES:
            expected = case["root_gate"]
            flat = " ".join(expected.split())
            for crlf in (False, True):
                for gap_name, gap in gaps.items():
                    with self.subTest(case=case["name"], crlf=crlf, gap=gap_name):
                        for kwargs in ({}, {"stack": stack}, {"tail": tail}):
                            wrong = output([expected, extra], gap=gap, crlf=crlf, **kwargs)
                            self.assertEqual(firmware_ci.cmake_errors(wrong)[0][2], f"{flat} {extra}")
                            problem = check(1, wrong, expected, exact=True)
                            self.assertIsNotNone(problem)
                            self.assertIn("the root CMake error is", problem)
                            self.assertIsNone(check(1, output([expected], crlf=crlf, **kwargs), expected,
                                                    exact=True))
                        # Extra text before the expected paragraph is not the gate's message either.
                        self.assertIsNotNone(check(1, output([extra, expected], gap=gap, crlf=crlf), expected,
                                                   exact=True))
            # The call stack and the unindented context after it stay outside the body.
            errors = firmware_ci.cmake_errors(output([expected], stack=stack, tail=(f"  {extra}",)))
            self.assertEqual(errors, [("CMakeLists.txt", "message", flat)])
        # A second error after blank lines is still a second error, not part of the first body.
        expected = firmware_ci.STAGE_A_CI_NEGATIVE_CASES[0]["root_gate"]
        two = output([expected], tail=("CMake Error at CMakeLists.txt:243 (message):", f"  {extra}", ""))
        self.assertEqual(len(firmware_ci.cmake_errors(two)), 2)
        self.assertIn("printed 2 CMake errors", check(1, two, expected, exact=True))
        # The six D2 fragments keep their containment match over the full multi-paragraph body.
        legacy = next(r for r in firmware_ci.stage_a_negative_recipes() if r["name"] == "rtc_without_transport")
        self.assertIsNone(check(1, output([legacy["root_gate"], extra]), legacy["root_gate"], exact=False))
        self.assertIsNotNone(check(1, output([extra, extra]), legacy["root_gate"], exact=False))

    def run_runner(self, root, output, fake, environment):
        with patch.object(firmware_ci, "ROOT", root), patch.object(firmware_ci.subprocess, "run", fake), \
                patch.dict(os.environ, environment, clear=False), patch("builtins.print"):
            if "IDF_TARGET" not in environment:
                os.environ.pop("IDF_TARGET", None)
            try:
                return firmware_ci.stage_a_negative_controls(output), None, os.environ.get("IDF_TARGET")
            except RuntimeError as error:
                return None, str(error), os.environ.get("IDF_TARGET")

    def test_ci_runner_selects_each_board_chip_and_restores_the_environment(self):
        with tempfile.TemporaryDirectory(prefix="rodak-ci-stage-a-run-") as tmp:
            root = Path(tmp) / "root"
            fixture = root / firmware_ci.PROBE_FIXTURES / "invalid_recipes.json"
            fixture.parent.mkdir(parents=True)
            fixture.write_bytes((FIXTURES / "invalid_recipes.json").read_bytes())
            output = Path(tmp) / "out"
            output.mkdir()
            seen = []
            full_text = {"rtc_display_without_jpeg": "RodakOS Stage A features 'ui' and 'rtc' select the display "
                                                     "peer, which requires 'jpeg_alloc'",
                         "rtc_without_transport": "RodakOS Stage A feature 'rtc' has no transport: add 'camera' "
                                                  "for the camera peer or 'ui' and 'jpeg_alloc' for the display peer"}

            def case_for(command):
                manifest = json.loads(Path(command[-2].split("=", 1)[1]).read_text(encoding="utf-8"))
                seen.append((manifest["board"], tuple(manifest["features"]), os.environ["IDF_TARGET"]))
                return next(c for c in firmware_ci.stage_a_negative_recipes()
                            if c["board"] == manifest["board"] and c["features"] == manifest["features"]
                            and c.get("idf_target", firmware_ci.CHIP_BOARDS[c["board"]]) == os.environ["IDF_TARGET"])

            def fake(command, **kwargs):
                case = case_for(command)
                return SimpleNamespace(returncode=1, stdout=idf_py_failure(
                    full_text.get(case["name"], case["root_gate"]),
                    call_stack=("C:/w/rodakos/build/run_root.cmake:2 (include)",)))

            results, error, after = self.run_runner(root, output, fake, {"IDF_TARGET": "esp32s3"})
            self.assertIsNone(error)
            self.assertEqual(after, "esp32s3")
            self.assertEqual(list(results), [*firmware_ci.PRE_PROJECT_NEGATIVE_CASES, *CI_STAGE_A_CASE_NAMES])
            self.assertEqual({name: r["match"] for name, r in results.items()},
                             {**{name: "fragment" for name in firmware_ci.PRE_PROJECT_NEGATIVE_CASES},
                              **{name: "exact" for name in CI_STAGE_A_CASE_NAMES}})
            self.assertIn(("rymcu_esp32c3_devkitm_1", ("storage", "usb_msc"), "esp32c3"), seen)
            self.assertIn(("rymcu_esp32_devkitc", ("iot_kit",), "esp32s3"), seen)
            self.assertEqual(results["environment_target_mismatch"]["idfTarget"], "esp32s3")
            self.assertTrue(all(path.is_relative_to(root / "build/stage-a-negative")
                                for path in root.rglob("product.json")))

            def wrong(command, **kwargs):
                return SimpleNamespace(returncode=1, stdout=idf_py_failure("RodakOS Stage A feature 'x' requires 'y'"))

            _, error, after = self.run_runner(root, output, wrong, {"IDF_TARGET": "esp32s3"})
            self.assertRegex(error, "Stage A negative apps_without_ui did not fail")
            self.assertEqual(after, "esp32s3")

            # Each CI case alone answered by a misleading status plus another sole root fatal, a
            # non-root error, or a zero exit fails the run, which restores IDF_TARGET whether the
            # shell had none or another chip, including after a non-S3 case set esp32 or esp32c3.
            def answer(failing, how):
                def run(command, **kwargs):
                    case = case_for(command)
                    text = full_text.get(case["name"], case["root_gate"])
                    if case["name"] != failing:
                        return SimpleNamespace(returncode=1, stdout=idf_py_failure(text))
                    if how == "status":
                        return SimpleNamespace(returncode=1, stdout=idf_py_failure(
                            "RodakOS Stage A feature 'apps' requires 'ui'", before=(f"-- {text}",)))
                    if how == "non-root":
                        return SimpleNamespace(returncode=1, stdout=idf_py_failure(
                            text, location="main/CMakeLists.txt:9 (message)"))
                    return SimpleNamespace(returncode=0, stdout=f"-- {text}\n-- Configuring done\n")
                return run

            for failing in CI_STAGE_A_CASE_NAMES:
                case = next(c for c in firmware_ci.STAGE_A_CI_NEGATIVE_CASES if c["name"] == failing)
                for how in ("status", "non-root", "exit 0"):
                    for environment in ({}, {"IDF_TARGET": "esp32p4"}):
                        with self.subTest(case=failing, how=how, environment=environment):
                            _, error, after = self.run_runner(root, output, answer(failing, how), environment)
                            self.assertRegex(error or "", f"Stage A negative {failing} did not fail")
                            self.assertEqual(after, environment.get("IDF_TARGET"))
                            if firmware_ci.CHIP_BOARDS[case["board"]] != "esp32s3":
                                self.assertNotEqual(after, firmware_ci.CHIP_BOARDS[case["board"]])
            for environment in ({}, {"IDF_TARGET": "esp32c6"}):
                with self.subTest(success_environment=environment):
                    _, error, after = self.run_runner(root, output, fake, environment)
                    self.assertIsNone(error)
                    self.assertEqual(after, environment.get("IDF_TARGET"))
            with patch.object(firmware_ci, "ROOT", root), patch("builtins.print"), \
                    patch.object(firmware_ci, "STAGE_A_CI_NEGATIVE_CASES",
                                 firmware_ci.STAGE_A_CI_NEGATIVE_CASES[:1] * 2):
                with self.assertRaisesRegex(RuntimeError, "Duplicate Stage A negative recipe names"):
                    firmware_ci.stage_a_negative_recipes()


class TrimInputParsingTests(unittest.TestCase):
    def test_sdkconfig_parses_set_and_unset_options(self):
        values = firmware_ci.parse_sdkconfig('CONFIG_A=y\n# CONFIG_B is not set\nCONFIG_C="x"\n# comment\n')
        self.assertEqual(values, {"CONFIG_A": "y", "CONFIG_B": "n", "CONFIG_C": '"x"'})

    def test_cmake_cache_keeps_empty_values(self):
        cache = firmware_ci.parse_cmake_cache("RODAK_OTA_FAULT_INJECTION_PHASE:STRING=\nA:BOOL=OFF\n//x\n")
        self.assertEqual(cache, {"RODAK_OTA_FAULT_INJECTION_PHASE": "", "A": "OFF"})

    def test_nm_parser_keeps_weak_definitions_and_drops_undefined(self):
        symbols = firmware_ci.parse_defined_symbols(
            "4200c0f4 T jpeg_calloc\n4200c0f8 W RegisterHomeApp(PhoneAppRegistry&)\n"
            "         U esp_psram_get_size\n00000010 a .callsz\n")
        self.assertEqual(symbols["RegisterHomeApp(PhoneAppRegistry&)"], "W")
        self.assertIn("jpeg_calloc", symbols)
        self.assertNotIn("esp_psram_get_size", symbols)

    def test_ninja_deps_lists_every_dependency(self):
        deps = firmware_ci.parse_ninja_deps(
            "a.obj: #deps 2, deps mtime 1 (VALID)\n    src/a.cc\n    inc/a.h\n\nb.obj: #deps 1\n    b.c\n")
        self.assertEqual(deps, ["src/a.cc", "inc/a.h", "b.c"])

    def test_ninja_dep_records_keep_objects_and_flag_inconsistent_listings(self):
        # Header shape copied from real Ninja 1.12.1 `-t deps` output of the IDF 6.0.2 Env build.
        text = ("esp-idf/main/CMakeFiles/__idf_main.dir/__/products/env_display_node/main/app_main.cc.obj: "
                "#deps 2, deps mtime 8189046870539145 (STALE)\n    C:/w/products/env_display_node/main/app_main.cc\n"
                "    C:/w/components/rodakos_cloud/phone_os/user_app.h\n\n")
        records, malformed = firmware_ci.parse_ninja_dep_records(text)
        self.assertEqual(list(records), ["esp-idf/main/CMakeFiles/__idf_main.dir/__/products/env_display_node/"
                                         "main/app_main.cc.obj"])
        self.assertEqual(malformed, [])
        for broken in (text.replace("#deps 2", "#deps 3"), "    orphan.h\n" + text, text + text,
                       "garbage line\n    x.h\n"):
            with self.subTest(broken=broken[:30]):
                self.assertTrue(firmware_ci.parse_ninja_dep_records(broken)[1])
        self.assertEqual(firmware_ci.parse_ninja_dep_records(""), ({}, []))
        self.assertEqual(firmware_ci.parse_ninja_dep_states(text), {
            "esp-idf/main/CMakeFiles/__idf_main.dir/__/products/env_display_node/main/app_main.cc.obj": "STALE"})

    def test_partition_records_keep_every_app_entry_from_the_real_csv(self):
        records = app_records(PARTITIONS_4M)
        self.assertEqual(records, [{"subtype": "ota_0", "label": "ota_0", "offset": 0x20000, "size": 0x1D0000},
                                   {"subtype": "ota_1", "label": "ota_1", "offset": 0x1F0000, "size": 0x1D0000}])
        self.assertEqual(firmware_ci.app_partition_problems(records, 1_743_664), [])
        duplicated = app_records(PARTITIONS_4M + [("ota_0", 0, 0x10, 0x3D0000, 0x1D0000)])
        self.assertEqual(len(duplicated), 3)

    # Env amendment digests keyed by (file bytes, listing line terminator), computed outside amend_hash
    # with sha256sum over printf'd "name:sha256" listings. ("crlf", "\r\n") 8f1f... is the
    # RODAKOS_AMEND_HASH the Windows generate_board_config.ps1 pinned for Env on a w/crlf checkout.
    ENV_AMEND_HASHES = {
        ("lf", "\n"): "c20c19082fc635546aa0ac124e6b52f5f07892fab903952015e5eacbd4739d0a",
        ("lf", "\r\n"): "2d4f0009d5228fa9608e3a3d4b730a00d106e71a38cb0d4bdd67b131f99241fa",
        ("crlf", "\n"): "01085835a5344c46a523ea2c8f09ca4d2e1bfc839104ebaa80df48379d5dc8d7",
        ("crlf", "\r\n"): "8f1f393d32d9043ee03b6bfddb4be1f88d75fcbe6c7ff968d7a1e864bceaf445",
    }

    def test_amend_hash_matches_generate_board_config_for_lf_and_crlf_checkouts(self):
        source = firmware_ci.ROOT / "products/env_display_node/amend"
        names = sorted(path.name for path in source.iterdir() if path.is_file())
        self.assertEqual(names, ["board_amend.yaml", "devices_amend.yaml", "peripherals_amend.yaml", "setup_panel.c"])
        lf_bytes = {name: (source / name).read_bytes().replace(b"\r\n", b"\n") for name in names}
        variants = {"lf": lf_bytes, "crlf": {name: data.replace(b"\n", b"\r\n") for name, data in lf_bytes.items()}}
        with tempfile.TemporaryDirectory() as directory:
            for eol, files in variants.items():
                (Path(directory) / eol).mkdir()
                for name, data in files.items():
                    (Path(directory) / eol / name).write_bytes(data)
            for (eol, linesep), expected in self.ENV_AMEND_HASHES.items():
                with self.subTest(eol=eol, linesep=linesep), patch.object(firmware_ci.os, "linesep", linesep):
                    self.assertEqual(firmware_ci.amend_hash(Path(directory) / eol), expected)
            # The digest covers raw bytes: one changed byte in one file moves it.
            edited = Path(directory) / "crlf" / "setup_panel.c"
            edited.write_bytes(edited.read_bytes() + b" ")
            with patch.object(firmware_ci.os, "linesep", "\r\n"):
                self.assertNotEqual(firmware_ci.amend_hash(edited.parent), self.ENV_AMEND_HASHES[("crlf", "\r\n")])
        # The real checkout may hold any mix of line endings Git legitimately wrote per file. Its expected
        # digest is rebuilt here from each file's raw bytes, the fixed name order above and this host's
        # listing terminator, without amend_hash or firmware_ci.digest.
        listing = "".join(f"{name}:{hashlib.sha256((source / name).read_bytes()).hexdigest()}{os.linesep}"
                          for name in names)
        expected = hashlib.sha256(listing.encode("utf-8")).hexdigest()
        self.assertEqual(firmware_ci.amend_hash(source), expected)
        self.assertEqual(firmware_ci.amend_hash(None), "none")

    def test_worktree_hygiene_allows_only_regenerated_configs_and_results(self):
        allowed, unexpected = firmware_ci.classify_worktree_status([
            " D sdkconfig", " M recovery/sdkconfig", " M dependencies.lock",
            "?? firmware-ci-results/build.log", " M CMakeLists.txt", "?? managed_components_x/a",
            " M partitions_4m_ab.csv", "?? products/new/product.json", "R  sdkconfig"])
        self.assertEqual(allowed, [" D sdkconfig", " M recovery/sdkconfig", " M dependencies.lock",
                                   "?? firmware-ci-results/build.log"])
        self.assertEqual(len(unexpected), 5)

    def test_stage_records_the_failing_step(self):
        with tempfile.TemporaryDirectory() as directory, patch("builtins.print"):
            with self.assertRaisesRegex(RuntimeError, "boom"):
                with firmware_ci.stage(directory, "probe x: build"):
                    raise RuntimeError("boom")
            failure = json.loads((Path(directory) / "failure.json").read_text())
            self.assertEqual(failure["stage"], "probe x: build")
            self.assertIn("boom", failure["error"])


FAKE_COMPILER = """import sys
source, obj, depfile, header = sys.argv[1:5]
open(obj, "w").write("object of " + source)
deps = [source] + ([header] if header != "-" else [])
open(depfile, "w").write(" ".join(d.replace(" ", "\\\\ ") for d in [obj + ":"] + deps) + "\\n")
"""


def make_link(link, target):
    """A directory symlink, or a Windows junction where symlinks need privileges; None if neither."""
    try:
        os.symlink(target, link, target_is_directory=True)
        return link
    except OSError:
        if os.name != "nt":
            return None
    import _winapi
    try:
        _winapi.CreateJunction(str(target), str(link))
    except OSError:
        return None
    return link


@unittest.skipUnless(shutil.which("ninja") or os.environ.get("GITHUB_ACTIONS") == "true",
                     "ninja is not on PATH (CI always has it after export.sh)")
class RealNinjaObjectTests(unittest.TestCase):
    """Run a real Ninja project whose depfiles come from a stand-in compiler, then read its own
    `ninja -t deps` verdicts through the same association code the CI audit uses."""

    def setUp(self):
        directory = tempfile.TemporaryDirectory(prefix="rodakos ninja objects ")
        self.addCleanup(directory.cleanup)
        self.root = Path(os.path.realpath(directory.name))
        self.build = self.root / "build"
        self.build.mkdir()
        (self.root / "cc.py").write_text(FAKE_COMPILER, encoding="utf-8")
        (self.root / "header.h").write_text("#define MARKER 1\n", encoding="utf-8")
        for name in ("a.c", "b.cc", "vectors.S"):
            (self.root / name).write_text("/* source */\n", encoding="utf-8")
        python = Path(sys.executable).as_posix()
        root = self.root.as_posix().replace(":", "$:").replace(" ", "$ ")
        (self.build / "build.ninja").write_text(
            f"rule cc\n  command = \"{python}\" ../cc.py $in $out $out.d $header\n"
            "  depfile = $out.d\n  deps = gcc\n"
            f"rule asm\n  command = \"{python}\" ../cc.py $in $out $out.d -\n"
            f"build obj/a.c.obj: cc {root}/a.c\n  header = ../header.h\n"
            f"build obj/b.cc.obj: cc {root}/b.cc\n  header = -\n"
            f"build obj/vectors.S.obj: asm {root}/vectors.S\n", encoding="utf-8")
        subprocess.run([self.ninja(), "-C", str(self.build), "-j", "1"], check=True, capture_output=True)
        self.commands = [{"directory": self.build.as_posix(), "file": (self.root / name).as_posix(),
                          "output": f"obj/{name}.obj"} for name in ("a.c", "b.cc", "vectors.S")]

    def ninja(self):
        return shutil.which("ninja")

    def problems(self, commands=None):
        text = subprocess.run([self.ninja(), "-C", str(self.build), "-t", "deps"], check=True,
                              capture_output=True, text=True).stdout
        facts = firmware_ci.compiled_object_facts(self.build, commands or self.commands, text, self.root)
        return firmware_ci.dependency_coverage_problems(facts), facts, text

    def test_built_objects_with_valid_records_are_accepted(self):
        problems, facts, text = self.problems()
        self.assertEqual(problems, [])
        self.assertEqual(text.count("(VALID)"), 2)
        self.assertEqual([(o["object"], o["dep_state"], o["deps"]) for o in facts["objects"]],
                         [("present", "VALID", 2), ("present", "VALID", 1), ("present", None, 0)])
        self.assertIn("header.h", [Path(dep).name for dep in facts["header_deps"]])

    def test_relative_sources_and_absolute_outputs_keep_their_association(self):
        commands = copy.deepcopy(self.commands)
        commands[0]["file"] = os.path.relpath(commands[0]["file"], self.build)
        commands[1]["output"] = (self.build / commands[1]["output"]).as_posix()
        (self.build / "sub").mkdir()
        commands[2]["output"] = str(self.build / "sub" / ".." / commands[2]["output"])
        problems, facts, _ = self.problems(commands)
        self.assertEqual(problems, [])
        self.assertEqual(facts["objects"][1]["output"], "obj/b.cc.obj")

    def test_deleting_only_the_object_is_rejected(self):
        (self.build / "obj/a.c.obj").unlink()
        problems, facts, text = self.problems()
        self.assertIn("(STALE)", text)
        self.assertEqual(facts["objects"][0]["object"], "missing")
        self.assertTrue(any("not files of this build directory: ['obj/a.c.obj (missing)']" in p for p in problems))
        self.assertTrue(any("not VALID for this build: ['obj/a.c.obj (STALE)']" in p for p in problems))

    def test_making_only_the_record_stale_is_rejected(self):
        future = (self.build / "obj/b.cc.obj").stat().st_mtime_ns + 3_600 * 10**9
        os.utime(self.build / "obj/b.cc.obj", ns=(future, future))
        problems, facts, _ = self.problems()
        self.assertEqual(facts["objects"][1]["object"], "present")
        self.assertEqual(problems, ["1 C/C++ ninja deps records are not VALID for this build: "
                                    "['obj/b.cc.obj (STALE)']"])

    def test_objects_outside_this_build_or_without_output_are_rejected(self):
        other = self.root / "other"
        other.mkdir()
        (other / "a.c.obj").write_text("foreign object", encoding="utf-8")
        commands = copy.deepcopy(self.commands)
        commands[0]["output"] = "../other/a.c.obj"
        del commands[1]["output"]
        problems, facts, _ = self.problems(commands)
        self.assertEqual([o["object"] for o in facts["objects"][:2]], ["outside build", "unassociated"])
        self.assertTrue(any("(outside build)" in p and "(unassociated)" in p for p in problems), problems)

    def test_object_reached_through_a_link_to_another_build_is_rejected(self):
        other = self.root / "other-build"
        (other / "obj").mkdir(parents=True)
        shutil.copy2(self.build / "obj/a.c.obj", other / "obj/a.c.obj")
        shutil.rmtree(self.build / "obj")
        if make_link(self.build / "obj", other / "obj") is None:
            self.skipTest("neither directory symlinks nor junctions are available")
        problems, facts, _ = self.problems()
        self.assertEqual(facts["objects"][0]["object"], "redirected")
        self.assertTrue(any("(redirected)" in p for p in problems), problems)

    def test_object_hard_linked_to_another_build_is_rejected(self):
        other = self.root / "other-build"
        other.mkdir()
        obj = self.build / "obj/a.c.obj"
        shutil.copy2(obj, other / "a.c.obj")
        obj.unlink()
        os.link(other / "a.c.obj", obj)
        problems, facts, text = self.problems()
        self.assertEqual(text.count("(VALID)"), 2)
        self.assertEqual(facts["objects"][0]["object"], "hard-linked")
        self.assertEqual(problems, ["1 C/C++ objects are not files of this build directory: "
                                    "['obj/a.c.obj (hard-linked)']"])

    def test_parent_step_over_a_link_to_another_build_is_rejected(self):
        # `jump/..` folds lexically to the build itself, but the OS leaves through the link first.
        other = self.root / "elsewhere" / "other-build"
        (other.parent / "obj").mkdir(parents=True)
        other.mkdir()
        shutil.copy2(self.build / "obj/a.c.obj", other.parent / "obj/a.c.obj")
        if make_link(self.build / "jump", other) is None:
            self.skipTest("neither directory symlinks nor junctions are available")
        commands = copy.deepcopy(self.commands)
        commands[0]["output"] = "jump/../obj/a.c.obj"
        commands[1]["output"] = "missing/../obj/b.cc.obj"
        problems, facts, text = self.problems(commands)
        self.assertEqual(text.count("(VALID)"), 2)
        self.assertEqual([o["object"] for o in facts["objects"][:2]], ["redirected", "unresolvable"])
        self.assertEqual([o["deps"] for o in facts["objects"][:2]], [0, 0])
        self.assertTrue(any("(redirected)" in p and "(unresolvable)" in p for p in problems), problems)

    def test_compile_directory_reached_through_a_link_is_rejected(self):
        if make_link(self.root / "aliased-build", self.build) is None:
            self.skipTest("neither directory symlinks nor junctions are available")
        commands = copy.deepcopy(self.commands)
        commands[0]["directory"] = (self.root / "aliased-build").as_posix()
        commands[1]["directory"] = (self.build / "obj").as_posix()
        commands[1]["output"] = "b.cc.obj"
        problems, facts, _ = self.problems(commands)
        self.assertEqual([o["object"] for o in facts["objects"][:2]], ["directory redirected", "present"])
        self.assertEqual(problems, ["1 C/C++ objects have no ninja deps record: ['obj/a.c.obj']",
                                    "1 C/C++ objects are not files of this build directory: "
                                    "['obj/a.c.obj (directory redirected)']"])

    def add_edges(self, *edges):
        """Append build edges for c.c to the real project and let Ninja build them."""
        (self.root / "c.c").write_text("/* source */\n", encoding="utf-8")
        def escape(path):
            return Path(path).as_posix().replace(":", "$:").replace(" ", "$ ")

        with (self.build / "build.ninja").open("a", encoding="utf-8") as ninja:
            for output, source in edges:
                ninja.write(f"build {escape(output)}: cc {escape(source)}\n  header = -\n")
        subprocess.run([self.ninja(), "-C", str(self.build), "-j", "1"], check=True, capture_output=True)

    def test_absolute_ninja_output_nodes_are_matched_to_their_object(self):
        absolute = self.build / "obj" / "c.c.obj"
        self.add_edges((absolute, self.root / "c.c"))
        commands = [*self.commands, {"directory": self.build.as_posix(), "file": (self.root / "c.c").as_posix(),
                                     "output": "obj/c.c.obj"}]
        problems, facts, text = self.problems(commands)
        self.assertIn(f"{absolute.as_posix()}: #deps 1", text.replace("\\", "/"))
        self.assertEqual(problems, [])
        self.assertEqual(facts["objects"][3], {"output": "obj/c.c.obj", "source": "c.c", "deps": 1,
                                               "first_dep": "c.c", "object": "present", "dep_state": "VALID"})
        commands[3]["output"] = absolute.as_posix()
        self.assertEqual(self.problems(commands)[0], [])

    def test_ninja_records_folding_onto_one_object_are_rejected(self):
        # The same logical object as a relative and an absolute node, from one source and from two.
        for second_source in ("c.c", "b.cc"):
            with self.subTest(second_source=second_source):
                self.setUp()
                self.add_edges(("obj/c.c.obj", self.root / "c.c"),
                               (self.build / "obj" / "c.c.obj", self.root / second_source))
                commands = [*self.commands, {"directory": self.build.as_posix(),
                                             "file": (self.root / "c.c").as_posix(), "output": "obj/c.c.obj"}]
                problems, facts, text = self.problems(commands)
                # Ninja keeps both records; the later build of the shared file leaves the first STALE.
                self.assertIn("obj/c.c.obj: #deps 1", text)
                self.assertIn(f"{(self.build / 'obj' / 'c.c.obj').as_posix()}: #deps 1", text.replace("\\", "/"))
                self.assertEqual(facts["objects"][3]["deps"], 0)
                self.assertTrue(any("2 ninja records name one object" in p for p in problems), problems)
                self.assertTrue(any("no ninja deps record: ['obj/c.c.obj']" in p for p in problems), problems)

    def test_two_compile_commands_for_one_object_are_rejected(self):
        commands = copy.deepcopy(self.commands)
        commands[1]["output"] = (self.build / "obj" / "a.c.obj").as_posix()
        problems, facts, _ = self.problems(commands)
        self.assertEqual(facts["objects"][1]["output"], "obj/a.c.obj")
        self.assertTrue(any("compiles several sources into one object: [\"obj/a.c.obj <- ['a.c', 'b.cc']\"]" in p
                            for p in problems), problems)


class ObjectPathTypeAndIdentityTests(unittest.TestCase):
    """Plain directories, regular files and hand-written Ninja records only: the compile directory
    and every entry a path steps into or back over must be a real directory, and one physical object
    has one compile entry and one record whichever spelling names it."""

    RECORDS = (("obj/a.c.obj", "a.c"), ("obj/b.cc.obj", "b.cc"))

    def setUp(self):
        directory = tempfile.TemporaryDirectory(prefix="rodakos object identity ")
        self.addCleanup(directory.cleanup)
        self.root = Path(os.path.realpath(directory.name))
        self.build = self.root / "build"
        (self.build / "obj").mkdir(parents=True)
        (self.build / "sub").mkdir()
        for name in ("a.c", "b.cc"):
            (self.root / name).write_text("/* source */\n", encoding="utf-8")
            (self.build / "obj" / f"{name}.obj").write_text("object\n", encoding="utf-8")
        self.builds = [self.build]
        self.commands = [{"directory": self.build.as_posix(), "file": (self.root / name).as_posix(),
                          "output": f"obj/{name}.obj"} for name in ("a.c", "b.cc")]

    def problems(self, commands=None, records=RECORDS):
        text = "".join(f"{name}: #deps 1, deps mtime 1 (VALID)\n    {(self.root / source).as_posix()}\n"
                       for name, source in records)
        facts = firmware_ci.compiled_object_facts(self.build, commands or self.commands, text, self.root)
        return firmware_ci.dependency_coverage_problems(facts), facts

    def test_plain_objects_in_real_directories_are_accepted(self):
        problems, facts = self.problems()
        self.assertEqual(problems, [])
        self.assertEqual([(o["object"], o["dep_state"]) for o in facts["objects"]],
                         [("present", "VALID"), ("present", "VALID")])
        commands = copy.deepcopy(self.commands)
        commands[0]["output"] = (self.build / "obj" / "a.c.obj").as_posix()
        commands[1]["directory"] = (self.build / "sub").as_posix() + "/"
        commands[1]["output"] = "../obj/b.cc.obj"
        problems, facts = self.problems(commands)
        self.assertEqual(problems, [])
        self.assertEqual([o["output"] for o in facts["objects"]], ["obj/a.c.obj", "obj/b.cc.obj"])

    def test_paths_need_directories_wherever_they_step_into_or_back_over_an_entry(self):
        member = firmware_ci.build_member
        self.assertEqual(member("sub/../obj/a.c.obj", self.build, self.builds), ("obj/a.c.obj", None))
        self.assertEqual(member("obj/", self.build, self.builds), ("obj", None))
        self.assertEqual(member(self.build / "obj", None, self.builds, directory=True), ("obj", None))
        for spelling in ("obj/a.c.obj/../a.c.obj", "obj/a.c.obj/", "obj/a.c.obj/.", "obj/a.c.obj/x"):
            with self.subTest(spelling=spelling):
                self.assertEqual(member(spelling, self.build, self.builds), (None, "not a directory"))
        self.assertEqual(member(self.build / "obj" / "a.c.obj", None, self.builds, directory=True),
                         (None, "not a directory"))

    def test_compile_directory_must_be_a_directory_even_for_absolute_outputs(self):
        commands = copy.deepcopy(self.commands)
        commands[0]["directory"] = (self.build / "obj" / "a.c.obj").as_posix()
        commands[0]["output"] = (self.build / "obj" / "a.c.obj").as_posix()
        commands[1]["directory"] = (self.build / "obj" / "a.c.obj").as_posix() + "/.."
        problems, facts = self.problems(commands)
        self.assertEqual([(o["object"], o["deps"]) for o in facts["objects"]],
                         [("directory not a directory", 0), ("directory not a directory", 0)])
        self.assertTrue(any(p.startswith("2 C/C++ objects are not files of this build directory")
                            and p.count("(directory not a directory)") == 2 for p in problems), problems)

    def test_object_outputs_with_directory_endings_are_refused(self):
        commands = copy.deepcopy(self.commands)
        commands[0]["output"] = "obj/a.c.obj/"
        commands[1]["output"] = (self.build / "obj" / "b.cc.obj").as_posix() + "/."
        problems, facts = self.problems(commands)
        self.assertEqual([(o["object"], o["deps"]) for o in facts["objects"]],
                         [("not a directory", 0), ("not a directory", 0)])
        self.assertTrue(any("(not a directory)" in p for p in problems), problems)

    def test_object_identity_is_the_physical_file_or_fails_closed(self):
        def status(mode, dev=7, ino=9):
            return SimpleNamespace(st_mode=mode, st_dev=dev, st_ino=ino, st_file_attributes=0)

        identity = firmware_ci.object_identity
        regular, folder, link = stat.S_IFREG | 0o644, stat.S_IFDIR | 0o755, stat.S_IFLNK | 0o777
        self.assertEqual(identity("obj/a.obj", status(regular)), ("file", 7, 9))
        self.assertEqual(identity("obj/a.obj", None), ("path", os.path.normcase("obj/a.obj")))
        for unconfirmed in (status(regular, ino=0), status(regular, dev=0), status(folder), status(link)):
            with self.subTest(status=unconfirmed):
                self.assertIsNone(identity("obj/a.obj", unconfirmed))
        relative = identity("obj/a.c.obj", os.lstat(self.build / "obj" / "a.c.obj"))
        self.assertEqual(relative[0], "file")
        self.assertEqual(relative, identity("obj/a.c.obj", os.lstat((self.build / "obj" / "a.c.obj").as_posix())))
        self.assertNotEqual(relative, identity("obj/b.cc.obj", os.lstat(self.build / "obj" / "b.cc.obj")))

    def same_object(self, key, status):
        """Stand-in identity: both objects are two spellings of one physical file."""
        return ("file", "one object") if status is not None else ("path", key)

    def test_two_spellings_of_one_object_cannot_hold_two_compile_entries(self):
        with patch.object(firmware_ci, "object_identity", self.same_object):
            problems, facts = self.problems(records=self.RECORDS[:1])
        self.assertEqual(facts["duplicate_objects"], ["obj/a.c.obj <- ['a.c', 'b.cc']"])
        self.assertTrue(any("compiles several sources into one object" in p for p in problems), problems)

    def test_two_spellings_of_one_object_cannot_hold_two_ninja_records(self):
        with patch.object(firmware_ci, "object_identity", self.same_object):
            problems, facts = self.problems(commands=self.commands[:1])
        self.assertEqual(facts["objects"][0]["deps"], 0)
        self.assertIn("2 ninja records name one object: ['obj/a.c.obj', 'obj/b.cc.obj']",
                      facts["dep_malformed"])
        self.assertTrue(any("no ninja deps record: ['obj/a.c.obj']" in p for p in problems), problems)

    def test_an_object_without_a_confirmable_identity_is_refused(self):
        with patch.object(firmware_ci, "object_identity", lambda key, status: None):
            problems, facts = self.problems()
        self.assertEqual([(o["object"], o["deps"]) for o in facts["objects"]],
                         [("identity unconfirmed", 0), ("identity unconfirmed", 0)])
        self.assertIn("ninja record obj/a.c.obj names no confirmable object file", facts["dep_malformed"])
        self.assertTrue(any("(identity unconfirmed)" in p for p in problems), problems)

    def test_missing_objects_keep_their_build_path_diagnostic(self):
        (self.build / "obj" / "a.c.obj").unlink()
        commands = copy.deepcopy(self.commands)
        commands[0]["output"] = (self.build / "obj" / "a.c.obj").as_posix()
        problems, facts = self.problems(commands)
        self.assertEqual((facts["objects"][0]["output"], facts["objects"][0]["object"]), ("obj/a.c.obj", "missing"))
        self.assertEqual(problems, ["1 C/C++ objects are not files of this build directory: "
                                    "['obj/a.c.obj (missing)']"])


class BuildEntryTests(unittest.TestCase):
    """Drive the real build() entry in its CI order; only IDF commands and the heavy BigSmart,
    package and headless inspectors are replaced, so stage order, the Env hybrid gate followed by
    the trim audit, failure records and worktree hygiene all run as in Actions."""

    COPIED = ("dependencies.lock", ".gitignore", "sdkconfig", "recovery/sdkconfig",
              "products/env_display_node/product.json", "products/esp32s3_devkitc_psram_node/product.json",
              "products/esp32_oled_button_node/product.json",
              "tests/product_compose/fixtures/mid_ui_apps_probe/product.json",
              "tests/product_compose/fixtures/rtc_display_probe/product.json",
              "tests/miniapp_sandbox/idf_probe/product.json",
              *(f"components/rodakos_hal_boards/boards/rymcu/{board}/board.json"
                for board, _ in firmware_ci.HEADLESS_CI_BOARDS))

    def setUp(self):
        checkout = tempfile.TemporaryDirectory(prefix="firmware ci entry ")
        self.addCleanup(checkout.cleanup)
        tools = tempfile.TemporaryDirectory(prefix="firmware ci runner ")
        self.addCleanup(tools.cleanup)
        self.root = Path(checkout.name).resolve()
        for name in self.COPIED:
            (self.root / name).parent.mkdir(parents=True, exist_ok=True)
            (self.root / name).write_bytes((firmware_ci.ROOT / name).read_bytes())
        git = ["git", "-C", str(self.root), "-c", "user.name=ci", "-c", "user.email=ci@example.invalid",
               "-c", "commit.gpgsign=false", "-c", "core.autocrlf=false"]
        self.git = git
        for command in (["init", "-q"], ["add", "-A"], ["commit", "-q", "-m", "fixture"]):
            subprocess.run(git + command, check=True, stdout=subprocess.DEVNULL)
        runner = Path(tools.name)
        (runner / "idf").mkdir()
        self.output = self.root / "firmware-ci-results"
        self.commands, self.fail_when, self.env_extra = [], (lambda command: False), []
        self.oled_bindings_valid = True
        self.oled_extra_config = {}
        previous = os.getcwd()
        os.chdir(self.root)
        self.addCleanup(os.chdir, previous)
        environment = patch.dict(os.environ, {"GITHUB_ACTIONS": "true", "IDF_PATH": str(runner / "idf"),
                                              "RUNNER_TEMP": str(runner)})
        for patcher in (
                environment, patch.object(firmware_ci, "ROOT", self.root),
                patch.object(firmware_ci, "run", self.fake_run),
                patch.object(firmware_ci, "environment", lambda idf: {"sourceCommit": "c" * 40}),
                patch.object(firmware_ci, "locked_components", lambda lock, download=True: None),
                patch.object(firmware_ci, "normalize_board_paths", lambda root, expected_board=None: None),
                patch.object(firmware_ci, "generate_board", self.fake_generate_board),
                patch.object(firmware_ci, "inspect_builds", lambda idf, output: "1.0.0"),
                patch.object(firmware_ci, "package", self.fake_package),
                patch.object(firmware_ci, "inspect_headless_build", lambda *args: {}),
                patch.object(firmware_ci, "collect_trim_facts", self.fake_trim_facts),
                patch.object(firmware_ci, "stage_a_negative_controls", lambda output: {}),
                patch("builtins.print")):
            patcher.start()
            self.addCleanup(patcher.stop)

    def fake_generate_board(self, board, chip, amend=None):
        gen_dir = self.root / "components/gen_bmgr_codes"
        gen_dir.mkdir(parents=True, exist_ok=True)
        if amend == "products/esp32_oled_button_node/amend":
            custom_h = ("typedef struct { int8_t i2c_addr; } dev_custom_oled_display_config_t;\n"
                        if self.oled_bindings_valid else "/* missing custom oled struct */\n")
            (gen_dir / "gen_board_device_custom.h").write_text(custom_h, encoding="utf-8")
            (gen_dir / "gen_board_device_config.c").write_text(
                "const static dev_custom_oled_display_config_t esp_bmgr_oled_display_cfg = {0};\n"
                "const static dev_button_config_t esp_bmgr_user_button_cfg = {0};\n",
                encoding="utf-8",
            )
            return "a" * 64
        return "none"

    def fake_package(self, output, keys, version, suffix, baseline=None):
        return output / ("development-" + suffix), {"fileSize": 1, "checksumValue": "0" * 64}

    def idf_builds(self):
        names = []
        for command in self.commands:
            if command[:1] == ["idf.py"] and command[-1] in ("build", "reconfigure"):
                names.append(Path(command[command.index("-B") + 1]).name if "-B" in command
                             else "recovery" if "-C" in command else command[-1])
        return names

    def project(self, build_dir, config_file):
        target = build_dir.name
        components = trim_facts(target)["components"] if target in firmware_ci.TRIM_TARGETS else ["main"]
        if target == "env_display_node":
            components = [*components, *self.env_extra]
        return {"target": "esp32s3", "build_components": components, "config_file": str(config_file),
                "build_component_info": {name: {"alias": f"idf::{name}"} for name in components}}

    def write_build(self, build_dir, config_file):
        build_dir.mkdir(parents=True, exist_ok=True)
        firmware_ci.write_json(build_dir / "project_description.json", self.project(build_dir, config_file))
        config = {"CONFIG_IDF_TARGET": '"esp32s3"', "CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE": "y"}
        if build_dir.name == "esp32s3_devkitc_psram_node":
            config.update({"CONFIG_SPIRAM": "y", "CONFIG_SPIRAM_MODE_OCT": "y",
                           "CONFIG_ESP_BOARD_NAME": f'"{firmware_ci.PROBE_BOARD}"',
                           "CONFIG_PARTITION_TABLE_CUSTOM_FILENAME": '"partitions_4m_ab.csv"'})
        elif build_dir.name == "esp32_oled_button_node":
            config.update({"CONFIG_IDF_TARGET": '"esp32"',
                           "CONFIG_ESP_BOARD_NAME": '"rymcu_esp32_devkitc"',
                           "CONFIG_PARTITION_TABLE_CUSTOM_FILENAME": '"partitions_4m_ab.csv"',
                           **self.oled_extra_config})
        elif build_dir.name in firmware_ci.TRIM_TARGETS:
            config.update(firmware_ci.TRIM_TARGETS[build_dir.name]["config_on"])
        config_file.write_text("".join(f"{key}={value}\n" for key, value in config.items()), encoding="utf-8")
        (build_dir / "CMakeCache.txt").write_text(
            "RODAKOS_HOME_HARDWARE_TEST_POPULATION:BOOL=OFF\nRODAKOS_RELEASE_TESTS:BOOL=OFF\n"
            "RODAKOS_QEMU_SMOKE:BOOL=OFF\n"
            "RODAK_OTA_FAULT_INJECTION_PHASE:STRING=\nRODAKOS_BOARD:STRING=fixture\n", encoding="utf-8")
        (build_dir / "partition_table").mkdir(exist_ok=True)
        (build_dir / "partition_table/partition-table.bin").write_bytes(partition_table(PARTITIONS_4M))
        (build_dir / "rodakos.bin").write_bytes(b"\xe9 fixture image")
        if build_dir.name == "ci_rtc_display_probe":
            firmware_ci.write_json(build_dir / "screen-jpeg-preflight.json", {"success": True})
            firmware_ci.write_json(build_dir / "screen-jpeg-linked.json", {"success": True})

    def fake_run(self, *args, cwd=None, capture=False):
        command = [str(arg) for arg in args]
        self.commands.append(command)
        if command[:1] == ["idf.py"] and command[-1] in ("build", "reconfigure"):
            if "-B" in command:
                build_dir = Path(command[command.index("-B") + 1])
                self.write_build(build_dir, build_dir / "sdkconfig")
            elif "-C" in command:
                self.write_build(self.root / "recovery/build", self.root / "recovery/sdkconfig")
            else:
                self.write_build(self.root / "build", self.root / "sdkconfig")
        if self.fail_when(command):
            raise subprocess.CalledProcessError(2, command)
        return "" if capture else None

    def fake_trim_facts(self, build_dir, target, spec, *, iso_lock, root_lock):
        facts = trim_facts(target)
        project = json.loads((Path(build_dir) / "project_description.json").read_text(encoding="utf-8"))
        extra = [name for name in project["build_components"] if name not in facts["components"]]
        facts["components"] += extra
        facts["aliases"].update({name: f"idf::{name}" for name in extra})
        facts.update(symbols_text="", empty_component_entries=0, image_sha256="0" * 64)
        return facts

    def build(self):
        firmware_ci.build()

    def test_success_keeps_the_serial_target_order_hygiene_and_result(self):
        self.env_extra = ["fatfs", "esp_driver_jpeg", "vendor__tinyusb_transport_metrics"]
        self.build()
        self.assertEqual(self.idf_builds(), ["reconfigure", "build", "recovery", *(b for b, _ in
                         firmware_ci.HEADLESS_CI_BOARDS), "esp32s3_devkitc_psram_node",
                         "esp32_oled_button_node", "env_display_node",
                         "ci_mid_ui_apps_probe", "ci_rtc_display_probe", "ci_miniapp_sandbox_probe"])
        result = json.loads((self.output / "result.json").read_text(encoding="utf-8"))
        self.assertEqual(sorted(result["trimmedTargets"]), sorted(firmware_ci.TRIM_TARGETS))
        self.assertEqual(result["headless"]["esp32_oled_button_node"]["verifiedBindings"],
                         ["gen_board_device_custom.h", "gen_board_device_config.c"])
        self.assertTrue((self.output / "esp32_oled_button_node-gen_board_device_custom.txt").is_file())
        self.assertEqual(len(result["negativeControls"]["crossRecipe"]), 12)
        hygiene = json.loads((self.output / "worktree-hygiene.json").read_text(encoding="utf-8"))
        self.assertEqual(hygiene["unexpected"], [])
        self.assertFalse((self.output / "failure-evidence.json").exists())
        self.assertFalse((self.output / "failure.json").exists())

    def test_oled_product_rejects_missing_custom_binding_header_struct(self):
        self.oled_bindings_valid = False
        with self.assertRaisesRegex(RuntimeError, r"dev_custom_oled_display_config_t"):
            self.build()
        failure = json.loads((self.output / "failure.json").read_text(encoding="utf-8"))
        self.assertEqual(failure["stage"], "headless product esp32_oled_button_node: Board Manager")
        self.assertNotIn("esp32_oled_button_node", self.idf_builds())

    def test_oled_product_rejects_unexpected_relay_driver_enablement(self):
        self.oled_extra_config = {"CONFIG_RODAKOS_IOT_DRIVER_RELAY": "y"}
        with self.assertRaisesRegex(RuntimeError, r"unexpectedly enabled CONFIG_RODAKOS_IOT_DRIVER_RELAY=y"):
            self.build()
        failure = json.loads((self.output / "failure.json").read_text(encoding="utf-8"))
        self.assertEqual(failure["stage"], "headless product esp32_oled_button_node: audit")
        self.assertNotIn("env_display_node", self.idf_builds())

    def test_env_hybrid_audit_rejects_board_device_components(self):
        self.env_extra = ["espressif__esp_lcd_touch_gt911"]
        with self.assertRaisesRegex(RuntimeError, r"Hybrid product env_display_node: board "
                                                  r"rymcu_esp32s3_devkitc_1 resolved board device component"):
            self.build()
        failure = json.loads((self.output / "failure.json").read_text(encoding="utf-8"))
        self.assertEqual(failure["stage"], "hybrid env_display_node: audit")

    def test_env_hybrid_audit_rejects_a_registry_pca9557(self):
        self.env_extra = ["espressif__esp_io_expander_pca9557"]
        with self.assertRaisesRegex(RuntimeError, r"Hybrid product env_display_node: board rymcu_esp32s3_devkitc_1 "
                                                  r"resolved board device component esp_io_expander_pca9557"):
            self.build()
        failure = json.loads((self.output / "failure.json").read_text(encoding="utf-8"))
        self.assertEqual(failure["stage"], "hybrid env_display_node: audit")

    def test_env_entry_chain_uses_exact_component_names(self):
        self.env_extra = ["espressif__tinyusb"]
        with self.assertRaisesRegex(RuntimeError, r"pulled forbidden .*espressif__tinyusb"):
            self.build()
        failure = json.loads((self.output / "failure.json").read_text(encoding="utf-8"))
        self.assertEqual(failure["stage"], "hybrid env_display_node: audit")
        self.assertNotIn("ci_mid_ui_apps_probe", self.idf_builds())

    def assert_failure(self, fail_when, stage, target, evidence):
        self.fail_when = fail_when
        with self.assertRaises(subprocess.CalledProcessError) as caught:
            self.build()
        self.assertEqual(caught.exception.returncode, 2)
        failure = json.loads((self.output / "failure.json").read_text(encoding="utf-8"))
        self.assertEqual(failure["stage"], stage)
        self.assertIn("CalledProcessError", failure["error"])
        report = json.loads((self.output / "failure-evidence.json").read_text(encoding="utf-8"))
        self.assertEqual((report["stage"], report["target"]), (stage, target))
        self.assertEqual(report["worktreeHygiene"], "clean")
        self.assertEqual(report["evidenceErrors"], [])
        self.assertEqual(sorted(report["targetEvidence"]), sorted(evidence))
        for name in evidence:
            self.assertTrue((self.output / name).is_file(), name)
        self.assertTrue((self.output / "worktree-hygiene.json").is_file())
        for path in self.output.rglob("*"):
            self.assertNotIn(path.suffix, (".bin", ".pem", ".key"), path)
            if path.is_file():
                self.assertNotIn(b"PRIVATE KEY", path.read_bytes(), path)
        return report

    def test_early_bigsmart_reconfigure_failure_keeps_its_stage_target_and_hygiene(self):
        report = self.assert_failure(lambda c: c[-1] == "reconfigure", "BigSmart: reconfigure", "build",
                                     ["failed-build-project_description.json", "failed-build-sdkconfig.txt"])
        self.assertEqual(report["cache"]["RODAKOS_RELEASE_TESTS"], "OFF")

    def test_bigsmart_build_and_recovery_failures_are_recorded(self):
        self.assert_failure(lambda c: c == ["idf.py", "build"], "BigSmart: build", "build",
                            ["failed-build-project_description.json", "failed-build-sdkconfig.txt"])

    def test_recovery_failure_is_recorded(self):
        self.assert_failure(lambda c: "-C" in c, "Recovery: build", "recovery-build",
                            ["failed-recovery-build-project_description.json",
                             "failed-recovery-build-sdkconfig.txt"])

    def test_board_manager_failure_names_the_target_without_a_build_directory(self):
        board = firmware_ci.HEADLESS_CI_BOARDS[0][0]
        self.assert_failure(lambda c: c[:2] == ["idf.py", "bmgr"] and board in c,
                            f"headless {board}: Board Manager", None, [])

    def test_probe_post_build_failure_exports_that_probe_diagnostics(self):
        probe = "ci_rtc_display_probe"
        label = f"build-{probe}"
        self.assert_failure(lambda c: c[:1] == ["idf.py"] and "-B" in c and Path(c[c.index("-B") + 1]).name == probe,
                            f"probe {probe}: build", label,
                            [f"failed-{label}-project_description.json", f"failed-{label}-sdkconfig.txt",
                             f"failed-{label}-screen-jpeg-preflight.json",
                             f"failed-{label}-screen-jpeg-linked.json"])
        self.assertNotIn("ci_rtc_display_probe-trim-audit.json", os.listdir(self.output))

    def test_probe_compile_failure_before_any_receipt_exports_what_exists(self):
        probe = "ci_mid_ui_apps_probe"
        label = f"build-{probe}"
        self.assert_failure(lambda c: c[:1] == ["idf.py"] and "-B" in c and Path(c[c.index("-B") + 1]).name == probe,
                            f"probe {probe}: build", label,
                            [f"failed-{label}-project_description.json", f"failed-{label}-sdkconfig.txt"])

    def test_evidence_problems_never_replace_the_original_failure(self):
        self.fail_when = lambda c: c[-1] == "reconfigure"
        with patch.object(firmware_ci, "worktree_hygiene", side_effect=OSError("git missing")), \
                patch.object(firmware_ci.shutil, "copyfile", side_effect=PermissionError("denied")):
            with self.assertRaises(subprocess.CalledProcessError):
                self.build()
        report = json.loads((self.output / "failure-evidence.json").read_text(encoding="utf-8"))
        self.assertEqual(report["worktreeHygiene"], "OSError: git missing")
        self.assertTrue(report["evidenceErrors"])
        self.assertEqual(json.loads((self.output / "failure.json").read_text())["stage"], "BigSmart: reconfigure")

    def test_stale_checkout_fails_in_a_named_stage(self):
        (self.root / "build").mkdir()
        with self.assertRaisesRegex(RuntimeError, "Fresh build required"):
            self.build()
        report = json.loads((self.output / "failure-evidence.json").read_text(encoding="utf-8"))
        self.assertEqual(report["stage"], "fresh checkout")
        self.assertEqual(report["worktreeHygiene"], "clean")

    def fail_after_kconfig(self, build_dir, config_file, failing):
        """IDF's Kconfig step writes the sdkconfig and the cache before CMake generates
        project_description.json; fail the configure in between."""
        def run(*args, cwd=None, capture=False):
            command = [str(arg) for arg in args]
            if not failing(command):
                return self.fake_run(*args, cwd=cwd, capture=capture)
            self.commands.append(command)
            build_dir.mkdir(parents=True, exist_ok=True)
            config_file.write_text("CONFIG_IDF_TARGET=\"esp32s3\"\n", encoding="utf-8")
            (build_dir / "CMakeCache.txt").write_text(
                f"SDKCONFIG:FILEPATH={config_file.as_posix()}\nRODAKOS_RELEASE_TESTS:BOOL=OFF\n",
                encoding="utf-8")
            raise subprocess.CalledProcessError(2, command)
        return run

    def test_early_bigsmart_and_recovery_configs_are_collected_without_a_project_description(self):
        cases = (("build", self.root / "build", self.root / "sdkconfig", lambda c: c[-1] == "reconfigure",
                  "BigSmart: reconfigure"),
                 ("recovery-build", self.root / "recovery/build", self.root / "recovery/sdkconfig",
                  lambda c: "-C" in c, "Recovery: build"))
        for label, build_dir, config_file, failing, stage in cases:
            with self.subTest(target=label):
                with patch.object(firmware_ci, "run", self.fail_after_kconfig(build_dir, config_file, failing)):
                    report = self.assert_failure(lambda c: False, stage, label, [f"failed-{label}-sdkconfig.txt"])
                self.assertFalse((build_dir / "project_description.json").exists())
                self.assertEqual(report["cache"]["SDKCONFIG"], config_file.as_posix())
                self.assertEqual((self.output / f"failed-{label}-sdkconfig.txt").read_text(encoding="utf-8"),
                                 "CONFIG_IDF_TARGET=\"esp32s3\"\n")
                shutil.rmtree(self.output)
                for path in (self.root / "build", self.root / "recovery/build"):
                    shutil.rmtree(path, ignore_errors=True)
                subprocess.run(["git", "-C", str(self.root), "checkout", "-q", "--", "."], check=True)

    def plant_sentinel(self):
        """A tracked public checkout file that is not on any target's evidence list; BigSmart's
        build then fails after a full configure, so its project description already exists."""
        self.fail_when = lambda c: c == ["idf.py", "build"]
        sentinel = self.root / "README.md"
        sentinel.write_text("NOT-A-DIAGNOSTIC-SENTINEL\n", encoding="utf-8")
        subprocess.run(self.git + ["add", "README.md"], check=True)
        subprocess.run(self.git + ["commit", "-q", "-m", "sentinel"], check=True, stdout=subprocess.DEVNULL)
        return sentinel

    def assert_no_sentinel(self):
        for path in self.output.rglob("*"):
            if path.is_file():
                self.assertNotIn(b"NOT-A-DIAGNOSTIC-SENTINEL", path.read_bytes(), path)

    def test_project_description_config_file_cannot_select_another_file(self):
        sentinel = self.plant_sentinel()
        original = self.write_build

        def write_build(build_dir, config_file):
            original(build_dir, config_file)
            if build_dir == self.root / "build":
                (self.root / "sdkconfig").unlink()
                firmware_ci.write_json(build_dir / "project_description.json", self.project(build_dir, sentinel))
        self.write_build = write_build
        report = self.assert_failure(self.fail_when, "BigSmart: build", "build",
                                     ["failed-build-project_description.json"])
        description = json.loads((self.output / "failed-build-project_description.json").read_text())
        self.assertEqual(Path(description["config_file"]), sentinel)
        self.assert_no_sentinel()
        self.assertNotIn("failed-build-sdkconfig.txt", report["targetEvidence"])

    def test_redirected_fixed_sources_are_refused_and_recorded(self):
        sentinel = self.plant_sentinel()
        outside = tempfile.TemporaryDirectory(prefix="rodakos outside ")
        self.addCleanup(outside.cleanup)
        outside_file = Path(outside.name) / "receipt.json"
        outside_file.write_text("NOT-A-DIAGNOSTIC-SENTINEL\n", encoding="utf-8")
        original, self.symlinked = self.write_build, False

        def write_build(build_dir, config_file):
            original(build_dir, config_file)
            if build_dir == self.root / "build":
                hard = build_dir / "camera-teardown-linked.json"
                hard.unlink(missing_ok=True)
                os.link(sentinel, hard)
                soft = build_dir / "screen-jpeg-linked.json"
                soft.unlink(missing_ok=True)
                try:
                    os.symlink(outside_file, soft)
                    self.symlinked = True
                except OSError:
                    pass
        self.write_build = write_build
        with self.assertRaises(subprocess.CalledProcessError):
            self.build()
        report = json.loads((self.output / "failure-evidence.json").read_text(encoding="utf-8"))
        self.assertEqual((report["stage"], report["worktreeHygiene"]), ("BigSmart: build", "clean"))
        refused = sorted(error.split(":")[0] for error in report["evidenceErrors"])
        self.assertEqual(refused, ["build/camera-teardown-linked.json",
                                   *(["build/screen-jpeg-linked.json"] if self.symlinked else [])])
        self.assertTrue(all("PermissionError" in error for error in report["evidenceErrors"]))
        self.assert_no_sentinel()
        self.assertEqual(sorted(report["targetEvidence"]),
                         ["failed-build-project_description.json", "failed-build-sdkconfig.txt"])

    def test_fixed_evidence_file_refuses_links_and_redirection(self):
        with tempfile.TemporaryDirectory(prefix="rodakos outside ") as outside:
            target = Path(outside) / "secret.txt"
            target.write_text("NOT-A-DIAGNOSTIC-SENTINEL\n", encoding="utf-8")
            (self.root / "build").mkdir()
            (self.root / "build/sdkconfig").write_text("CONFIG_X=y\n", encoding="utf-8")
            self.assertEqual(firmware_ci.fixed_evidence_file("build/sdkconfig"),
                             Path(os.path.realpath(self.root)) / "build" / "sdkconfig")
            self.assertIsNone(firmware_ci.fixed_evidence_file("build/absent.json"))
            junction = make_link(self.root / "build" / "env_display_node", Path(outside))
            if junction is None:
                self.skipTest("neither directory symlinks nor junctions are available")
            (Path(outside) / "sdkconfig").write_text("NOT-A-DIAGNOSTIC-SENTINEL\n", encoding="utf-8")
            with self.assertRaisesRegex(PermissionError, "outside its fixed path"):
                firmware_ci.fixed_evidence_file("build/env_display_node/sdkconfig")

    def test_evidence_schema_is_fixed_per_target(self):
        schema = firmware_ci.failure_evidence_schema
        self.assertEqual(schema(self.root / "build")["sdkconfig.txt"], "sdkconfig")
        self.assertIn("camera-teardown-linked.json", schema(self.root / "build"))
        self.assertEqual(schema(self.root / "recovery/build"),
                         {"project_description.json": "recovery/build/project_description.json",
                          "sdkconfig.txt": "recovery/sdkconfig"})
        self.assertIn("screen-jpeg-linked.json", schema(self.root / "build/ci_rtc_display_probe"))
        self.assertNotIn("screen-jpeg-linked.json", schema(self.root / "build/ci_mid_ui_apps_probe"))
        self.assertEqual(schema(self.root / "build/env_display_node")["sdkconfig.txt"],
                         "build/env_display_node/sdkconfig")
        for name, _ in firmware_ci.HEADLESS_CI_BOARDS:
            self.assertEqual(set(schema(self.root / "build" / name)),
                             {"project_description.json", "sdkconfig.txt"})
        for name, *_ in firmware_ci.HEADLESS_CI_PRODUCTS:
            self.assertEqual(set(schema(self.root / "build" / name)),
                             {"project_description.json", "sdkconfig.txt"})
        for unknown in (self.root / "build/other", self.root / "products", self.root.parent / "build"):
            self.assertIsNone(schema(unknown))


class D2FixtureCompatibilityTests(unittest.TestCase):
    """The CI recipes restate the canonical D2 fixtures and root CMake; they never widen them."""

    def test_trim_targets_match_canonical_manifests(self):
        for target, spec in firmware_ci.TRIM_TARGETS.items():
            with self.subTest(target=target):
                manifest = json.loads((firmware_ci.ROOT / spec["manifest"]).read_text(encoding="utf-8"))
                self.assertEqual(manifest["product"], target)
                self.assertEqual(manifest["board"], firmware_ci.PROBE_BOARD)
                self.assertEqual(sorted(manifest["features"]), sorted(spec["features"]))
                self.assertEqual(manifest["sdkconfig_defaults_user"], spec["user_defaults"])
                self.assertEqual(manifest.get("amend_dir"), spec["amend"])
                self.assertTrue((firmware_ci.ROOT / spec["source"]).is_file())
        self.assertEqual([name for name, _ in firmware_ci.CI_PROBES],
                         [t for t in firmware_ci.TRIM_TARGETS if t.startswith("ci_")])

    def test_rtc_probe_mbedtls_options_are_its_fixture_defaults(self):
        text = (FIXTURES / "rtc_display_probe/sdkconfig.defaults.user").read_text(encoding="utf-8")
        for option in firmware_ci.RTC_MBEDTLS_OPTIONS:
            self.assertIn(f"{option}=y", text.splitlines())

    def test_component_rules_cover_the_root_cmake_forbidden_table(self):
        root = (firmware_ci.ROOT / "CMakeLists.txt").read_text(encoding="utf-8")
        table = root[root.index("set(_rodak_forbidden_when_disabled"):]
        table = table[: table.index("\n)\n")]
        rules = {member: set(owners) for owners, members in firmware_ci.STAGE_A_COMPONENT_RULES for member in members}
        for features, members in re.findall(r'"([a-z_|]+):([^"]+)"', table):
            for member in members.split("|"):
                with self.subTest(member=member):
                    self.assertIn(member, rules)
                    self.assertTrue(rules[member] <= set(features.split("|")) or member in (
                        "rodakos_fonts", "rodak_appearance"), (member, rules[member], features))

    def test_gated_units_exist_and_sit_inside_their_module_gate(self):
        for gate, units, headers in firmware_ci.GATED_TRANSLATION_UNITS:
            for unit in units:
                with self.subTest(unit=unit):
                    path = firmware_ci.ROOT / unit
                    self.assertTrue(path.is_file())
                    cmake = (firmware_ci.ROOT / "/".join(unit.split("/")[:2]) / "CMakeLists.txt").read_text(
                        encoding="utf-8")
                    self.assertIn('"' + "/".join(unit.split("/")[2:]) + '"', cmake)
            for header in headers:
                self.assertTrue(list(firmware_ci.ROOT.glob(f"rodakos_modules/**/{header}")), header)

    def test_pre_project_negative_recipes_keep_their_stable_root_gate(self):
        cases = {case["name"]: case for case in json.loads(
            (FIXTURES / "invalid_recipes.json").read_text(encoding="utf-8"))}
        root = " ".join((firmware_ci.ROOT / "CMakeLists.txt").read_text(encoding="utf-8").split())
        self.assertIn("rtc_display_without_jpeg", firmware_ci.PRE_PROJECT_NEGATIVE_CASES)
        self.assertEqual(sorted(cases["rtc_display_without_jpeg"]["features"]), ["rtc", "ui"])
        for name in firmware_ci.PRE_PROJECT_NEGATIVE_CASES:
            with self.subTest(case=name):
                gate = cases[name]["root_gate"]
                # CMake substitutes the quoted feature names; the fixed text around them is stable.
                for fragment in re.split(r"'[^']*'", gate):
                    fragment = " ".join(fragment.split())
                    if fragment:
                        self.assertIn(fragment, root)

    def test_board_config_diagnostic_does_not_change_cleanup_conditions(self):
        script = (firmware_ci.ROOT / "generate_board_config.ps1").read_text(encoding="utf-8")
        start = script.index("\n# Read-only diagnostic")
        end = script.index("\nif ($isIsolated) {\n    if ($genBoardChanged)")
        diagnostic = script[start:end]
        for token in ("Remove-Item", "$buildBoardChanged =", "$genBoardChanged =", "$isIsolated =", "idf.py"):
            self.assertNotIn(token, diagnostic)
        self.assertIn("Board Manager guard:", diagnostic)
        # Without the diagnostic block the script keeps every selection, generation and cleanup line.
        rest = script[:start] + script[end:]
        self.assertEqual(rest.count("Remove-Item"), 5)
        for condition in ("$buildBoardChanged = ($cmakeBoard -and $cmakeBoard -ne $Board) -or",
                          "$genBoardChanged = ($genBoard -and $genBoard -ne $Board) -or",
                          "if ($genBoardChanged) {", "if ($buildBoardChanged) {",
                          "} elseif ($buildBoardChanged -or $genBoardChanged) {"):
            self.assertEqual(rest.count(condition), 1, condition)

    def test_headless_ci_products_match_manifests_and_enforce_4m_ota0_limit(self):
        for product_name, board_name, chip in firmware_ci.HEADLESS_CI_PRODUCTS:
            with self.subTest(product=product_name):
                manifest = json.loads(
                    (firmware_ci.ROOT / "products" / product_name / "product.json").read_text(encoding="utf-8")
                )
                spec = firmware_ci.HEADLESS_PRODUCT_AUDITS[product_name]
                self.assertEqual(manifest["product"], product_name)
                self.assertEqual(manifest["board"], board_name)
                self.assertEqual(manifest.get("amend_dir") or None, spec["amend_dir"])
                if spec["amend_dir"]:
                    self.assertTrue((firmware_ci.ROOT / spec["amend_dir"] / "board_amend.yaml").is_file())
                board_meta = json.loads(
                    (firmware_ci.ROOT / "components/rodakos_hal_boards/boards/rymcu" / board_name / "board.json"
                     ).read_text(encoding="utf-8")
                )
                self.assertEqual(board_meta["chip"], chip)
        with tempfile.TemporaryDirectory(prefix="headless-4m-limit-") as tmp:
            build_dir = Path(tmp) / "esp32_oled_button_node"
            output_dir = Path(tmp) / "out"
            build_dir.mkdir(parents=True)
            firmware_ci.write_json(build_dir / "project_description.json", {
                "target": "esp32",
                "build_components": ["rodakos_core", "rodakos_cloud", "rodakos_iot_kit", "main"],
            })
            (build_dir / "CMakeCache.txt").write_text(
                "RODAKOS_HOME_HARDWARE_TEST_POPULATION:BOOL=OFF\nRODAKOS_RELEASE_TESTS:BOOL=OFF\n"
                "RODAKOS_QEMU_SMOKE:BOOL=OFF\n"
                "RODAK_OTA_FAULT_INJECTION_PHASE:STRING=\n",
                encoding="utf-8",
            )
            (build_dir / "partition_table").mkdir()
            (build_dir / "partition_table/partition-table.bin").write_bytes(partition_table(PARTITIONS_4M))
            (build_dir / "rodakos.bin").write_bytes(b"\xe9" * (firmware_ci.PARTITION_4M_OTA0_MAX_BYTES + 1))
            with patch.object(firmware_ci, "run", lambda *args, **kwargs: None):
                with self.assertRaisesRegex(RuntimeError, r"exceeds 4 MiB ota_0 slot"):
                    firmware_ci.inspect_headless_build(
                        build_dir, "esp32_oled_button_node", "esp32", Path(tmp), output_dir
                    )


    def test_release_diag_and_screen_mirror_artifacts_are_refused_in_production_off_audits(self):
        self.assertEqual(firmware_ci.release_diag_problems(["rodakos_core", "main"], ["main/main.cc"], {}), [])
        for bad_comp in ("rodakos_release_diag", "idf::rodakos_release_diag"):
            probs = firmware_ci.release_diag_problems([bad_comp], [], {})
            self.assertTrue(any("forbidden diagnostic component" in p for p in probs), probs)
        for bad_src in (
            "rodakos_modules/rodakos_release_diag/phone_os/screen_mirror_diagnostic.cc",
            "other/screen_mirror_codec.cc",
        ):
            probs = firmware_ci.release_diag_problems(["main"], [bad_src], {})
            self.assertTrue(any("release diagnostic sources compiled" in p for p in probs), probs)
        for bad_hdr in (
            "rodakos_modules/rodakos_release_diag/phone_os/screen_mirror_diagnostic.h",
            "include/release_test_wiring.h",
        ):
            probs = firmware_ci.release_diag_problems(["main"], [], {}, [bad_hdr])
            self.assertTrue(any("release diagnostic headers" in p for p in probs), probs)
        for bad_sym in (
            "rodakos::ScreenMirrorDiagnostic::HandleSerialLine(std::basic_string_view<char>)",
            "rodakos::ScreenMirrorStreamParser::PushBytes(unsigned char const*, unsigned int)",
            "rodakos::Rle565StreamEncoder::PushPixel(unsigned short)",
            "rodakos::EncodeScreenMirrorBinaryPacket(unsigned int, unsigned short, unsigned short)",
            "rodakos::InstallReleaseTestDiagnostics(rodakos::ReleaseTestServices const&)",
            "rodakos::InstallCompactReleaseScreenMirror(rodakos::CompactReleaseScreenMirrorConfig const&)",
            "rodakos::PumpReleaseTestDiagnostics()",
        ):
            probs = firmware_ci.release_diag_problems(["main"], [], {bad_sym: "T"})
            self.assertTrue(any("forbidden diagnostic symbol" in p for p in probs), (bad_sym, probs))
        for marker in (b"RODAK_SCREEN_MIRROR_CTL", b"<<RSM1:1:0:1:AAAA>>"):
            self.assertTrue(firmware_ci.has_non_production_marker(b"\x00\xe9" + marker))
        self.assertFalse(firmware_ci.has_non_production_marker(b"\x00\xe9ordinary_firmware_bytes"))
        with self.assertRaisesRegex(RuntimeError, r"release diagnostic component"):
            firmware_ci.verify_headless_build_components(
                ["rodakos_core", "rodakos_cloud", "rodakos_iot_kit", "rodakos_release_diag", "main"],
                "rymcu_esp32s3_devkitc_1",
            )


if __name__ == "__main__":
    unittest.main()
