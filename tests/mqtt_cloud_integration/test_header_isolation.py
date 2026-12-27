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
