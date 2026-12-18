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
                'description: "a: b # c, [d] {e} &f *g"\n'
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
        # A plain metadata value with ': ' is invalid YAML, and an empty flow mapping is outside the subset.
        self.assert_parse_rejected("description: a: b\n", "Unsupported YAML value")
        self.assert_parse_rejected("dependencies: {}\n", "Unsupported YAML value")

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


class StrictManifestSubsetTests(unittest.TestCase):
    """The whole manifest must fit the block-YAML subset; nothing outside it is skipped or partly read."""

    setUp = ManifestSourceParsingTests.setUp
    parse = ManifestSourceParsingTests.parse
    assert_parse_rejected = ManifestSourceParsingTests.assert_parse_rejected

    def test_real_manifest_shapes_parse_exactly(self):
        text = ("description: RodakOS HAL boards component that provides\n"
                "  board-specific device configurations.\n"
                "version: \"1.5.6\"\n"
                "url: \"https://example.invalid/tree/main/esp_peer\"\n"
                "issues: https://example.invalid/issues#tracker\n"
                "license: MIT\n"
                "tags:\n   - \"WebRTC\"\n   - P2P\n"
                "maintainers:\n  - Rodak <dev@example.invalid>\n"
                "targets:\n  - esp32s3\n"
                "files:\n  exclude:\n    - \"test/**\"\n    - docs\n"
                "dependencies:\n"
                "  espressif/esp_lcd_touch_gt911:\n"
                "    version: \"1.2.0~3\"\n"
                "    matches:\n"
                "      - if: \"$CONFIG{ESP_BOARD_DEV_LCD_TOUCH_SUPPORT} == True\"\n"
                "  esp_lvgl_port:\n"
                "    version: \"2.8.0~1\"\n"
                "    public: true\n"
                "    require: private\n"
                "    rules:\n"
                "      - if: \"target in [esp32s3, esp32p4]\"\n"
                "      - if: \"idf_version >=5.3\"  # comment\n"
                "  idf: \">=5.3\"\n")
        self.path.write_text(text, encoding="utf-8")
        loaded = rodak_paths.load_manifest(self.path)
        self.assertEqual(loaded["description"],
                         "RodakOS HAL boards component that provides board-specific device configurations.")
        self.assertEqual(loaded["tags"], ["WebRTC", "P2P"])
        self.assertEqual(loaded["files"], {"exclude": ["test/**", "docs"]})
        self.assertEqual(loaded["issues"], "https://example.invalid/issues#tracker")
        self.assertEqual(loaded["dependencies"]["espressif/esp_lcd_touch_gt911"]["matches"],
                         [{"if": "$CONFIG{ESP_BOARD_DEV_LCD_TOUCH_SUPPORT} == True"}])
        self.assertEqual(self.parse(text), {"espressif/esp_lcd_touch_gt911": "1.2.0~3",
                                            "esp_lvgl_port": "2.8.0~1", "idf": ">=5.3"})
        self.path.write_bytes(b'\xef\xbb\xbfversion: 1.0.0\r\ndependencies:\r\n  a: "1"\r\n')
        self.assertEqual(rodak_paths.parse_manifest_dependencies(self.path), {"a": "1"})
        self.assertEqual(self.parse("dependencies:\n  # every pin moved elsewhere\nversion: 1.0.0\n"), {})
        # The plain spelling of the list condition above carries flow brackets outside any quotes, which the
        # strict subset rejects anywhere; only its quoted counterpart stays accepted.
        self.assert_parse_rejected(text.replace('"target in [esp32s3, esp32p4]"', "target in [esp32s3, esp32p4]"),
                                   r"Unsupported YAML value 'target in \[esp32s3, esp32p4\]'.*flow collection")

    def test_flow_collections_are_rejected_at_any_depth(self):
        cases = (
            "{dependencies: {lvgl: {path: vendor/lvgl}}}\n",
            "{}\n", "[]\n", "[dependencies]\n",
            "version: 1.0.0\ntargets: [esp32s3]\n",
            "files: {}\ndependencies:\n  a: \"1\"\n",
            "dependencies:\n  a: \"1\"\nfiles:\n  exclude: [docs]\n",
            "dependencies: []\n",
            "dependencies:\n  lvgl: {path: vendor/lvgl}\n",
            "dependencies:\n  a:\n    version: \"1\"\n    rules: []\n",
            "dependencies:\n  a:\n    version: \"1\"\n    rules: [{if: \"target == esp32\", version: \"2\"}]\n",
            "dependencies:\n  a:\n    version: \"1\"\n    matches:\n      - {if: \"target == esp32\", version: \"2\"}\n",
            "dependencies:\n  a:\n    version: \"1\"\n    rules:\n      - {if: \"target == esp32\"}\n",
            "dependencies:\n  a:\n    version: \"1\"\n    public: {}\n",
        )
        for text in cases:
            with self.subTest(text=text):
                self.assert_parse_rejected(text, r"Unsupported YAML (value|key|line)|not a block mapping")

    def test_conditional_versions_are_rejected_in_every_form(self):
        rule_items = (
            '      - if: "target == esp32"\n        version: "2.0.0"\n',
            '      - version: "2.0.0"\n        if: "target == esp32"\n',
            '      - if: "target == esp32"\n        "version": "2.0.0"\n',
            "      - 'version': \"2.0.0\"\n        if: \"target == esp32\"\n",
            '      - if: "target == esp32"\n      - version: "2.0.0"\n',
            '      -\n        if: "target == esp32"\n        version: "2.0.0"\n',
        )
        for field in ("rules", "matches"):
            for item in rule_items:
                for order in ("version_first", "rules_first"):
                    with self.subTest(field=field, item=item, order=order):
                        pin, cond = '    version: "1.0.0"\n', f"    {field}:\n{item}"
                        body = pin + cond if order == "version_first" else cond + pin
                        self.assert_parse_rejected(f"dependencies:\n  a:\n{body}", "Unsupported conditional version")
        for item in ('      - if: "x"\n        public: true\n', "      - x\n", "      -\n",
                     '      - if: "x"\n        if: "y"\n', "      - if: true\n"):
            with self.subTest(item=item):
                self.assert_parse_rejected(f'dependencies:\n  a:\n    version: "1"\n    rules:\n{item}',
                                           r"Unsupported 'rules' item|Duplicate key 'if'|non-string scalar")

    def test_anchors_aliases_merges_and_tags_are_rejected_anywhere(self):
        cases = (
            "targets: &t\n  - esp32s3\ndependencies:\n  a: \"1\"\n",
            "version: &v 1.0.0\n",
            "dependencies:\n  a: \"1\"\nother: *v\n",
            "<<: {dependencies: {lvgl: {path: x}}}\n",
            "base:\n  a: \"1\"\n<<:\n  dependencies: x\n",
            "dependencies:\n  <<:\n    lvgl:\n      path: x\n",
            "dependencies:\n  a:\n    <<:\n      path: x\n",
            "dependencies:\n  a:\n    version: \"1\"\n    rules:\n      - <<:\n          version: \"2\"\n",
            "dependencies:\n  a: !!str 1.0\n",
            "!!map\ndependencies:\n  a: \"1\"\n",
            "dependencies: !!map\n  a: \"1\"\n",
            "description: &d x\n",
            "dependencies:\n  &a lvgl:\n    path: x\n",
            "dependencies:\n  a: =\n",
        )
        for text in cases:
            with self.subTest(text=text):
                self.assert_parse_rejected(text, r"Unsupported YAML|merge")

    def test_duplicate_keys_are_rejected_at_every_level(self):
        cases = (
            ('version: 1.0.0\nversion: 2.0.0\n', "Duplicate key 'version' under the manifest root"),
            ('version: 1.0.0\n"version": 2.0.0\n', "Duplicate key 'version' under the manifest root"),
            ("files:\n  exclude: a\n  'exclude': b\n", "Duplicate key 'exclude' under files"),
            ('dependencies:\n  a: "1"\n"dependencies":\n  b: "1"\n', "Duplicate top-level 'dependencies'"),
            ('dependencies:\n  a:\n    path: x\n    "path": y\n', "Duplicate field 'path' for dependency 'a'"),
            ('dependencies:\n  a:\n    version: "1"\n    rules:\n      - if: "x"\n        \'if\': "y"\n',
             "Duplicate key 'if' under dependencies/a/rules/0"),
            ("true: a\nTrue: b\n", "Unsupported YAML key"),
            ("1: a\n01: b\n", "Unsupported YAML key"),
        )
        for text, pattern in cases:
            with self.subTest(text=text):
                self.assert_parse_rejected(text, pattern)

    def test_non_mapping_roots_and_document_forms_are_rejected(self):
        cases = (
            ("", "not a block mapping"), ("# only a comment\n", "not a block mapping"),
            ("- dependencies\n", "not a block mapping"), ('"dependencies"\n', "Unsupported YAML line"),
            ("plain text\n", "Unsupported YAML line"), (" dependencies:\n  a: \"1\"\n", "not a block mapping"),
            ("---\ndependencies:\n  a: \"1\"\n", "not a block mapping|Unsupported YAML"),
            ("%YAML 1.2\n---\ndependencies: {}\n", "Unsupported YAML"),
            ("dependencies:\n  a: \"1\"\n---\nversion: 2\n", "Unsupported YAML document marker '---'"),
            ("dependencies:\n  a: \"1\"\n...\n", "Unsupported YAML document marker '...'"),
            ("? dependencies\n: x\n", "Unsupported YAML line|not a block mapping"),
        )
        for text, pattern in cases:
            with self.subTest(text=text):
                self.assert_parse_rejected(text, pattern)

    def test_unsupported_scalars_and_indentation_are_rejected_outside_dependencies(self):
        cases = (
            ("description: |\n  text\ndependencies:\n  a: \"1\"\n", "Unsupported YAML value"),
            ("description: >-\n  text\n", "Unsupported YAML value"),
            ('description: "multi\n  line"\n', "Unsupported double-quoted scalar"),
            ("description: 'multi\n  line'\n", "Unterminated single-quoted scalar"),
            ('description: "esc\\n"\n', "Unsupported double-quoted scalar"),
            ("description: a: b\n", "Unsupported YAML value"),
            ("description: text\n\n  after blank\n", "Unexpected nested line"),
            ("description: text\n  # comment\n  after\n", "Unexpected nested line"),
            ("tags:\n- a\n", "Unsupported YAML line"),
            ("files:\n    exclude: a\n  include: b\n", "Inconsistent YAML indentation"),
            ("files:\n  - a\n  b: c\n", "Inconsistent YAML sequence line"),
            ("version: 1.0.0\n\tdependencies: {}\n", "Tab"),
            ("description: a\x85b\n", "Control character"),
            ("description: a\u2028b\n", "Control character"),
            ("tags:\n  - a: b\n   c: d\n", "Inconsistent YAML sequence line"),
            ("dependencies:\n  a: \"1\"\n  b:\n", "missing an explicit version|Unsupported"),
            (": value\n", "Unsupported YAML key"),
        )
        for text, pattern in cases:
            with self.subTest(text=text):
                if "missing an explicit" in pattern:
                    self.assertEqual(self.parse(text), {"a": "1", "b": ""})
                    continue
                self.assert_parse_rejected(text, pattern)

    def test_plain_typed_source_and_version_scalars_must_be_quoted(self):
        for text in ("dependencies:\n  a: 1.0\n", "dependencies:\n  a:\n    version: 2\n",
                     "dependencies:\n  a:\n    override_path: true\n", "dependencies:\n  a:\n    path: 1\n",
                     "dependencies:\n  a:\n    git: 2001-01-02\n"):
            with self.subTest(text=text):
                self.assert_parse_rejected(text, "non-string scalar; quote it")
        self.assertEqual(self.parse('dependencies:\n  a: "1.0"\n  b: 1.2.0\n  c:\n    path: "1"\n'),
                         {"a": "1.0", "b": "1.2.0", "c": "path:1"})


