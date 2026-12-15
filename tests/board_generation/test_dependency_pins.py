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

    def test_override_path_keeps_local_identity_in_either_property_order(self):
        for label, body in (("version_first", '    version: "1.2.0~3"\n    override_path: ../Local_GT911\n'),
                            ("override_first", '    override_path: ../Local_GT911\n    version: "1.2.0~3"\n')):
            with self.subTest(order=label):
                self.write("probe.yml", f"dependencies:\n  Local_GT911:\n{body}")
                self.assertEqual(rodak_paths.parse_manifest_dependencies(self.root / "probe.yml"),
                                 {"Local_GT911": "override:../Local_GT911"})
        self.write("probe.yml", 'dependencies:\n  lvgl/lvgl:\n    version: "9.3.0"\n'
                                '    rules:\n      - if: "target == esp32s3"\n')
        self.assertEqual(rodak_paths.parse_manifest_dependencies(self.root / "probe.yml"), {"lvgl/lvgl": "9.3.0"})

    def test_local_gt911_with_a_version_cannot_satisfy_the_reviewed_pin(self):
        pin = '    version: "1.2.0~3"\n'
        for label, body in (("override_first", "    override_path: local/gt911\n" + pin),
                            ("version_first", pin + "    override_path: local/gt911\n")):
            for check_lock in (False, True):
                with self.subTest(order=label, check_lock=check_lock):
                    self.setUp()
                    self.replace(HAL_MANIFEST, pin, body)
                    self.assert_rejected(r"Reviewed board dependency 'espressif/esp_lcd_touch_gt911' is a local "
                                         r"override 'espressif/esp_lcd_touch_gt911' in components/rodakos_hal_boards",
                                         check_lock=check_lock)

    def test_local_override_with_a_version_keeps_its_spelling_and_path(self):
        for label, body in (("override_first", '    override_path: ../rodak_local_probe\n    version: "1.0.0"\n'),
                            ("version_first", '    version: "1.0.0"\n    override_path: ../rodak_local_probe\n')):
            with self.subTest(order=label):
                self.setUp()
                self.append_dependency("components/rodakos_core/idf_component.yml", f"  Rodak_Local_Probe:\n{body}")
                resolved = check_dependency_pins.check_dependency_pins(self.root, check_lock=False)
                self.assertEqual(resolved["Rodak_Local_Probe"][1], "override:../rodak_local_probe")
                self.assert_rejected(r"Unlocked dependencies added .*Rodak_Local_Probe")

    def test_local_override_of_a_registry_pin_is_a_duplicate_in_either_manifest_order(self):
        # The UI manifest pins Registry esp_lvgl_port; rodakos_core is read before it, rodakos_voice after.
        for owner in ("components/rodakos_core/idf_component.yml", "rodakos_modules/rodakos_voice/idf_component.yml"):
            for spelled in ("esp_lvgl_port", "espressif/esp_lvgl_port", "ESP_LVGL_PORT", "Espressif/Esp_Lvgl_Port"):
                for check_lock in (False, True):
                    with self.subTest(owner=owner, spelled=spelled, check_lock=check_lock):
                        self.setUp()
                        self.append_dependency(owner, f"  {spelled}:\n    override_path: local/esp_lvgl_port\n")
                        self.assert_rejected(
                            rf"(?s)Duplicate managed dependency pins.*espressif/esp_lvgl_port: pinned in 2 manifests"
                            rf".*{re.escape(spelled)}: override:local/esp_lvgl_port", check_lock=check_lock)

    def test_local_gt911_beside_the_registry_pin_is_a_duplicate(self):
        self.append_dependency(UI_MANIFEST, '  esp_lcd_touch_gt911:\n    override_path: local/gt911\n'
                                            '    version: "1.2.0~3"\n')
        self.assert_rejected(r"(?s)Duplicate.*espressif/esp_lcd_touch_gt911: pinned in 2", check_lock=False)

    def test_other_namespaces_and_unrelated_local_sources_are_not_conflated(self):
        core = "components/rodakos_core/idf_component.yml"
        self.append_dependency(core, "  acme/esp_lvgl_port:\n    override_path: local/acme_port\n"
                                     "  rodak_local_a:\n    override_path: local/a\n")
        self.append_dependency("rodakos_modules/rodakos_voice/idf_component.yml",
                               "  rodak_local_b:\n    override_path: local/b\n")
        resolved = check_dependency_pins.check_dependency_pins(self.root, check_lock=False)
        self.assertEqual(resolved["acme/esp_lvgl_port"][1], "override:local/acme_port")
        self.assertEqual(resolved["esp_lvgl_port"], (self.root / UI_MANIFEST, "2.8.0~1"))
        self.assertEqual({resolved["rodak_local_a"][1], resolved["rodak_local_b"][1]},
                         {"override:local/a", "override:local/b"})

    def test_registry_pca9557_spellings_are_board_only(self):
        core = "components/rodakos_core/idf_component.yml"
        for spelled in ("esp_io_expander_pca9557", "espressif/esp_io_expander_pca9557",
                        "espressif__esp_io_expander_pca9557", "Espressif/ESP_IO_EXPANDER_PCA9557"):
            for check_lock in (False, True):
                with self.subTest(spelled=spelled, check_lock=check_lock):
                    self.setUp()
                    self.append_dependency(core, f'  {spelled}: "0.1.0"\n')
                    self.assert_rejected(r"Board Manager owned dependencies pinned in a RodakOS manifest: "
                                         r"espressif/(espressif__)?esp_io_expander_pca9557$", check_lock=check_lock)

    def test_unrelated_io_expander_names_are_not_board_only(self):
        core = "components/rodakos_core/idf_component.yml"
        for spelled in ("espressif/esp_io_expander_pca9554", "esp_io_expander_pca9557x", "acme/esp_io_expander_pca9557"):
            with self.subTest(spelled=spelled):
                self.setUp()
                self.append_dependency(core, f'  {spelled}: "1.0.0"\n')
                resolved = check_dependency_pins.check_dependency_pins(self.root, check_lock=False)
                self.assertEqual(resolved[spelled][1], "1.0.0")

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


