import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import struct
from types import SimpleNamespace
import unittest
from unittest.mock import patch

import sys
sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))
import check_screen_jpeg_allocator as check

REPO = Path(__file__).resolve().parents[2]
# Exact identities from the ESP-IDF 6.0.2 BigSmart and RTC probe ELFs.
DISPLAY = check.SCOPE_CALLERS[0][1]
CAMERA = check.SCOPE_CALLERS[1][1]
IMAGE = check.SCOPE_CALLERS[2][1]
TEST_OUTPUT = Path(tempfile.gettempdir()) / "rodakos-jpeg-allocator-unittest"
TEST_OUTPUT.mkdir(parents=True, exist_ok=True)


def link_directory(link, target):
    """Point `link` at `target` the way a user could: a junction on Windows, a symlink elsewhere."""
    if os.name == "nt":
        subprocess.run(["cmd.exe", "/d", "/c", "mklink", "/J", str(link), str(target)],
                       check=True, capture_output=True, text=True)
    else:
        link.symlink_to(target, target_is_directory=True)


def probe_fixture_copy(root):
    """A complete copy of the real probe fixture (manifest and source) under root."""
    fixture = root / check.DISPLAY_PROBE_MANIFEST
    shutil.copytree((REPO / check.DISPLAY_PROBE_MANIFEST).parent, fixture.parent)
    return fixture