class RegistrySourceInventoryTests(unittest.TestCase):
    """Every Registry-managed identity must keep a Registry source, with and without a lock file."""

    setUp = RepositoryManifestMutationTests.setUp
    text = RepositoryManifestMutationTests.text
    write = RepositoryManifestMutationTests.write
    replace = RepositoryManifestMutationTests.replace
    append_dependency = RepositoryManifestMutationTests.append_dependency
    assert_rejected = RepositoryManifestMutationTests.assert_rejected

    CORE = "components/rodakos_core/idf_component.yml"
    CLOUD = "components/rodakos_cloud/idf_component.yml"
    VOICE = "rodakos_modules/rodakos_voice/idf_component.yml"
    SOURCES = (
        ("path", "    path: vendor/x\n", "local path source", "path:vendor/x"),
        ("override_path", "    override_path: vendor/x\n", "local override", "override:vendor/x"),
        ("git", "    git: https://example.invalid/x.git\n", "git source", "git:https://example.invalid/x.git"),
        ("git_subpath", "    git: https://example.invalid/m.git\n    path: x\n", "git source",
         "git:https://example.invalid/m.git#path=x"),
    )
    # (owning manifest, exact real pin line, Registry identity, version).
    PINS = (
        (CORE, '  espressif/led_strip: "3.0.3"\n', "espressif/led_strip", "3.0.3"),
        (CORE, '  espressif/button: "4.2.0"\n', "espressif/button", "4.2.0"),
        (CORE, '  espressif/mdns: "1.14.0"\n', "espressif/mdns", "1.14.0"),
        (CLOUD, '  espressif/mqtt: "1.0.0"\n', "espressif/mqtt", "1.0.0"),
        (VOICE, '  78/esp-opus:\n    version: "1.0.5"\n    rules:\n      - if: "target == esp32s3"\n',
         "78/esp-opus", "1.0.5"),
    )

    def modes(self):
        """(label, check_lock, keep lock file) for locked, unlocked, and lock-less repositories."""
        return (("lock", True, True), ("no_lock", False, True), ("no_lock_file", False, False))

    def apply_mode(self, keep_lock):
        if not keep_lock:
            (self.root / "dependencies.lock").unlink()

    def test_inventory_covers_every_locked_registry_package(self):
        types = check_dependency_pins.parse_lock_source_types(REPO_ROOT / "dependencies.lock")
        self.assertEqual({name for name, kind in types.items() if kind == "service"},
                         set(check_dependency_pins.MANAGED_REGISTRY_IDENTITIES))
        self.assertEqual(types["idf"], "idf")
        self.assertEqual({types["cmake_utilities"], types["esp_io_expander_pca9557"]}, {"local"})
        resolved = check_dependency_pins.check_dependency_pins(REPO_ROOT, check_lock=True)
        self.assertEqual(len(resolved), 22)
        # Transitive Registry packages stay locked-only; they are never demanded as direct pins.
        for transitive in ("espressif/esp-dsp", "espressif/dl_fft", "espressif/esp_cam_sensor"):
            self.assertNotIn(transitive, resolved)
            self.assertNotIn(transitive, check_dependency_pins.parse_lock_direct_dependencies(
                REPO_ROOT / "dependencies.lock"))

    def test_ordinary_registry_pins_cannot_become_path_git_or_override_sources(self):
        for rel, line, identity, version in self.PINS:
            short = identity.rsplit("/", 1)[-1]
            spellings = {identity, identity.upper(), identity.replace("/", "__")}
            if identity.startswith("espressif/"):
                spellings.add(short)
            for spelled in sorted(spellings):
                for label, source, kind, value in self.SOURCES:
                    pin = f'    version: "{version}"\n'
                    for order, body in (("version_first", pin + source), ("source_first", source + pin),
                                        ("no_version", source)):
                        for mode, check_lock, keep_lock in self.modes():
                            with self.subTest(identity=identity, spelled=spelled, source=label, order=order,
                                              mode=mode):
                                self.setUp()
                                self.apply_mode(keep_lock)
                                self.replace(rel, line, f"  {spelled}:\n{body}")
                                self.assert_rejected(
                                    rf"^Registry-managed dependency '{re.escape(identity)}' is a {kind} "
                                    rf"'{re.escape(spelled)}' in {re.escape(rel)} \({re.escape(value)}\)",
                                    check_lock=check_lock)

    def test_transitive_registry_packages_cannot_be_declared_from_another_source(self):
        for spelled in ("espressif/esp-dsp", "esp-dsp", "ESP-DSP", "espressif__dl_fft", "espressif/esp_cam_sensor"):
            for label, source, kind, _ in self.SOURCES:
                for mode, check_lock, keep_lock in self.modes():
                    with self.subTest(spelled=spelled, source=label, mode=mode):
                        self.setUp()
                        self.apply_mode(keep_lock)
                        self.append_dependency(self.VOICE, f'  {spelled}:\n{source}    version: "1.0.0"\n')
                        self.assert_rejected(rf"^Registry-managed dependency '[^']+' is a {kind} "
                                             rf"'{re.escape(spelled)}'", check_lock=check_lock)

    def test_overlay_and_unrelated_registry_pins_alike_reject_substitutes(self):
        # Overlay pins (lvgl, mqtt) and pins outside every reviewed list get one rule.
        for rel, line, spelled, identity in (
                ("rodakos_modules/rodakos_usb_msc/idf_component.yml",
                 '  espressif/tinyusb:\n    version: "0.21.0~1"\n', "espressif/tinyusb", "espressif/tinyusb"),
                ("rodakos_modules/rodakos_camera/idf_component.yml",
                 '  espressif/usb:\n    version: "1.5.0"\n', "usb", "espressif/usb"),
                ("rodakos_modules/rodakos_audio/idf_component.yml",
                 '  chmorgan/esp-libhelix-mp3:\n    version: "1.0.3"\n', "chmorgan/esp-libhelix-mp3",
                 "chmorgan/esp-libhelix-mp3"),
                ("rodakos_modules/esp_peer/idf_component.yml",
                 '  espressif/esp_libsrtp:\n    version: "^1.0.0"\n', "espressif/esp_libsrtp",
                 "espressif/esp_libsrtp")):
            for mode, check_lock, keep_lock in self.modes():
                with self.subTest(identity=identity, mode=mode):
                    self.setUp()
                    self.apply_mode(keep_lock)
                    self.replace(rel, line, f"  {spelled}:\n    override_path: vendor/x\n")
                    self.assert_rejected(rf"^Registry-managed dependency '{re.escape(identity)}' is a local "
                                         rf"override '{re.escape(spelled)}'", check_lock=check_lock)

    def test_unrelated_custom_locals_stay_accepted_in_every_mode(self):
        locals_ = ("  rodak_board_probe:\n    override_path: boards/rymcu/rymcu_bigsmart/components/probe\n",
                   '  Rodak_Path_Probe:\n    path: ../probe\n    version: "0.1.0"\n',
                   "  acme/led_strip:\n    git: https://example.invalid/acme.git\n",
                   "  led_strip_extra:\n    override_path: local/led_strip_extra\n")
        for mode, check_lock, keep_lock in self.modes():
            with self.subTest(mode=mode):
                self.setUp()
                self.apply_mode(keep_lock)
                self.append_dependency(HAL_MANIFEST, locals_[0])
                self.append_dependency(self.CORE, "".join(locals_[1:]))
                if check_lock:
                    # Locking the custom locals is all lock parity asks; none is mistaken for a Registry pin.
                    lock = self.text("dependencies.lock").replace("  idf:\n", "".join(
                        f"  {name}:\n    dependencies: []\n    source:\n      path: {path}\n      type: {kind}\n"
                        f"    version: 0.1.0\n" for name, path, kind in (
                            ("Rodak_Path_Probe", "probe", "local"), ("acme/led_strip", "x", "git"),
                            ("led_strip_extra", "x", "local"), ("rodak_board_probe", "x", "local"))) + "  idf:\n")
                    lock = lock.replace("- idf\n", "- Rodak_Path_Probe\n- acme/led_strip\n- idf\n"
                                                   "- led_strip_extra\n- rodak_board_probe\n")
                    self.write("dependencies.lock", lock)
                resolved = check_dependency_pins.check_dependency_pins(self.root, check_lock=check_lock)
                self.assertEqual(resolved["rodak_board_probe"],
                                 (self.root / HAL_MANIFEST,
                                  "override:boards/rymcu/rymcu_bigsmart/components/probe"))
                self.assertEqual(resolved["Rodak_Path_Probe"][1], "path:../probe")
                self.assertEqual(resolved["acme/led_strip"][1], "git:https://example.invalid/acme.git")
                self.assertEqual(resolved["led_strip_extra"][1], "override:local/led_strip_extra")
                self.assertEqual(resolved["espressif/led_strip"], (self.root / self.CORE, "3.0.3"))
                self.assertEqual(resolved[GT911], (self.root / HAL_MANIFEST, "1.2.0~3"))

    def test_unlocked_custom_local_fails_only_lock_parity(self):
        self.append_dependency(HAL_MANIFEST, "  rodak_board_probe:\n    override_path: local/probe\n")
        self.assert_rejected(r"^Unlocked dependencies added to RodakOS manifests without lock update: "
                             r"rodak_board_probe$")

    def test_no_lock_check_needs_no_lock_file(self):
        (self.root / "dependencies.lock").unlink()
        self.assertEqual(len(check_dependency_pins.check_dependency_pins(self.root, check_lock=False)), 22)
        self.assert_rejected(r"Missing dependencies.lock")

    def test_flow_root_cannot_hide_a_local_lvgl(self):
        for rel in ("main/idf_component.yml", self.CORE):
            for text in ("{dependencies: {lvgl: {path: vendor/lvgl}}}\n",
                         "dependencies: {lvgl: {path: vendor/lvgl}}\n",
                         "dependencies:\n  lvgl: {path: vendor/lvgl}\n",
                         "version: 1.0.0\n{dependencies: {lvgl: {path: vendor/lvgl}}}: x\n"):
                for mode, check_lock, keep_lock in self.modes():
                    with self.subTest(rel=rel, text=text, mode=mode):
                        self.setUp()
                        self.apply_mode(keep_lock)
                        (self.root / rel).parent.mkdir(parents=True, exist_ok=True)
                        self.write(rel, text)
                        self.assert_rejected(r"Unsupported YAML (value|key)", check_lock=check_lock)

    def test_flow_and_block_conditional_versions_are_rejected_in_real_manifests(self):
        old = '  lvgl/lvgl:\n    version: "9.3.0"\n    rules:\n      - if: "target == esp32s3"\n'
        for rules in ('    rules: [{if: "target == esp32", version: "8.0.0"}]\n',
                      '    rules:\n      - {if: "target == esp32", version: "8.0.0"}\n',
                      '    rules:\n      - if: "target == esp32"\n        "version": "8.0.0"\n',
                      '    matches:\n      - version: "8.0.0"\n        if: "target == esp32"\n'):
            for mode, check_lock, keep_lock in self.modes():
                with self.subTest(rules=rules, mode=mode):
                    self.setUp()
                    self.apply_mode(keep_lock)
                    self.replace(UI_MANIFEST, old, '  lvgl/lvgl:\n    version: "9.3.0"\n' + rules)
                    self.assert_rejected(r"Unsupported (YAML value|YAML key|conditional version)",
                                         check_lock=check_lock)

    def test_unsupported_syntax_outside_dependencies_fails_the_check(self):
        for text in ("targets: &t\n  - esp32s3\n", "x: *t\n", "<<: {a: b}\n", "version: 1\nversion: 2\n",
                     "description: |\n  x\n", "- item\n", "files:\n  exclude: [a]\n", "%TAG ! x\n"):
            for mode, check_lock, keep_lock in self.modes():
                with self.subTest(text=text, mode=mode):
                    self.setUp()
                    self.apply_mode(keep_lock)
                    self.write(self.CLOUD, self.text(self.CLOUD) + text)
                    self.assert_rejected(r"Unsupported YAML|Duplicate key|not a block mapping|Inconsistent",
                                         check_lock=check_lock)
                    self.setUp()
                    self.apply_mode(keep_lock)
                    self.write(self.CLOUD, text + self.text(self.CLOUD))
                    self.assert_rejected(r"Unsupported YAML|Duplicate key|not a block mapping|Inconsistent",
                                         check_lock=check_lock)