class ManifestSourceParsingTests(unittest.TestCase):
    """Source identity per Source.from_dependency (idf-component-manager 3.0.3 sources/__init__.py:46-51)."""

    def setUp(self):
        tmp = tempfile.TemporaryDirectory(prefix="rodak-parse-")
        self.addCleanup(tmp.cleanup)
        self.path = Path(tmp.name) / "idf_component.yml"

    def parse(self, text):
        self.path.write_text(text, encoding="utf-8")
        return rodak_paths.parse_manifest_dependencies(self.path)

    def assert_parse_rejected(self, text, pattern):
        self.path.write_text(text, encoding="utf-8")
        with self.assertRaisesRegex(ValueError, pattern):
            rodak_paths.parse_manifest_dependencies(self.path)

    def test_non_registry_sources_keep_their_identity_beside_a_version(self):
        pin = '    version: "1.2.0~3"\n'
        sources = (
            ("override_path", "    override_path: ../Local_GT911\n", "override:../Local_GT911"),
            ("path", "    path: ../Local_GT911\n", "path:../Local_GT911"),
            ("git", "    git: https://example.invalid/gt911.git\n", "git:https://example.invalid/gt911.git"),
            ("git_subpath", "    git: https://example.invalid/mono.git\n    path: components/gt911\n",
             "git:https://example.invalid/mono.git#path=components/gt911"),
            ("subpath_git", "    path: components/gt911\n    git: https://example.invalid/mono.git\n",
             "git:https://example.invalid/mono.git#path=components/gt911"),
        )
        for label, source, expected in sources:
            for order, body in (("version_first", pin + source), ("source_first", source + pin),
                                ("no_version", source)):
                with self.subTest(source=label, order=order):
                    self.assertEqual(self.parse(f"dependencies:\n  espressif/esp_lcd_touch_gt911:\n{body}"),
                                     {GT911: expected})

    def test_accepted_forms_parse_exactly(self):
        text = ("# leading comment\n"
                "version: 0.1.0\n"
                "description: a: b\n"
                "dependencies:   # trailing\n"
                "    # indented comment\n"
                '    "espressif/led_strip": "3.0.3"  # pinned\n'
                "    'espressif/button':   4.2.0\n"
                "    espressif/mdns :   '1.14.0'\n"
                "    lvgl/lvgl:\n"
                '        version: "9.3.0"   # reviewed\n'
                "        rules:\n"
                '          - if: "target == esp32s3"\n'
                "        public: true\n"
                "    Local_Probe:\n"
                "        override_path: \"../Local Probe\"\n"
                "    'quoted''name':\n"
                "        version: '>=1.0'\n"
                "    idf:\n"
                '        version: ">=5.3"\n'
                "issues: https://example.invalid\n")
        self.assertEqual(self.parse(text), {
            "espressif/led_strip": "3.0.3", "espressif/button": "4.2.0", "espressif/mdns": "1.14.0",
            "lvgl/lvgl": "9.3.0", "Local_Probe": "override:../Local Probe", "quoted'name": ">=1.0",
            "idf": ">=5.3"})
        self.assertEqual(self.parse("version: 1.0.0\n"), {})
        self.assertEqual(self.parse("dependencies: {}\n"), {})

    def test_repeated_raw_dependency_names_are_rejected(self):
        for first, second in (("espressif/mqtt", "espressif/mqtt"), ("espressif/mqtt", '"espressif/mqtt"'),
                              ("'espressif/mqtt'", '"espressif/mqtt"'), ("idf", "'idf'")):
            for second_body in (' "1.0.0"\n', '\n    override_path: local/mqtt\n',
                                '\n    git: https://example.invalid/mqtt.git\n'):
                with self.subTest(first=first, second=second, second_body=second_body.strip()):
                    self.assert_parse_rejected(f'dependencies:\n  {first}: "1.0.0"\n  {second}:{second_body}',
                                               r"Duplicate dependency '(espressif/mqtt|idf)'")
        self.assert_parse_rejected('dependencies:\n  a: "1"\ndependencies:\n  b: "1"\n',
                                   "Duplicate top-level 'dependencies'")
        self.assert_parse_rejected('dependencies:\n  a:\n    version: "1"\n    version: "2"\n',
                                   "Duplicate field 'version'")
        # Distinct names, including names only differing in case, are separate raw keys.
        self.assertEqual(self.parse('dependencies:\n  ns/a: "1"\n  NS/A: "2"\n'), {"ns/a": "1", "NS/A": "2"})

    def test_unsupported_or_ambiguous_declarations_fail_closed(self):
        cases = (
            ('dependencies:\n  a: {version: "1.0.0", override_path: x}\n', "Unsupported YAML value"),
            ('dependencies:\n  a: &pin "1.0.0"\n', "Unsupported YAML value"),
            ("dependencies:\n  a: *pin\n", "Unsupported YAML value"),
            ("dependencies:\n  a: >=1.0\n", "Unsupported YAML value"),
            ("dependencies:\n  a: |\n    1.0.0\n", "Unsupported YAML value"),
            ('dependencies:\n  a: "1.0.0" extra\n', "Unexpected text after quoted scalar"),
            ('dependencies:\n  a: "1.0\\u0030"\n', "Unsupported double-quoted scalar"),
            ("dependencies:\n  a: 'unterminated\n", "Unterminated single-quoted scalar"),
            ('dependencies: {a: "1.0.0"}\n', "Unsupported YAML value"),
            ("dependencies: a\n", "Unsupported inline dependencies value"),
            ('dependencies:\n  - a: "1.0.0"\n', "Unsupported dependency entry"),
            ('dependencies:\n  <<: *base\n', "merge key"),
            ('dependencies:\n\ta: "1.0.0"\n', "Tab indentation"),
            ('dependencies:\n    a: "1.0.0"\n  b: "1.0.0"\n', "Inconsistent dependency indentation"),
            ('dependencies:\n  a: "1.0.0"\n    version: "2.0.0"\n', "mixes a scalar pin"),
            ('dependencies:\n  a:\n      version: "1.0.0"\n    path: x\n', "Inconsistent dependency field"),
            ('dependencies:\n  a:\n    version: "1.0.0"\n      path: x\n', "Unexpected nested line"),
            ('dependencies:\n  a:\n    versoin: "1.0.0"\n', "Unknown field 'versoin'"),
            ('dependencies:\n  a:\n    rules:\n      - if: "target == esp32"\n        version: "2.0.0"\n',
             "Unsupported conditional version"),
            ("dependencies:\n  a:\n    path: x\n    override_path: y\n", "both path and override_path"),
            ("dependencies:\n  a:\n    git: https://example.invalid/a.git\n    override_path: y\n",
             "both git and override_path"),
            ('dependencies:\n  a:\n    version: "1.0.0"\n    path: ""\n', "empty 'path' source"),
            ("dependencies:\n  a:\n    git: ~\n", "empty 'git' source"),
            ('dependencies:\n  a: "override:../a"\n', "names a non-Registry source"),
            ('dependencies:\n  a:\n    version: "path:../a"\n', "names a non-Registry source"),
            ("dependencies:\n  a: git:https://example.invalid/a.git\n", "names a non-Registry source"),
        )
        for text, pattern in cases:
            with self.subTest(text=text):
                self.assert_parse_rejected(text, pattern)

    def test_idf_stays_the_idf_source(self):
        self.assertEqual(self.parse('dependencies:\n  idf:\n    version: "6.0.2"\n'), {"idf": "6.0.2"})
        self.assertEqual(self.parse('dependencies:\n  idf: ">=5.3"\n'), {"idf": ">=5.3"})