class AuditTests(unittest.TestCase):
    def test_cfg_follows_both_paths_but_never_decodes_jump_padding(self):
        listing = {
            0x5000: "5000: 004136 entry a1, 32\n5003: 000000 bnez a2, 5010 <codec+0x10>\n",
            0x5006: "5006: 000005 call8 2000 <allocator>\n5009: 000046 j 5020 <codec+0x20>\n500c: 000000 ill\n",
            0x5010: "5010: 000081 l32r a8, 3000 <literal>\n5013: 0008e0 callx8 a8\n5016: 000046 j 5020 <codec+0x20>\n",
            0x5020: "5020: f01d retw.n\n",
        }
        edges, unknown = check.codec_cfg("codec", {"address": 0x5000, "size": 0x22},
                                         lambda start, end: listing[start], lambda address: 0x2100)
        self.assertEqual(sorted(edge["target"] for edge in edges), [0x2000, 0x2100])
        self.assertEqual(unknown, [])

    def test_cfg_rejects_unknown_jumps_opcodes_gaps_and_out_of_range_branches(self):
        for listing in ("5000: 000000 jx a8", "5000: 000000 unfamiliar a2, a3", "5000: 00 .byte 00",
                        "5000: 000046 j 4000 <outside>", "5000: 004136 entry a1, 32\n5004: f01d retw.n",
                        "5000: 004136 entry a1, 32\n5003: 000046 j 5001 <overlap>"):
            with self.subTest(listing=listing), self.assertRaises(ValueError):
                check.codec_cfg("codec", {"address": 0x5000, "size": 0x30},
                                lambda start, end: listing, lambda address: 0)

    def elf_fixture(self, path):
        names = b"\0.text\0.xt.prop\0.shstrtab\0.symtab\0.strtab\0"
        data = bytearray(0x300)
        data[:7] = b"\x7fELF\x01\x01\x01"
        struct.pack_into("<HHIIIIIHHHHHH", data, 16, 2, 94, 1, 0x5000, 52, 0x200, 0, 52, 32, 1, 40, 6, 3)
        struct.pack_into("<8I", data, 52, 1, 0x100, 0x5000, 0x5000, 4, 4, 5, 4)
        data[0x100:0x104] = b"\x36\x41\0\0"
        data[0x130:0x130 + len(names)] = names
        data[0x180:0x188] = b"\0codec\0\0"
        struct.pack_into("<IIIBBH", data, 0x1a0, 1, 0x5000, 4, 0x12, 0, 1)
        def section(index, name, kind, flags, address, offset, size, link=0, entsize=0):
            struct.pack_into("<10I", data, 0x200 + index * 40,
                             names.index(name.encode()), kind, flags, address, offset, size, link, 0, 1, entsize)
        section(1, ".text", 1, 6, 0x5000, 0x100, 4)
        section(2, ".xt.prop", 1, 0, 0, 0x110, 12)
        section(3, ".shstrtab", 3, 0, 0, 0x130, len(names))
        section(4, ".symtab", 2, 0, 0, 0x190, 32, 5, 16)
        section(5, ".strtab", 3, 0, 0, 0x180, 8)
        path.write_bytes(data)
        return check.Elf32(path)

    def test_analysis_view_changes_only_metadata_and_rejects_load_or_symbol_drift(self):
        with tempfile.TemporaryDirectory(dir=TEST_OUTPUT) as directory:
            root = Path(directory)
            elf = self.elf_fixture(root / "original.elf")
            view = root / "analysis-only.elf"
            check.make_analysis_view(elf, view)
            data = view.read_bytes()
            self.assertEqual(data.count(b".no.prop"), 1)
            self.assertEqual(sum(a != b for a, b in zip(data, elf.data)), 2)
            for offset in (0x100, 52 + 20, 0x1a0 + 4):
                changed = bytearray(data)
                changed[offset] ^= 1
                view.write_bytes(changed)
                with self.assertRaises(ValueError):
                    check.verify_analysis_view(elf, check.Elf32(view))

    def symbols(self):
        result = {"jpeg_enc_open": {"address": 0x5000}, "heap_caps_calloc": {"address": 0x8000},
                  "heap_caps_aligned_calloc": {"address": 0x8100}}
        for index, name in enumerate(check.ALLOCATORS):
            result[name] = {"address": 0x1000 + index * 0x100}
            result["__wrap_" + name] = {"address": 0x2000 + index * 0x100}
        return result

    def edges(self):
        values = []
        for index, name in enumerate(check.ALLOCATORS):
            values.append({"caller": "jpeg_enc_open", "address": 0x5000 + index * 4,
                           "target": 0x2000 + index * 0x100, "kind": "call8"})
            values.append({"caller": "__wrap_" + name, "address": 0x2000 + index * 0x100 + 4,
                           "target": 0x1000 + index * 0x100, "kind": "call8"})
            values.append({"caller": "__wrap_" + name, "address": 0x2000 + index * 0x100 + 8,
                           "target": 0x8100 if "align" in name else 0x8000, "kind": "callx8"})
        return values

    def expected(self):
        return {"jpeg_enc_open": {name: 1 for name in check.ALLOCATORS}}

    def test_resolves_direct_and_literal_indirect_calls(self):
        text = """00005000 <jpeg_enc_open>:
    5000: 004136 entry a1, 32
    5003: 000081 l32r a8, 3c001000 <literal>
    5006: 0008e0 callx8 a8
    5009: 000005 call8 2100 <__wrap_jpeg_calloc_inner>
"""
        edges, unknown = check.linked_calls(text, lambda address: 0x2000 if address == 0x3c001000 else None)
        self.assertEqual([edge["target"] for edge in edges], [0x2000, 0x2100])
        self.assertEqual(unknown, [])

    def test_iram_literal_pool_label_is_not_a_function(self):
        # Actual 021 final ELF 79ca1660...: .iram0.text begins with data at
        # _iram_text_start; objdump misreads it as this out-of-range l32r.
        text = """40374404 <_iram_text_start>:
40374462: 2c0001 l32r a0, 4033f464 <esp_rom_opiflash_read_raw+0x2f1a90>
42000000 <__wrap_jpeg_calloc>:
42000000: 000005 call8 42100000 <jpeg_calloc>
"""
        functions = {"_iram_text_start": {"type": 0, "address": 0x40374404, "size": 0},
                     "__wrap_jpeg_calloc": {"type": 2, "address": 0x42000000, "size": 3}}
        def invalid_word(address):
            self.fail("attempted to read a literal in a non-function data pool")
        edges, unknown = check.linked_calls(text, invalid_word, functions)
        self.assertEqual(len(edges), 1)
        self.assertEqual(unknown, [])

    def test_real_wrapper_branch_entry_skips_misdecoded_alignment_padding(self):
        # Actual 021 wrapper starts its PSRAM branch at ...ddd after padding
        # at ...ddb; a full linear objdump misses heap_caps_aligned_calloc.
        listing = {
            0x42049dbc: "42049dbc: 004136 entry a1, 32\n42049dbf: e38e70 rur.threadptr a8\n42049dc2: e16891 l32r a9, 42042364 <tls>\n42049dc5: 02ad mov.n a10, a2\n42049dc7: 889a add.n a8, a8, a9\n42049dc9: 000882 l8ui a8, a8, 0\n42049dcc: d8cc bnez.n a8, 42049ddd <scope>\n",
            0x42049dce: "42049dce: 03bd mov.n a11, a3\n42049dd0: e16681 l32r a8, 42042368 <original>\n42049dd3: 0008e0 callx8 a8\n42049dd6: 0a2d mov.n a2, a10\n42049dd8: 000486 j 42049dee <exit>\n42049ddb: 200000 or a0, a0, a0\n",
            0x42049ddd: "42049ddd: 20c220 or a12, a2, a2\n42049de0: 04a4d2 movi a13, 0x404\n42049de3: 01a0b2 movi a11, 1\n42049de6: 20a330 or a10, a3, a3\n42049de9: bb16a5 call8 42004f54 <heap_caps_aligned_calloc>\n42049dec: 0a2d mov.n a2, a10\n42049dee: f01d retw.n\n",
            0x42049dee: "42049dee: f01d retw.n\n",
        }
        edges, unknown = check.codec_cfg("__wrap_jpeg_calloc_align", {"address": 0x42049dbc, "size": 0x34},
            lambda start, end: listing[start], lambda address: {0x42042364: 0x21, 0x42042368: 0x421acf4c}[address],
            check.CODEC_OPCODES | {"rur.threadptr"})
        self.assertEqual(sorted(edge["target"] for edge in edges), [0x42004f54, 0x421acf4c])
        self.assertEqual(unknown, [])

    def test_unreadable_literal_remains_a_rejected_critical_unknown(self):
        text = """00002000 <__wrap_jpeg_calloc>:
2000: 000081 l32r a8, 4033f464 <outside>
2003: 0008e0 callx8 a8
"""
        def missing_word(address):
            raise ValueError("outside readable ELF")
        edges, unknown = check.linked_calls(text, missing_word)
        self.assertEqual(edges, [])
        self.assertEqual(unknown[0]["kind"], "unreadable-literal")
        with self.assertRaisesRegex(ValueError, "unresolved call"):
            check.verify_edges(self.symbols(), self.expected(), self.edges(), unknown)

    def test_clobbered_register_does_not_reuse_stale_literal(self):
        text = """00005000 <jpeg_enc_open>:
    5000: 000081 l32r a8, 3c001000 <literal>
    5003: 080c movi.n a8, 0
    5005: 0008e0 callx8 a8
"""
        edges, unknown = check.linked_calls(text, lambda address: 0x2000)
        self.assertEqual(edges, [])
        self.assertEqual(len(unknown), 1)

    def test_expected_calls_and_passthrough_are_required(self):
        self.assertEqual(check.verify_edges(self.symbols(), self.expected(), self.edges(), []), self.expected())

    def test_retained_codec_unknown_call_is_rejected_even_after_all_expected_calls(self):
        with self.assertRaisesRegex(ValueError, "unresolved call inside retained codec"):
            check.verify_edges(self.symbols(), self.expected(), self.edges(),
                               [{"caller": "jpeg_enc_open", "address": 0x5060}])

    def test_wrapper_symbol_presence_without_call_is_rejected(self):
        with self.assertRaisesRegex(ValueError, "missing/unrecognized wrapped call"):
            check.verify_edges(self.symbols(), self.expected(), self.edges()[1:], [])

    def test_unwrapped_original_call_is_rejected(self):
        edges = self.edges()
        edges[0]["target"] = 0x1000
        with self.assertRaisesRegex(ValueError, "allocator bypass"):
            check.verify_edges(self.symbols(), self.expected(), edges, [])

    def test_missing_wrap_symbol_is_rejected(self):
        symbols = self.symbols()
        del symbols["__wrap_jpeg_calloc_inner"]
        with self.assertRaisesRegex(ValueError, "missing linked"):
            check.verify_edges(symbols, self.expected(), self.edges(), [])

    def test_recursive_or_unresolved_wrapper_is_rejected(self):
        edges = self.edges()
        edges[1]["target"] = 0x2000
        with self.assertRaisesRegex(ValueError, "missing real passthrough"):
            check.verify_edges(self.symbols(), self.expected(), edges, [])
        with self.assertRaisesRegex(ValueError, "unresolved call"):
            check.verify_edges(self.symbols(), self.expected(), self.edges(),
                               [{"caller": "__wrap_jpeg_calloc", "address": 0x2004}])

    def test_expected_counts_reject_partial_interception(self):
        expected = self.expected()
        expected["jpeg_enc_open"]["jpeg_calloc_inner"] = 2
        with self.assertRaisesRegex(ValueError, "expected 2, got 1"):
            check.verify_edges(self.symbols(), expected, self.edges(), [])

    def test_missing_psram_call_or_extra_wrapper_call_is_rejected(self):
        with self.assertRaisesRegex(ValueError, "missing exact PSRAM"):
            check.verify_edges(self.symbols(), self.expected(), self.edges()[:-1], [])
        with self.assertRaisesRegex(ValueError, "unexpected call"):
            check.verify_edges(self.symbols(), self.expected(), self.edges() + [{
                "caller": "__wrap_jpeg_calloc", "address": 0x2010, "target": 0x9000}], [])

    def test_only_gc_removed_functions_may_be_absent(self):
        expected = self.expected()
        expected["jpeg_dec_open"] = {"jpeg_calloc_inner": 1}
        check.verify_edges(self.symbols(), expected, self.edges(), [])
        symbols = self.symbols()
        symbols["jpeg_dec_open"] = {"address": 0x6000}
        with self.assertRaisesRegex(ValueError, "jpeg_dec_open"):
            check.verify_edges(symbols, expected, self.edges(), [])

    def test_relocation_counter_ignores_duplicate_literal_and_debug_references(self):
        value = """RELOCATION RECORDS FOR [.literal.jpeg_enc_open]:
00000030 R_XTENSA_32 jpeg_calloc_inner
RELOCATION RECORDS FOR [.text.jpeg_enc_open]:
0000006b R_XTENSA_ASM_EXPAND jpeg_calloc_inner
RELOCATION RECORDS FOR [.debug_info]:
00000030 R_XTENSA_32 jpeg_calloc_inner
"""
        self.assertEqual(check.relocation_calls(value), {"jpeg_enc_open": {"jpeg_calloc_inner": 1}})

    def test_archive_function_owners_are_unambiguous(self):
        value = """esp_jpeg_memory.c.obj:     file format elf32-xtensa-le
RELOCATION RECORDS FOR [.text.jpeg_calloc_inner]:
00000012 R_XTENSA_ASM_EXPAND heap_caps_calloc_prefer
esp_jpeg_enc.c.obj:     file format elf32-xtensa-le
RELOCATION RECORDS FOR [.text.jpeg_enc_open]:
0000006b R_XTENSA_ASM_EXPAND jpeg_calloc_inner
"""
        self.assertEqual(check.relocation_owners(value), {
            "jpeg_calloc_inner": "esp_jpeg_memory.c.obj", "jpeg_enc_open": "esp_jpeg_enc.c.obj"})
        with self.assertRaisesRegex(ValueError, "ambiguous"):
            check.relocation_owners(value + "RELOCATION RECORDS FOR [.text.jpeg_calloc_inner]:\n")

    def map_fixture(self):
        archive = TEST_OUTPUT / "libesp_new_jpeg.a"
        symbols = self.symbols()
        names = ("jpeg_enc_open", *check.ALLOCATORS)
        owners = {name: "esp_jpeg_memory.c.obj" for name in names}
        owners["jpeg_enc_open"] = "esp_jpeg_enc.c.obj"
        text = ""
        for name in names:
            symbols[name]["size"] = 0x1c
            # GNU ld wraps long input section names onto the next line.
            text += f" .text.{name}\n   0x{symbols[name]['address']:08x} 0x1c {archive.resolve()}({owners[name]})\n"
        return archive, symbols, owners, text

    def test_map_must_match_function_bytes_and_archive_member(self):
        archive, symbols, owners, text = self.map_fixture()
        result = check.verify_map(text, symbols, self.expected(), owners, archive)
        self.assertEqual(len(result), 5)
        mutations = [text.replace("0x00005000", "0x00005004"), text.replace("0x1c", "0x20", 1),
                     text.replace("esp_jpeg_enc.c.obj", "other.obj"), text.replace("libesp_new_jpeg.a", "replacement.a"),
                     text + text]
        for mutation in mutations:
            with self.subTest(mutation=mutation), self.assertRaises(ValueError):
                check.verify_map(mutation, symbols, self.expected(), owners, archive)

    def test_map_rejects_allocators_removed_from_the_final_elf(self):
        # Actual RTC probe ELF without a screen encoder reference: --gc-sections dropped every
        # allocator and wrapper, which must fail as a named missing function.
        archive, symbols, owners, text = self.map_fixture()
        del symbols["jpeg_calloc"]
        with self.assertRaisesRegex(ValueError, "missing linked JPEG allocator/codec function: jpeg_calloc"):
            check.verify_map(text, symbols, {}, owners, archive)

    def scope_fixture(self):
        symbols = {
            "g_screen_jpeg_scope_active": {"type": 6, "size": 1, "address": 0, "section": 1},
            "_ZN7rodakos25ScreenJpegAllocationScopeC1Ev": {"type": 2, "address": 0x6000},
            "_ZN7rodakos25ScreenJpegAllocationScopeD1Ev": {"type": 2, "address": 0x6100},
        }
        for name, value in (("data_start", 0x3c000000), ("data_end", 0x3c000000),
                            ("bss_start", 0x3c000000), ("bss_end", 0x3c000001)):
            symbols["_thread_local_" + name] = {"address": value}
        elf = SimpleNamespace(symbols=symbols, sections=[{}, {
            "flags": 0x403, "type": 8, "address": 0x3c000000, "size": 1}])
        edges = []
        for index, caller in enumerate((DISPLAY, CAMERA, IMAGE)):
            edges.append({"caller": caller, "address": 0x7000 + index * 0x100, "target": 0x6000})
            edges.append({"caller": caller, "address": 0x7050 + index * 0x100, "target": 0x6100})
        return elf, edges

    def test_reviewed_scope_callers_are_decoded_within_their_own_bounds(self):
        # Actual final ELF after unrelated code moved LoadMemoryImage: the full linear
        # objdump printed its bytes as raw words, so the scope lifetime looked missing.
        symbols = {
            IMAGE: {"type": 2, "address": 0x7000, "size": 0x20},
            CAMERA: {"type": 2, "address": 0x7100, "size": 0x20},
            DISPLAY: {"type": 2, "address": 0x7200, "size": 0x20},
            "_ZN7rodakos9PhotosApp6UpdateEv": {"type": 2, "address": 0x7300, "size": 0x20},
            "_ZN7rodakos12ImageLibrary16IsSupportedImageEv": {"type": 2, "address": 0x7400, "size": 0x20},
            DISPLAY + ".cold": {"type": 2, "address": 0x7500, "size": 0},
            # Similar owners, methods, signatures and unreviewed splits are not callers.
            "_ZN7rodakos19OtherDisplayService19EncodeJpegLookalikeEv": {"type": 2, "address": 0x7600, "size": 0x20},
            "_ZN7rodakos14DisplayService10EncodeJpegEv": {"type": 2, "address": 0x7700, "size": 0x20},
            DISPLAY + ".part.0": {"type": 2, "address": 0x7800, "size": 0x20},
            "_ZZN7rodakos14DisplayService10EncodeJpegEPKhjiiRSt6vectorIhSaIhEEPNS0_13EncodeMetricsEENKUlvE_clEv":
                {"type": 2, "address": 0x7900, "size": 0x20},
        }
        self.assertEqual(check.reviewed_scope_callers(symbols), {IMAGE, CAMERA, DISPLAY})
        name = IMAGE
        text = f"""00007000 <{name}>:
    7000: 004136 entry a1, 32
    7003: 000081 l32r a8, 3c001000 <literal>
    7006: 0008e0 callx8 a8
    7009: 000005 call8 6100 <_ZN7rodakos25ScreenJpegAllocationScopeD1Ev>
    7100: 000005 call8 6000 <outside_bounds>
"""
        edges, unknown = check.linked_calls(text, lambda address: 0x6000, {name: symbols[name]})
        self.assertEqual([edge["target"] for edge in edges], [0x6000, 0x6100])
        self.assertEqual(unknown, [])

    def test_native_tls_scope_records_real_calls_and_alignment(self):
        elf, edges = self.scope_fixture()
        self.assertEqual(check.verify_scope(elf, edges)["per_task_aligned_bytes"], 16)

    def test_merged_progbits_tls_requires_zero_flag(self):
        elf, edges = self.scope_fixture()
        elf.sections[1].update(type=1, offset=0)
        elf.data = b"\0"
        check.verify_scope(elf, edges)
        elf.data = b"\1"
        with self.assertRaisesRegex(ValueError, "constant-zero"):
            check.verify_scope(elf, edges)

    def test_native_tls_requires_properties_and_instruction_access(self):
        elf = SimpleNamespace(symbols={"__wrap_jpeg_calloc": {"address": 0x2000}},
                              sections=[{"name": ".xt.prop", "size": 12}])
        disassembly = "00002000 <__wrap_jpeg_calloc>:\n  2000: e38e70 rur.threadptr a8\n"
        self.assertEqual(check.verify_native_tls(elf, disassembly, []), [0x2000])
        with self.assertRaisesRegex(ValueError, "thread-pointer"):
            check.verify_native_tls(elf, disassembly.replace("rur.threadptr", "movi"), [])
        with self.assertRaisesRegex(ValueError, "unresolved TLS"):
            check.verify_native_tls(elf, disassembly, [{"caller": "__wrap_jpeg_calloc"}])
        elf.sections = []
        with self.assertRaisesRegex(ValueError, "instruction properties"):
            check.verify_native_tls(elf, disassembly, [])

    def test_scope_rejects_wrong_caller_missing_lifetime_and_global_flag(self):
        for mutation in ("wrong-caller", "partial-name", "extra-caller", "missing-exit", "missing-caller",
                         "global-flag", "dynamic-tls", "bad-bounds", "outside-tls", "not-tls-section"):
            with self.subTest(mutation=mutation):
                elf, edges = self.scope_fixture()
                if mutation == "wrong-caller":
                    edges[0]["caller"] = "CameraService"
                elif mutation == "partial-name":
                    edges[2]["caller"] = "_ZN7rodakos13CameraService12StartPreviewEv"
                elif mutation == "extra-caller":
                    edges.append({"caller": "_ZN7rodakos9PhotosApp6UpdateEv", "address": 0x7400, "target": 0x6000})
                elif mutation == "missing-exit":
                    edges.pop()
                elif mutation == "missing-caller":
                    edges = edges[:4]
                elif mutation == "global-flag":
                    elf.symbols["g_screen_jpeg_scope_active"]["type"] = 1
                elif mutation == "dynamic-tls":
                    elf.symbols["__emutls_get_address"] = {"address": 0x8000}
                    elf.symbols["innocent_alias"] = {"address": 0x8000}
                    edges.append({"caller": "__wrap_jpeg_calloc", "address": 0x2004, "target": 0x8000})
                elif mutation == "bad-bounds":
                    elf.symbols["_thread_local_data_end"]["address"] += 16
                elif mutation == "outside-tls":
                    elf.symbols["g_screen_jpeg_scope_active"]["address"] = 8
                elif mutation == "not-tls-section":
                    elf.sections[1]["flags"] = 3
                with self.assertRaises(ValueError):
                    check.verify_scope(elf, edges)

    def test_branch_or_prior_call_cannot_reuse_stale_literal(self):
        for instruction in ("bnez a2, 5010", "call8 1234", "jx a3"):
            text = f"""00005000 <jpeg_enc_open>:
    5000: 000081 l32r a8, 3c001000 <literal>
    5003: 000000 {instruction}
    5006: 0008e0 callx8 a8
"""
            edges, unknown = check.linked_calls(text, lambda address: 0x2000)
            self.assertEqual(len(unknown), 1)
            self.assertFalse(any(edge["target"] == 0x2000 for edge in edges))

    def fixture_identity(self, root):
        component = root / "managed_components/espressif__esp_new_jpeg"
        pins = {}
        for name in check.PINS:
            path = component / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(name.encode())
            pins[name] = check.digest(path)
        (root / "main").mkdir()
        (root / "main/idf_component.yml").write_text('  espressif/esp_new_jpeg: "0.6.1"\n')
        (root / "dependencies.lock").write_text('dependencies:\n  espressif/esp_new_jpeg:\n    component_hash: ' + check.COMPONENT_HASH + '\n    version: 0.6.1\n')
        (root / "sdkconfig").write_text('CONFIG_IDF_TARGET="esp32s3"\nCONFIG_IDF_TARGET_ESP32S3=y\n')
        return component, pins

    def test_identity_mutations_fail_closed(self):
        for mutation in ("target", "idf", "archive", "header", "manifest", "lock", "sdkconfig", "heap-abort"):
            with self.subTest(mutation=mutation), tempfile.TemporaryDirectory(dir=TEST_OUTPUT) as directory:
                root = Path(directory)
                component, pins = self.fixture_identity(root)
                target, idf = "esp32s3", "6.0.2"
                if mutation == "target":
                    target = "esp32p4"
                elif mutation == "idf":
                    idf = "6.0.3"
                elif mutation == "archive":
                    (component / "lib/esp32s3/libesp_new_jpeg.a").write_bytes(b"drift")
                elif mutation == "header":
                    (component / "include/esp_jpeg_common.h").write_bytes(b"drift")
                elif mutation == "manifest":
                    (root / "main/idf_component.yml").write_text('  espressif/esp_new_jpeg: "0.6.2"\n')
                elif mutation == "lock":
                    (root / "dependencies.lock").write_text('dependencies: {}\n')
                elif mutation == "sdkconfig":
                    (root / "sdkconfig").write_text('CONFIG_IDF_TARGET="esp32p4"\n')
                else:
                    with (root / "sdkconfig").open("a") as config:
                        config.write('CONFIG_HEAP_ABORT_WHEN_ALLOCATION_FAILS=y\n')
                with patch.object(check, "PINS", pins), self.assertRaises(ValueError):
                    check.check_identity(root, target, idf)

    def display_fixture(self):
        elf, edges = self.scope_fixture()
        elf.symbols[DISPLAY] = {"type": 2, "address": 0x7000, "size": 0x40}
        return elf, edges[:2]

    def test_lookalike_callers_cannot_stand_in_for_the_real_encoder(self):
        # Reviewer repro: two lifetime edges from a lookalike symbol and no real EncodeJpeg caller.
        lookalikes = {
            "similar-owner": "_ZN7rodakos19OtherDisplayService10EncodeJpegEPKhjiiRSt6vectorIhSaIhEEPNS0_13EncodeMetricsE",
            "similar-method": "_ZN7rodakos14DisplayService19EncodeJpegLookalikeEv",
            "both-similar": "_ZN7rodakos19OtherDisplayService19EncodeJpegLookalikeEv",
            "other-signature": "_ZN7rodakos14DisplayService10EncodeJpegEv",
            "other-namespace": "_ZN5other14DisplayService10EncodeJpegEPKhjiiRSt6vectorIhSaIhEEPNS0_13EncodeMetricsE",
            "unreviewed-split": DISPLAY + ".part.0",
            "cold-split": DISPLAY + ".cold",
            "lambda-inside": "_ZZN7rodakos14DisplayService10EncodeJpegEPKhjiiRSt6vectorIhSaIhEEPNS0_13EncodeMetricsEENKUlvE_clEv",
            "camera-lookalike": "_ZN7rodakos16WebCameraService11CaptureJpegERSt6vectorIhSaIhEEPmPxPNS_20CameraCaptureOutcomeE",
        }
        for context in ("display-encoder", "full"):
            callers = check.SCOPE_CONTEXTS[context]
            for case, name in lookalikes.items():
                with self.subTest(context=context, case=case):
                    elf, edges = self.scope_fixture() if context == "full" else self.display_fixture()
                    elf.symbols.pop(DISPLAY, None)
                    elf.symbols[name] = {"type": 2, "size": 0x80, "address": 0x7000}
                    edges = [dict(edge, caller=name) if edge["caller"] == DISPLAY else edge for edge in edges]
                    self.assertNotIn(name, check.reviewed_scope_callers(elf.symbols, callers))
                    with self.assertRaisesRegex(ValueError, "outside reviewed JPEG codec callers"):
                        check.verify_scope(elf, edges, callers)
            with self.subTest(context=context, case="lookalike-beside-real"):
                elf, edges = self.scope_fixture() if context == "full" else self.display_fixture()
                edges.append(dict(edges[0], caller=lookalikes["similar-owner"], address=0x7500))
                with self.assertRaisesRegex(ValueError, "outside reviewed JPEG codec callers"):
                    check.verify_scope(elf, edges, callers)

    def test_caller_identity_has_no_dynamic_widening(self):
        self.assertEqual(check.REVIEWED_CALLER_SUFFIXES, ())
        self.assertEqual(check.SCOPE_CONTEXTS["display-encoder"], (("DisplayService::EncodeJpeg", DISPLAY),))
        self.assertEqual(check.SCOPE_CONTEXTS["full"], check.SCOPE_CALLERS)
        self.assertEqual(len({identity for _, identity in check.SCOPE_CALLERS}), 3)
        self.assertEqual(check.scope_caller_label(DISPLAY), "DisplayService::EncodeJpeg")
        self.assertIsNone(check.scope_caller_label(DISPLAY, check.SCOPE_CONTEXTS["display-encoder"][:0]))
        self.assertIsNone(check.scope_caller_label(CAMERA, check.SCOPE_CONTEXTS["display-encoder"]))
        with patch.object(check, "REVIEWED_CALLER_SUFFIXES", (".cold",)):
            self.assertEqual(check.scope_caller_label(DISPLAY + ".cold"), "DisplayService::EncodeJpeg")
            self.assertIsNone(check.scope_caller_label(DISPLAY + ".cold.1"))

    def test_display_context_requires_only_the_screen_encoder_scope(self):
        elf, edges = self.display_fixture()
        callers = check.SCOPE_CONTEXTS["display-encoder"]
        self.assertEqual(check.verify_scope(elf, edges, callers)["per_task_aligned_bytes"], 16)
        # The default full context keeps demanding Camera and ImageLibrary on the same ELF.
        with self.assertRaisesRegex(ValueError, "CameraService::CaptureJpeg"):
            check.verify_scope(elf, edges)

    def test_display_context_rejects_missing_or_extra_scope_callers(self):
        callers = check.SCOPE_CONTEXTS["display-encoder"]
        for mutation in ("missing-enter", "missing-exit", "camera-edge", "camera-symbol",
                         "image-symbol", "photos-edge", "global-flag"):
            with self.subTest(mutation=mutation):
                elf, edges = self.display_fixture()
                if mutation == "missing-enter":
                    edges = edges[1:]
                elif mutation == "missing-exit":
                    edges = edges[:1]
                elif mutation == "camera-edge":
                    edges.append({"caller": CAMERA, "address": 0x7100, "target": 0x6000})
                elif mutation == "camera-symbol":
                    elf.symbols[CAMERA] = {"type": 2, "address": 0x7100, "size": 0x20}
                elif mutation == "image-symbol":
                    elf.symbols[IMAGE] = {"type": 2, "address": 0x7200, "size": 0x20}
                elif mutation == "photos-edge":
                    edges.append({"caller": "_ZN7rodakos9PhotosApp6UpdateEv", "address": 0x7400,
                                  "target": 0x6100})
                else:
                    elf.symbols["g_screen_jpeg_scope_active"]["type"] = 1
                with self.assertRaises(ValueError):
                    check.verify_scope(elf, edges, callers)

    def test_display_context_keeps_wrapper_and_encoder_checks(self):
        # The context narrows only scope callers: all four originals, wrappers, exact heap calls
        # and jpeg_enc_open stay mandatory.
        with self.assertRaisesRegex(ValueError, "open allocation caller was not verified"):
            check.verify_edges(self.symbols(), {}, [e for e in self.edges() if e["caller"] != "jpeg_enc_open"], [])
        symbols = self.symbols()
        del symbols["jpeg_calloc_align"]
        with self.assertRaisesRegex(ValueError, "missing linked"):
            check.verify_edges(symbols, self.expected(), self.edges(), [])

    def test_scope_context_resolution_is_explicit_and_bound_to_the_probe_manifest(self):
        canonical = REPO / check.DISPLAY_PROBE_MANIFEST
        self.assertEqual(check.resolve_scope_context(REPO, None, None), ("full", check.SCOPE_CALLERS))
        self.assertEqual(check.resolve_scope_context(REPO, "full", None)[1], check.SCOPE_CALLERS)
        self.assertEqual(check.resolve_scope_context(REPO, "display-encoder", canonical),
                         ("display-encoder", (("DisplayService::EncodeJpeg", DISPLAY),)))
        manifest = json.loads(canonical.read_text(encoding="utf-8"))
        with tempfile.TemporaryDirectory(dir=TEST_OUTPUT) as directory:
            root = Path(directory)
            copy = root / "tests/product_compose/fixtures/rtc_display_probe/product.json"
            copy.parent.mkdir(parents=True)
            copy.write_text(json.dumps(manifest), encoding="utf-8")
            cases = {
                "unknown": ("camera-only", canonical, REPO),
                "camera-free-name": ("display", canonical, REPO),
                "missing-manifest": ("display-encoder", None, REPO),
                "full-with-manifest": ("full", canonical, REPO),
                "same-name-elsewhere": ("display-encoder", copy, REPO),
                "nonexistent": ("display-encoder", root / "absent.json", REPO),
            }
            for name, (context, product, repo) in cases.items():
                with self.subTest(case=name), self.assertRaises((ValueError, OSError)):
                    check.resolve_scope_context(repo, context, product)
            for name, change in (("camera", {"features": ["jpeg_alloc", "ui", "rtc", "camera"]}),
                                 ("apps", {"features": ["jpeg_alloc", "ui", "rtc", "apps"]}),
                                 ("short", {"features": ["ui", "rtc"]}),
                                 ("duplicate", {"features": ["jpeg_alloc", "ui", "rtc", "ui"]}),
                                 ("product", {"product": "ci_other"}),
                                 ("bigsmart-board", {"board": "rymcu_bigsmart"}),
                                 ("other-board", {"board": "rymcu_esp32_devkitc"}),
                                 ("missing-board", {"board": None}),
                                 ("sources", {"sources": ["main/other.cc"]}),
                                 ("absolute-sources", {"sources": [str(REPO / "main/main.cc")]})):
                with self.subTest(recipe=name):
                    copy.write_text(json.dumps(dict(manifest, **change)), encoding="utf-8")
                    with self.assertRaises(ValueError):
                        check.resolve_scope_context(root, "display-encoder", copy)
            (copy.parent / "main").mkdir()
            (copy.parent / "main/app_main.cc").write_text("// probe\n", encoding="utf-8")
            copy.write_text(json.dumps(manifest), encoding="utf-8")
            self.assertEqual(check.resolve_scope_context(root, "display-encoder", copy)[0], "display-encoder")
            copy.write_text(json.dumps(manifest)[:-1] + ', "features": ["ui"]}', encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "repeats"):
                check.resolve_scope_context(root, "display-encoder", copy)
            copy.write_text(json.dumps(manifest)[:-1] + ', "extra": NaN}', encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "non-JSON"):
                check.resolve_scope_context(root, "display-encoder", copy)
            copy.write_text(json.dumps(manifest), encoding="utf-8")
            (copy.parent / "main/app_main.cc").unlink()
            with self.assertRaisesRegex(ValueError, "probe source"):
                check.resolve_scope_context(root, "display-encoder", copy)

    def test_scope_context_rejects_aliases_and_redirected_fixture(self):
        canonical = REPO / check.DISPLAY_PROBE_MANIFEST
        manifest = canonical.read_text(encoding="utf-8")
        with tempfile.TemporaryDirectory(dir=TEST_OUTPUT) as directory:
            root = Path(directory)
            spelled = {
                "dotted": REPO / "tests/product_compose/fixtures/../fixtures/rtc_display_probe/product.json",
                "directory": canonical.parent,
                "sibling": REPO / "tests/product_compose/fixtures/mid_ui_apps_probe/product.json",
            }
            for case, product in spelled.items():
                with self.subTest(case=case), self.assertRaises((ValueError, OSError)):
                    check.resolve_scope_context(REPO, "display-encoder", product)
            fake = root / "outside/rtc_display_probe/product.json"
            fake.parent.mkdir(parents=True)
            fake.write_text(manifest, encoding="utf-8")
            (fake.parent / "main").mkdir()
            (fake.parent / "main/app_main.cc").write_text("// probe\n", encoding="utf-8")
            try:
                (root / "alias.json").symlink_to(canonical)
                relocated = root / "relocated" / check.DISPLAY_PROBE_MANIFEST
                relocated.parent.mkdir(parents=True)
                (relocated.parent / "main").mkdir()
                (relocated.parent / "main/app_main.cc").write_text("// probe\n", encoding="utf-8")
                relocated.symlink_to(fake)
                linked_root = root / "linked"
                (linked_root / "tests/product_compose/fixtures").mkdir(parents=True)
                (linked_root / "tests/product_compose/fixtures/rtc_display_probe").symlink_to(
                    fake.parent, target_is_directory=True)
            except OSError as error:
                self.skipTest(f"symlinks unavailable: {error}")
            cases = {
                "selected-alias": (REPO, root / "alias.json"),
                "canonical-file-redirected": (root / "relocated", relocated),
                "canonical-directory-redirected": (
                    linked_root, linked_root / check.DISPLAY_PROBE_MANIFEST),
            }
            for case, (repo, product) in cases.items():
                with self.subTest(case=case), self.assertRaisesRegex(ValueError, "outside|link|redirected"):
                    check.resolve_scope_context(repo, "display-encoder", product)

    def redirected_source_fixture(self, root):
        """The complete fixture with only main/ moved out and linked back, source bytes unchanged."""
        fixture = probe_fixture_copy(root / "repo")
        outside = root / "outside-main"
        shutil.move(str(fixture.parent / "main"), outside)
        try:
            link_directory(fixture.parent / "main", outside)
        except (OSError, subprocess.CalledProcessError) as error:
            self.skipTest(f"directory links unavailable: {error}")
        self.assertTrue((fixture.parent / "main/app_main.cc").is_file())
        self.assertEqual((fixture.parent / "main/app_main.cc").read_bytes(),
                         (REPO / check.DISPLAY_PROBE_MANIFEST).parent.joinpath("main/app_main.cc").read_bytes())
        return root / "repo", fixture

    def test_scope_context_binds_every_source_level_to_the_repository(self):
        with tempfile.TemporaryDirectory(dir=TEST_OUTPUT) as directory:
            root = Path(directory)
            repo = root / "intact"
            fixture = probe_fixture_copy(repo)
            self.assertEqual(check.resolve_scope_context(repo, "display-encoder", fixture)[0], "display-encoder")
            repo, fixture = self.redirected_source_fixture(root / "main-linked")
            with self.assertRaisesRegex(ValueError, "probe source path is a link: .*main$"):
                check.resolve_scope_context(repo, "display-encoder", fixture)
            repo = root / "main-missing"
            fixture = probe_fixture_copy(repo)
            shutil.rmtree(fixture.parent / "main")
            with self.assertRaisesRegex(ValueError, "probe source path is missing: .*main$"):
                check.resolve_scope_context(repo, "display-encoder", fixture)
            repo = root / "source-directory"
            fixture = probe_fixture_copy(repo)
            (fixture.parent / "main/app_main.cc").unlink()
            (fixture.parent / "main/app_main.cc").mkdir()
            with self.assertRaisesRegex(ValueError, "probe source is not a file"):
                check.resolve_scope_context(repo, "display-encoder", fixture)
            repo = root / "source-file-linked"
            fixture = probe_fixture_copy(repo)
            outside = root / "outside-app_main.cc"
            shutil.move(str(fixture.parent / "main/app_main.cc"), outside)
            try:
                (fixture.parent / "main/app_main.cc").symlink_to(outside)
            except OSError as error:
                self.skipTest(f"file symlinks unavailable: {error}")
            with self.assertRaisesRegex(ValueError, "probe source path is a link: .*app_main.cc$"):
                check.resolve_scope_context(repo, "display-encoder", fixture)

    def test_source_level_realpath_must_stay_inside_the_repository(self):
        with tempfile.TemporaryDirectory(dir=TEST_OUTPUT) as directory:
            repo = Path(directory) / "repo"
            fixture = probe_fixture_copy(repo)
            main = fixture.parent / "main"
            real_resolve = Path.resolve

            def drifted(self, strict=False):
                resolved = real_resolve(self, strict=strict)
                return Path(directory) / "elsewhere/main" if self == main else resolved

            with patch.object(Path, "resolve", drifted), \
                    self.assertRaisesRegex(ValueError, "probe source path is redirected: .*main$"):
                check.resolve_scope_context(repo, "display-encoder", fixture)

    def test_cli_rejects_a_redirected_probe_source_before_any_audit(self):
        with tempfile.TemporaryDirectory(dir=TEST_OUTPUT) as directory:
            repo, fixture = self.redirected_source_fixture(Path(directory))
            for extra in ([], ["--elf", str(repo / "absent.elf"), "--map", str(repo / "absent.map")]):
                with self.subTest(linked=bool(extra)):
                    result = subprocess.run(
                        [sys.executable, "-I", str(REPO / "tools/check_screen_jpeg_allocator.py"),
                         "--repo", str(repo), "--tool-prefix", "missing-", "--target", "esp32s3",
                         "--idf-version", "6.0.2", "--scope-context", "display-encoder",
                         "--scope-product-json", str(fixture), *extra],
                        capture_output=True, text=True, check=False)
                    self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
                    report = json.loads(result.stdout)
                    self.assertFalse(report["success"])
                    self.assertRegex(report["error"], "probe source path is a link: .*main$")

    def test_cli_rejects_unknown_or_unbound_context_before_any_audit(self):
        for extra in (["--scope-context", "bogus"], ["--scope-context", "display-encoder"],
                      ["--scope-context", "display-encoder", "--scope-product-json",
                       str(REPO / "products/env_display_node/product.json")]):
            with self.subTest(extra=extra):
                result = subprocess.run(
                    [sys.executable, "-I", str(REPO / "tools/check_screen_jpeg_allocator.py"),
                     "--repo", str(REPO), "--tool-prefix", "missing-", "--target", "esp32s3",
                     "--idf-version", "6.0.2", *extra], capture_output=True, text=True, check=False)
                self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
                report = json.loads(result.stdout)
                self.assertFalse(report["success"])
                self.assertIn("scope context", report["error"])


