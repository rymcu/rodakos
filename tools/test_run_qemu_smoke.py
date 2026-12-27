#!/usr/bin/env python3
"""Unit tests for tools/run_qemu_smoke.py."""

from __future__ import annotations

import json
import os
from pathlib import Path
import struct
import tempfile
import textwrap
import time
import unittest

try:
    import run_qemu_smoke as smoke
except ModuleNotFoundError:
    from tools import run_qemu_smoke as smoke


VALID_METRICS = (
    "RODAKOS_QEMU_SMOKE_METRICS rounds=100 busy_rejections=100 inflight_replays=100 "
    "coalesced_batches=100 runtime_coalesced=100 heap_integrity=1 "
    "sensor_sequence=1 sensor_offline=1 stack_min_free=4288 actor_lowest_stack=4160"
)


def _pack_partition_entry(
    ptype: int,
    subtype: int,
    offset: int,
    size: int,
    label: str,
    flags: int = 0,
) -> bytes:
    raw_label = label.encode("ascii")[:15].ljust(16, b"\x00")
    return struct.pack(
        "<HBBII16sI",
        smoke.PARTITION_MAGIC,
        ptype,
        subtype,
        offset,
        size,
        raw_label,
        flags,
    )


def _make_4m_ab_partition_table() -> bytes:
    entries = [
        _pack_partition_entry(0x01, 0x02, 0x9000, 0x6000, "nvs"),
        _pack_partition_entry(0x01, 0x00, 0xF000, 0x2000, "otadata"),
        _pack_partition_entry(0x01, 0x01, 0x11000, 0x1000, "phy_init"),
        _pack_partition_entry(0x00, 0x10, 0x20000, 0x1D0000, "ota_0"),
        _pack_partition_entry(0x00, 0x11, 0x1F0000, 0x1D0000, "ota_1"),
        _pack_partition_entry(0x01, 0x03, 0x3C0000, 0x10000, "coredump"),
    ]
    end_marker = struct.pack("<H30s", smoke.PARTITION_END_MAGIC, b"\xff" * 30)
    blob = b"".join(entries) + end_marker
    return blob.ljust(0xC00, b"\xff")


