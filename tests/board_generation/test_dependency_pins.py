"""Unit tests for tools/check_dependency_pins.py and tools/rodak_paths.py manifest resolution."""

from __future__ import annotations

import re
import shutil
import sys
import tempfile
import unittest
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[2]
if str(REPO_ROOT / "tools") not in sys.path:
    sys.path.insert(0, str(REPO_ROOT / "tools"))

import check_dependency_pins  # noqa: E402
import rodak_paths  # noqa: E402

HAL_MANIFEST = "components/rodakos_hal_boards/idf_component.yml"
UI_MANIFEST = "rodakos_modules/rodakos_ui/idf_component.yml"
GT911 = "espressif/esp_lcd_touch_gt911"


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

    def test_hal_manifest_is_enumerated_and_owns_the_reviewed_gt911_pin(self):
        manifests = [path.relative_to(REPO_ROOT).as_posix()
                     for path in rodak_paths.iter_rodakos_manifests(REPO_ROOT)]
        self.assertIn(HAL_MANIFEST, manifests)
        self.assertEqual(len(manifests), len(set(manifests)))
        resolved = check_dependency_pins.check_dependency_pins(REPO_ROOT, check_lock=True)
        self.assertEqual(resolved[GT911], (REPO_ROOT / HAL_MANIFEST, "1.2.0~3"))
        self.assertEqual(rodak_paths.resolve_manifest_for_dependency(GT911, REPO_ROOT), REPO_ROOT / HAL_MANIFEST)
        self.assertEqual(check_dependency_pins.parse_lock_versions(REPO_ROOT / "dependencies.lock")[GT911],
                         check_dependency_pins.REVIEWED_HAL_PINS[GT911][1])
        for owned in check_dependency_pins.HAL_OWNED_DIRECT_DEPENDENCIES:
            self.assertNotIn(owned, resolved)
            self.assertNotIn(check_dependency_pins.canonical_registry_name(owned), resolved)

    def test_canonical_registry_names(self):
        self.assertEqual(check_dependency_pins.canonical_registry_name("esp_lvgl_port", "2.8.0~1"),
                         "espressif/esp_lvgl_port")
        self.assertEqual(check_dependency_pins.canonical_registry_name("lvgl/lvgl", "9.3.0"), "lvgl/lvgl")
        self.assertEqual(check_dependency_pins.canonical_registry_name(
            "esp_io_expander_pca9557", "override:boards/x"), "esp_io_expander_pca9557")
        # idf-component-manager 3.0.3 WebServiceSource.normalized_name lowercases Registry names.
        for spelled in ("ESP_LCD_TOUCH_GT911", "Esp_Lcd_Touch_GT911", "Espressif/ESP_LCD_TOUCH_GT911",
                        "espressif/Esp_Lcd_Touch_Gt911", "ESPRESSIF/esp_lcd_touch_gt911"):
            with self.subTest(spelled=spelled):
                self.assertEqual(check_dependency_pins.canonical_registry_name(spelled, "1.2.0~3"), GT911)
        self.assertEqual(check_dependency_pins.canonical_registry_name("LVGL/LVGL", "9.3.0"), "lvgl/lvgl")
        # A local override keeps its own spelling and case, and idf stays the IDF source.
        self.assertEqual(check_dependency_pins.canonical_registry_name("My_Local", "override:components/x"),
                         "My_Local")
        self.assertEqual(check_dependency_pins.canonical_registry_name("idf", "6.0.2"), "idf")