class SourceSubstitutionTests(unittest.TestCase):
    """Local and git declarations that would stand in for Registry pins, on copies of the real manifests."""

    # Shares the copy-and-mutate fixture without inheriting, so the earlier mutation tests run once.
    setUp = RepositoryManifestMutationTests.setUp
    text = RepositoryManifestMutationTests.text
    write = RepositoryManifestMutationTests.write
    replace = RepositoryManifestMutationTests.replace
    append_dependency = RepositoryManifestMutationTests.append_dependency
    assert_rejected = RepositoryManifestMutationTests.assert_rejected

    CORE = "components/rodakos_core/idf_component.yml"
    VOICE = "rodakos_modules/rodakos_voice/idf_component.yml"

    def test_gt911_path_and_git_impostors_cannot_satisfy_the_reviewed_pin(self):
        pin = '    version: "1.2.0~3"\n'
        impostors = (
            ("path", "    path: local/gt911\n", "local path source"),
            ("override_path", "    override_path: local/gt911\n", "local override"),
            ("git", "    git: https://example.invalid/gt911.git\n", "git source"),
            ("git_subpath", "    git: https://example.invalid/mono.git\n    path: gt911\n", "git source"),
        )
        for label, source, kind in impostors:
            for order, body in (("version_first", pin + source), ("source_first", source + pin),
                                ("no_version", source)):
                for check_lock in (False, True):
                    with self.subTest(source=label, order=order, check_lock=check_lock):
                        self.setUp()
                        self.replace(HAL_MANIFEST, pin, body)
                        self.assert_rejected(rf"Reviewed board dependency 'espressif/esp_lcd_touch_gt911' is a "
                                             rf"{kind} 'espressif/esp_lcd_touch_gt911' in "
                                             rf"components/rodakos_hal_boards/idf_component.yml, expected the "
                                             rf"Registry pin", check_lock=check_lock)

    def test_path_and_git_gt911_beside_the_registry_pin_are_duplicates(self):
        for spelled in ("esp_lcd_touch_gt911", "espressif/esp_lcd_touch_gt911", "ESPRESSIF/Esp_Lcd_Touch_GT911"):
            for source in ("    path: local/gt911\n", "    git: https://example.invalid/gt911.git\n"):
                for check_lock in (False, True):
                    with self.subTest(spelled=spelled, source=source.strip(), check_lock=check_lock):
                        self.setUp()
                        self.append_dependency(UI_MANIFEST, f'  {spelled}:\n{source}    version: "1.2.0~3"\n')
                        self.assert_rejected(rf"(?s)Duplicate managed dependency pins.*espressif/esp_lcd_touch_gt911:"
                                             rf" pinned in 2 manifests.*{re.escape(spelled)}: (path|git):",
                                             check_lock=check_lock)

    def test_bare_local_short_name_replaces_a_namespaced_registry_pin(self):
        # The UI manifest pins Registry lvgl/lvgl; rodakos_core is read before it, rodakos_voice after.
        for owner in (self.CORE, self.VOICE):
            for spelled in ("lvgl", "LVGL", "Lvgl", "lvgl__lvgl", "LVGL__lvgl", "lvgl/lvgl", "LVGL/LVGL"):
                for source in ("    override_path: local/lvgl\n", '    path: local/lvgl\n    version: "9.3.0"\n',
                               '    version: "9.3.0"\n    override_path: local/lvgl\n'):
                    for check_lock in (False, True):
                        with self.subTest(owner=owner, spelled=spelled, source=source, check_lock=check_lock):
                            self.setUp()
                            self.append_dependency(owner, f"  {spelled}:\n{source}")
                            self.assert_rejected(
                                rf"(?s)^Duplicate managed dependency pins detected:\n  lvgl/lvgl: pinned in 2 "
                                rf"manifests.*\({re.escape(spelled)}: (override|path):local/lvgl\)",
                                check_lock=check_lock)

    def test_bare_local_short_name_conflicts_whichever_manifest_declares_the_registry_pin(self):
        # Moving the Registry pin to the later manifest and the local short name to the earlier one.
        self.replace(UI_MANIFEST, '  lvgl/lvgl:\n    version: "9.3.0"\n    rules:\n      - if: "target == esp32s3"\n',
                     "  lvgl:\n    override_path: local/lvgl\n")
        self.append_dependency(self.VOICE, '  lvgl/lvgl: "9.3.0"\n')
        for check_lock in (False, True):
            with self.subTest(check_lock=check_lock):
                self.assert_rejected(r"(?s)^Duplicate managed dependency pins detected:\n  lvgl/lvgl: pinned in 2 "
                                     r"manifests.*rodakos_ui/idf_component.yml \(lvgl: override:local/lvgl\)",
                                     check_lock=check_lock)

    def test_short_name_collision_in_one_manifest_is_a_conflict(self):
        for order in ("local_first", "registry_first"):
            for check_lock in (False, True):
                with self.subTest(order=order, check_lock=check_lock):
                    self.setUp()
                    local = "  Lvgl:\n    override_path: local/lvgl\n"
                    if order == "local_first":
                        self.append_dependency(UI_MANIFEST, local)
                    else:
                        self.replace(UI_MANIFEST, "  idf:\n", local + "  idf:\n")
                    self.assert_rejected(r"(?s)^Duplicate managed dependency pins detected:\n  lvgl/lvgl: pinned in 2",
                                         check_lock=check_lock)

    def test_distinct_qualified_namespaces_are_not_conflated(self):
        self.append_dependency(self.CORE, '  ns1/foo: "1.0.0"\n  ns3/bar:\n    override_path: local/Ns3_Bar\n')
        self.append_dependency(self.VOICE, '  ns2/foo:\n    version: "1.0.0"\n'
                                           '  ns1/bar: "2.0.0"\n'
                                           '  lvgl_extra:\n    override_path: local/lvgl_extra\n')
        resolved = check_dependency_pins.check_dependency_pins(self.root, check_lock=False)
        self.assertEqual(resolved["ns1/foo"], (self.root / self.CORE, "1.0.0"))
        self.assertEqual(resolved["ns2/foo"], (self.root / self.VOICE, "1.0.0"))
        self.assertEqual(resolved["ns1/bar"], (self.root / self.VOICE, "2.0.0"))
        self.assertEqual(resolved["ns3/bar"], (self.root / self.CORE, "override:local/Ns3_Bar"))
        self.assertEqual(resolved["lvgl_extra"][1], "override:local/lvgl_extra")
        self.assertEqual(resolved["lvgl/lvgl"], (self.root / UI_MANIFEST, "9.3.0"))
        self.assert_rejected(r"^Unlocked dependencies added to RodakOS manifests without lock update: "
                             r"lvgl_extra, ns1/bar, ns1/foo, ns2/foo, ns3/bar$")

    def test_bare_local_name_collides_with_a_qualified_registry_short_name(self):
        self.append_dependency(self.CORE, '  ns1/foo: "1.0.0"\n')
        self.append_dependency(self.VOICE, "  FOO:\n    override_path: local/foo\n")
        for check_lock in (False, True):
            with self.subTest(check_lock=check_lock):
                self.assert_rejected(r"(?s)^Duplicate managed dependency pins detected:\n  ns1/foo: pinned in 2.*"
                                     r"\(FOO: override:local/foo\)", check_lock=check_lock)

    def test_local_path_spelling_is_preserved(self):
        self.append_dependency(self.CORE, '  Rodak_Local_Probe:\n    path: "../Rodak Local/Probe_X"\n'
                                          '    version: "1.0.0"\n')
        resolved = check_dependency_pins.check_dependency_pins(self.root, check_lock=False)
        self.assertEqual(resolved["Rodak_Local_Probe"], (self.root / self.CORE, "path:../Rodak Local/Probe_X"))
        self.assertEqual(check_dependency_pins.canonical_registry_name("Rodak_Local_Probe", "path:x"),
                         "Rodak_Local_Probe")
        self.assertEqual(check_dependency_pins.canonical_registry_name("Rodak_Git", "git:https://x"), "Rodak_Git")
        self.assert_rejected(r"^Unlocked dependencies added to RodakOS manifests without lock update: "
                             r"Rodak_Local_Probe$")

    def test_duplicate_raw_key_in_a_real_manifest_copy_is_rejected(self):
        for second in ('  "lvgl/lvgl": "9.3.0"\n', "  'lvgl/lvgl':\n    path: local/lvgl\n"):
            for check_lock in (False, True):
                with self.subTest(second=second, check_lock=check_lock):
                    self.setUp()
                    self.replace(UI_MANIFEST, "  idf:\n", second + "  idf:\n")
                    self.assert_rejected(r"Duplicate dependency 'lvgl/lvgl' in .*rodakos_ui", check_lock=check_lock)


if __name__ == "__main__":
    unittest.main()
