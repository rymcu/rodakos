"""Compile real fixture headers with equal metadata and both include orders."""
from __future__ import annotations

import argparse
import gzip
import hashlib
import json
import os
from pathlib import Path

import re
import shutil
import subprocess
import tempfile
import unittest

import sys as _rodak_sys
_RODAK_TOOLS = str(Path(__file__).resolve().parents[2] / 'tools')
if _RODAK_TOOLS not in _rodak_sys.path:
    _rodak_sys.path.insert(0, _RODAK_TOOLS)
from rodak_paths import resolve_include_roots, resolve_source  # noqa: E402

ROOT = Path(__file__).resolve().parents[2]
COMPILER = "c++"
EVIDENCE = None
HEADERS = (
    "tests/mqtt_volume_service/fakes/esp_event.h",
    "tests/mqtt_volume_service/fakes/host_sdk.h",
    "tests/server_trust/fakes/esp_http_client.h",
    "tests/server_trust/fakes/host_sdk.h",
)

class HeaderIsolationTests(unittest.TestCase):
    def compile_headers(self, http_first=False, old_wrapper=False):
        with tempfile.TemporaryDirectory(prefix="rodak-mqtt-cloud-header-") as temporary:
            directory = Path(temporary)
            for relative in HEADERS:
                target = directory / relative
                target.parent.mkdir(parents=True, exist_ok=True)
                shutil.copyfile(ROOT / relative, target)
            mqtt = directory / HEADERS[0]
            http = directory / HEADERS[2]
            if old_wrapper:
                # Reproduce the old shared forwarding form in this isolated copy.
                shutil.copyfile(mqtt, http)
            for relative in HEADERS:
                os.utime(directory / relative, (1_700_000_000, 1_700_000_000))
            self.assertEqual(mqtt.stat().st_mtime_ns, http.stat().st_mtime_ns)
            self.assertNotEqual(mqtt.stat().st_ino, http.stat().st_ino)
            ordered = (http, mqtt) if http_first else (mqtt, http)
            source = directory / "headers.cc"
            source.write_text("#define RODAK_MQTT_REAL_CLOUD 1\n" +
                "".join(f'#include "{path.relative_to(directory).as_posix()}"\n' for path in ordered) +
                "struct CloudContract {\n"
                "  static void configure(esp_http_client_config_t& http);\n"
                "  static void attach(esp_http_client_handle_t client);\n"
                "};\n", encoding="utf-8")
            environment = {**os.environ, "LC_ALL": "C"}
            base = [COMPILER, "-std=c++20", "-Wall", "-Wextra", "-Werror", source.name]
            commands = {"preprocess": base + ["-E", "-H"], "compile": base + ["-fsyntax-only"]}
            preprocessing = subprocess.run(commands["preprocess"], capture_output=True,
                text=True, timeout=30, env=environment, cwd=directory)
            result = subprocess.run(commands["compile"], capture_output=True,
                text=True, timeout=30, env=environment, cwd=directory)
            record = {
                "include_order": [str(path.relative_to(directory)) for path in ordered],
                "compiler": COMPILER, "returncode": result.returncode,
                "preprocess_returncode": preprocessing.returncode,
                "http_definition_present": "struct esp_http_client_config_t {" in preprocessing.stdout,
                "headers": [{"path": str(path.relative_to(directory)), "size": path.stat().st_size,
                    "mtime_ns": path.stat().st_mtime_ns, "inode": path.stat().st_ino,
                    "sha256": hashlib.sha256(path.read_bytes()).hexdigest()} for path in (mqtt, http)],
                "declaration_errors": [line for line in result.stderr.splitlines() if "error:" in line],
            }
            if old_wrapper and EVIDENCE is not None:
                EVIDENCE.mkdir(parents=True, exist_ok=True)
                record["intent"] = "Identical pragma-once wrappers with equal timestamps must reproduce the missing HTTP declarations"
                record["compiler_version"] = subprocess.check_output(
                    [COMPILER, "--version"], text=True, env=environment).splitlines()[0]
                record["commands"] = commands
                record["working_directory"] = "inputs"
                record["environment"] = {"LC_ALL": "C"}
                record["input_files"] = []
                for relative in (*HEADERS, source.name):
                    original = directory / relative
                    saved = EVIDENCE / "inputs" / relative
                    saved.parent.mkdir(parents=True, exist_ok=True)
                    shutil.copy2(original, saved)
                    record["input_files"].append({"path": relative,
                        "sha256": hashlib.sha256(original.read_bytes()).hexdigest(),
                        "mtime_ns": original.stat().st_mtime_ns})
                preprocessed_bytes = preprocessing.stdout.encode("utf-8")
                record["preprocessed_sha256"] = hashlib.sha256(preprocessed_bytes).hexdigest()
                (EVIDENCE / "preprocessed.ii.gz").write_bytes(gzip.compress(preprocessed_bytes, mtime=0))
                (EVIDENCE / "compiler.log").write_text(result.stdout + result.stderr, encoding="utf-8")
                (EVIDENCE / "include-trace.log").write_text(preprocessing.stderr, encoding="utf-8")
                (EVIDENCE / "result.json").write_text(json.dumps(record, indent=2) + "\n", encoding="utf-8")
            self.assertEqual(preprocessing.returncode, 0)
            return result, record

    def test_mqtt_first_keeps_cloud_http_declarations(self):
        result, record = self.compile_headers()
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertTrue(record["http_definition_present"])

    def test_http_first_keeps_cloud_http_declarations(self):
        result, record = self.compile_headers(http_first=True)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertTrue(record["http_definition_present"])

    def test_identical_old_wrappers_reproduce_the_exact_failure(self):
        result, record = self.compile_headers(old_wrapper=True)
        self.assertEqual(result.returncode, 1)
        self.assertFalse(record["http_definition_present"])
        self.assertEqual(record["headers"][0]["sha256"], record["headers"][1]["sha256"])
        for name in ("esp_http_client_config_t", "esp_http_client_handle_t"):
            self.assertRegex(result.stderr, re.escape(name) + r"' has not been declared")
        self.assertEqual(len(record["declaration_errors"]), 2)
        self.assertNotRegex(result.stderr, r"fatal error:|AddressSanitizer|LeakSanitizer|runtime error:")
        if EVIDENCE is not None:
            record["detected"] = True
            record["expected_missing_declarations"] = ["esp_http_client_config_t", "esp_http_client_handle_t"]
            (EVIDENCE / "result.json").write_text(json.dumps(record, indent=2) + "\n", encoding="utf-8")

    @staticmethod
    def _extract_included_headers(preprocess_stderr: str) -> list[str]:
        included = []
        for line in preprocess_stderr.splitlines():
            match = re.match(r"^\.+\s+(.+)$", line)
            if match:
                included.append(match.group(1).strip().replace("\\", "/"))
        return included

    @staticmethod
    def _system_mbedtls_flags() -> list[str]:
        for candidate in (
            Path("/opt/homebrew/opt/mbedtls/include"),
            Path("/usr/local/opt/mbedtls/include"),
        ):
            if (candidate / "mbedtls/sha256.h").is_file():
                return ["-isystem", str(candidate)]
        return []

    def test_cloud_units_exclude_ui_and_media_headers(self):
        forbidden_basenames = {
            "lvgl.h",
            "esp_lvgl_port.h",
            "appearance_service.h",
            "rodak_appearance_policy.h",
            "audio_output_service.h",
            "audio_codec_output.h",
            "dev_audio_codec.h",
            "esp_codec_dev.h",
            "mp3dec.h",
            "minimp3.h",
            "voice_wake_service.h",
            "voice_identity.h",
            "realtime_voice_service.h",
            "esp_afe_sr_iface.h",
            "esp_wn_iface.h",
            "esp_mn_iface.h",
            "camera_service.h",
            "esp_camera.h",
            "webrtc_camera_service.h",
            "webrtc_display_service.h",
            "esp_peer.h",
            "setup_qr_scan_service.h",
            "inbox_service.h",
        }
        excluded_fake_entries = {
            "phone_os",
            "dev_audio_codec.h",
            "esp_codec_dev.h",
            "rodak_appearance_policy.h",
        }
        cloud_units = (
            "phone_os/unified_mqtt_service.cc",
            "phone_os/user_app.cc",
            "phone_os/user_app_runtime.cc",
            "phone_os/mqtt_dispatch_handler.cc",
            "phone_os/mqtt_ota_appearance_handler.cc",
            "phone_os/mqtt_shadow_effects_handler.cc",
            "phone_os/mqtt_stream_handler.cc",
            "phone_os/mqtt_stream_peer_commands.cc",
            "phone_os/mqtt_volume_effect.cc",
            "phone_os/mqtt_light_effect.cc",
            "phone_os/mqtt_command_ledger.cc",
            "phone_os/mqtt_credential_refresh_policy.cc",
            "phone_os/device_cloud_config.cc",
            "phone_os/serial_provisioning_protocol.cc",
            "phone_os/serial_provisioning_binding.cc",
        )
        ota_units = (
            "phone_os/ota_direct_ab.cc",
            "phone_os/ota_update_service.cc",
        )
        ota_shims = (
            "esp_app_desc.h",
            "esp_cpu.h",
            "esp_err.h",
            "esp_heap_caps.h",
            "esp_http_client.h",
            "esp_image_format.h",
            "esp_log.h",
            "esp_memory_utils.h",
            "esp_ota_ops.h",
            "esp_partition.h",
            "esp_system.h",
            "nvs.h",
            "nvs_flash.h",
            "freertos/FreeRTOS.h",
            "freertos/task.h",
            "freertos/timers.h",
        )

        environment = {**os.environ, "LC_ALL": "C"}
        mbedtls_flags = self._system_mbedtls_flags()
        with tempfile.TemporaryDirectory(prefix="rodak-cloud-ui-media-fence-") as temporary:
            sandbox = Path(temporary)
            sdk_fakes = sandbox / "tests/mqtt_volume_service/fakes"
            sdk_fakes.mkdir(parents=True, exist_ok=True)
            mqtt_fakes_root = ROOT / "tests/mqtt_volume_service/fakes"
            for entry in mqtt_fakes_root.iterdir():
                if entry.name in excluded_fake_entries:
                    continue
                destination = sdk_fakes / entry.name
                if entry.is_dir():
                    shutil.copytree(entry, destination)
                else:
                    shutil.copy2(entry, destination)
            timers_header = sdk_fakes / "freertos/timers.h"
            timers_header.write_text(
                timers_header.read_text(encoding="utf-8")
                + "\nstruct StaticTimer_t { int reserved; };\n",
                encoding="utf-8",
            )
            server_trust_fakes = sandbox / "tests/server_trust/fakes"
            shutil.copytree(ROOT / "tests/server_trust/fakes", server_trust_fakes)

            cloud_includes = [
                f"-I{ROOT / 'tests/mqtt_cloud_integration/fakes'}",
                f"-I{sdk_fakes}",
                f"-I{server_trust_fakes}",
                f"-I{ROOT / 'tests/light_service/fakes'}",
                f"-I{ROOT / 'third_party/cjson'}",
                *[f"-I{inc}" for inc in resolve_include_roots(ROOT)],
                f"-I{ROOT / 'components/rodak_ota_state/include'}",
                *mbedtls_flags,
            ]
            for relative in cloud_units:
                source = str(resolve_source(relative, ROOT))
                base_cmd = [
                    COMPILER,
                    "-std=c++20",
                    "-Wall",
                    "-Wextra",
                    "-Wpedantic",
                    "-Werror",
                    "-DRODAK_MQTT_REAL_CLOUD=1",
                    *cloud_includes,
                ]
                preprocess = subprocess.run(
                    [*base_cmd, "-E", "-H", source],
                    capture_output=True,
                    text=True,
                    timeout=30,
                    env=environment,
                )
                self.assertEqual(
                    preprocess.returncode,
                    0,
                    f"{relative} preprocess failed:\n{preprocess.stderr}",
                )
                syntax = subprocess.run(
                    [*base_cmd, "-fsyntax-only", source],
                    capture_output=True,
                    text=True,
                    timeout=30,
                    env=environment,
                )
                self.assertEqual(
                    syntax.returncode,
                    0,
                    f"{relative} syntax check failed:\n{syntax.stderr}",
                )
                for header in self._extract_included_headers(preprocess.stderr):
                    basename = Path(header).name
                    self.assertNotIn(
                        basename,
                        forbidden_basenames,
                        f"{relative} transitively included forbidden UI/media header {header}",
                    )
                    self.assertNotIn(
                        "/phone_ui/",
                        header,
                        f"{relative} transitively included phone_ui header {header}",
                    )
                    self.assertNotIn(
                        "/screens/",
                        header,
                        f"{relative} transitively included screen header {header}",
                    )

            report_shims = sandbox / "ota_report_shims"
            for shim in ota_shims:
                shim_path = report_shims / shim
                shim_path.parent.mkdir(parents=True, exist_ok=True)
                shim_path.write_text('#pragma once\n#include "ota_report_host.h"\n', encoding="utf-8")

            ota_includes = [
                f"-I{ROOT / 'tests/ota_security/report_fakes'}",
                f"-I{report_shims}",
                f"-I{ROOT / 'third_party/cjson'}",
                *[f"-I{inc}" for inc in resolve_include_roots(ROOT)],
                f"-I{ROOT / 'components/rodak_ota_state/include'}",
                *mbedtls_flags,
            ]
            for relative in ota_units:
                source = str(resolve_source(relative, ROOT))
                base_cmd = [
                    COMPILER,
                    "-std=c++20",
                    "-Wall",
                    "-Wextra",
                    "-Wpedantic",
                    "-Werror",
                    *ota_includes,
                ]
                preprocess = subprocess.run(
                    [*base_cmd, "-E", "-H", source],
                    capture_output=True,
                    text=True,
                    timeout=30,
                    env=environment,
                )
                self.assertEqual(
                    preprocess.returncode,
                    0,
                    f"{relative} preprocess failed:\n{preprocess.stderr}",
                )
                syntax = subprocess.run(
                    [*base_cmd, "-fsyntax-only", source],
                    capture_output=True,
                    text=True,
                    timeout=30,
                    env=environment,
                )
                self.assertEqual(
                    syntax.returncode,
                    0,
                    f"{relative} syntax check failed:\n{syntax.stderr}",
                )
                for header in self._extract_included_headers(preprocess.stderr):
                    basename = Path(header).name
                    self.assertNotIn(
                        basename,
                        forbidden_basenames,
                        f"{relative} transitively included forbidden UI/media header {header}",
                    )
                    self.assertNotIn(
                        "/phone_ui/",
                        header,
                        f"{relative} transitively included phone_ui header {header}",
                    )

    def test_product_stage_runner_compiles_without_sdk_or_ui_headers(self):
        environment = {**os.environ, "LC_ALL": "C"}
        runner_source = resolve_source("phone_os/product_stage_runner.cc", ROOT)
        runner_header = resolve_source("phone_os/product_stage_runner.h", ROOT)
        source = str(runner_source)
        base_cmd = [
            COMPILER,
            "-std=c++17",
            "-Wall",
            "-Wextra",
            "-Wpedantic",
            "-Werror",
            *[f"-I{inc}" for inc in resolve_include_roots(ROOT)],
        ]
        preprocess = subprocess.run(
            [*base_cmd, "-E", "-H", source],
            capture_output=True,
            text=True,
            timeout=30,
            env=environment,
        )
        self.assertEqual(preprocess.returncode, 0, preprocess.stderr)
        syntax = subprocess.run(
            [*base_cmd, "-fsyntax-only", source],
            capture_output=True,
            text=True,
            timeout=30,
            env=environment,
        )
        self.assertEqual(syntax.returncode, 0, syntax.stderr)
        repo_root_posix = ROOT.as_posix()
        repo_headers = [
            Path(h).resolve().relative_to(ROOT).as_posix()
            for h in self._extract_included_headers(preprocess.stderr)
            if Path(h).resolve().as_posix().startswith(repo_root_posix + "/")
        ]
        self.assertEqual(repo_headers, [runner_header.resolve().relative_to(ROOT).as_posix()])

    def test_crash_record_compiles_without_sdk_or_ui_headers(self):
        environment = {**os.environ, "LC_ALL": "C"}
        crash_source = resolve_source("phone_os/crash_record.cc", ROOT)
        crash_header = resolve_source("phone_os/crash_record.h", ROOT)
        source = str(crash_source)
        base_cmd = [
            COMPILER,
            "-std=c++17",
            "-Wall",
            "-Wextra",
            "-Wpedantic",
            "-Werror",
            *[f"-I{inc}" for inc in resolve_include_roots(ROOT)],
        ]
        preprocess = subprocess.run(
            [*base_cmd, "-E", "-H", source],
            capture_output=True,
            text=True,
            timeout=30,
            env=environment,
        )
        self.assertEqual(preprocess.returncode, 0, preprocess.stderr)
        syntax = subprocess.run(
            [*base_cmd, "-fsyntax-only", source],
            capture_output=True,
            text=True,
            timeout=30,
            env=environment,
        )
        self.assertEqual(syntax.returncode, 0, syntax.stderr)
        repo_root_posix = ROOT.as_posix()
        repo_headers = [
            Path(h).resolve().relative_to(ROOT).as_posix()
            for h in self._extract_included_headers(preprocess.stderr)
            if Path(h).resolve().as_posix().startswith(repo_root_posix + "/")
        ]
        self.assertEqual(repo_headers, [crash_header.resolve().relative_to(ROOT).as_posix()])

    def test_app_actor_loop_compiles_without_sdk_or_ui_headers(self):
        environment = {**os.environ, "LC_ALL": "C"}
        actor_source = resolve_source("phone_os/app_actor_loop.cc", ROOT)
        actor_header = resolve_source("phone_os/app_actor_loop.h", ROOT)
        source = str(actor_source)
        base_cmd = [
            COMPILER,
            "-std=c++20",
            "-Wall",
            "-Wextra",
            "-Wpedantic",
            "-Werror",
            *[f"-I{inc}" for inc in resolve_include_roots(ROOT)],
        ]
        preprocess = subprocess.run(
            [*base_cmd, "-E", "-H", source],
            capture_output=True,
            text=True,
            timeout=30,
            env=environment,
        )
        self.assertEqual(preprocess.returncode, 0, preprocess.stderr)
        syntax = subprocess.run(
            [*base_cmd, "-fsyntax-only", source],
            capture_output=True,
            text=True,
            timeout=30,
            env=environment,
        )
        self.assertEqual(syntax.returncode, 0, syntax.stderr)
        repo_root_posix = ROOT.as_posix()
        repo_headers = [
            Path(h).resolve().relative_to(ROOT).as_posix()
            for h in self._extract_included_headers(preprocess.stderr)
            if Path(h).resolve().as_posix().startswith(repo_root_posix + "/")
        ]
        self.assertEqual(repo_headers, [actor_header.resolve().relative_to(ROOT).as_posix()])

    def test_actuator_hub_compiles_without_sdk_or_ui_headers(self):
        environment = {**os.environ, "LC_ALL": "C"}
        hub_source = resolve_source("iot_kit/actuator_hub.cc", ROOT)
        hub_header = resolve_source("iot_kit/actuator_hub.h", ROOT)
        cap_header = resolve_source("iot_kit/thing_capability.h", ROOT)
        source = str(hub_source)
        base_cmd = [
            COMPILER,
            "-std=c++20",
            "-Wall",
            "-Wextra",
            "-Wpedantic",
            "-Werror",
            *[f"-I{inc}" for inc in resolve_include_roots(ROOT)],
        ]
        preprocess = subprocess.run(
            [*base_cmd, "-E", "-H", source],
            capture_output=True,
            text=True,
            timeout=30,
            env=environment,
        )
        self.assertEqual(preprocess.returncode, 0, preprocess.stderr)
        syntax = subprocess.run(
            [*base_cmd, "-fsyntax-only", source],
            capture_output=True,
            text=True,
            timeout=30,
            env=environment,
        )
        self.assertEqual(syntax.returncode, 0, syntax.stderr)
        repo_root_posix = ROOT.as_posix()
        repo_headers = [
            Path(h).resolve().relative_to(ROOT).as_posix()
            for h in self._extract_included_headers(preprocess.stderr)
            if Path(h).resolve().as_posix().startswith(repo_root_posix + "/")
        ]
        self.assertEqual(
            repo_headers,
            [
                hub_header.resolve().relative_to(ROOT).as_posix(),
                cap_header.resolve().relative_to(ROOT).as_posix(),
            ],
        )

    def test_ssd1306_oled_canvas_compiles_without_sdk_or_ui_headers(self):
        environment = {**os.environ, "LC_ALL": "C"}
        canvas_source = resolve_source("iot_kit/ssd1306_oled_canvas.cc", ROOT)
        canvas_header = resolve_source("iot_kit/ssd1306_oled_canvas.h", ROOT)
        source = str(canvas_source)
        base_cmd = [
            COMPILER,
            "-std=c++20",
            "-Wall",
            "-Wextra",
            "-Wpedantic",
            "-Werror",
            *[f"-I{inc}" for inc in resolve_include_roots(ROOT)],
        ]
        preprocess = subprocess.run(
            [*base_cmd, "-E", "-H", source],
            capture_output=True,
            text=True,
            timeout=30,
            env=environment,
        )
        self.assertEqual(preprocess.returncode, 0, preprocess.stderr)
        syntax = subprocess.run(
            [*base_cmd, "-fsyntax-only", source],
            capture_output=True,
            text=True,
            timeout=30,
            env=environment,
        )
        self.assertEqual(syntax.returncode, 0, syntax.stderr)
        repo_root_posix = ROOT.as_posix()
        repo_headers = [
            Path(h).resolve().relative_to(ROOT).as_posix()
            for h in self._extract_included_headers(preprocess.stderr)
            if Path(h).resolve().as_posix().startswith(repo_root_posix + "/")
        ]
        self.assertEqual(repo_headers, [canvas_header.resolve().relative_to(ROOT).as_posix()])

    def test_physical_component_include_boundaries_enforce_core_and_cloud_isolation(self):
        core_dir = (ROOT / "components/rodakos_core").resolve()
        cloud_dir = (ROOT / "components/rodakos_cloud").resolve()
        modules_dir = (ROOT / "rodakos_modules").resolve()
        main_dir = (ROOT / "main").resolve()
        self.assertTrue(core_dir.is_dir())
        self.assertTrue(cloud_dir.is_dir())
        self.assertTrue(modules_dir.is_dir())

        inc_pattern = re.compile(r'^\s*#include\s+"([^"]+)"', re.M)
        cloud_rel_files = {
            p.relative_to(cloud_dir).as_posix()
            for p in cloud_dir.rglob("*")
            if p.is_file()
        }
        module_rel_files = {
            p.relative_to(mod).as_posix()
            for mod in modules_dir.iterdir()
            if mod.is_dir()
            for p in mod.rglob("*")
            if p.is_file()
        }
        main_rel_files = {
            p.relative_to(main_dir).as_posix()
            for p in main_dir.rglob("*")
            if p.is_file()
        }

        for p in sorted(core_dir.rglob("*")):
            if p.is_file() and p.suffix in {".c", ".cc", ".h"}:
                for inc in inc_pattern.findall(p.read_text(encoding="utf-8")):
                    self.assertNotIn(inc, cloud_rel_files, f"rodakos_core file {p.name} includes cloud header {inc}")
                    self.assertNotIn(inc, module_rel_files, f"rodakos_core file {p.name} includes module header {inc}")
                    self.assertNotIn(inc, main_rel_files, f"rodakos_core file {p.name} includes main header {inc}")

        for p in sorted(cloud_dir.rglob("*")):
            if p.is_file() and p.suffix in {".c", ".cc", ".h"}:
                for inc in inc_pattern.findall(p.read_text(encoding="utf-8")):
                    self.assertNotIn(inc, module_rel_files, f"rodakos_cloud file {p.name} includes module header {inc}")
                    self.assertNotIn(inc, main_rel_files, f"rodakos_cloud file {p.name} includes main header {inc}")

    @staticmethod
    def _strict_cxx17_compiler() -> str:
        if COMPILER != "c++":
            return COMPILER
        return shutil.which("g++") or COMPILER

    def test_phone_widget_types_and_registry_compile_and_run_without_sdk_or_lvgl_headers(self):
        environment = {**os.environ, "LC_ALL": "C"}
        cxx = self._strict_cxx17_compiler()
        ui_root = (ROOT / "rodakos_modules/rodakos_ui").resolve()
        types_header = (ui_root / "phone_os/phone_widget_types.h").resolve()
        registry_header = (ui_root / "phone_os/phone_widget_registry.h").resolve()
        registry_source = (ui_root / "phone_os/phone_widget_registry.cc").resolve()
        app_registry_header = (ui_root / "phone_os/phone_app_registry.h").resolve()
        app_header = (ui_root / "phone_os/phone_app.h").resolve()

        for hdr in (types_header, registry_header):
            text = hdr.read_text(encoding="utf-8")
            for forbidden in ("lvgl.h", "esp_heap_caps.h", "esp_log.h", "freertos/", "sdkconfig.h"):
                self.assertNotIn(forbidden, text, f"{hdr.name} mentions forbidden header {forbidden}")
        self.assertNotIn("phone_app_registry.h", registry_header.read_text(encoding="utf-8"))

        strict_flags = [
            cxx,
            "-std=c++17",
            "-Wall",
            "-Wextra",
            "-Wpedantic",
            "-pedantic-errors",
            "-Werror",
            f"-I{ui_root}",
        ]
        repo_root_posix = ROOT.resolve().as_posix()

        def repo_includes(stderr_text: str) -> list[str]:
            found = []
            for inc in self._extract_included_headers(stderr_text):
                resolved = Path(inc).resolve()
                if resolved.as_posix().startswith(repo_root_posix + "/"):
                    found.append(resolved.relative_to(ROOT.resolve()).as_posix())
            return found

        with tempfile.TemporaryDirectory(prefix="rodak-widget-isolation-") as temporary:
            sandbox = Path(temporary)
            types_tu = sandbox / "types_only.cc"
            types_tu.write_text('#include "phone_os/phone_widget_types.h"\n', encoding="utf-8")
            prep_types = subprocess.run(
                [*strict_flags, "-E", "-H", str(types_tu)],
                capture_output=True, text=True, timeout=30, env=environment,
            )
            self.assertEqual(prep_types.returncode, 0, prep_types.stderr)
            self.assertEqual(
                repo_includes(prep_types.stderr),
                [types_header.relative_to(ROOT.resolve()).as_posix()],
            )

            reg_hdr_tu = sandbox / "registry_hdr_only.cc"
            reg_hdr_tu.write_text('#include "phone_os/phone_widget_registry.h"\n', encoding="utf-8")
            prep_reg_hdr = subprocess.run(
                [*strict_flags, "-E", "-H", str(reg_hdr_tu)],
                capture_output=True, text=True, timeout=30, env=environment,
            )
            self.assertEqual(prep_reg_hdr.returncode, 0, prep_reg_hdr.stderr)
            self.assertEqual(
                repo_includes(prep_reg_hdr.stderr),
                [
                    registry_header.relative_to(ROOT.resolve()).as_posix(),
                    types_header.relative_to(ROOT.resolve()).as_posix(),
                ],
            )

            prep_reg_cc = subprocess.run(
                [*strict_flags, "-E", "-H", str(registry_source)],
                capture_output=True, text=True, timeout=30, env=environment,
            )
            self.assertEqual(prep_reg_cc.returncode, 0, prep_reg_cc.stderr)
            self.assertEqual(
                repo_includes(prep_reg_cc.stderr),
                [
                    registry_header.relative_to(ROOT.resolve()).as_posix(),
                    types_header.relative_to(ROOT.resolve()).as_posix(),
                    app_registry_header.relative_to(ROOT.resolve()).as_posix(),
                    app_header.relative_to(ROOT.resolve()).as_posix(),
                ],
            )

            # Compile untouched production phone_widget_registry.cc WITHOUT RODAKOS_WIDGET_MODEL_TEST.
            reg_obj = sandbox / "phone_widget_registry.o"
            compile_reg = subprocess.run(
                [*strict_flags, "-c", str(registry_source), "-o", str(reg_obj)],
                capture_output=True, text=True, timeout=30, env=environment,
            )
            self.assertEqual(compile_reg.returncode, 0, compile_reg.stderr)

            probe_cc = sandbox / "widget_registry_probe.cc"
            probe_cc.write_text(
                r'''#include "phone_os/phone_widget_registry.h"
#include "phone_os/phone_app_registry.h"

#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

void PhoneAppRegistry::Register(PhoneAppDescriptor descriptor) {
    apps_.push_back(std::move(descriptor));
}

namespace {

using rodakos::PhoneWidgetDescriptor;
using rodakos::PhoneWidgetRegistry;
using rodakos::PhoneWidgetSpan;

bool ValidateLightId(std::string_view param) {
    if (param.empty()) {
        return false;
    }
    for (char ch : param) {
        const bool ok = (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '_';
        if (!ok) {
            return false;
        }
    }
    return true;
}

#define CHECK(cond)                                                            \
    do {                                                                       \
        if (!(cond)) {                                                         \
            std::fprintf(stderr, "CHECK failed at line %d: %s\n", __LINE__,    \
                         #cond);                                               \
            return 1;                                                          \
        }                                                                      \
    } while (0)

}  // namespace

int main() {
    constexpr uint8_t kSpan1x1 = static_cast<uint8_t>(PhoneWidgetSpan::k1x1);
    constexpr uint8_t kSpan2x1 = static_cast<uint8_t>(PhoneWidgetSpan::k2x1);
    constexpr uint8_t kSpan2x2 = static_cast<uint8_t>(PhoneWidgetSpan::k2x2);

    // 1. 16-slot deep-copy verification (zero dangling caller pointers + 17th rejection).
    {
        PhoneWidgetRegistry reg;
        CHECK(reg.valid());
        CHECK(!reg.finalized());
        CHECK(reg.size() == 0u);
        for (size_t i = 0; i < rodakos::kHomeMaxRegisteredWidgets; ++i) {
            char id_buf[32];
            char owner_buf[32];
            char title_buf[32];
            char icon_buf[8];
            std::snprintf(id_buf, sizeof(id_buf), "widget.slot_%zu", i);
            std::snprintf(owner_buf, sizeof(owner_buf), "owner_%zu", i);
            std::snprintf(title_buf, sizeof(title_buf), "Widget Title %zu", i);
            std::snprintf(icon_buf, sizeof(icon_buf), "\xf3\xb0\x80\x92");

            const auto desc = PhoneWidgetDescriptor::MakeForModelTest(
                id_buf, owner_buf, title_buf, icon_buf,
                static_cast<uint8_t>(kSpan1x1 | kSpan2x1),
                PhoneWidgetSpan::k2x1, 12, rodakos::kWidgetFlagNone,
                i % 2 == 0 ? 0u : 500u);
            CHECK(reg.Register(desc));
            // Scrub caller buffers immediately to detect any shallow pointer retention.
            std::memset(id_buf, 'X', sizeof(id_buf) - 1);
            std::memset(owner_buf, 'Y', sizeof(owner_buf) - 1);
            std::memset(title_buf, 'Z', sizeof(title_buf) - 1);
            std::memset(icon_buf, 'W', sizeof(icon_buf) - 1);
        }
        CHECK(reg.size() == rodakos::kHomeMaxRegisteredWidgets);
        CHECK(reg.valid());
        CHECK(reg.entries().size() == rodakos::kHomeMaxRegisteredWidgets);

        for (size_t i = 0; i < rodakos::kHomeMaxRegisteredWidgets; ++i) {
            const std::string expected_id = "widget.slot_" + std::to_string(i);
            const std::string expected_owner = "owner_" + std::to_string(i);
            const std::string expected_title = "Widget Title " + std::to_string(i);
            const auto* stored = reg.Find(expected_id);
            CHECK(stored != nullptr);
            CHECK(stored->descriptor.id() == stored->id);
            CHECK(stored->descriptor.owner_app_id() == stored->owner_app_id);
            CHECK(stored->descriptor.title() == stored->title);
            CHECK(stored->descriptor.icon() == stored->icon);
            CHECK(std::string_view(stored->descriptor.id()) == expected_id);
            CHECK(std::string_view(stored->descriptor.owner_app_id()) == expected_owner);
            CHECK(std::string_view(stored->descriptor.title()) == expected_title);
            CHECK(std::string_view(stored->descriptor.icon()) == "\xf3\xb0\x80\x92");
            CHECK(!reg.IsAvailableOnTarget(expected_id));

            // By-value StoredDescriptor copy/move must also rebind to its own buffers.
            const auto copied = *stored;
            CHECK(copied.descriptor.id() == copied.id);
            CHECK(copied.descriptor.id() != stored->id);
            CHECK(std::string_view(copied.descriptor.id()) == expected_id);
        }

        // 17th registration must fail closed and latch valid_ = false.
        const auto extra = PhoneWidgetDescriptor::MakeForModelTest(
            "widget.overflow", "clock", "Overflow", "O", kSpan1x1,
            PhoneWidgetSpan::k1x1, 1, rodakos::kWidgetFlagNone, 0);
        CHECK(!reg.Register(extra));
        CHECK(reg.size() == rodakos::kHomeMaxRegisteredWidgets);
        CHECK(!reg.valid());
        PhoneAppRegistry empty_apps;
        CHECK(!reg.Finalize(empty_apps, true));
    }

    // 1b. Exact 32/32/32/7-byte positive boundary cases (ASCII + multi-byte UTF-8).
    {
        const std::string id_32 = "w12345678901234567890123456789.z";       // 32 bytes
        const std::string owner_32 = "app_5678901234567890123456789012";   // 32 bytes
        const std::string title_32 = std::string(29, 'T') + "\xe6\x97\xb6"; // 29 + 3 = 32 bytes
        const std::string icon_7 = "abc\xf3\xb0\x80\x92";                  // 3 + 4 = 7 bytes
        CHECK(id_32.size() == rodakos::kHomeWidgetIdMaxBytes);
        CHECK(owner_32.size() == rodakos::kHomeAppIdMaxBytes);
        CHECK(title_32.size() == rodakos::kHomeWidgetTitleMaxBytes);
        CHECK(icon_7.size() == rodakos::kHomeWidgetIconMaxBytes);

        PhoneWidgetRegistry boundary_reg;
        CHECK(boundary_reg.Register(PhoneWidgetDescriptor::MakeForModelTest(
            id_32.c_str(), owner_32.c_str(), title_32.c_str(), icon_7.c_str(),
            kSpan1x1, PhoneWidgetSpan::k1x1, 12, rodakos::kWidgetFlagNone, 500)));
        CHECK(boundary_reg.valid());

        PhoneAppRegistry boundary_apps;
        PhoneAppDescriptor owner_desc;
        owner_desc.id = owner_32;
        owner_desc.show_on_home = true;
        boundary_apps.Register(std::move(owner_desc));
        CHECK(boundary_reg.Finalize(boundary_apps, false));

        const auto* stored = boundary_reg.Find(id_32);
        CHECK(stored != nullptr);
        CHECK(stored->descriptor.id() == stored->id);
        CHECK(stored->descriptor.owner_app_id() == stored->owner_app_id);
        CHECK(stored->descriptor.title() == stored->title);
        CHECK(stored->descriptor.icon() == stored->icon);
        CHECK(std::strlen(stored->descriptor.id()) == 32u);
        CHECK(std::strlen(stored->descriptor.owner_app_id()) == 32u);
        CHECK(std::strlen(stored->descriptor.title()) == 32u);
        CHECK(std::strlen(stored->descriptor.icon()) == 7u);
        CHECK(std::string_view(stored->descriptor.title()) == title_32);
        CHECK(std::string_view(stored->descriptor.icon()) == icon_7);
        CHECK(boundary_reg.IsAvailableOnTarget(id_32));
    }

    // 2. Exhaustive single-fault Register() negative controls & fail-closed latch.
    auto expect_invalid = [&](const PhoneWidgetDescriptor& bad) -> bool {
        PhoneWidgetRegistry reg;
        if (reg.Register(bad) || reg.size() != 0u || reg.valid()) {
            return false;
        }
        const auto good = PhoneWidgetDescriptor::MakeForModelTest(
            "clock.digital", "clock", "Clock", "", kSpan2x1,
            PhoneWidgetSpan::k2x1, 1, rodakos::kWidgetFlagNone, 1000);
        if (!reg.Register(good) || reg.size() != 1u || reg.valid()) {
            return false;
        }
        PhoneAppRegistry apps;
        return !reg.Finalize(apps, true) && !reg.valid();
    };

    // Rule 2: create == nullptr (both default-constructed and single-fault).
    CHECK(expect_invalid(PhoneWidgetDescriptor{}));
    CHECK(expect_invalid(PhoneWidgetDescriptor::MakeForModelTest(
        "clock.digital", "clock", "Clock", "C", kSpan2x1,
        PhoneWidgetSpan::k2x1, 1, rodakos::kWidgetFlagNone, 1000, nullptr, nullptr)));

    // Rule 3: id validation.
    const std::string id_33(33, 'a');
    for (const char* bad_id : {
             static_cast<const char*>(nullptr), "", id_33.c_str(),
             "Clock.digital", "clock-digital", ".clock", "clock.",
             "_clock", "clock_", "clock..digital", "clock space"}) {
        CHECK(expect_invalid(PhoneWidgetDescriptor::MakeForModelTest(
            bad_id, "clock", "Clock", "C", kSpan2x1,
            PhoneWidgetSpan::k2x1, 1, rodakos::kWidgetFlagNone, 0)));
    }
    {
        PhoneWidgetRegistry dup_reg;
        const auto d = PhoneWidgetDescriptor::MakeForModelTest(
            "clock.digital", "clock", "Clock", "C", kSpan2x1,
            PhoneWidgetSpan::k2x1, 1, rodakos::kWidgetFlagNone, 0);
        CHECK(dup_reg.Register(d));
        CHECK(!dup_reg.Register(d));
        CHECK(dup_reg.size() == 1u);
        CHECK(!dup_reg.valid());
    }

    // Rule 4: owner_app_id validation.
    for (const char* bad_owner : {
             static_cast<const char*>(nullptr), "", id_33.c_str(),
             "home", "clock.app", "Clock", "my-app"}) {
        CHECK(expect_invalid(PhoneWidgetDescriptor::MakeForModelTest(
            "clock.digital", bad_owner, "Clock", "C", kSpan2x1,
            PhoneWidgetSpan::k2x1, 1, rodakos::kWidgetFlagNone, 0)));
    }

    // Rule 5: title & icon UTF-8 / length / ASCII control validation (incl. truncated UTF-8 at 32/7 bytes).
    const std::string title_33(33, 'T');
    const std::string title_trunc_32 = std::string(30, 'T') + "\xe6\x97";
    const std::string icon_trunc_7 = "abcd\xf3\xb0\x80";
    for (const char* bad_title : {
             static_cast<const char*>(nullptr), "", title_33.c_str(), title_trunc_32.c_str(),
             "Bad\nTitle", "Bad\tTitle", "Bad\x1fTitle", "Bad\x7fTitle",
             "\xff", "\xc0\xaf", "\xed\xa0\x80", "\xf3\xb0\x80"}) {
        CHECK(expect_invalid(PhoneWidgetDescriptor::MakeForModelTest(
            "clock.digital", "clock", bad_title, "C", kSpan2x1,
            PhoneWidgetSpan::k2x1, 1, rodakos::kWidgetFlagNone, 0)));
    }
    for (const char* bad_icon : {
             static_cast<const char*>(nullptr), "12345678", icon_trunc_7.c_str(),
             "\xfe", "\xf3\xb0", "\xf4\x90\x80\x80"}) {
        CHECK(expect_invalid(PhoneWidgetDescriptor::MakeForModelTest(
            "clock.digital", "clock", "Clock", bad_icon, kSpan2x1,
            PhoneWidgetSpan::k2x1, 1, rodakos::kWidgetFlagNone, 0)));
    }

    // Rule 6: supported_spans & default_span.
    CHECK(expect_invalid(PhoneWidgetDescriptor::MakeForModelTest(
        "clock.digital", "clock", "Clock", "C", 0u,
        PhoneWidgetSpan::k1x1, 1, rodakos::kWidgetFlagNone, 0)));
    CHECK(expect_invalid(PhoneWidgetDescriptor::MakeForModelTest(
        "clock.digital", "clock", "Clock", "C", 0x08u,
        static_cast<PhoneWidgetSpan>(0x08u), 1, rodakos::kWidgetFlagNone, 0)));
    CHECK(expect_invalid(PhoneWidgetDescriptor::MakeForModelTest(
        "clock.digital", "clock", "Clock", "C", static_cast<uint8_t>(kSpan1x1 | kSpan2x1),
        static_cast<PhoneWidgetSpan>(kSpan1x1 | kSpan2x1), 1, rodakos::kWidgetFlagNone, 0)));
    CHECK(expect_invalid(PhoneWidgetDescriptor::MakeForModelTest(
        "clock.digital", "clock", "Clock", "C", kSpan2x1,
        PhoneWidgetSpan::k2x2, 1, rodakos::kWidgetFlagNone, 0)));

    // Rule 7: max_instances in [1, 12].
    for (uint8_t bad_max : {uint8_t{0}, uint8_t{13}, uint8_t{255}}) {
        CHECK(expect_invalid(PhoneWidgetDescriptor::MakeForModelTest(
            "clock.digital", "clock", "Clock", "C", kSpan1x1,
            PhoneWidgetSpan::k1x1, bad_max, rodakos::kWidgetFlagNone, 0)));
    }

    // Rule 8: flags mask & validate_param pairing.
    CHECK(expect_invalid(PhoneWidgetDescriptor::MakeForModelTest(
        "clock.digital", "clock", "Clock", "C", kSpan1x1,
        PhoneWidgetSpan::k1x1, 1, 0x20u, 0)));
    CHECK(expect_invalid(PhoneWidgetDescriptor::MakeForModelTest(
        "smart.light", "smart", "Light", "L", kSpan2x1,
        PhoneWidgetSpan::k2x1, 4, rodakos::kWidgetFlagParameterized, 0, nullptr)));
    CHECK(expect_invalid(PhoneWidgetDescriptor::MakeForModelTest(
        "clock.digital", "clock", "Clock", "C", kSpan2x1,
        PhoneWidgetSpan::k2x1, 1, rodakos::kWidgetFlagNone, 0, &ValidateLightId)));

    // Rule 9: refresh_period_ms == 0 || >= 500.
    for (uint32_t bad_ms : {1u, 250u, 499u}) {
        CHECK(expect_invalid(PhoneWidgetDescriptor::MakeForModelTest(
            "clock.digital", "clock", "Clock", "C", kSpan2x1,
            PhoneWidgetSpan::k2x1, 1, rodakos::kWidgetFlagNone, bad_ms)));
    }

    // 3. Finalize available_on_target, repeated Finalize() idempotency, ValidateWidgetParam,
    //    and whole-PhoneWidgetRegistry copy/move rebinding after scrubbing & destroying source.
    auto register_suite = [](PhoneWidgetRegistry& reg) -> bool {
        return reg.Register(PhoneWidgetDescriptor::MakeForModelTest(
                   "clock.digital", "clock", "Digital Clock", "",
                   static_cast<uint8_t>(kSpan2x1 | kSpan2x2), PhoneWidgetSpan::k2x1, 1,
                   rodakos::kWidgetFlagClockProvider, 1000)) &&
               reg.Register(PhoneWidgetDescriptor::MakeForModelTest(
                   "music.player", "music", "Music Player", "123\xf3\xb0\x80\x92",
                   static_cast<uint8_t>(kSpan2x1 | kSpan2x2), PhoneWidgetSpan::k2x1, 1,
                   rodakos::kWidgetFlagPsramOnly, 500)) &&
               reg.Register(PhoneWidgetDescriptor::MakeForModelTest(
                   "camera.guard", "camera", "Camera Guard", "C",
                   static_cast<uint8_t>(kSpan1x1 | kSpan2x1), PhoneWidgetSpan::k1x1, 1,
                   rodakos::kWidgetFlagPsramOnly, 0)) &&
               reg.Register(PhoneWidgetDescriptor::MakeForModelTest(
                   "hidden.panel", "hidden_app", "Hidden", "H",
                   kSpan1x1, PhoneWidgetSpan::k1x1, 1, rodakos::kWidgetFlagNone, 0)) &&
               reg.Register(PhoneWidgetDescriptor::MakeForModelTest(
                   "fuzzy.panel", "my_app", "Fuzzy", "F",
                   kSpan1x1, PhoneWidgetSpan::k1x1, 1, rodakos::kWidgetFlagNone, 0)) &&
               reg.Register(PhoneWidgetDescriptor::MakeForModelTest(
                   "smart.light", "smart", "Smart Light", "L",
                   static_cast<uint8_t>(kSpan1x1 | kSpan2x1), PhoneWidgetSpan::k2x1, 4,
                   static_cast<uint8_t>(rodakos::kWidgetFlagParameterized |
                                        rodakos::kWidgetFlagPrivacyMask),
                   0, &ValidateLightId));
    };

    PhoneAppRegistry apps;
    {
        PhoneAppDescriptor clock_app;
        clock_app.id = "clock";
        clock_app.show_on_home = true;
        apps.Register(std::move(clock_app));

        PhoneAppDescriptor music_app;
        music_app.id = "music";
        music_app.show_on_home = true;
        apps.Register(std::move(music_app));

        PhoneAppDescriptor hidden_app;
        hidden_app.id = "hidden_app";
        hidden_app.show_on_home = false;
        apps.Register(std::move(hidden_app));

        PhoneAppDescriptor fuzzy_app;
        fuzzy_app.id = "My_App";
        fuzzy_app.show_on_home = true;
        apps.Register(std::move(fuzzy_app));

        PhoneAppDescriptor smart_app;
        smart_app.id = "smart";
        smart_app.show_on_home = true;
        apps.Register(std::move(smart_app));
    }

    {
        PhoneWidgetRegistry reg_spiram;
        CHECK(register_suite(reg_spiram));
        CHECK(reg_spiram.Finalize(apps, true));
        CHECK(reg_spiram.finalized());
        CHECK(reg_spiram.valid());
        CHECK(reg_spiram.has_spiram());

        // Repeated Finalize() with conflicting arguments must be idempotent.
        PhoneAppRegistry empty_apps;
        CHECK(reg_spiram.Finalize(empty_apps, false));
        CHECK(reg_spiram.has_spiram());
        CHECK(reg_spiram.IsAvailableOnTarget("clock.digital"));
        CHECK(reg_spiram.IsAvailableOnTarget("music.player"));
        CHECK(!reg_spiram.IsAvailableOnTarget("camera.guard"));
        CHECK(reg_spiram.FindDescriptor("camera.guard") != nullptr);
        CHECK(!reg_spiram.IsAvailableOnTarget("hidden.panel"));
        CHECK(!reg_spiram.IsAvailableOnTarget("fuzzy.panel"));
        CHECK(reg_spiram.IsAvailableOnTarget("smart.light"));
        CHECK(!reg_spiram.IsAvailableOnTarget("missing.widget"));

        CHECK(reg_spiram.ValidateWidgetParam("clock.digital", ""));
        CHECK(!reg_spiram.ValidateWidgetParam("clock.digital", "unexpected"));
        CHECK(reg_spiram.ValidateWidgetParam("smart.light", "desk_main_1"));
        CHECK(reg_spiram.ValidateWidgetParam("smart.light", std::string(40, 'a')));
        CHECK(!reg_spiram.ValidateWidgetParam("smart.light", std::string(41, 'a')));
        CHECK(!reg_spiram.ValidateWidgetParam("smart.light", ""));
        CHECK(!reg_spiram.ValidateWidgetParam("smart.light", "bad-dash"));
        CHECK(!reg_spiram.ValidateWidgetParam("missing.widget", ""));

        // Post-Finalize Register() must fail closed, latch valid_ = false, and Finalize() returns false.
        CHECK(!reg_spiram.Register(PhoneWidgetDescriptor::MakeForModelTest(
            "extra.post", "clock", "Post", "P", kSpan1x1,
            PhoneWidgetSpan::k1x1, 1, rodakos::kWidgetFlagNone, 0)));
        CHECK(!reg_spiram.valid());
        CHECK(!reg_spiram.Finalize(apps, true));
    }

    {
        PhoneWidgetRegistry reg_no_spiram;
        CHECK(register_suite(reg_no_spiram));
        CHECK(reg_no_spiram.Finalize(apps, false));
        CHECK(!reg_no_spiram.has_spiram());
        CHECK(reg_no_spiram.IsAvailableOnTarget("clock.digital"));
        CHECK(!reg_no_spiram.IsAvailableOnTarget("music.player"));
        CHECK(reg_no_spiram.FindDescriptor("music.player") != nullptr);
        CHECK(!reg_no_spiram.IsAvailableOnTarget("camera.guard"));
        CHECK(reg_no_spiram.IsAvailableOnTarget("smart.light"));
    }

    // 4. Whole-PhoneWidgetRegistry copy/move construction & assignment rebinding check.
    {
        auto make_heap_reg = [&]() {
            auto ptr = std::make_unique<PhoneWidgetRegistry>();
            if (!register_suite(*ptr) || !ptr->Finalize(apps, true)) {
                ptr.reset();
            }
            return ptr;
        };
        PhoneWidgetRegistry poison;
        CHECK(poison.Register(PhoneWidgetDescriptor::MakeForModelTest(
            "zzzz.poison", "zzzz", "ZZZZ Poison", "ZZZZZZZ", kSpan1x1,
            PhoneWidgetSpan::k1x1, 1, rodakos::kWidgetFlagNone, 0)));

        auto src1 = make_heap_reg();
        CHECK(src1 != nullptr);
        PhoneWidgetRegistry copy_constructed(*src1);
        PhoneWidgetRegistry copy_assigned;
        copy_assigned = *src1;
        *src1 = poison;
        src1.reset();

        auto src2 = make_heap_reg();
        CHECK(src2 != nullptr);
        PhoneWidgetRegistry move_constructed(std::move(*src2));
        *src2 = poison;
        src2.reset();

        auto src3 = make_heap_reg();
        CHECK(src3 != nullptr);
        PhoneWidgetRegistry move_assigned;
        move_assigned = std::move(*src3);
        *src3 = poison;
        src3.reset();

        for (const PhoneWidgetRegistry* candidate : {
                 &copy_constructed, &copy_assigned, &move_constructed, &move_assigned}) {
            CHECK(candidate->size() == 6u);
            CHECK(candidate->finalized());
            CHECK(candidate->valid());
            CHECK(candidate->has_spiram());
            for (const auto& entry : candidate->entries()) {
                CHECK(entry.descriptor.id() == entry.id);
                CHECK(entry.descriptor.owner_app_id() == entry.owner_app_id);
                CHECK(entry.descriptor.title() == entry.title);
                CHECK(entry.descriptor.icon() == entry.icon);
            }
            CHECK(candidate->IsAvailableOnTarget("clock.digital"));
            CHECK(candidate->IsAvailableOnTarget("music.player"));
            CHECK(!candidate->IsAvailableOnTarget("camera.guard"));
            CHECK(candidate->ValidateWidgetParam("smart.light", "desk_main_1"));
            CHECK(std::string_view(candidate->FindDescriptor("music.player")->icon()) ==
                  "123\xf3\xb0\x80\x92");
        }
    }

    return 0;
}
''',
                encoding="utf-8",
            )
            baremetal_cross = self._is_baremetal_cross_compiler(cxx, environment)
            probe_bin = sandbox / "widget_registry_probe"
            link_san = (
                ["-fsanitize=address,undefined", "-fno-omit-frame-pointer"]
                if _rodak_sys.platform.startswith("linux") and not baremetal_cross
                else []
            )
            reg_san_obj = sandbox / "phone_widget_registry_san.o"
            compile_reg_san = subprocess.run(
                [*strict_flags, *link_san, "-DRODAKOS_WIDGET_MODEL_TEST=1",
                 "-c", str(registry_source), "-o", str(reg_san_obj)],
                capture_output=True, text=True, timeout=30, env=environment,
            )
            self.assertEqual(compile_reg_san.returncode, 0, compile_reg_san.stderr)
            if baremetal_cross:
                probe_obj = sandbox / "widget_registry_probe.o"
                compile_probe = subprocess.run(
                    [*strict_flags, "-DRODAKOS_WIDGET_MODEL_TEST=1",
                     "-c", str(probe_cc), "-o", str(probe_obj)],
                    capture_output=True, text=True, timeout=30, env=environment,
                )
                self.assertEqual(compile_probe.returncode, 0, compile_probe.stderr)
            else:
                build_probe = subprocess.run(
                    [*strict_flags, *link_san, "-DRODAKOS_WIDGET_MODEL_TEST=1",
                     str(probe_cc), str(reg_san_obj), "-o", str(probe_bin)],
                    capture_output=True, text=True, timeout=30, env=environment,
                )
                self.assertEqual(build_probe.returncode, 0, build_probe.stderr)
                run_probe = subprocess.run(
                    [str(probe_bin)],
                    capture_output=True, text=True, timeout=30,
                    env={
                        **environment,
                        "ASAN_OPTIONS": "detect_leaks=1:halt_on_error=1",
                        "UBSAN_OPTIONS": "halt_on_error=1",
                    },
                )
                self.assertEqual(run_probe.returncode, 0, run_probe.stdout + run_probe.stderr)

    @staticmethod
    def _is_baremetal_cross_compiler(cxx: str, environment: dict[str, str]) -> bool:
        ver = subprocess.run(
            [cxx, "--version"],
            capture_output=True, text=True, timeout=15, env=environment,
        )
        return any(
            line.strip().startswith("Target:") and line.strip().endswith("-elf")
            for line in ver.stdout.splitlines()
        )

    @staticmethod
    def _scan_widget_model_test_confinement(
        scan_root: Path,
        types_rel: str,
        self_rel: str,
    ) -> dict[str, list[str] | int]:
        skip_top_dirs = {
            ".git", ".arch-gov", ".host-idf", ".agents", "build", "managed_components",
            "docs", "site", "contracts", "images", "host-check-results",
            ".venv", "__pycache__", "node_modules", ".ruff_cache", ".mypy_cache",
            ".pytest_cache", ".cache", ".vscode", ".idea",
        }
        production_top_dirs = {
            "main", "components", "rodakos_modules", "products", "recovery",
            "cmake", "third_party", "patches", "tools",
        }
        skip_suffixes = {
            ".md", ".png", ".jpg", ".jpeg", ".gif", ".webp", ".ico", ".bmp",
            ".pdf", ".wav", ".mp3", ".bin", ".glb", ".stl", ".step",
            ".ttf", ".otf", ".woff", ".woff2", ".pyc", ".o", ".a",
            ".so", ".dll", ".exe", ".wasm",
        }
        guard_re = re.compile(
            r"#\s*(?:if|ifdef|ifndef|elif|elifdef|elifndef)\b[^\n]*\bRODAKOS_WIDGET_MODEL_TEST\b"
        )
        approved_guard_line_re = re.compile(
            r"(?m)^[ \t]*#[ \t]*if[ \t]+defined\(RODAKOS_WIDGET_MODEL_TEST\)[ \t]*$"
        )
        macro_token_re = re.compile(r"(?:\b|(?<=[DU]))RODAKOS_WIDGET_MODEL_TEST\b")
        caller_re = re.compile(r"\bMakeForModelTest\b")
        block_comment_re = re.compile(r"/\*.*?\*/", re.DOTALL)

        guard_files: list[str] = []
        prod_macro_files: list[str] = []
        unauthorized_callers: list[str] = []
        approved_guard_count = 0

        for dirpath, dirnames, filenames in os.walk(scan_root):
            cur_dir = Path(dirpath)
            rel_dir = cur_dir.relative_to(scan_root).as_posix() if cur_dir != scan_root else ""
            if not rel_dir:
                dirnames[:] = sorted(
                    d for d in dirnames
                    if d not in skip_top_dirs
                    and not d.startswith(("build-", "build_", "cmake-build-"))
                )
            else:
                dirnames[:] = sorted(
                    d for d in dirnames
                    if d != "__pycache__"
                    and f"{rel_dir}/{d}" != "components/gen_bmgr_codes"
                )

            for fname in sorted(filenames):
                path = cur_dir / fname
                if path.suffix.lower() in skip_suffixes:
                    continue
                rel = f"{rel_dir}/{fname}" if rel_dir else fname
                parts = rel.split("/")
                raw_text = path.read_text(encoding="utf-8", errors="ignore")
                spliced = re.sub(r"\\\r?\n", "", raw_text).replace("\r\n", "\n")
                decommented = block_comment_re.sub(" ", spliced)

                if rel != self_rel and (
                    guard_re.search(spliced) or guard_re.search(decommented)
                ):
                    guard_files.append(rel)

                is_prod = (len(parts) == 1 or parts[0] in production_top_dirs)
                if is_prod and rel != self_rel:
                    if rel == types_rel:
                        approved_guard_count = len(approved_guard_line_re.findall(spliced))
                        remainder = approved_guard_line_re.sub("", spliced)
                        if macro_token_re.search(remainder):
                            prod_macro_files.append(rel)
                    elif macro_token_re.search(spliced):
                        prod_macro_files.append(rel)

                if caller_re.search(spliced):
                    if rel not in (types_rel, self_rel) and not rel.startswith("tests/app_model/"):
                        unauthorized_callers.append(rel)

        return {
            "guard_files": guard_files,
            "prod_macro_files": prod_macro_files,
            "unauthorized_callers": unauthorized_callers,
            "approved_guard_count": approved_guard_count,
        }

    def test_phone_widget_pedantic_default_arg_and_model_test_macro_confinement(self):
        environment = {**os.environ, "LC_ALL": "C"}
        cxx = self._strict_cxx17_compiler()
        ui_root = (ROOT / "rodakos_modules/rodakos_ui").resolve()
        types_header = (ui_root / "phone_os/phone_widget_types.h").resolve()
        widget_header = (ui_root / "phone_os/phone_widget.h").resolve()
        alloc_source = (ui_root / "phone_os/phone_widget_alloc.cc").resolve()

        strict_flags = [
            cxx,
            "-std=c++17",
            "-Wall",
            "-Wextra",
            "-Wpedantic",
            "-pedantic-errors",
            "-Werror",
        ]

        with tempfile.TemporaryDirectory(prefix="rodak-widget-confinement-") as temporary:
            sandbox = Path(temporary)
            lvgl_stub_dir = sandbox / "lvgl_stub"
            lvgl_stub_dir.mkdir()
            (lvgl_stub_dir / "lvgl.h").write_text(
                "#pragma once\ntypedef struct _lv_obj_t lv_obj_t;\n",
                encoding="utf-8",
            )

            # 1. Paired negative & positive MakeForModelTest compile probes.
            model_probe = sandbox / "model_test_probe.cc"
            model_probe.write_text(
                '#include "phone_os/phone_widget_types.h"\n'
                "[[maybe_unused]] const auto kProbe = rodakos::PhoneWidgetDescriptor::MakeForModelTest(\n"
                '    "clock.digital", "clock", "Clock", "C",\n'
                "    static_cast<uint8_t>(rodakos::PhoneWidgetSpan::k2x1),\n"
                "    rodakos::PhoneWidgetSpan::k2x1, 1, rodakos::kWidgetFlagNone, 1000);\n",
                encoding="utf-8",
            )
            neg_model = subprocess.run(
                [*strict_flags, f"-I{ui_root}", "-fsyntax-only", str(model_probe)],
                capture_output=True, text=True, timeout=30, env=environment,
            )
            self.assertNotEqual(neg_model.returncode, 0)
            self.assertIn("MakeForModelTest", neg_model.stderr)

            pos_model = subprocess.run(
                [*strict_flags, "-DRODAKOS_WIDGET_MODEL_TEST=1", f"-I{ui_root}",
                 "-fsyntax-only", str(model_probe)],
                capture_output=True, text=True, timeout=30, env=environment,
            )
            self.assertEqual(pos_model.returncode, 0, pos_model.stderr)

            # 2. Positive MakePhoneWidgetDescriptor default-arg + global ::new + exception-safe
            #    over-aligned allocator probe, plus -fno-exceptions syntax check & ESP_PLATFORM probe,
            #    paired with a negative [dcl.fct.default] p4 duplicate-default-arg mutation probe.
            widget_probe = sandbox / "widget_default_arg_probe.cc"
            widget_probe.write_text(
                r'''#include "phone_os/phone_widget.h"
#include <cstddef>
#include <cstdint>

namespace {

int g_destroyed = 0;

class alignas(64) OverAlignedProbeWidget final : public rodakos::PhoneWidget {
public:
    // Deleted class-specific operator new proves CreateBoundPhoneWidget uses global ::new (raw) T().
    static void* operator new(size_t) = delete;

    ~OverAlignedProbeWidget() override { ++g_destroyed; }
    bool OnMount(rodakos::PhoneWidgetContext&, lv_obj_t*,
                 rodakos::PhoneWidgetSpan, std::string_view) override { return true; }
    void OnRefresh(rodakos::PhoneWidgetContext&) override {}
    void OnPrimaryTap(rodakos::PhoneWidgetContext&) override {}
    alignas(64) uint8_t payload[64] = {};
};

#if defined(__cpp_exceptions) && __cpp_exceptions >= 199711L
bool g_throw_on_ctor = false;

class ThrowingProbeWidget final : public rodakos::PhoneWidget {
public:
    ThrowingProbeWidget() {
        if (g_throw_on_ctor) {
            throw 42;
        }
    }
    bool OnMount(rodakos::PhoneWidgetContext&, lv_obj_t*,
                 rodakos::PhoneWidgetSpan, std::string_view) override { return true; }
    void OnRefresh(rodakos::PhoneWidgetContext&) override {}
    void OnPrimaryTap(rodakos::PhoneWidgetContext&) override {}
};

constexpr auto kThrowingDesc =
    rodakos::MakePhoneWidgetDescriptor<ThrowingProbeWidget, false>(
        "throw.probe", "clock", "Throw", "T",
        static_cast<uint8_t>(rodakos::PhoneWidgetSpan::k1x1),
        rodakos::PhoneWidgetSpan::k1x1, 1, rodakos::kWidgetFlagNone, 0);
#endif

constexpr bool ValidateProbeParam(std::string_view p) { return !p.empty(); }

constexpr auto kDefaultArgDesc =
    rodakos::MakePhoneWidgetDescriptor<OverAlignedProbeWidget, true>(
        "music.player", "music", "Music", "M",
        static_cast<uint8_t>(rodakos::PhoneWidgetSpan::k2x1),
        rodakos::PhoneWidgetSpan::k2x1, 1, rodakos::kWidgetFlagNone, 500);

constexpr auto kExplicitArgDesc =
    rodakos::MakePhoneWidgetDescriptor<OverAlignedProbeWidget, false>(
        "smart.light", "smart", "Light", "L",
        static_cast<uint8_t>(rodakos::PhoneWidgetSpan::k2x1),
        rodakos::PhoneWidgetSpan::k2x1, 4,
        static_cast<uint8_t>(rodakos::kWidgetFlagParameterized |
                             rodakos::kWidgetFlagPsramOnly),
        0, &ValidateProbeParam);

static_assert((kDefaultArgDesc.flags() & rodakos::kWidgetFlagPsramOnly) != 0u,
              "kPsramOnly=true must set kWidgetFlagPsramOnly");
static_assert(kDefaultArgDesc.validate_param() == nullptr,
              "omitted validate_param must default to nullptr");
static_assert((kExplicitArgDesc.flags() & rodakos::kWidgetFlagPsramOnly) == 0u,
              "kPsramOnly=false must strip kWidgetFlagPsramOnly");
static_assert(kExplicitArgDesc.validate_param() == &ValidateProbeParam,
              "explicit validate_param must be preserved");

}  // namespace

int main() {
    if (rodakos::AllocatePhoneWidgetStorage(0, 8, true) != nullptr ||
        rodakos::AllocatePhoneWidgetStorage(16, 0, true) != nullptr ||
        rodakos::AllocatePhoneWidgetStorage(16, 3, true) != nullptr) {
        return 1;
    }
    rodakos::FreePhoneWidgetStorage(nullptr);

    auto ptr = kDefaultArgDesc.create()();
    if (!ptr || (reinterpret_cast<uintptr_t>(ptr.get()) % 64u) != 0u) {
        return 2;
    }
    ptr.reset();
    if (g_destroyed != 1) {
        return 3;
    }

    rodakos::SetPhoneWidgetAllocFailHookForHostTest(
        [](size_t, size_t, bool allow_fallback) noexcept { return !allow_fallback; });
    auto psram_blocked = kDefaultArgDesc.create()();
    auto fallback_ok = kExplicitArgDesc.create()();
    rodakos::SetPhoneWidgetAllocFailHookForHostTest(nullptr);
    if (psram_blocked != nullptr || fallback_ok == nullptr) {
        return 4;
    }

#if defined(__cpp_exceptions) && __cpp_exceptions >= 199711L
    g_throw_on_ctor = true;
    auto thrown = kThrowingDesc.create()();
    g_throw_on_ctor = false;
    if (thrown != nullptr) {
        return 5;
    }
#endif
    return 0;
}
''',
                encoding="utf-8",
            )

            no_exc_check = subprocess.run(
                [*strict_flags, "-fno-exceptions", f"-I{ui_root}", f"-I{lvgl_stub_dir}",
                 "-fsyntax-only", str(widget_probe)],
                capture_output=True, text=True, timeout=30, env=environment,
            )
            self.assertEqual(no_exc_check.returncode, 0, no_exc_check.stderr)

            baremetal_cross = self._is_baremetal_cross_compiler(cxx, environment)
            widget_bin = sandbox / "widget_default_arg_probe"
            widget_san = (
                ["-fsanitize=address,undefined", "-fno-omit-frame-pointer"]
                if _rodak_sys.platform.startswith("linux") and not baremetal_cross
                else []
            )
            if baremetal_cross:
                pos_widget = subprocess.run(
                    [*strict_flags, f"-I{ui_root}", f"-I{lvgl_stub_dir}",
                     "-c", str(widget_probe), "-o", str(sandbox / "widget_probe.o")],
                    capture_output=True, text=True, timeout=30, env=environment,
                )
                self.assertEqual(pos_widget.returncode, 0, pos_widget.stderr)
            else:
                pos_widget = subprocess.run(
                    [*strict_flags, *widget_san, f"-I{ui_root}", f"-I{lvgl_stub_dir}",
                     str(widget_probe), str(alloc_source), "-o", str(widget_bin)],
                    capture_output=True, text=True, timeout=30, env=environment,
                )
                self.assertEqual(pos_widget.returncode, 0, pos_widget.stderr)
                run_widget = subprocess.run(
                    [str(widget_bin)],
                    capture_output=True, text=True, timeout=30,
                    env={
                        **environment,
                        "ASAN_OPTIONS": "detect_leaks=1:halt_on_error=1",
                        "UBSAN_OPTIONS": "halt_on_error=1",
                    },
                )
                self.assertEqual(run_widget.returncode, 0, run_widget.stdout + run_widget.stderr)

            # ESP_PLATFORM + -fno-exceptions SPIRAM/internal fallback probe.
            esp_stub_dir = sandbox / "esp_stub"
            esp_stub_dir.mkdir()
            (esp_stub_dir / "esp_heap_caps.h").write_text(
                "#pragma once\n"
                "#include <cstddef>\n"
                "#include <cstdint>\n"
                "inline constexpr uint32_t MALLOC_CAP_SPIRAM = 1u << 10;\n"
                "inline constexpr uint32_t MALLOC_CAP_INTERNAL = 1u << 11;\n"
                "inline constexpr uint32_t MALLOC_CAP_DEFAULT = 1u << 12;\n"
                "inline constexpr uint32_t MALLOC_CAP_8BIT = 1u << 2;\n"
                "void* heap_caps_aligned_alloc(size_t alignment, size_t size, uint32_t caps);\n"
                "void heap_caps_free(void* ptr);\n",
                encoding="utf-8",
            )
            esp_probe = sandbox / "widget_esp_alloc_probe.cc"
            esp_probe.write_text(
                r'''#include "phone_os/phone_widget.h"
#include <esp_heap_caps.h>
#include <cstdlib>

namespace {
bool g_spiram_oom = false;
unsigned g_spiram_calls = 0;
unsigned g_internal_calls = 0;
unsigned g_free_calls = 0;
alignas(64) unsigned char g_fake_pool[256];
}  // namespace

void* heap_caps_aligned_alloc(size_t alignment, size_t size, uint32_t caps) {
    if (alignment < sizeof(void*) || size == 0 || size > sizeof(g_fake_pool)) {
        return nullptr;
    }
    if ((caps & MALLOC_CAP_SPIRAM) != 0u) {
        ++g_spiram_calls;
        return g_spiram_oom ? nullptr : g_fake_pool;
    }
    if ((caps & MALLOC_CAP_INTERNAL) != 0u) {
        ++g_internal_calls;
        return g_fake_pool;
    }
    return nullptr;
}

void heap_caps_free(void* ptr) {
    if (ptr == g_fake_pool) {
        ++g_free_calls;
    }
}

namespace {
class SimpleEspWidget final : public rodakos::PhoneWidget {
public:
    bool OnMount(rodakos::PhoneWidgetContext&, lv_obj_t*,
                 rodakos::PhoneWidgetSpan, std::string_view) override { return true; }
    void OnRefresh(rodakos::PhoneWidgetContext&) override {}
    void OnPrimaryTap(rodakos::PhoneWidgetContext&) override {}
};
}  // namespace

int main() {
    constexpr auto kPsramOnlyDesc =
        rodakos::MakePhoneWidgetDescriptor<SimpleEspWidget, true>(
            "music.player", "music", "Music", "M",
            static_cast<uint8_t>(rodakos::PhoneWidgetSpan::k2x1),
            rodakos::PhoneWidgetSpan::k2x1, 1, rodakos::kWidgetFlagNone, 500);
    constexpr auto kFallbackDesc =
        rodakos::MakePhoneWidgetDescriptor<SimpleEspWidget, false>(
            "clock.digital", "clock", "Clock", "C",
            static_cast<uint8_t>(rodakos::PhoneWidgetSpan::k2x1),
            rodakos::PhoneWidgetSpan::k2x1, 1, rodakos::kWidgetFlagNone, 1000);

    g_spiram_oom = true;
    auto blocked = kPsramOnlyDesc.create()();
    if (blocked != nullptr || g_spiram_calls != 1u || g_internal_calls != 0u) {
        return 1;
    }
    auto fallback = kFallbackDesc.create()();
    if (fallback == nullptr || g_spiram_calls != 2u || g_internal_calls != 1u) {
        return 2;
    }
    fallback.reset();
    return g_free_calls == 1u ? 0 : 3;
}
''',
                encoding="utf-8",
            )
            if baremetal_cross:
                for src, obj_name in ((esp_probe, "esp_probe.o"), (alloc_source, "alloc_esp.o")):
                    compile_esp = subprocess.run(
                        [*strict_flags, "-fno-exceptions", "-DESP_PLATFORM=1",
                         f"-I{ui_root}", f"-I{lvgl_stub_dir}", f"-I{esp_stub_dir}",
                         "-c", str(src), "-o", str(sandbox / obj_name)],
                        capture_output=True, text=True, timeout=30, env=environment,
                    )
                    self.assertEqual(compile_esp.returncode, 0, compile_esp.stderr)
            else:
                esp_bin = sandbox / "widget_esp_alloc_probe"
                build_esp = subprocess.run(
                    [*strict_flags, *widget_san, "-fno-exceptions", "-DESP_PLATFORM=1",
                     f"-I{ui_root}", f"-I{lvgl_stub_dir}", f"-I{esp_stub_dir}",
                     str(esp_probe), str(alloc_source), "-o", str(esp_bin)],
                    capture_output=True, text=True, timeout=30, env=environment,
                )
                self.assertEqual(build_esp.returncode, 0, build_esp.stderr)
                run_esp = subprocess.run(
                    [str(esp_bin)],
                    capture_output=True, text=True, timeout=30,
                    env={
                        **environment,
                        "ASAN_OPTIONS": "detect_leaks=1:halt_on_error=1",
                        "UBSAN_OPTIONS": "halt_on_error=1",
                    },
                )
                self.assertEqual(run_esp.returncode, 0, run_esp.stdout + run_esp.stderr)

            mutated_root = sandbox / "mutated_ui"
            (mutated_root / "phone_os").mkdir(parents=True)
            shutil.copy2(types_header, mutated_root / "phone_os/phone_widget_types.h")
            orig_widget_text = widget_header.read_text(encoding="utf-8")
            target_param = "    bool (*validate_param)(std::string_view)) {"
            self.assertEqual(orig_widget_text.count(target_param), 1)
            (mutated_root / "phone_os/phone_widget.h").write_text(
                orig_widget_text.replace(
                    target_param,
                    "    bool (*validate_param)(std::string_view) = nullptr) {",
                    1,
                ),
                encoding="utf-8",
            )
            neg_default_arg = subprocess.run(
                [*strict_flags, f"-I{mutated_root}", f"-I{lvgl_stub_dir}",
                 "-fsyntax-only", str(widget_probe)],
                capture_output=True, text=True, timeout=30, env=environment,
            )
            self.assertNotEqual(neg_default_arg.returncode, 0)
            self.assertRegex(neg_default_arg.stderr, r"default argument")

            # Negative self-tests for _scan_widget_model_test_confinement (B3 coverage).
            fake_repo = sandbox / "fake_repo"
            fake_types = "rodakos_modules/rodakos_ui/phone_os/phone_widget_types.h"
            fake_self = "tests/mqtt_cloud_integration/test_header_isolation.py"
            for rel_file, content in (
                (fake_types, "#if defined(RODAKOS_WIDGET_MODEL_TEST)\nMakeForModelTest();\n#endif\n"
                             "#if defined(RODAKOS_WIDGET_MODEL_TEST)\n#endif\n"),
                (fake_self, "#ifndef RODAKOS_WIDGET_MODEL_TEST\nMakeForModelTest();\n"),
                ("tests/app_model/CMakeLists.txt",
                 "target_compile_definitions(t PRIVATE RODAKOS_WIDGET_MODEL_TEST=1)\n"),
                ("tests/app_model/model_test.cc", "auto d = MakeForModelTest();\n"),
                ("components/esp_board_manager/leak_ifndef.h",
                 "#ifndef \\\n RODAKOS_WIDGET_MODEL_TEST\n#endif\n"),
                ("third_party/cjson/leak_elif.c",
                 "#if 0\n#elif defined(RODAKOS_WIDGET_MODEL_TEST)\n#endif\n"),
                ("rodakos_modules/rodakos_apps/CMakeLists.txt",
                 "target_compile_definitions(a PRIVATE $<$<BOOL:1>:RODAKOS_WIDGET_MODEL_TEST=1>)\n"),
                ("build_rodakos.ps1", '$extra = "-DFOO=1,-DRODAKOS_WIDGET_MODEL_TEST"\n'),
                ("tests/home_ui/bad_caller.cc", "auto d = MakeForModelTest();\n"),
            ):
                dst = fake_repo / rel_file
                dst.parent.mkdir(parents=True, exist_ok=True)
                dst.write_text(content, encoding="utf-8")

            fake_scan = self._scan_widget_model_test_confinement(fake_repo, fake_types, fake_self)
            self.assertEqual(
                sorted(fake_scan["guard_files"]),
                [
                    "components/esp_board_manager/leak_ifndef.h",
                    fake_types,
                    "third_party/cjson/leak_elif.c",
                ],
            )
            self.assertEqual(
                sorted(fake_scan["prod_macro_files"]),
                [
                    "build_rodakos.ps1",
                    "components/esp_board_manager/leak_ifndef.h",
                    "rodakos_modules/rodakos_apps/CMakeLists.txt",
                    "third_party/cjson/leak_elif.c",
                ],
            )
            self.assertEqual(fake_scan["unauthorized_callers"], ["tests/home_ui/bad_caller.cc"])

            # Unapproved #elif inside phone_widget_types.h itself must also be flagged.
            (fake_repo / fake_types).write_text(
                "#if defined(RODAKOS_WIDGET_MODEL_TEST)\n"
                "#elif defined(RODAKOS_WIDGET_MODEL_TEST)\n#endif\n",
                encoding="utf-8",
            )
            tampered_scan = self._scan_widget_model_test_confinement(fake_repo, fake_types, fake_self)
            self.assertIn(fake_types, tampered_scan["prod_macro_files"])

        # 3. Repository-wide RODAKOS_WIDGET_MODEL_TEST and MakeForModelTest confinement scan.
        root_resolved = ROOT.resolve()
        types_rel = types_header.relative_to(root_resolved).as_posix()
        self_rel = Path(__file__).resolve().relative_to(root_resolved).as_posix()
        real_scan = self._scan_widget_model_test_confinement(root_resolved, types_rel, self_rel)
        self.assertEqual(real_scan["approved_guard_count"], 2)
        self.assertEqual(real_scan["guard_files"], [types_rel])
        self.assertEqual(real_scan["prod_macro_files"], [])
        self.assertEqual(real_scan["unauthorized_callers"], [])

if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--compiler", required=True)
    parser.add_argument("--root", type=Path, default=ROOT)
    parser.add_argument("--negative-evidence", type=Path)
    args, test_args = parser.parse_known_args()
    COMPILER = args.compiler
    ROOT = args.root.resolve()
    EVIDENCE = args.negative_evidence
    unittest.main(argv=[__file__, *test_args])