class LineLexingTests(unittest.TestCase):
    """Every physical line is checked whole, before its indentation or key is read, in both lock modes."""

    setUp = RepositoryManifestMutationTests.setUp
    text = RepositoryManifestMutationTests.text
    write = RepositoryManifestMutationTests.write
    replace = RepositoryManifestMutationTests.replace
    append_dependency = RepositoryManifestMutationTests.append_dependency
    assert_rejected = RepositoryManifestMutationTests.assert_rejected

    MAIN = "main/idf_component.yml"
    CLOUD = "components/rodakos_cloud/idf_component.yml"
    REPRODUCER = "version: 1.0.0\n--- {'dependencies':{'lvgl':{'path': vendor/lvgl}}}\n"
    FLOW_LVGL = "{'dependencies':{'lvgl':{'path': vendor/lvgl}}}"

    def assert_rejected_both_modes(self, rel, text, pattern, append=False):
        for check_lock in (True, False):
            with self.subTest(rel=rel, text=text, append=append, check_lock=check_lock):
                self.setUp()
                (self.root / rel).parent.mkdir(parents=True, exist_ok=True)
                self.write(rel, self.text(rel) + text if append else text)
                self.assert_rejected(pattern, check_lock=check_lock)

    def test_multi_document_reproduction_in_a_scratch_main_manifest(self):
        # A single-document YAML loader refuses this input; the line reader used to keep `version` and drop
        # the second document, so a local lvgl passed both lock modes unseen.
        self.assert_rejected_both_modes(
            self.MAIN, self.REPRODUCER,
            r"^Unsupported YAML document marker \"--- \{'dependencies'.*\" at line 2 in .*main")

    def test_column_zero_document_markers_are_rejected_with_any_attached_text(self):
        markers = ("---", "--- ", "---dependencies:", f"--- {self.FLOW_LVGL}", "--- dependencies:",
                   "--- lvgl: {path: vendor/lvgl}", "--- !!map", "--- &a", "--- # comment",
                   "...", "... ", "...dependencies:", f"... {self.FLOW_LVGL}", "... # comment", "----", "....")
        for marker in markers:
            for before, after in (("", "version: 1.0.0\n"), ("version: 1.0.0\n", ""),
                                  ("version: 1.0.0\n", "description: x\n")):
                self.assert_rejected_both_modes(self.MAIN, f"{before}{marker}\n{after}",
                                                r"^Unsupported YAML document marker")
            self.assert_rejected_both_modes(self.CLOUD, f"{marker}\n  lvgl:\n    path: vendor/lvgl\n",
                                            r"^Unsupported YAML document marker", append=True)

    def test_column_zero_directives_are_rejected(self):
        for directive in ("%YAML 1.2", "%YAML 1.1", "%TAG ! tag:example.invalid,2026:", "%TAG !e! x",
                          "%FOO bar", "%", "%dependencies: x"):
            for before, after in (("", "---\ndependencies:\n  a: \"1\"\n"), ("", "version: 1.0.0\n"),
                                  ("version: 1.0.0\n", "")):
                self.assert_rejected_both_modes(self.MAIN, f"{before}{directive}\n{after}",
                                                r"^Unsupported YAML directive")
            self.assert_rejected_both_modes(self.CLOUD, directive + "\n", r"^Unsupported YAML directive",
                                            append=True)

    def test_keys_must_match_the_strict_plain_alphabet(self):
        keys = ("a b", "lvgl lvgl/lvgl", "a\"b", "a'b", "a,b", "a;b", "a=b", "a+b", "a%b", "a$b", "a`b", "a|b",
                "a>b", "a<b", "a\\b", "a~b", "a#b", "a...b", "a---b", "-a", ".a", "@a", "a:b")
        for key in keys:
            for template in ("{k}: 1.0.0\n", "dependencies:\n  {k}: \"1.0.0\"\n",
                             "dependencies:\n  a:\n    {k}: x\n", "tags:\n  - {k}: x\n",
                             "dependencies:\n  a:\n    version: \"1\"\n    rules:\n      - {k}: \"x\"\n"):
                text = template.format(k=key)
                self.assert_rejected_both_modes(self.MAIN, text, r"^Unsupported YAML (key|line)")

    def test_forbidden_indicators_are_rejected_anywhere_outside_quotes_and_comments(self):
        values = ("{}", "[]", "{a: b}", "[a]", "x{y}", "x]", "&a x", "x &a", "*a", "x*y", "!!str x", "x!", "? x",
                  "x?y", "<<", "x<<y", "x\"{y}\"", "x'[y]'", "x '#' {", "https://x.invalid/?a=b", "a\"b\" &c")
        for value in values:
            for template in ("description: {v}\n", "dependencies:\n  a:\n    path: {v}\n",
                             "tags:\n  - {v}\n", "tags:\n  - k: {v}\n", "files:\n  - - {v}\n",
                             "description: first\n  {v}\n", "dependencies:\n  a:\n    version: \"1\"\n"
                             "    rules:\n      - if: {v}\n"):
                self.assert_rejected_both_modes(self.MAIN, template.format(v=value),
                                                r"^Unsupported YAML (value|line|key)")
        # Leading or concealed fragments in keys and dash prefixes are found before any colon is split.
        for text in ("{a: 1}: x\n", "&a key: x\n", "*a : x\n", "!!str key: x\n", "? key\n", "<<: {a: b}\n",
                     "key{x}: y\n", "k&a: y\n", "dependencies:\n  - &a lvgl: x\n", "dependencies:\n  - ? a\n",
                     "tags:\n  - - &x a\n", "dependencies:\n  lvgl{: x\n", "x: 1\n<<: y\n"):
            self.assert_rejected_both_modes(self.MAIN, text, r"^Unsupported YAML (key|line|value)")
        for text in ("targets: &t\n  - esp32s3\n", "x: *t\n", "<<: {a: b}\n", "issues: https://x.invalid/?q\n",
                     "description: first\n  then {x}\n"):
            self.assert_rejected_both_modes(self.CLOUD, text, r"^Unsupported YAML (value|line|key)", append=True)

    def test_comments_quotes_and_plain_text_are_tokenized_consistently(self):
        # A `#` after a space starts a comment that may hold anything; a quote inside plain text is plain text.
        cases = (
            ("description: a #'{ [x] &y *z !t ?\n", {}, None),
            ("description: x '#' {\n", None, "Unsupported YAML value"),
            ("description: a\"b # {c}\n", {}, None),
            ("description: a'b\" [\n", None, "Unsupported YAML value"),
            ("description: \"a # {b}\" # 'c' [d]\n", {}, None),
            ("description: 'it''s {fine} # here' # trailing\n", {}, None),
            ("description: 'it''s' {not}\n", None, "Unexpected text after quoted scalar"),
            ("description: x#{y}\n", None, "Unsupported YAML value"),
        )
        for text, expected, pattern in cases:
            with self.subTest(text=text):
                self.path.write_text(text, encoding="utf-8")
                if pattern is None:
                    self.assertEqual(rodak_paths.parse_manifest_dependencies(self.path), expected)
                else:
                    with self.assertRaisesRegex(ValueError, pattern):
                        rodak_paths.parse_manifest_dependencies(self.path)

    def test_quoted_scalars_comments_and_supported_metadata_stay_accepted(self):
        quoted = ("description: \"Board: {a} [b] &c *d !e ?f <<g # h\"  # comment {i}\n"
                  "url: 'https://example.invalid/x?y=z#frag'\n"
                  "issues: https://example.invalid/issues#tracker\n"
                  "repository: https://example.invalid/r.git\n"
                  "version: 0.1.0\n"
                  "maintainers:\n  - 'O''Neil <dev@example.invalid>'\n  - Rodak <dev@example.invalid>\n"
                  "tags:\n  - \"[tag]\"\n  - plain-tag_1.0\n"
                  "dependencies:\n"
                  "  'espressif/esp_lcd_touch_gt911':\n"
                  "    version: \"1.2.0~3\"\n"
                  "    matches:\n"
                  "      - if: \"$CONFIG{ESP_BOARD_DEV_LCD_TOUCH_SUPPORT} == True\"  # '{x}'\n"
                  "  \"weird key: {x}\": \"1.0.0\"\n"
                  "  'a''b' :  'x''y'   # c\n")
        self.path.write_text(quoted, encoding="utf-8")
        loaded = rodak_paths.load_manifest(self.path)
        self.assertEqual(loaded["description"], "Board: {a} [b] &c *d !e ?f <<g # h")
        self.assertEqual(loaded["url"], "https://example.invalid/x?y=z#frag")
        self.assertEqual(loaded["maintainers"], ["O'Neil <dev@example.invalid>", "Rodak <dev@example.invalid>"])
        self.assertEqual(loaded["tags"], ["[tag]", "plain-tag_1.0"])
        self.assertEqual(rodak_paths.parse_manifest_dependencies(self.path),
                         {GT911: "1.2.0~3", "weird key: {x}": "1.0.0", "a'b": "x'y"})

    def test_local_require_false_is_the_only_plain_bool_require(self):
        for source in ("    path: ../probe\n", "    override_path: ../probe\n",
                       '    override_path: ../probe\n    version: "1.0.0"\n'):
            for require in ("    require: false\n", "    require: private\n",
                            "    require: public\n", "    require: false  # c\n"):
                with self.subTest(source=source, require=require):
                    text = f"dependencies:\n  rodak_local:\n{source}{require}"
                    self.path.write_text(text, encoding="utf-8")
                    self.assertTrue(rodak_paths.parse_manifest_dependencies(self.path)["rodak_local"]
                                    .startswith(("path:", "override:")))
        rejected = (
            ('    version: "1.0.0"\n', "    require: false\n"),
            ("    git: https://example.invalid/a.git\n", "    require: false\n"),
            ("    git: https://example.invalid/a.git\n    path: sub\n", "    require: false\n"),
            ("    path: ../probe\n", "    require: no\n"),
            ("    path: ../probe\n", "    require: False\n"),
            ("    path: ../probe\n", "    require: true\n"),
            ("    path: false\n", "    require: false\n"),
            ("    override_path: ../probe\n    version: 1.0\n", "    require: false\n"),
        )
        for source, require in rejected:
            with self.subTest(source=source, require=require):
                self.path.write_text(f"dependencies:\n  rodak_local:\n{source}{require}", encoding="utf-8")
                with self.assertRaisesRegex(ValueError, "non-string scalar; quote it"):
                    rodak_paths.parse_manifest_dependencies(self.path)

    def test_local_require_false_passes_both_lock_modes_in_real_manifests(self):
        block = "  rodak_board_probe:\n    override_path: local/probe\n    require: false\n"
        self.append_dependency(HAL_MANIFEST, block)
        resolved = check_dependency_pins.check_dependency_pins(self.root, check_lock=False)
        self.assertEqual(resolved["rodak_board_probe"], (self.root / HAL_MANIFEST, "override:local/probe"))
        self.assertEqual(len(resolved), 23)
        self.assert_rejected(r"^Unlocked dependencies added to RodakOS manifests without lock update: "
                             r"rodak_board_probe$")
        lock = self.text("dependencies.lock").replace(
            "  idf:\n", "  rodak_board_probe:\n    dependencies: []\n    source:\n      path: x\n      type: local\n"
                        "    version: 0.1.0\n  idf:\n").replace("- idf\n", "- idf\n- rodak_board_probe\n")
        self.write("dependencies.lock", lock)
        self.assertEqual(len(check_dependency_pins.check_dependency_pins(self.root, check_lock=True)), 23)
        # The same plain bool on a Registry or git entry stays a non-string scalar that must be quoted.
        for body in ('  rodak_registry_probe:\n    version: "1.0.0"\n    require: false\n',
                     "  rodak_git_probe:\n    git: https://example.invalid/p.git\n    require: false\n"):
            for check_lock in (True, False):
                with self.subTest(body=body, check_lock=check_lock):
                    self.setUp()
                    self.append_dependency(HAL_MANIFEST, body)
                    self.assert_rejected("non-string scalar; quote it", check_lock=check_lock)

    def test_real_manifests_keep_all_pins_and_service_identities(self):
        for check_lock in (True, False):
            with self.subTest(check_lock=check_lock):
                self.assertEqual(len(check_dependency_pins.check_dependency_pins(REPO_ROOT, check_lock=check_lock)),
                                 22)
        self.assertEqual(len(check_dependency_pins.MANAGED_REGISTRY_IDENTITIES), 27)
        for manifest in rodak_paths.iter_rodakos_manifests(REPO_ROOT):
            with self.subTest(manifest=manifest.relative_to(REPO_ROOT).as_posix()):
                self.assertIsInstance(rodak_paths.load_manifest(manifest), dict)

    @property
    def path(self):
        return self.root / "probe.yml"