CMAKE_STUBS = r"""
cmake_minimum_required(VERSION 3.16)
set(PROJECT_NAME rodakos)
set(CMAKE_OBJDUMP "/toolchain/xtensa-esp32s3-elf-objdump")
set(IDF_TARGET esp32s3)
set(IDF_VERSION_MAJOR 6)
set(IDF_VERSION_MINOR 0)
set(IDF_VERSION_PATCH 2)
function(idf_build_get_property var name)
    set(${var} "${JPEG_TEST_${name}}" PARENT_SCOPE)
endfunction()
function(idf_component_get_property var component name)
    set(dirs ${JPEG_TEST_COMPONENT_DIRS})
    set(value "")
    foreach(pair IN LISTS dirs)
        string(REPLACE "=" ";" pair "${pair}")
        list(GET pair 0 key)
        if(key STREQUAL component)
            list(GET pair 1 value)
        endif()
    endforeach()
    set(${var} "${value}" PARENT_SCOPE)
endfunction()
function(set_property)
endfunction()
function(execute_process)
    cmake_parse_arguments(EP "" "RESULT_VARIABLE;OUTPUT_VARIABLE;ERROR_VARIABLE" "COMMAND" ${ARGN})
    string(REPLACE ";" "|" joined "${EP_COMMAND}")
    message(STATUS "AUDIT_COMMAND=${joined}")
    set(${EP_RESULT_VARIABLE} 0 PARENT_SCOPE)
endfunction()
function(add_custom_command)
endfunction()
include("${JPEG_TEST_SCRIPT}")
message(STATUS "AUDIT_CONFIGURED")
"""

