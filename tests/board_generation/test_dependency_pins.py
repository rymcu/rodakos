"""Unit tests for tools/check_dependency_pins.py and tools/rodak_paths.py manifest resolution."""

from __future__ import annotations

import sys
import tempfile
import unittest
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[2]
if str(REPO_ROOT / "tools") not in sys.path:
    sys.path.insert(0, str(REPO_ROOT / "tools"))

import check_dependency_pins  # noqa: E402
import rodak_paths  # noqa: E402


class DependencyPinChecksTests(unittest.TestCase):
    def test_repository_manifests_have_unique_complete_pins(self):
        resolved = check_dependency_pins.check_dependency_pins(REPO_ROOT, check_lock=True)
        self.assertGreaterEqual(len(resolved), 22)
        for dep_name, expected_ver in check_dependency_pins.REVIEWED_OVERLAY_PINS.items():
            self.assertIn(dep_name, resolved)
            manifest, actual_ver = resolved[dep_name]
            self.assertEqual(actual_ver, expected_ver)
            self.assertEqual(
                rodak_paths.resolve_manifest_for_dependency(dep_name, REPO_ROOT).resolve(),
                manifest.resolve(),
            )

    def test_duplicate_dependency_across_manifests_is_rejected(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "components" / "rodakos_cloud").mkdir(parents=True)
            (root / "rodakos_modules" / "rodakos_voice").mkdir(parents=True)
            (root / "components" / "rodakos_cloud" / "idf_component.yml").write_text(
                'dependencies:\n  espressif/mqtt: "1.0.0"\n  idf:\n    version: "6.0.2"\n',
                encoding="utf-8",
            )
            (root / "rodakos_modules" / "rodakos_voice" / "idf_component.yml").write_text(
                'dependencies:\n  espressif/mqtt:\n    version: "1.0.0"\n',
                encoding="utf-8",
            )
            with self.assertRaisesRegex(ValueError, r"(?s)Duplicate managed dependency pins.*espressif/mqtt"):
                check_dependency_pins.check_dependency_pins(root, check_lock=False)

    def test_empty_dependency_version_is_rejected(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "components" / "rodakos_core").mkdir(parents=True)
            (root / "components" / "rodakos_core" / "idf_component.yml").write_text(
                "dependencies:\n  espressif/led_strip:\n",
                encoding="utf-8",
            )
            with self.assertRaisesRegex(ValueError, "missing an explicit version pin"):
                check_dependency_pins.check_dependency_pins(root, check_lock=False)

    def test_split_manifests_resolve_each_dependency_uniquely(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "components" / "rodakos_core").mkdir(parents=True)
            (root / "components" / "rodakos_cloud").mkdir(parents=True)
            (root / "rodakos_modules" / "rodakos_ui").mkdir(parents=True)
            (root / "components" / "rodakos_core" / "idf_component.yml").write_text(
                'dependencies:\n  espressif/led_strip: "3.0.3"\n',
                encoding="utf-8",
            )
            (root / "components" / "rodakos_cloud" / "idf_component.yml").write_text(
                'dependencies:\n  espressif/mqtt: "1.0.0"\n',
                encoding="utf-8",
            )
            (root / "rodakos_modules" / "rodakos_ui" / "idf_component.yml").write_text(
                'dependencies:\n  lvgl/lvgl:\n    version: "9.3.0"\n    rules:\n      - if: "target == esp32s3"\n',
                encoding="utf-8",
            )
            resolved = check_dependency_pins.check_dependency_pins(root, check_lock=False)
            self.assertEqual(set(resolved.keys()), {"espressif/led_strip", "espressif/mqtt", "lvgl/lvgl"})
            self.assertEqual(
                rodak_paths.resolve_manifest_for_dependency("lvgl/lvgl", root),
                root / "rodakos_modules" / "rodakos_ui" / "idf_component.yml",
            )


if __name__ == "__main__":
    unittest.main()