class LockSourceTypeTests(unittest.TestCase):
    """The lock must resolve every Registry-managed identity, transitive ones included, from the Registry."""

    setUp = RepositoryManifestMutationTests.setUp
    text = RepositoryManifestMutationTests.text
    write = RepositoryManifestMutationTests.write
    assert_rejected = RepositoryManifestMutationTests.assert_rejected

    def lock_entry(self, name):
        lock = self.text("dependencies.lock")
        start = lock.index(f"  {name}:\n")
        end = re.compile(r"^ {0,2}\S", re.M).search(lock, start + 3).start()
        return lock, start, end

    def set_source(self, name, source):
        lock, start, end = self.lock_entry(name)
        entry = re.sub(r"(?ms)^    source:\n(      .*\n)+", source, lock[start:end])
        self.write("dependencies.lock", lock[:start] + entry + lock[end:])

    def test_direct_and_transitive_entries_must_be_service_sources(self):
        for name in ("espressif/led_strip", "espressif/esp-dsp", "espressif/dl_fft", "lvgl/lvgl",
                     "espressif/esp_lcd_touch_gt911"):
            for source in ("    source:\n      path: vendor/x\n      type: local\n",
                           "    source:\n      git: https://example.invalid/x.git\n      type: git\n",
                           "    source:\n      type: idf\n"):
                with self.subTest(name=name, source=source.split("type: ")[1].strip()):
                    self.setUp()
                    self.set_source(name, source)
                    check_dependency_pins.check_dependency_pins(self.root, check_lock=False)
                    self.assert_rejected(rf"Registry-managed dependency '{re.escape(name)}' is locked as "
                                         rf"'{re.escape(name)}' with source type '(local|git|idf)'|"
                                         rf"Lock entry '{re.escape(name)}' has source type 'idf'")

    def test_lock_roots_cannot_take_a_managed_name(self):
        for name, kind in (("esp-dsp", "local"), ("espressif__esp-dsp", "local"), ("Espressif/Esp-Dsp", "service"),
                           ("LVGL", "git"), ("led_strip", "local")):
            with self.subTest(name=name, kind=kind):
                self.setUp()
                lock = self.text("dependencies.lock").replace(
                    "  idf:\n", f"  {name}:\n    source:\n      path: x\n      type: {kind}\n    version: 1.0.0\n"
                                "  idf:\n")
                self.write("dependencies.lock", lock)
                self.assert_rejected(rf"(replaces Registry-managed dependency|Registry-managed dependency '[^']+' "
                                     rf"is locked as '{re.escape(name)}')")

    def test_unreviewed_missing_and_malformed_lock_sources_fail_closed(self):
        self.write("dependencies.lock", self.text("dependencies.lock").replace(
            "  idf:\n", "  acme/new_pkg:\n    source:\n      registry_url: https://x\n      type: service\n"
                        "    version: 1.0.0\n  idf:\n"))
        self.assert_rejected(r"unreviewed Registry package 'acme/new_pkg'")
        cases = (("drop", ""), ("twice", "    source:\n      type: service\n      type: local\n"),
                 ("none", "    source:\n      path: x\n"))
        for label, source in cases:
            with self.subTest(label=label):
                self.setUp()
                if label == "drop":
                    lock, start, end = self.lock_entry("espressif/esp-dsp")
                    self.write("dependencies.lock", lock[:start] + lock[end:])
                    self.assert_rejected(r"Registry-managed dependencies missing from dependencies.lock: "
                                         r"espressif/esp-dsp$")
                else:
                    self.set_source("espressif/esp-dsp", source)
                    self.assert_rejected(r"Lock entry 'espressif/esp-dsp' .* has [02] source types, expected 1")
        self.setUp()
        self.write("dependencies.lock", self.text("dependencies.lock").replace(
            "  idf:\n", "  idf:\n    source:\n      type: idf\n    version: 6.0.2\n  idf:\n", 1))
        self.assert_rejected(r"Unsupported or duplicate lock entry")


if __name__ == "__main__":
    unittest.main()