def _populate_synthetic_build_dir(
    build_dir: Path,
    *,
    chip: str = "esp32s3",
    app_size: int = 4096,
    app_offset_hex: str = "0x20000",
    flash_files_override: dict[str, str] | None = None,
) -> dict[str, bytes]:
    (build_dir / "bootloader").mkdir(parents=True, exist_ok=True)
    (build_dir / "partition_table").mkdir(parents=True, exist_ok=True)

    bootloader_bytes = b"\xe9\x01\x02\x20" + b"BOOT" * 64
    part_bytes = _make_4m_ab_partition_table()
    otadata_bytes = b"\x01\x00\x00\x00" + b"\xff" * (0x2000 - 4)
    app_bytes = b"\xe9\x05\x02\x20" + (b"RODAK_APP_" * ((app_size // 10) + 1))
    app_bytes = app_bytes[:app_size]

    (build_dir / "bootloader" / "bootloader.bin").write_bytes(bootloader_bytes)
    (build_dir / "partition_table" / "partition-table.bin").write_bytes(part_bytes)
    (build_dir / "ota_data_initial.bin").write_bytes(otadata_bytes)
    (build_dir / "rodakos.bin").write_bytes(app_bytes)

    (build_dir / "project_description.json").write_text(
        json.dumps({"project_name": "rodakos", "target": chip}, indent=2),
        encoding="utf-8",
    )

    boot_offset = "0x1000" if chip == "esp32" else "0x0"
    flash_files = flash_files_override or {
        boot_offset: "bootloader/bootloader.bin",
        "0x8000": "partition_table/partition-table.bin",
        "0xf000": "ota_data_initial.bin",
        app_offset_hex: "rodakos.bin",
    }
    flasher_args = {
        "extra_esptool_args": {"chip": chip},
        "partition-table": {
            "offset": "0x8000",
            "file": "partition_table/partition-table.bin",
        },
        "app": {"offset": app_offset_hex, "file": "rodakos.bin"},
        "flash_files": flash_files,
    }
    (build_dir / "flasher_args.json").write_text(
        json.dumps(flasher_args, indent=2),
        encoding="utf-8",
    )
    return {
        "bootloader": bootloader_bytes,
        "partition_table": part_bytes,
        "otadata": otadata_bytes,
        "app": app_bytes,
    }


def _write_fake_qemu_script(path: Path, body: str) -> Path:
    script = (
        "#!/usr/bin/env python3\n"
        "import sys, time\n"
        "if '--version' in sys.argv:\n"
        "    print('QEMU emulator version 9.2.2 (esp_develop_9.2.2_20250817)')\n"
        "    sys.exit(0)\n"
        + textwrap.dedent(body)
    )
    path.write_text(script, encoding="utf-8")
    return path


class FlashAssemblyTests(unittest.TestCase):
    def test_assemble_4m_flash_image_places_segments_and_stays_inside_build_dir(
        self,
    ) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            workspace = Path(tmp) / "repo"
            build_dir = workspace / "build" / "rymcu_esp32s3_devkitc_1"
            sentinel = workspace / "README.md"
            workspace.mkdir(parents=True)
            sentinel.write_text("clean", encoding="utf-8")

            blobs = _populate_synthetic_build_dir(build_dir, chip="esp32s3")
            image_path, segments, partitions = smoke.assemble_flash_image(build_dir)

            self.assertEqual(image_path.parent, build_dir.resolve())
            self.assertEqual(image_path.stat().st_size, 4 * 1024 * 1024)
            self.assertEqual(len(segments), 4)
            self.assertEqual(len(partitions), 6)

            raw = image_path.read_bytes()
            self.assertEqual(
                raw[0x0 : len(blobs["bootloader"])],
                blobs["bootloader"],
            )
            self.assertEqual(
                raw[0x8000 : 0x8000 + len(blobs["partition_table"])],
                blobs["partition_table"],
            )
            self.assertEqual(
                raw[0xF000 : 0xF000 + len(blobs["otadata"])],
                blobs["otadata"],
            )
            self.assertEqual(
                raw[0x20000 : 0x20000 + len(blobs["app"])],
                blobs["app"],
            )
            # Unwritten NVS region stays erased (0xFF) before first boot
            self.assertEqual(raw[0x9000:0x9100], b"\xff" * 0x100)
            # Zero files written outside build_dir
            self.assertEqual(
                sorted(p.name for p in workspace.iterdir()),
                ["README.md", "build"],
            )

    def test_rejects_output_image_outside_build_dir(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            build_dir = root / "build_s3"
            _populate_synthetic_build_dir(build_dir)
            outside_target = root / "leaked_flash.bin"
            with self.assertRaisesRegex(
                smoke.QemuSmokeError, "outside build directory"
            ):
                smoke.assemble_flash_image(build_dir, outside_target)
            self.assertFalse(outside_target.exists())

    def test_rejects_path_traversal_and_oversized_app_and_overlap(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            secret = root / "outside.bin"
            secret.write_bytes(b"SECRET")

            traversal_dir = root / "build_traversal"
            _populate_synthetic_build_dir(
                traversal_dir,
                flash_files_override={
                    "0x0": "../outside.bin",
                    "0x8000": "partition_table/partition-table.bin",
                    "0x20000": "rodakos.bin",
                },
            )
            with self.assertRaisesRegex(smoke.QemuSmokeError, "relative path inside"):
                smoke.assemble_flash_image(traversal_dir)

            oversized_dir = root / "build_oversized"
            _populate_synthetic_build_dir(oversized_dir, app_size=0x1D0000 + 16)
            with self.assertRaisesRegex(smoke.QemuSmokeError, "exceeds partition"):
                smoke.assemble_flash_image(oversized_dir)

            overlap_dir = root / "build_overlap"
            _populate_synthetic_build_dir(overlap_dir)
            (overlap_dir / "bootloader" / "bootloader.bin").write_bytes(
                b"B" * 0x9000
            )
            with self.assertRaisesRegex(
                smoke.QemuSmokeError, "Overlapping flash segments"
            ):
                smoke.assemble_flash_image(overlap_dir)

    def test_detect_chip_rejects_mismatch(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            build_dir = Path(tmp) / "build_c3"
            _populate_synthetic_build_dir(build_dir, chip="esp32c3")
            self.assertEqual(smoke.detect_build_chip(build_dir), "esp32c3")
            with self.assertRaisesRegex(smoke.QemuSmokeError, "does not match"):
                smoke.detect_build_chip(build_dir, "esp32s3")

    def test_inject_fault_writes_unpartitioned_tail_marker(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            build_dir = Path(tmp) / "build_fault"
            _populate_synthetic_build_dir(build_dir, chip="esp32s3")
            for mode in ("low_stack", "sensor_not_started", "sensor_unprobed"):
                with self.subTest(mode=mode):
                    img_path, _, _ = smoke.assemble_flash_image(
                        build_dir, inject_fault=mode
                    )
                    raw = img_path.read_bytes()
                    expected = b"RODAK_QEMU_FAULT:" + mode.encode("ascii") + b"\x00"
                    off = smoke.FAULT_MARKER_FLASH_OFFSET
                    self.assertEqual(raw[off : off + len(expected)], expected)


class QemuDiscoveryTests(unittest.TestCase):
    def test_discovers_idf_tools_and_eim_layouts(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            idf_path = root / "esp-idf"
            (idf_path / "tools").mkdir(parents=True)
            (idf_path / "tools" / "tools.json").write_text(
                json.dumps(
                    {
                        "tools": [
                            {
                                "name": "qemu-xtensa",
                                "versions": [
                                    {
                                        "name": "esp_develop_9.2.2_20250817",
                                        "status": "recommended",
                                    }
                                ],
                            },
                            {
                                "name": "qemu-riscv32",
                                "versions": [
                                    {
                                        "name": "esp_develop_9.2.2_20250817",
                                        "status": "recommended",
                                    }
                                ],
                            },
                        ]
                    }
                ),
                encoding="utf-8",
            )

            tools_root = root / "idf-tools"
            exe_suffix = ".exe" if os.name == "nt" else ""

            # EIM layout (<IDF_TOOLS_PATH>/qemu-xtensa/<ver>/qemu/bin/...)
            xtensa_bin = (
                tools_root
                / "qemu-xtensa"
                / "esp_develop_9.2.2_20250817"
                / "qemu"
                / "bin"
                / f"qemu-system-xtensa{exe_suffix}"
            )
            xtensa_bin.parent.mkdir(parents=True)
            xtensa_bin.write_bytes(b"stub")

            # Standard idf_tools.py layout (<IDF_TOOLS_PATH>/tools/qemu-riscv32/...)
            riscv_bin = (
                tools_root
                / "tools"
                / "qemu-riscv32"
                / "esp_develop_9.2.2_20250817"
                / "qemu"
                / "bin"
                / f"qemu-system-riscv32{exe_suffix}"
            )
            riscv_bin.parent.mkdir(parents=True)
            riscv_bin.write_bytes(b"stub")

            isolated_env = {
                "PATH": "",
                "IDF_PATH": str(idf_path),
                "IDF_TOOLS_PATH": str(tools_root),
                "SYSTEMDRIVE": str(root / "nonexistent_drive"),
            }
            self.assertEqual(
                smoke.find_qemu_binary("esp32s3", env=isolated_env),
                xtensa_bin.resolve(),
            )
            self.assertEqual(
                smoke.find_qemu_binary("esp32c3", env=isolated_env),
                riscv_bin.resolve(),
            )
            c3_cmd = smoke.build_qemu_command(
                riscv_bin.resolve(), "esp32c3", root / "qemu_flash_4m.bin"
            )
            self.assertIn(
                "driver=timer.esp32c3.timg,property=wdt_disable,value=true",
                c3_cmd,
            )

    def test_instruction_clock_is_specific_to_c3_and_can_be_overridden(self) -> None:
        binary, image = Path("qemu"), Path("flash.bin")
        c3 = smoke.build_qemu_command(binary, "esp32c3", image)
        self.assertEqual(c3[c3.index("-icount") + 1], "shift=3,align=off,sleep=off")
        s3 = smoke.build_qemu_command(binary, "esp32s3", image)
        self.assertNotIn("-icount", s3)
        override = smoke.build_qemu_command(binary, "esp32c3", image, ["-icount", "auto"])
        self.assertEqual(override.count("-icount"), 1)
        self.assertEqual(override[-1], "auto")


class QemuRunnerExecutionAndNegativeControlTests(unittest.TestCase):
    def _run_transcript(self, transcript: str, **options) -> smoke.SmokeRunResult:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            image = root / "flash.bin"
            image.touch()
            fake_qemu = _write_fake_qemu_script(
                root / "fake_qemu.py", f"print({transcript!r})"
            )
            return smoke.run_qemu_session(
                chip="esp32s3",
                build_dir=root,
                flash_image=image,
                qemu_bin=fake_qemu,
                quiet=True,
                **options,
            )

    def test_skipped_targets_never_report_a_passing_boot(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            build = Path(tmp)
            _populate_synthetic_build_dir(build)
            for args in (
                ["--assemble-only"],
                ["--skip-if-qemu-missing", "--qemu-bin", str(build / "absent")],
            ):
                with self.subTest(args=args):
                    self.assertEqual(smoke.main(["--build-dir", tmp, *args]), 0)
                    report = json.loads(
                        (build / "qemu_smoke_report.json").read_text(encoding="utf-8")
                    )
                    self.assertTrue(report["skipped"])
                    self.assertFalse(report["passed"])

    def test_happy_path_parses_metrics_verifies_watermark_and_exits_promptly(
        self,
    ) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            build_dir = root / "build_s3"
            _populate_synthetic_build_dir(build_dir, chip="esp32s3")
            fake_qemu = _write_fake_qemu_script(
                root / "fake_qemu_ok.py",
                f"""
                print("I (25) RodakOS: Starting RodakOS Standard Product")
                print("I (42) RodakOS: Board manager initialized")
                print("I (360) RodakOS: RodakOS started successfully")
                print("I (410) RodakOS: {VALID_METRICS}")
                print("I (412) RodakOS: RODAKOS_QEMU_SMOKE_PASS")
                sys.stdout.flush()
                # Emulate guest idle loop; runner must stop QEMU right after PASS
                time.sleep(20.0)
                """,
            )

            started = time.monotonic()
            exit_code = smoke.main(
                [
                    "--build-dir",
                    str(build_dir),
                    "--qemu-bin",
                    str(fake_qemu),
                    "--timeout-sec",
                    "15",
                    "--quiet",
                ]
            )
            elapsed = time.monotonic() - started

            self.assertEqual(exit_code, 0)
            self.assertLess(elapsed, 8.0)
            report = json.loads(
                (build_dir / "qemu_smoke_report.json").read_text(encoding="utf-8")
            )
            self.assertTrue(report["passed"])
            self.assertEqual(report["rounds"], 100)
            self.assertEqual(report["runtime_coalesced"], 100)
            self.assertEqual(report["sensor_sequence"], 1)
            self.assertEqual(report["sensor_offline"], 1)
            self.assertEqual(report["stack_min_free_bytes"], 4288)
            self.assertEqual(report["actor_lowest_stack_bytes"], 4160)

    def test_only_exact_pass_marker_ends_a_valid_run(self) -> None:
        for message in (
            "I (412) RodakOS: RODAKOS_QEMU_SMOKE_PASS_PENDING",
            "expected RODAKOS_QEMU_SMOKE_PASS",
            "I (412) RodakOS: RODAKOS_QEMU_SMOKE_PASS extra",
        ):
            with self.subTest(message=message):
                result = self._run_transcript(f"{VALID_METRICS}\n{message}")
                self.assertEqual(result.failure_kind, "missing_pass_marker")

    def test_rejects_multiple_pass_markers(self) -> None:
        result = self._run_transcript(
            f"{VALID_METRICS}\n{smoke.PASS_MARKER}\n{smoke.PASS_MARKER}"
        )
        self.assertEqual(result.failure_kind, "invalid_metrics")

    def test_requires_one_complete_metrics_line_without_duplicate_keys(self) -> None:
        for lines in (
            VALID_METRICS.replace(" busy_rejections", f"\n{smoke.METRICS_PREFIX} busy_rejections"),
            f"{VALID_METRICS}\n{VALID_METRICS}",
            VALID_METRICS.replace("stack_min_free=", "stack_min_free=884 stack_min_free="),
            VALID_METRICS.replace("heap_integrity=1", "heap_integrity=1.0"),
        ):
            with self.subTest(lines=lines):
                result = self._run_transcript(f"{lines}\n{smoke.PASS_MARKER}")
                self.assertEqual(result.failure_kind, "invalid_metrics")

    def test_checks_all_round_counters_and_runtime_dispatches(self) -> None:
        for field, replacement in (
            ("busy_rejections=100", "busy_rejections=1"),
            ("inflight_replays=100", "inflight_replays=99"),
            ("coalesced_batches=100", "coalesced_batches=101"),
            ("runtime_coalesced=100", "runtime_coalesced=25"),
            ("runtime_coalesced=100", ""),
        ):
            with self.subTest(field=field, replacement=replacement):
                metrics = VALID_METRICS.replace(field, replacement)
                result = self._run_transcript(f"{metrics}\n{smoke.PASS_MARKER}")
                self.assertEqual(result.failure_kind, "workload_coverage")

    def test_requires_a_completed_offline_sensor_probe(self) -> None:
        for field in ("sensor_sequence", "sensor_offline"):
            for replacement in ("", f"{field}=0"):
                with self.subTest(field=field, replacement=replacement):
                    metrics = VALID_METRICS.replace(f"{field}=1", replacement)
                    result = self._run_transcript(f"{metrics}\n{smoke.PASS_MARKER}")
                    self.assertEqual(result.failure_kind, "sensor_probe")

    def test_requires_both_final_stack_readings_even_after_healthy_boot(self) -> None:
        health = "Main health: stack_min_free=7500 actor_lowest_stack=7300"
        for field in ("stack_min_free=4288", "actor_lowest_stack=4160"):
            with self.subTest(field=field):
                metrics = VALID_METRICS.replace(field, "")
                result = self._run_transcript(f"{health}\n{metrics}\n{smoke.PASS_MARKER}")
                self.assertEqual(result.failure_kind, "missing_stack_watermark")
                if field.startswith("stack_min_free"):
                    self.assertIsNone(result.stack_min_free_bytes)
                else:
                    self.assertIsNone(result.actor_lowest_stack_bytes)

    def test_lowest_stack_reading_wins_and_exact_floor_passes(self) -> None:
        transcript = f"{VALID_METRICS}\n{smoke.PASS_MARKER}"
        for sample in (
            transcript.replace("4288", "1535"),
            transcript.replace("4160", "1535"),
            f"Main health: stack_min_free=1535\n{transcript}",
            f"AppActorLoop warning: stack_watermark_low_bytes=1535\n{transcript}",
        ):
            with self.subTest(sample=sample):
                result = self._run_transcript(sample)
                self.assertEqual(result.failure_kind, "stack_watermark")
        at_floor = transcript.replace("4288", "1536").replace("4160", "1536")
        self.assertTrue(self._run_transcript(at_floor).passed)

    def test_gate_overrides_can_only_tighten_limits(self) -> None:
        transcript = f"{VALID_METRICS}\n{smoke.PASS_MARKER}"
        for option in (
            {"expected_rounds": 99},
            {"min_stack_free_bytes": 1535},
            {"timeout_sec": float("inf")},
            {"timeout_sec": float("nan")},
        ):
            with self.subTest(option=option), self.assertRaises(smoke.QemuSmokeError):
                self._run_transcript(transcript, **option)
        more_rounds = self._run_transcript(transcript, expected_rounds=101)
        self.assertEqual(more_rounds.failure_kind, "workload_rounds")
        more_stack = self._run_transcript(transcript, min_stack_free_bytes=4200)
        self.assertEqual(more_stack.failure_kind, "stack_watermark")

    def test_negative_low_stack_watermark_below_1536_bytes_fails_closed(
        self,
    ) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            build_dir = root / "build_low_stack"
            _populate_synthetic_build_dir(build_dir, chip="esp32s3")
            fake_qemu = _write_fake_qemu_script(
                root / "fake_qemu_low_stack.py",
                """
                print(
                    "I (410) RodakOS: RODAKOS_QEMU_SMOKE_METRICS "
                    "rounds=100 busy_rejections=100 inflight_replays=100 "
                    "coalesced_batches=100 runtime_coalesced=100 heap_integrity=1 "
                    "sensor_sequence=1 sensor_offline=1 "
                    "stack_min_free=1280 actor_lowest_stack=1280"
                )
                print("I (412) RodakOS: RODAKOS_QEMU_SMOKE_PASS")
                sys.stdout.flush()
                """,
            )

            res = smoke.execute_target_smoke(
                build_dir,
                qemu_bin=fake_qemu,
                timeout_sec=5.0,
                min_stack_free_bytes=1536,
                quiet=True,
            )
            self.assertFalse(res.passed)
            self.assertEqual(res.failure_kind, "stack_watermark")
            self.assertIn("1280 B", res.failure_detail)

            exit_code = smoke.main(
                [
                    "--build-dir",
                    str(build_dir),
                    "--qemu-bin",
                    str(fake_qemu),
                    "--timeout-sec",
                    "5",
                    "--quiet",
                ]
            )
            self.assertNotEqual(exit_code, 0)

    def test_negative_panic_assert_and_watchdog_markers_abort_immediately(
        self,
    ) -> None:
        fatal_samples = [
            "Guru Meditation Error: Core  0 panic'ed (LoadProhibited).",
            'assert failed: SmokeWorkload main/qemu_smoke_workload.cc:88 (0)',
            "E (5012) task_wdt: Task watchdog got triggered.",
            "E (400) RodakOS: RODAKOS_QEMU_SMOKE_FAIL reason=heap_corrupt",
        ]
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            build_dir = root / "build_panic"
            _populate_synthetic_build_dir(build_dir, chip="esp32c3")
            for idx, fatal_line in enumerate(fatal_samples):
                fake_qemu = _write_fake_qemu_script(
                    root / f"fake_qemu_fatal_{idx}.py",
                    f"""
                    print("I (20) boot: ESP-IDF v6.0.2")
                    print({fatal_line!r})
                    sys.stdout.flush()
                    time.sleep(20.0)
                    """,
                )
                started = time.monotonic()
                res = smoke.execute_target_smoke(
                    build_dir,
                    qemu_bin=fake_qemu,
                    timeout_sec=15.0,
                    quiet=True,
                )
                elapsed = time.monotonic() - started
                self.assertFalse(res.passed, msg=fatal_line)
                self.assertEqual(res.failure_kind, "fatal_marker", msg=fatal_line)
                self.assertLess(elapsed, 6.0, msg=fatal_line)

    def test_negative_infinite_loop_without_newline_enforces_wall_clock_timeout(
        self,
    ) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            build_dir = root / "build_hang"
            _populate_synthetic_build_dir(build_dir, chip="esp32s3")
            fake_qemu = _write_fake_qemu_script(
                root / "fake_qemu_hang.py",
                """
                sys.stdout.write("I (30) RodakOS: entering tight spin without newline")
                sys.stdout.flush()
                time.sleep(30.0)
                """,
            )

            started = time.monotonic()
            res = smoke.execute_target_smoke(
                build_dir,
                qemu_bin=fake_qemu,
                timeout_sec=0.7,
                quiet=True,
            )
            elapsed = time.monotonic() - started
            self.assertFalse(res.passed)
            self.assertEqual(res.failure_kind, "timeout")
            self.assertLess(elapsed, 6.0)

    def test_negative_premature_exit_or_incomplete_rounds_fails_closed(
        self,
    ) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            build_dir = root / "build_incomplete"
            _populate_synthetic_build_dir(build_dir, chip="esp32s3")
            fake_exit = _write_fake_qemu_script(
                root / "fake_qemu_early_exit.py",
                """
                print("I (20) RodakOS: exited before smoke test ran")
                """,
            )
            res_exit = smoke.execute_target_smoke(
                build_dir, qemu_bin=fake_exit, timeout_sec=5.0, quiet=True
            )
            self.assertFalse(res_exit.passed)
            self.assertEqual(res_exit.failure_kind, "missing_pass_marker")

            fake_short = _write_fake_qemu_script(
                root / "fake_qemu_short_rounds.py",
                """
                print(
                    "I (300) RodakOS: RODAKOS_QEMU_SMOKE_METRICS "
                    "rounds=42 busy_rejections=42 inflight_replays=42 "
                    "coalesced_batches=42 runtime_coalesced=42 heap_integrity=1 "
                    "sensor_sequence=1 sensor_offline=1 "
                    "stack_min_free=4096 actor_lowest_stack=4096"
                )
                print("I (301) RodakOS: RODAKOS_QEMU_SMOKE_PASS")
                """,
            )
            res_short = smoke.execute_target_smoke(
                build_dir, qemu_bin=fake_short, timeout_sec=5.0, quiet=True
            )
            self.assertFalse(res_short.passed)
            self.assertEqual(res_short.failure_kind, "workload_rounds")


if __name__ == "__main__":
    unittest.main()
