"""Unit and negative-control tests for ROM TJpgDec vs LVGL TJpgDec isolation."""

from __future__ import annotations

import json
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / "tools"))
from check_dma_reserve import check_dma_reserve  # noqa: E402
import check_rom_tjpgd_isolation as guard  # noqa: E402

CLEAN_MAP = """\
Linker script and memory map
                [!provide]                        PROVIDE (jd_prepare = 0x40000858)
                [!provide]                        PROVIDE (jd_decomp = 0x40000864)
                0x42115764                jd_prepare

Cross Reference Table

Symbol                                            File
jd_decomp                                         esp-idf/lvgl__lvgl/liblvgl__lvgl.a(tjpgd.c.obj)
jd_prepare                                        esp-idf/lvgl__lvgl/liblvgl__lvgl.a(tjpgd.c.obj)
                                                  esp-idf/lvgl__lvgl/liblvgl__lvgl.a(lv_tjpgd.c.obj)
jpeg_calloc                                       managed_components/espressif__esp_new_jpeg/lib/esp32s3/libesp_new_jpeg.a(esp_jpeg_memory.c.obj)
"""


class DmaReserveTests(unittest.TestCase):
    def test_only_idf_startup_may_reserve_the_dma_pool(self):
        table = (
            "Cross Reference Table\n"
            "esp_psram_extram_reserve_dma_pool    esp-idf/esp_psram/libesp_psram.a(esp_psram.c.obj)\n"
            "                                      esp-idf/freertos/libfreertos.a(app_startup.c.obj)\n"
        )
        check_dma_reserve(table)
        with self.assertRaisesRegex(ValueError, "extra.c.obj"):
            check_dma_reserve(table + "    esp-idf/main/libmain.a(extra.c.obj)\n")
        spoofed_def = (
            "Cross Reference Table\n"
            "esp_psram_extram_reserve_dma_pool    esp-idf/main/libmain.a(fake_psram.c.obj)\n"
            "                                      esp-idf/freertos/libfreertos.a(app_startup.c.obj)\n"
        )
        with self.assertRaisesRegex(ValueError, "esp_psram to define"):
            check_dma_reserve(spoofed_def)
        with self.assertRaisesRegex(ValueError, "esp_psram to define"):
            check_dma_reserve(CLEAN_MAP)