# Component directories as the real RTC probe's project_description.json resolved them.
PROBE_COMPONENT_DIRS = {
    "main": "main", "rodakos_core": "components/rodakos_core", "rodakos_ui": "rodakos_modules/rodakos_ui",
    "rodakos_fonts": "rodakos_modules/rodakos_fonts", "rodakos_rtc": "rodakos_modules/rodakos_rtc",
    "esp_peer": "rodakos_modules/esp_peer", "rodakos_jpeg_alloc": "rodakos_modules/rodakos_jpeg_alloc",
    "espressif__esp_new_jpeg": "managed_components/espressif__esp_new_jpeg",
    "lvgl__lvgl": "managed_components/lvgl__lvgl",
}


def _cmake_list(name):
    text = (REPO / "cmake/screen_jpeg_allocator.cmake").read_text(encoding="utf-8")
    start = text.index(f"set({name}\n") + len(f"set({name}\n")
    return text[start:text.index(")", start)].split()


# The closed graph of the standard ESP-IDF 6.0.2 RTC probe configure (its project_description.json):
# 136 SDK members at IDF components/<name> and 27 repository, generated or managed members.
STANDARD_SDK_COMPONENTS = _cmake_list("jpeg_display_probe_sdk_components")
STANDARD_PROJECT_DIRS = dict(item.split("=", 1) for item in _cmake_list("jpeg_display_probe_project_components"))
STANDARD_COMPONENTS = sorted(STANDARD_SDK_COMPONENTS + list(STANDARD_PROJECT_DIRS))


