"""Provenance, drift and consistency checks for the generated cJSON overlay."""

import difflib
import hashlib
import importlib.util
import os
from pathlib import Path
import sys as _rodak_sys
_RODAK_TOOLS = str(Path(__file__).resolve().parents[2] / 'tools')
if _RODAK_TOOLS not in _rodak_sys.path:
    _rodak_sys.path.insert(0, _RODAK_TOOLS)
from rodak_paths import resolve_manifest_for_dependency  # noqa: E402

import re
import shutil
import subprocess
import sys
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[2]
SPEC = importlib.util.spec_from_file_location("cjson_patch", ROOT / "tools/prepare_cjson_patch.py")
PATCH = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(PATCH)
COMPONENT = ROOT / "managed_components/espressif__cjson"
VENDORED = ROOT / "third_party/cjson/cJSON.c"
UPSTREAM_SHA = "607e756460fa0de37d20a7a9181f2de29c97bfb7ce5a0e6c2f548243836cd852"
REVIEWED_FILES = ("cJSON/cJSON.c", "cJSON/cJSON.h", "cJSON/cJSON_Utils.c", "cJSON/cJSON_Utils.h",
                  "CMakeLists.txt", "idf_component.yml", "LICENSE", ".component_hash")


class CjsonPatchTests(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.addCleanup(self.temporary.cleanup)
        self.directory = Path(self.temporary.name)
        self.component = self.directory / "component"
        self.output = self.directory / "generated" / "cJSON.c"
        self.lock = self.directory / "dependencies.lock"
        self.manifest = self.directory / "manifest.yml"
        self.vendored = self.directory / "vendored.c"
        for relative in REVIEWED_FILES:
            target = self.component / relative
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(COMPONENT / relative, target)
        shutil.copyfile(ROOT / "dependencies.lock", self.lock)
        shutil.copyfile(resolve_manifest_for_dependency("espressif/cjson", ROOT), self.manifest)
        shutil.copyfile(VENDORED, self.vendored)

    def prepare(self, vendored=None):
        return PATCH.prepare(self.component, self.lock, self.manifest, self.output, vendored)

    def test_upstream_source_is_the_reviewed_original(self):
        content = PATCH.read_lf(COMPONENT / "cJSON/cJSON.c")
        self.assertEqual(hashlib.sha256(content).hexdigest(), UPSTREAM_SHA)
        self.assertEqual(content.count(b"global_error"), 6)

    def test_generates_idempotently_without_changing_managed_inputs(self):
        before = {path.relative_to(self.component): path.read_bytes()
                  for path in self.component.rglob("*") if path.is_file()}
        self.assertTrue(self.prepare(self.vendored))
        timestamp = self.output.stat().st_mtime_ns
        self.assertFalse(self.prepare(self.vendored))
        self.assertEqual(timestamp, self.output.stat().st_mtime_ns)
        self.assertEqual(before, {path.relative_to(self.component): path.read_bytes()
                                 for path in self.component.rglob("*") if path.is_file()})

    def test_removes_only_the_global_error_state(self):
        self.prepare()
        generated = self.output.read_text().splitlines()
        upstream = PATCH.read_lf(COMPONENT / "cJSON/cJSON.c").decode().splitlines()
        self.assertNotIn("global_error", "\n".join(generated))
        delta = [line for line in difflib.unified_diff(upstream, generated, lineterm="", n=0)
                 if line[:1] in "+-" and not line.startswith(("+++", "---"))]
        self.assertEqual(delta, [
            "-static error global_error = { NULL, 0 };",
            "-",
            "+",
            "+/* RodakOS overlay: parse errors are reported only through return_parse_end. */",
            "-    return (const char*) (global_error.json + global_error.position);",
            "+    return NULL;",
            "-    /* reset error position */",
            "-    global_error.json = NULL;",
            "-    global_error.position = 0;",
            "-",
            "-",
            "-        global_error = local_error;"])
        text = self.output.read_text()
        self.assertIn("CJSON_PUBLIC(const char *) cJSON_GetErrorPtr(void)\n{\n    return NULL;\n}", text)
        # No new synchronization, thread-local storage, allocation or static state enters the parser.
        original = "\n".join(upstream)
        for token in ("pthread", "_Thread_local", "__thread", "atomic", "malloc", "allocate(",
                      "realloc", "localeconv", "global_hooks"):
            self.assertEqual(text.count(token), original.count(token), token)
        self.assertEqual(re.findall(r"(?m)^static [^(]*=.*$", text),
                         ["static internal_hooks global_hooks = { internal_malloc, internal_free, "
                          "internal_realloc };"])

    def test_vendored_copy_is_the_generated_overlay(self):
        self.prepare()
        self.assertEqual(PATCH.read_lf(VENDORED), self.output.read_bytes())

    def test_rejects_vendored_drift_or_unpatched_vendored_copy(self):
        for content in (PATCH.read_lf(COMPONENT / "cJSON/cJSON.c"),
                        PATCH.read_lf(VENDORED) + b"\n/* changed */\n"):
            with self.subTest(size=len(content)):
                self.vendored.write_bytes(content)
                with self.assertRaisesRegex(ValueError, "Vendored cJSON copy differs"):
                    self.prepare(self.vendored)
                self.assertFalse(self.output.exists())

    def test_rejects_each_reviewed_source_drift_before_output(self):
        for relative in REVIEWED_FILES[:-1]:
            with self.subTest(relative=relative):
                path = self.component / relative
                original = path.read_bytes()
                path.write_bytes(original + b"\n/* changed */\n")
                with self.assertRaisesRegex(ValueError, "Unreviewed cJSON"):
                    self.prepare()
                self.assertFalse(self.output.exists())
                path.write_bytes(original)

    def test_rejects_missing_boundary_even_with_matching_hash(self):
        source = PATCH.read_lf(COMPONENT / "cJSON/cJSON.c").decode()
        for original, _ in PATCH.BOUNDARIES:
            with self.subTest(boundary=original[:40]):
                with self.assertRaisesRegex(ValueError, "boundary differs"):
                    PATCH.transform(source.replace(original, original.replace("    ", "  "), 1))
        with self.assertRaisesRegex(ValueError, "left a global_error"):
            PATCH.transform(source + "\nstatic int global_error_copy;\n")

    def test_rejects_lock_and_project_version_drift(self):
        cases = ((self.lock, "espressif/cjson:", "espressif/unreviewed_cjson:"),
                 (self.manifest, 'espressif/cjson: "1.7.19~2"', 'espressif/cjson: "1.7.19~3"'),
                 (self.lock, "version: 1.7.19~2", "version: 1.7.19~3"),
                 (self.lock, "e788323270d90738662d66fffa910bfe1fba019bba087f01557e70c40485b469",
                  "0" * 64))
        for path, old, new in cases:
            with self.subTest(path=path.name, old=old):
                original = path.read_text()
                self.assertIn(old, original)
                path.write_text(original.replace(old, new))
                with self.assertRaises(ValueError):
                    self.prepare()
                self.assertFalse(self.output.exists())
                path.write_text(original)

    def test_rejects_managed_package_identity_drift(self):
        (self.component / ".component_hash").write_text("unreviewed")
        with self.assertRaisesRegex(ValueError, "package hash"):
            self.prepare()

    def test_refuses_to_write_inside_managed_component(self):
        self.output = self.component / "cJSON/cJSON.c"
        with self.assertRaisesRegex(ValueError, "outside managed"):
            self.prepare()

    def test_accepts_line_ending_conversion_only(self):
        for path in self.component.rglob("*"):
            if path.is_file() and path.name != ".component_hash":
                path.write_bytes(PATCH.read_lf(path).replace(b"\n", b"\r\n"))
        self.vendored.write_bytes(PATCH.read_lf(self.vendored).replace(b"\n", b"\r\n"))
        self.assertTrue(self.prepare(self.vendored))
        self.assertNotIn(b"\r\n", self.output.read_bytes())

    def test_command_line_refusal_is_reported(self):
        (self.component / "cJSON/cJSON.c").write_text("/* not cJSON */\n")
        result = subprocess.run(
            ["python3" if shutil.which("python3") else "python",
             str(ROOT / "tools/prepare_cjson_patch.py"), "--component-dir", str(self.component),
             "--lock-file", str(self.lock), "--project-manifest", str(self.manifest),
             "--output", str(self.output)], capture_output=True, text=True,
            env={**os.environ, "PYTHONDONTWRITEBYTECODE": "1"})
        self.assertEqual(result.returncode, 1)
        self.assertIn("cJSON overlay refused: Unreviewed cJSON", result.stderr)

    def test_every_managed_host_entry_uses_the_overlay(self):
        """A suite that names managed cJSON.c must route it through rodak_apply_cjson_patch."""
        pending = {"voice_identity_integration"}  # wired by the separate MQTT/identity slice
        for cmake in sorted((ROOT / "tests").glob("*/CMakeLists.txt")):
            text = cmake.read_text()
            if "espressif__cjson/cJSON/cJSON.c" not in text or cmake.parent.name in pending:
                continue
            with self.subTest(suite=cmake.parent.name):
                self.assertIn("rodak_apply_cjson_patch(", text)
        root = (ROOT / "CMakeLists.txt").read_text()
        self.assertIn("include(cmake/cjson_patch.cmake)", root)
        self.assertIn("rodak_apply_cjson_patch(${rodak_cjson_target}", root)
        self.assertIn('VENDORED "${PROJECT_DIR}/third_party/cjson/cJSON.c"', root)


@unittest.skipUnless(shutil.which("cmake"), "cmake is required for target substitution checks")
class CjsonCmakeTargetTests(unittest.TestCase):
    """Configure-time behavior of rodak_apply_cjson_patch on a throwaway project."""

    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.addCleanup(self.temporary.cleanup)
        self.directory = Path(self.temporary.name)
        self.component = self.directory / "component"
        for relative in REVIEWED_FILES:
            target = self.component / relative
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(COMPONENT / relative, target)
        self.vendored = self.directory / "vendored.c"
        shutil.copyfile(VENDORED, self.vendored)

    def configure(self, sources):
        project = self.directory / "project"
        project.mkdir(exist_ok=True)
        listed = " ".join(f'"{source}"' for source in sources)
        (project / "CMakeLists.txt").write_text(
            "cmake_minimum_required(VERSION 3.20)\nproject(probe LANGUAGES C)\n"
            f'add_library(probe STATIC "{project.as_posix()}/other.c" {listed})\n'
            f'include("{ROOT.as_posix()}/cmake/cjson_patch.cmake")\n'
            f'rodak_apply_cjson_patch(probe "{self.component.as_posix()}" "{ROOT.as_posix()}" '
            f'"{Path(sys.executable).as_posix()}" VENDORED "{self.vendored.as_posix()}")\n'
            "get_target_property(sources probe SOURCES)\n"
            'file(WRITE "${CMAKE_BINARY_DIR}/sources.txt" "${sources}")\n')
        (project / "other.c").write_text("int probe_other;\n")
        build = self.directory / "build"
        shutil.rmtree(build, ignore_errors=True)
        result = subprocess.run(["cmake", "-S", str(project), "-B", str(build)],
                                capture_output=True, text=True)
        sources_file = build / "sources.txt"
        return result, sources_file.read_text().split(";") if sources_file.exists() else None

    def test_replaces_exactly_the_managed_source(self):
        original = (self.component / "cJSON/cJSON.c").as_posix()
        utils = (self.component / "cJSON/cJSON_Utils.c").as_posix()
        result, sources = self.configure([original, utils])
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        generated = [source for source in sources if source.endswith("rodak_patches/cjson/cJSON.c")]
        self.assertEqual(len(generated), 1)
        self.assertNotIn(original, sources)
        self.assertIn(utils, sources)
        self.assertTrue(Path(generated[0]).is_file())

    def test_rejects_missing_or_duplicate_target_mapping(self):
        original = (self.component / "cJSON/cJSON.c").as_posix()
        for sources in ([], [original, original]):
            with self.subTest(count=len(sources)):
                result, _ = self.configure(sources)
                self.assertNotEqual(result.returncode, 0)
                self.assertIn("Expected exactly one managed cJSON.c", result.stderr)

    def test_rejects_source_or_vendored_drift_at_configure(self):
        original = (self.component / "cJSON/cJSON.c").as_posix()
        for path, message in ((self.component / "cJSON/cJSON.c", "Unreviewed cJSON"),
                              (self.vendored, "Vendored cJSON copy differs")):
            with self.subTest(path=path.name, message=message):
                content = path.read_bytes()
                path.write_bytes(content + b"\n/* changed */\n")
                result, sources = self.configure([original])
                self.assertNotEqual(result.returncode, 0)
                self.assertIn(message, result.stderr)
                self.assertIsNone(sources)
                path.write_bytes(content)


if __name__ == "__main__":
    unittest.main()
