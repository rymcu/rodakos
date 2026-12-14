"""Offline regressions for firmware CI input validation."""

import copy
import importlib.util
import json
import os
from pathlib import Path
import re
import shlex
import tempfile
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
}
SDK_SAMPLE = ("freertos", "fatfs", "esp_driver_jpeg", "esp_hal_jpeg", "mbedtls", "esp_psram")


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
        "header_deps": ["/w/rodakos_modules/rodakos_ui/phone_ui/phone_ui.h", "/idf/components/fatfs/src/ff.h"],
        "symbols": {name: "T" for name in SAMPLE_SYMBOLS[target]},
        "slots": {"ota_0": (0x20000, 0x1D0000), "ota_1": (0x1F0000, 0x1D0000)},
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
                 "/w/rodakos_modules/rodakos_camera/phone_os/camera_service.h")
        for leak in leaks:
            with self.subTest(leak=leak):
                facts = trim_facts("env_display_node")
                facts["header_deps"].append(leak)
                self.assert_trim_error("env_display_node", facts, "disabled headers in compiled dependencies")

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
        facts = trim_facts("env_display_node")
        del facts["slots"]["ota_1"]
        self.assert_trim_error("env_display_node", facts, "partition ota_1 is None")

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

    def test_cross_recipe_negative_controls_need_content_failures(self):
        facts = {target: trim_facts(target) for target in firmware_ci.TRIM_TARGETS}
        results = firmware_ci.cross_negative_controls(facts)
        self.assertEqual(len(results), 6)
        same = {target: trim_facts("ci_mid_ui_apps_probe") for target in ("ci_mid_ui_apps_probe", "copy")}
        with patch.dict(firmware_ci.TRIM_TARGETS, {"copy": firmware_ci.TRIM_TARGETS["ci_mid_ui_apps_probe"]}):
            with self.assertRaisesRegex(RuntimeError, "passed the"):
                firmware_ci.cross_negative_controls(same)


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

    def test_partition_slots_come_from_the_binary_table(self):
        import struct
        table = b"".join(struct.pack("<HBBII16sI", 0x50AA, kind, subtype, offset, size, b"", 0)
                         for kind, subtype, offset, size in ((1, 2, 0x9000, 0x6000), (0, 0x10, 0x20000, 0x1D0000),
                                                             (0, 0x11, 0x1F0000, 0x1D0000)))
        table += b"\xff" * 32
        self.assertEqual(firmware_ci.app_partition_slots(table),
                         {"ota_0": (0x20000, 0x1D0000), "ota_1": (0x1F0000, 0x1D0000)})

    def test_amend_hash_matches_generate_board_config_on_windows_line_endings(self):
        # 8f1f... is the RODAKOS_AMEND_HASH the Windows generate_board_config.ps1 pinned for Env.
        with patch.object(firmware_ci.os, "linesep", "\r\n"):
            self.assertEqual(firmware_ci.amend_hash(firmware_ci.ROOT / "products/env_display_node/amend"),
                             "8f1f393d32d9043ee03b6bfddb4be1f88d75fcbe6c7ff968d7a1e864bceaf445")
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


if __name__ == "__main__":
    unittest.main()