class CMakeContextTests(unittest.TestCase):
    """Run the unmodified cmake/screen_jpeg_allocator.cmake in script mode with the resolved build
    properties a real project() would publish, and read the audit command it would execute."""

    BASE_COMPONENTS = STANDARD_COMPONENTS
    PROBE = "ci_rtc_display_probe"
    BOARD = "rymcu_esp32s3_devkitc_1"
    RECIPE = "jpeg_alloc,ui,rtc"

    def setUp(self):
        self.cmake = shutil.which("cmake")
        if self.cmake is None:
            self.skipTest("cmake is required to run the JPEG audit context derivation")

    IDF = TEST_OUTPUT / "esp-idf-6.0.2"

    def standard_dirs(self, root):
        dirs = {name: f"{self.IDF.as_posix()}/components/{name}" for name in STANDARD_SDK_COMPONENTS}
        dirs.update({name: f"{root.as_posix()}/{relative}" for name, relative in STANDARD_PROJECT_DIRS.items()})
        return dirs

    def configure(self, project, *, product_json="", product="", features="", components=None,
                  aliases=None, product_dir=None, board="rymcu_bigsmart", component_root=None,
                  component_dirs=None, idf_path=None):
        script = Path(tempfile.mkdtemp(dir=TEST_OUTPUT)) / "run.cmake"
        script.write_text(CMAKE_STUBS, encoding="utf-8")
        if product_dir is None:
            product_dir = Path(product_json).parent.as_posix() if product_json else ""
        dirs = component_dirs if component_dirs is not None else self.standard_dirs(component_root or project)
        components = self.BASE_COMPONENTS if components is None else components
        if aliases is None:
            aliases = [f"idf::{name}" for name in components]
        values = {
            "PROJECT_DIR": project.as_posix(), "CMAKE_BINARY_DIR": (project / "build").as_posix(),
            "JPEG_TEST_SCRIPT": (REPO / "cmake/screen_jpeg_allocator.cmake").as_posix(),
            "JPEG_TEST_PYTHON": "python", "JPEG_TEST_EXECUTABLE": "rodakos.elf",
            "JPEG_TEST_SDKCONFIG": (project / "sdkconfig").as_posix(),
            "JPEG_TEST_RODAKOS_PRODUCT_JSON": product_json, "JPEG_TEST_RODAKOS_PRODUCT": product,
            "JPEG_TEST_RODAKOS_FEATURES_CSV": features,
            "JPEG_TEST_BUILD_COMPONENTS": ";".join(components),
            "JPEG_TEST_BUILD_COMPONENT_ALIASES": ";".join(aliases),
            "JPEG_TEST_IDF_PATH": (self.IDF.as_posix() if idf_path is None else idf_path),
            "JPEG_TEST_RODAKOS_PRODUCT_DIR": product_dir,
            "JPEG_TEST_RODAKOS_BOARD": board,
            "JPEG_TEST_COMPONENT_DIRS": ";".join(f"{key}={value}" for key, value in dirs.items()),
        }
        command = [self.cmake, *[f"-D{key}={value}" for key, value in values.items()], "-P", str(script)]
        result = subprocess.run(command, capture_output=True, text=True, check=False)
        output = result.stdout + result.stderr
        audits = [line.split("AUDIT_COMMAND=", 1)[1].split("|") for line in output.splitlines()
                  if "AUDIT_COMMAND=" in line]
        return result.returncode, output, audits

    def probe(self, root=REPO):
        return (root / check.DISPLAY_PROBE_MANIFEST).as_posix()

    def probe_args(self, root=REPO, **changes):
        arguments = dict(product_json=self.probe(root), product=self.PROBE, features=self.RECIPE,
                         board=self.BOARD)
        arguments.update(changes)
        return arguments

    def assertFullContext(self, code, output, audits):
        self.assertEqual(code, 0, output)
        self.assertEqual(len(audits), 1, output)
        self.assertFalse([arg for arg in audits[0] if arg.startswith("--scope")], audits[0])

    def assertDisplayContext(self, code, output, audits, root=REPO):
        self.assertEqual(code, 0, output)
        self.assertEqual(len(audits), 1, output)
        index = audits[0].index("--scope-context")
        self.assertEqual(audits[0][index:index + 4],
                         ["--scope-context", "display-encoder", "--scope-product-json", self.probe(root)])

    def assertRefused(self, code, output, audits, reason=""):
        self.assertNotEqual(code, 0, output)
        self.assertIn("JPEG audit context refused", output)
        self.assertIn(reason, " ".join(output.split()))
        self.assertEqual(audits, [])

    def test_bigsmart_and_products_keep_the_full_context(self):
        self.assertFullContext(*self.configure(REPO, features="storage,usb_msc,jpeg_alloc,ui,audio,voice,camera,rtc,apps"))
        self.assertFullContext(*self.configure(
            REPO, product_json=(REPO / "products/env_display_node/product.json").as_posix(),
            product="env_display_node", features="iot_kit,ui", board=self.BOARD))
        self.assertFullContext(*self.configure(
            REPO, product_json=(REPO / "tests/product_compose/fixtures/mid_ui_apps_probe/product.json").as_posix(),
            product="ci_mid_ui_apps_probe", features="ui,apps", board=self.BOARD))

    def test_only_the_canonical_probe_selects_the_display_context(self):
        self.assertDisplayContext(*self.configure(REPO, **self.probe_args()))
        # The same build properties the real RTC probe cache recorded, with Windows drive casing.
        if sys.platform == "win32":
            upper = self.probe().replace(self.probe()[0], self.probe()[0].upper(), 1)
            self.assertDisplayContext(*self.configure(REPO, **self.probe_args(product_json=upper)))

    def test_probe_recipe_board_or_graph_mismatch_fails_configure(self):
        cases = {
            "camera-feature": (dict(features="jpeg_alloc,ui,rtc,camera"), "recipe"),
            "apps-feature": (dict(features="jpeg_alloc,ui,rtc,apps"), "recipe"),
            "short-recipe": (dict(features="ui,rtc"), "recipe"),
            "duplicate-feature": (dict(features="jpeg_alloc,ui,rtc,ui"), "recipe"),
            "empty-feature": (dict(features="jpeg_alloc,ui,,rtc"), "recipe"),
            "product-name": (dict(product="ci_other_probe"), "product"),
            "bigsmart-board": (dict(board="rymcu_bigsmart"), "board"),
            "other-board": (dict(board="rymcu_esp32_devkitc"), "board"),
            "empty-board": (dict(board=""), "board"),
            "empty-graph": (dict(components=[]), "empty resolved"),
            "no-product-dir": (dict(product_dir=""), "manifest and product directory"),
            "foreign-product-dir": (dict(product_dir=(REPO / "products/env_display_node").as_posix()), "imitates"),
            "sibling-product-dir": (dict(product_dir=(
                REPO / "tests/product_compose/fixtures/mid_ui_apps_probe").as_posix()), "imitates"),
        }
        for component in PROBE_COMPONENT_DIRS:
            cases[f"graph-lacks-{component}"] = (
                dict(components=[c for c in self.BASE_COMPONENTS if c != component]), "lacks")
        for component in ("rodakos_camera", "rodakos_apps", "rodak_appearance", "rodakos_audio",
                          "rodakos_voice", "rodakos_storage", "rodakos_usb_msc", "rodakos_iot_kit",
                          "espressif__esp_video", "espressif__esp_cam_sensor", "espressif__esp_sccb_intf",
                          "espressif__usb_host_uvc", "espressif__esp32-camera", "quirc", "esp_video"):
            cases[f"graph-{component}"] = (dict(components=self.BASE_COMPONENTS + [component]), component)
        for alias in ("idf::rodakos_camera", "idf::rodakos_apps", "idf::espressif__esp_video",
                      "espressif::esp_cam_sensor"):
            cases[f"alias-{alias}"] = (dict(aliases=[f"idf::{c}" for c in self.BASE_COMPONENTS] + [alias]), alias)
        for name, (change, reason) in cases.items():
            with self.subTest(case=name):
                self.assertRefused(*self.configure(REPO, **self.probe_args(**change)), reason)

    def test_resolved_components_must_be_the_real_modules(self):
        with tempfile.TemporaryDirectory(dir=TEST_OUTPUT) as directory:
            elsewhere = Path(directory)
            for component in ("rodakos_ui", "rodakos_rtc", "rodakos_jpeg_alloc", "espressif__esp_new_jpeg"):
                with self.subTest(component=component):
                    dirs = self.standard_dirs(REPO)
                    dirs[component] = (elsewhere / component).as_posix()
                    self.assertRefused(*self.configure(REPO, **self.probe_args(component_dirs=dirs)), component)
            with self.subTest(component="unresolved"):
                dirs = self.standard_dirs(REPO)
                del dirs["rodakos_rtc"]
                self.assertRefused(*self.configure(REPO, **self.probe_args(component_dirs=dirs)), "rodakos_rtc")

    def test_probe_graph_is_closed_over_reviewed_members_and_sources(self):
        self.assertEqual((len(STANDARD_SDK_COMPONENTS), len(STANDARD_PROJECT_DIRS)), (136, 27))
        self.assertFalse(set(STANDARD_SDK_COMPONENTS) & set(STANDARD_PROJECT_DIRS))
        for name, relative in PROBE_COMPONENT_DIRS.items():
            self.assertEqual(STANDARD_PROJECT_DIRS[name], relative)
        with tempfile.TemporaryDirectory(dir=TEST_OUTPUT) as directory:
            elsewhere = Path(directory)
            unlisted = {
                "external-library": ("unreviewed_ci_component", (elsewhere / "unreviewed_ci_component").as_posix()),
                "repo-release-diag": ("rodakos_release_diag", (REPO / "rodakos_modules/rodakos_release_diag").as_posix()),
                "repo-board-member": ("esp_lcd_touch_ft5x06", (
                    REPO / "components/rodakos_hal_boards/boards/rymcu/rymcu_bigsmart/components/x").as_posix()),
                "sdk-unlisted": ("esp_driver_usb_host", f"{self.IDF.as_posix()}/components/esp_driver_usb_host"),
            }
            for case, (name, path) in unlisted.items():
                with self.subTest(case=case):
                    dirs = dict(self.standard_dirs(REPO), **{name: path})
                    self.assertRefused(*self.configure(REPO, **self.probe_args(
                        components=self.BASE_COMPONENTS + [name], component_dirs=dirs)),
                        f"unreviewed component '{name}'")
            misplaced = {
                "repo-json-external": ("json", (elsewhere / "json").as_posix()),
                "generated-elsewhere": ("gen_bmgr_codes", (elsewhere / "gen_bmgr_codes").as_posix()),
                "managed-in-repo-components": ("espressif__mqtt", (REPO / "components/espressif__mqtt").as_posix()),
                "pca9557-other-board": ("esp_io_expander_pca9557", (
                    REPO / "components/rodakos_hal_boards/boards/rymcu/rymcu_esp32s3_devkitc_1/components/"
                    "esp_io_expander_pca9557").as_posix()),
                "sdk-in-repo": ("freertos", (REPO / "components/freertos").as_posix()),
                "sdk-other-idf": ("esp_lcd", (elsewhere / "esp-idf/components/esp_lcd").as_posix()),
                "sdk-nested": ("lwip", f"{self.IDF.as_posix()}/components/bt/lwip"),
                "project-under-sdk": ("rodakos_core", f"{self.IDF.as_posix()}/components/rodakos_core"),
                "unresolved-sdk": ("heap", ""),
            }
            for case, (name, path) in misplaced.items():
                with self.subTest(case=case):
                    dirs = dict(self.standard_dirs(REPO), **{name: path})
                    self.assertRefused(*self.configure(REPO, **self.probe_args(component_dirs=dirs)),
                                       f"component '{name}' resolves to")
            for case, change, reason in (
                    ("no-idf-path", dict(idf_path=""), "IDF_PATH"),
                    ("duplicate-member", dict(components=self.BASE_COMPONENTS + ["freertos"]), "duplicates"),
                    ("alias-short", dict(aliases=[f"idf::{c}" for c in self.BASE_COMPONENTS[1:]]), "pair"),
                    ("alias-foreign", dict(aliases=[f"idf::{c}" for c in self.BASE_COMPONENTS[1:]] +
                                           ["idf::unreviewed_ci_component"]), "names no resolved"),
                    ("alias-prefix", dict(aliases=[f"other::{c}" for c in self.BASE_COMPONENTS]), "names no resolved")):
                with self.subTest(case=case):
                    self.assertRefused(*self.configure(REPO, **self.probe_args(**change)), reason)

    def test_closed_graph_applies_only_to_the_probe(self):
        components = self.BASE_COMPONENTS + ["unreviewed_ci_component", "rodakos_camera", "rodakos_apps"]
        self.assertFullContext(*self.configure(REPO, features="storage,usb_msc,jpeg_alloc,ui,audio,voice,camera,rtc,apps",
                                               components=components, component_dirs={}, idf_path=""))

    def test_probe_identity_without_manifest_is_refused_not_downgraded(self):
        for name, change in {"name-only": dict(product_json="", product_dir=""),
                             "dir-only": dict(product_json="", product="ci_other",
                                              product_dir=self.probe().rsplit("/", 1)[0]),
                             "json-only": dict(product="ci_other", product_dir="")}.items():
            with self.subTest(case=name):
                code, output, audits = self.configure(REPO, **self.probe_args(**change))
                self.assertRefused(code, output, audits)

    def test_lexical_aliases_of_the_probe_are_refused(self):
        aliases = {
            "dotted": (REPO / "tests/product_compose/fixtures/../fixtures/rtc_display_probe/product.json").as_posix(),
            "sibling": (REPO / "tests/product_compose/fixtures/mid_ui_apps_probe/../rtc_display_probe/"
                        "product.json").as_posix(),
        }
        for name, spelled in aliases.items():
            with self.subTest(case=name):
                self.assertRefused(*self.configure(REPO, **self.probe_args(
                    product_json=spelled, product_dir=self.probe().rsplit("/", 1)[0])), "imitates")
        with self.subTest(case="dotted-dir"):
            self.assertRefused(*self.configure(REPO, **self.probe_args(product_dir=(
                REPO / "tests/product_compose/fixtures/../fixtures/rtc_display_probe").as_posix())), "imitates")

    def test_same_named_probe_elsewhere_is_refused_not_downgraded(self):
        with tempfile.TemporaryDirectory(dir=TEST_OUTPUT) as directory:
            fake = Path(directory) / "rtc_display_probe/product.json"
            fake.parent.mkdir()
            shutil.copyfile(REPO / check.DISPLAY_PROBE_MANIFEST, fake)
            for product in (self.PROBE, "ci_other"):
                with self.subTest(product=product):
                    self.assertRefused(*self.configure(
                        REPO, product_json=fake.as_posix(), product=product, features=self.RECIPE,
                        board=self.BOARD), "imitates")
            with self.subTest(case="canonical-json-foreign-dir"):
                self.assertRefused(*self.configure(REPO, **self.probe_args(
                    product_dir=fake.parent.as_posix())), "imitates")

    def copied_project(self, root, manifest_change=None):
        fixture = root / "project/tests/product_compose/fixtures/rtc_display_probe"
        (fixture / "main").mkdir(parents=True)
        manifest = json.loads((REPO / check.DISPLAY_PROBE_MANIFEST).read_text(encoding="utf-8"))
        manifest.update(manifest_change or {})
        (fixture / "product.json").write_text(json.dumps(manifest), encoding="utf-8")
        (fixture / "main/app_main.cc").write_text("// probe\n", encoding="utf-8")
        return root / "project"

    def test_manifest_board_and_fields_are_checked_in_cmake(self):
        with tempfile.TemporaryDirectory(dir=TEST_OUTPUT) as directory:
            project = self.copied_project(Path(directory))
            self.assertDisplayContext(*self.configure(project, **self.probe_args(project)), root=project)
            cases = {
                "manifest-bigsmart": ({"board": "rymcu_bigsmart"}, self.BOARD, "board"),
                "both-bigsmart": ({"board": "rymcu_bigsmart"}, "rymcu_bigsmart", "board"),
                "both-other-devkit": ({"board": "rymcu_esp32_devkitc"}, "rymcu_esp32_devkitc", "board"),
                "manifest-product": ({"product": "ci_other"}, self.BOARD, "product"),
                "manifest-recipe": ({"features": ["jpeg_alloc", "ui", "rtc", "camera"]}, self.BOARD, "recipe"),
                "manifest-sources": ({"sources": ["main/other.cc"]}, self.BOARD, "sources"),
                "manifest-two-sources": ({"sources": ["main/app_main.cc", "main/x.cc"]}, self.BOARD, "sources"),
            }
            for name, (change, board, reason) in cases.items():
                with self.subTest(case=name):
                    project = self.copied_project(Path(directory) / name, change)
                    self.assertRefused(*self.configure(project, **self.probe_args(project, board=board)), reason)

    def test_redirected_fixture_paths_are_refused(self):
        canonical = REPO / check.DISPLAY_PROBE_MANIFEST
        with tempfile.TemporaryDirectory(dir=TEST_OUTPUT) as directory:
            root = Path(directory)
            outside = self.copied_project(root / "outside")
            outside_fixture = outside / "tests/product_compose/fixtures/rtc_display_probe"
            relocated = root / "relocated"
            (relocated / "tests/product_compose/fixtures/rtc_display_probe").mkdir(parents=True)
            linked = root / "linked"
            (linked / "tests/product_compose/fixtures").mkdir(parents=True)
            try:
                (root / "alias.json").symlink_to(canonical)
                (root / "alias-dir").symlink_to(canonical.parent, target_is_directory=True)
                (relocated / check.DISPLAY_PROBE_MANIFEST).symlink_to(outside_fixture / "product.json")
                (relocated / "tests/product_compose/fixtures/rtc_display_probe/main").symlink_to(
                    outside_fixture / "main", target_is_directory=True)
                (linked / "tests/product_compose/fixtures/rtc_display_probe").symlink_to(
                    outside_fixture, target_is_directory=True)
            except OSError as error:
                self.skipTest(f"symlinks unavailable: {error}")
            cases = {
                "selected-alias": (REPO, dict(product_json=(root / "alias.json").as_posix(),
                                              product_dir=canonical.parent.as_posix())),
                "selected-dir-alias": (REPO, dict(product_dir=(root / "alias-dir").as_posix())),
                "both-aliased": (REPO, dict(product_json=(root / "alias-dir/product.json").as_posix())),
                "canonical-file-redirected": (relocated, {}),
                "canonical-directory-redirected": (linked, {}),
            }
            for name, (project, change) in cases.items():
                with self.subTest(case=name):
                    code, output, audits = self.configure(project, **self.probe_args(project, **change),
                                                          component_root=REPO)
                    self.assertRefused(code, output, audits)

    def test_no_cache_or_environment_override_exists(self):
        text = (REPO / "cmake/screen_jpeg_allocator.cmake").read_text(encoding="utf-8")
        context = text[text.index("jpeg_display_probe_manifest"):]
        self.assertNotIn("CACHE", context[: context.index("set(jpeg_audit_command")])
        self.assertNotIn("$ENV{", text)
        self.assertEqual(text.count("--scope-context"), 1)


if __name__ == "__main__":
    unittest.main()