class RepositoryManifestMutationTests(unittest.TestCase):
    """Each mutation applies to a copy of the real manifests and lock, which pass unmodified."""

    def setUp(self):
        tmp = tempfile.TemporaryDirectory(prefix="rodak-pins-")
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        for manifest in rodak_paths.iter_rodakos_manifests(REPO_ROOT):
            target = self.root / manifest.relative_to(REPO_ROOT)
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(manifest, target)
        shutil.copyfile(REPO_ROOT / "dependencies.lock", self.root / "dependencies.lock")

    def text(self, rel):
        return (self.root / rel).read_bytes().decode("utf-8").replace("\r\n", "\n")

    def write(self, rel, text):
        (self.root / rel).write_text(text, encoding="utf-8")

    def replace(self, rel, old, new):
        text = self.text(rel)
        self.assertEqual(text.count(old), 1, f"{rel} lost its mutation anchor {old!r}")
        self.write(rel, text.replace(old, new))

    def append_dependency(self, rel, block):
        self.replace(rel, "dependencies:\n", "dependencies:\n" + block)

    def assert_rejected(self, pattern, check_lock=True):
        with self.assertRaisesRegex(ValueError, pattern):
            check_dependency_pins.check_dependency_pins(self.root, check_lock=check_lock)

    def test_unmodified_copy_passes(self):
        resolved = check_dependency_pins.check_dependency_pins(self.root, check_lock=True)
        self.assertEqual(resolved[GT911][1], "1.2.0~3")

    def test_restored_ui_gt911_pin_is_a_duplicate(self):
        self.append_dependency(UI_MANIFEST, '  espressif/esp_lcd_touch_gt911:\n    version: "1.2.0~3"\n'
                                            '    rules:\n      - if: "target == esp32s3"\n')
        self.assert_rejected(r"(?s)Duplicate managed dependency pins.*espressif/esp_lcd_touch_gt911: pinned in 2")

    def test_short_and_namespaced_spellings_are_one_dependency(self):
        # Raw-name grouping saw two single-owner pins here; the component manager sees one package.
        self.append_dependency(UI_MANIFEST, '  esp_lcd_touch_gt911:\n    version: "1.2.0~3"\n')
        self.assert_rejected(r"(?s)Duplicate.*espressif/esp_lcd_touch_gt911.*esp_lcd_touch_gt911: 1\.2\.0~3",
                             check_lock=False)

    def test_short_spelling_duplicate_of_a_module_pin_is_rejected(self):
        self.append_dependency("components/rodakos_core/idf_component.yml",
                               '  espressif/esp_lvgl_port: "2.8.0~1"\n')
        self.assert_rejected(r"(?s)Duplicate.*espressif/esp_lvgl_port: pinned in 2", check_lock=False)

    def test_case_variant_spellings_are_one_registry_dependency(self):
        # Each spelling names the HAL's GT911 to the component manager, so it is a second pin.
        for spelled in ("ESP_LCD_TOUCH_GT911", "Espressif/ESP_LCD_TOUCH_GT911", "espressif/Esp_Lcd_Touch_GT911",
                        "ESPRESSIF/esp_lcd_touch_gt911"):
            for check_lock in (False, True):
                with self.subTest(spelled=spelled, check_lock=check_lock):
                    self.setUp()
                    self.append_dependency(UI_MANIFEST, f'  {spelled}:\n    version: "1.2.0~3"\n')
                    self.assert_rejected(
                        rf"(?s)Duplicate managed dependency pins.*espressif/esp_lcd_touch_gt911: pinned in 2 "
                        rf"manifests.*{re.escape(spelled)}: 1\.2\.0~3", check_lock=check_lock)

    def test_case_variant_duplicates_of_a_module_pin_are_rejected(self):
        self.append_dependency("components/rodakos_core/idf_component.yml", '  LVGL/LVGL: "9.3.0"\n')
        self.assert_rejected(r"(?s)Duplicate.*lvgl/lvgl: pinned in 2.*LVGL/LVGL: 9\.3\.0", check_lock=False)

    def test_case_variant_board_manager_edges_stay_excluded(self):
        self.append_dependency(HAL_MANIFEST, '  ESPRESSIF/ESP_LCD_TOUCH: "^1.2.0"\n')
        self.assert_rejected(r"Board Manager owned dependencies pinned in a RodakOS manifest: "
                             r"espressif/esp_lcd_touch$", check_lock=False)

    def test_local_override_case_is_preserved(self):
        # A local override is not a Registry package; its spelling is its identity.
        self.append_dependency("components/rodakos_core/idf_component.yml",
                               '  Rodak_Local_Probe:\n    override_path: ../rodak_local_probe\n')
        resolved = check_dependency_pins.check_dependency_pins(self.root, check_lock=False)
        self.assertEqual(resolved["Rodak_Local_Probe"][1], "override:../rodak_local_probe")
        self.assert_rejected(r"Unlocked dependencies added .*Rodak_Local_Probe")

    def test_gt911_version_must_be_the_reviewed_exact_pin(self):
        self.replace(HAL_MANIFEST, '    version: "1.2.0~3"\n', '    version: "^1.2.0"\n')
        self.assert_rejected(r"Reviewed board dependency 'espressif/esp_lcd_touch_gt911' in "
                             r"components/rodakos_hal_boards/idf_component.yml has '\^1\.2\.0'")

    def test_gt911_must_be_pinned_by_the_board_layer(self):
        hal = self.text(HAL_MANIFEST)
        start = hal.index("  espressif/esp_lcd_touch_gt911:\n")
        end = hal.index("issues:")
        self.write(HAL_MANIFEST, hal[:start] + hal[end:])
        self.assert_rejected(r"'espressif/esp_lcd_touch_gt911' is not pinned in components/rodakos_hal_boards")
        self.append_dependency(UI_MANIFEST, '  espressif/esp_lcd_touch_gt911:\n    version: "1.2.0~3"\n')
        self.assert_rejected(r"'espressif/esp_lcd_touch_gt911' is pinned in rodakos_modules/rodakos_ui/"
                             r"idf_component.yml, expected components/rodakos_hal_boards")

    def test_locked_gt911_version_must_agree(self):
        lock = self.text("dependencies.lock")
        block = lock.index("  espressif/esp_lcd_touch_gt911:\n")
        old = "    version: 1.2.0~3\n"
        position = lock.index(old, block)
        self.write("dependencies.lock", lock[:position] + "    version: 1.2.0~2\n" + lock[position + len(old):])
        check_dependency_pins.check_dependency_pins(self.root, check_lock=False)
        self.assert_rejected(r"'espressif/esp_lcd_touch_gt911' is locked at '1\.2\.0~2', expected '1\.2\.0~3'")

    def test_board_manager_owned_edges_cannot_return_to_a_rodakos_manifest(self):
        for block in ('  esp_io_expander_pca9557:\n'
                      '    override_path: boards/rymcu/rymcu_bigsmart/components/esp_io_expander_pca9557\n'
                      '    rules:\n      - if: "target == esp32s3"\n',
                      '  esp_lcd_touch: "^1.2.0"\n'):
            with self.subTest(block=block.split(":")[0].strip()):
                self.setUp()
                self.append_dependency(HAL_MANIFEST, block)
                self.assert_rejected(r"Board Manager owned dependencies pinned in a RodakOS manifest: "
                                     r"(esp_io_expander_pca9557|espressif/esp_lcd_touch)$", check_lock=False)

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