class RomTjpgdIsolationTests(unittest.TestCase):
    def test_include_scanner_ignores_comments_and_catches_real_rom_tjpgd_includes(self):
        benign = """
        // Do not #include <rom/tjpgd.h> when CONFIG_LV_USE_TJPGD=y
        /* #include "esp32s3/rom/tjpgd.h" */
        const char* note = "#include <rom/tjpgd.h>";
        #include <lvgl.h>
        """
        self.assertEqual(guard.find_rom_tjpgd_includes_in_text(benign), [])

        bad_cases = (
            '#include <rom/tjpgd.h>\n',
            '  #  include "rom/tjpgd.h"\n',
            '#include <esp32s3/rom/tjpgd.h>\n',
            '#include "esp32c3/rom/tjpgd.h"\n',
            '#include <esp32/rom/tjpgd.h>\n',
        )
        for source in bad_cases:
            with self.subTest(source=source.strip()):
                hits = guard.find_rom_tjpgd_includes_in_text(source)
                self.assertEqual(len(hits), 1)
                self.assertEqual(hits[0][0], 1)

    def test_actual_repository_sources_have_zero_rom_tjpgd_includes(self):
        scan_dirs = [
            REPO / "main",
            REPO / "components",
            REPO / "rodakos_modules",
        ]
        excludes = (
            REPO / "components/esp_board_manager",
            REPO / "components/cmake_utilities",
            REPO / "components/gen_bmgr_codes",
        )
        scanned, violations = guard.scan_directories_for_rom_tjpgd(scan_dirs, exclude_paths=excludes)
        self.assertGreater(scanned, 100)
        self.assertEqual(violations, [])

    def test_preflight_rejects_injected_rom_tjpgd_include_and_respects_excludes(self):
        with tempfile.TemporaryDirectory(prefix="rodak-tjpgd-pre-") as tmp:
            root = Path(tmp)
            app_dir = root / "app"
            lvgl_dir = root / "lvgl__lvgl"
            app_dir.mkdir()
            lvgl_dir.mkdir()
            (app_dir / "bad_caller.c").write_text('#include <esp32s3/rom/tjpgd.h>\n', encoding="utf-8")
            (lvgl_dir / "tjpgd.c").write_text('#include "rom/tjpgd.h"\n', encoding="utf-8")
            report = root / "preflight.json"

            with self.assertRaisesRegex(ValueError, r"bad_caller\.c:1"):
                guard.main([
                    "--mode", "preflight",
                    "--target", "esp32s3",
                    "--scan-dir", str(app_dir),
                    "--scan-dir", str(lvgl_dir),
                    "--exclude-dir", str(lvgl_dir),
                    "--output", str(report),
                ])

            (app_dir / "bad_caller.c").write_text("// clean\n", encoding="utf-8")
            rc = guard.main([
                "--mode", "preflight",
                "--target", "esp32s3",
                "--scan-dir", str(app_dir),
                "--scan-dir", str(lvgl_dir),
                "--exclude-dir", str(lvgl_dir),
                "--output", str(report),
            ])
            self.assertEqual(rc, 0)
            payload = json.loads(report.read_text(encoding="utf-8"))
            self.assertTrue(payload["success"])
            self.assertEqual(payload["scanned_files"], 1)

    def test_pruned_symbol_may_be_absent_from_both_elf_and_cref(self):
        trimmed = "\n".join(line for line in CLEAN_MAP.splitlines() if "jd_decomp" not in line)
        elf = {"jd_prepare": {"address": 0x42115764, "type": "T"}}
        result = guard.audit_linked_tjpgd(target="esp32s3", map_text=trimmed, elf_symbols=elf)
        self.assertIsNone(result["symbols"]["jd_decomp"]["defined_by"])
        elf["jd_decomp"] = {"address": 0x42113000, "type": "T"}
        with self.assertRaisesRegex(ValueError, "jd_decomp.*missing from linker"):
            guard.audit_linked_tjpgd(target="esp32s3", map_text=trimmed, elf_symbols=elf)

    def test_indirect_product_header_dependency(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            with self.assertRaisesRegex(ValueError, "No compiler dependency"):
                guard.check_header_dependencies(root, None)
            dep = root / "app.cc.obj.d"
            dep.write_text(
                "app.cc.obj: app.cc \\\n  jpeg.h /idf/esp32s3/rom/tjpgd.h\n",
                encoding="utf-8",
            )
            with self.assertRaisesRegex(ValueError, "ROM TJpgDec dependency"):
                guard.check_header_dependencies(root, None)
            dep.write_text("app.cc.obj: app.cc \\\n  jpeg.h\n", encoding="utf-8")
            bl_dir = root / "bootloader" / "esp-idf" / "main"
            bl_dir.mkdir(parents=True)
            (bl_dir / "boot.c.obj.d").write_text(
                "boot.c.obj: boot.c /idf/esp32s3/rom/tjpgd.h\n",
                encoding="utf-8",
            )
            self.assertEqual(guard.check_header_dependencies(root, None), 1)
            with patch.object(guard.subprocess, "Popen") as popen:
                proc = popen.return_value.__enter__.return_value
                proc.wait.return_value = 0
                proc.stdout = [
                    "main/app.cc.obj: #deps 3, deps mtime 123 (VALID)\n",
                    "    products/test/app.cc\n", "    products/test/jpeg.h\n",
                    "    C:\\IDF\\ESP32S3\\ROM\\TJPGD.H\n",
                ]
                with self.assertRaisesRegex(ValueError, "main/app.cc.obj"):
                    guard.check_header_dependencies(root, "ninja")

    def test_depfile_scan_checks_nested_bootloader_directory_in_app(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "main.c.obj.d").write_text("main.c.obj: main.c\n", encoding="utf-8")
            app = root / "esp-idf" / "main" / "CMakeFiles" / "__idf_main.dir" / "bootloader"
            app.mkdir(parents=True)
            (app / "probe.c.obj.d").write_text(
                "probe.c.obj: probe.c /idf/esp32s3/rom/tjpgd.h\n", encoding="utf-8"
            )
            with self.assertRaisesRegex(ValueError, r"ROM TJpgDec dependency in .*probe\.c\.obj\.d"):
                guard.check_header_dependencies(root, None)

    def test_linked_audit_accepts_clean_lvgl_only_map_and_elf(self):
        elf_symbols = {"jd_prepare": {"address": 0x42115764, "type": "T"}}
        summary = guard.audit_linked_tjpgd(
            target="esp32s3",
            map_text=CLEAN_MAP,
            elf_symbols=elf_symbols,
        )
        self.assertEqual(
            summary["symbols"]["jd_prepare"]["defined_by"],
            "esp-idf/lvgl__lvgl/liblvgl__lvgl.a(tjpgd.c.obj)",
        )
        self.assertEqual(
            summary["symbols"]["jd_prepare"]["referenced_by"],
            ["esp-idf/lvgl__lvgl/liblvgl__lvgl.a(lv_tjpgd.c.obj)"],
        )
        self.assertEqual(summary["symbols"]["jd_decomp"]["referenced_by"], [])

    def test_linked_audit_rejects_external_caller_duplicate_def_rom_addr_and_missing_cref(self):
        elf_symbols = {"jd_prepare": {"address": 0x42115764, "type": "T"}}

        bad_caller_map = CLEAN_MAP.replace(
            "                                                  esp-idf/lvgl__lvgl/liblvgl__lvgl.a(lv_tjpgd.c.obj)\n",
            "                                                  esp-idf/lvgl__lvgl/liblvgl__lvgl.a(lv_tjpgd.c.obj)\n"
            "                                                  esp-idf/main/libmain.a(rogue_jpeg.cc.obj)\n",
        )
        with self.assertRaisesRegex(ValueError, r"referenced outside lvgl__lvgl.*rogue_jpeg\.cc\.obj"):
            guard.audit_linked_tjpgd(target="esp32s3", map_text=bad_caller_map, elf_symbols=elf_symbols)

        bad_decomp_caller_map = CLEAN_MAP.replace(
            "jd_decomp                                         esp-idf/lvgl__lvgl/liblvgl__lvgl.a(tjpgd.c.obj)\n",
            "jd_decomp                                         esp-idf/lvgl__lvgl/liblvgl__lvgl.a(tjpgd.c.obj)\n"
            "                                                  esp-idf/rodakos_camera/librodakos_camera.a(cam.cc.obj)\n",
        )
        with self.assertRaisesRegex(ValueError, r"Symbol 'jd_decomp' is referenced outside lvgl__lvgl"):
            guard.audit_linked_tjpgd(target="esp32s3", map_text=bad_decomp_caller_map, elf_symbols=elf_symbols)

        bad_def_map = CLEAN_MAP.replace(
            "esp-idf/lvgl__lvgl/liblvgl__lvgl.a(tjpgd.c.obj)",
            "esp-idf/vendor_jpg/libvendor_jpg.a(tjpgd.c.obj)",
            1,
        )
        with self.assertRaisesRegex(ValueError, r"defined by 'esp-idf/vendor_jpg/libvendor_jpg\.a\(tjpgd\.c\.obj\)'"):
            guard.audit_linked_tjpgd(target="esp32s3", map_text=bad_def_map, elf_symbols=elf_symbols)

        rom_addr_symbols = {"jd_prepare": {"address": 0x40000858, "type": "T"}}
        with self.assertRaisesRegex(ValueError, r"resolved to chip ROM address 0x40000858"):
            guard.audit_linked_tjpgd(target="esp32s3", map_text=CLEAN_MAP, elf_symbols=rom_addr_symbols)

        with self.assertRaisesRegex(ValueError, r"Cross Reference Table"):
            guard.audit_linked_tjpgd(target="esp32s3", map_text="No cref table here\n", elf_symbols=elf_symbols)

    def test_linked_cli_end_to_end_and_non_rom_target_skip(self):
        with tempfile.TemporaryDirectory(prefix="rodak-tjpgd-link-") as tmp:
            root = Path(tmp)
            elf = root / "rodakos.elf"
            elf.write_bytes(b"\x7fELFfixture")
            map_path = root / "rodakos.map"
            map_path.write_text(CLEAN_MAP, encoding="utf-8")
            src = root / "good.c"
            src.write_text("int ok(void) { return 0; }\n", encoding="utf-8")
            (root / "good.c.obj.d").write_text("good.c.obj: good.c\n", encoding="utf-8")
            cc = root / "compile_commands.json"
            cc.write_text(
                json.dumps([{"directory": str(root), "file": str(src), "command": "cc -c good.c"}]),
                encoding="utf-8",
            )
            out = root / "rom-tjpgd-linked.json"

            with patch.object(
                guard,
                "query_elf_symbols",
                return_value={"jd_prepare": {"address": 0x42115764, "type": "T"}},
            ):
                rc = guard.main([
                    "--mode", "linked",
                    "--target", "esp32s3",
                    "--tool-prefix", "xtensa-esp32s3-elf-",
                    "--elf", str(elf),
                    "--map", str(map_path),
                    "--compile-commands", str(cc),
                    "--output", str(out),
                ])
            self.assertEqual(rc, 0)
            report = json.loads(out.read_text(encoding="utf-8"))
            self.assertTrue(report["success"])
            self.assertEqual(report["elf_sha256"], guard.sha256_file(elf))
            self.assertEqual(report["scanned_files"], 1)

            # Target without ROM TJpgDec (e.g. esp32c6) skips cleanly.
            skip_out = root / "skip.json"
            rc_skip = guard.main(["--mode", "linked", "--target", "esp32c6", "--output", str(skip_out)])
            self.assertEqual(rc_skip, 0)
            self.assertIn("skipped_reason", json.loads(skip_out.read_text(encoding="utf-8")))


if __name__ == "__main__":
    unittest.main()
