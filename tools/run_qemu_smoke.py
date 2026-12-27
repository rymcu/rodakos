#!/usr/bin/env python3
"""Assemble an ESP-IDF 4 MiB flash image and run RodakOS QEMU boot/stack smoke checks."""

from __future__ import annotations

import argparse
from dataclasses import asdict, dataclass
import json
import math
import os
from pathlib import Path
import queue
import re
import shutil
import struct
import subprocess
import sys
import threading
import time

PARTITION_MAGIC = 0x50AA
PARTITION_END_MAGIC = 0xEBEB
PARTITION_RECORD_SIZE = 32
PARTITION_TABLE_MAX_BYTES = 0xC00
APP_PARTITION_TYPE = 0x00
DATA_PARTITION_TYPE = 0x01
APP_SUBTYPE_FACTORY = 0x00
APP_SUBTYPE_OTA_0 = 0x10
DATA_SUBTYPE_OTA = 0x00

SUPPORTED_FLASH_SIZES_MB = (2, 4, 8, 16)
DEFAULT_FLASH_SIZE_MB = 4
DEFAULT_TIMEOUT_SEC = 45.0
DEFAULT_MIN_STACK_FREE_BYTES = 1536
DEFAULT_EXPECTED_ROUNDS = 100

PASS_MARKER = "RODAKOS_QEMU_SMOKE_PASS"
FAIL_MARKER = "RODAKOS_QEMU_SMOKE_FAIL"
METRICS_PREFIX = "RODAKOS_QEMU_SMOKE_METRICS"

FAULT_MARKER_FLASH_OFFSET = 0x3F0000
FAULT_MARKER_PREFIX = b"RODAK_QEMU_FAULT:"
SUPPORTED_INJECT_FAULTS = (
    "low_stack",
    "assert_fail",
    "infinite_loop",
    "sensor_not_started",
    "sensor_unprobed",
)

ANSI_ESCAPE_RE = re.compile(r"\x1b\[[0-9;]*[A-Za-z]")
ESP_LOG_PREFIX_RE = re.compile(r"^[EWIDV] \(\d+\) [\w.-]+:\s+")
MAIN_HEALTH_STACK_RE = re.compile(
    r"Main health:.*?\bstack_min_free=(\d+)(?:.*?\bactor_lowest_stack=(\d+))?"
)
ACTOR_LOW_STACK_WARN_RE = re.compile(
    r"AppActorLoop warning:\s*stack_watermark_low_bytes=(\d+)"
)
KEY_VALUE_TOKEN_RE = re.compile(r"([a-z_]+)=([0-9]{1,10})")

FATAL_LINE_PATTERNS: tuple[tuple[str, re.Pattern[str]], ...] = (
    ("smoke_fail", re.compile(rf"\b{FAIL_MARKER}\b")),
    ("guru_meditation", re.compile(r"Guru Meditation Error")),
    (
        "cpu_exception",
        re.compile(
            r"\b(?:LoadProhibited|StoreProhibited|InstrFetchProhibited|"
            r"IllegalInstruction|IntegerDivideByZero|Unhandled debug exception)\b"
        ),
    ),
    ("panic", re.compile(r"(?:\bKernel panic\b|\bPANIC\b|panic'ed)")),
    ("abort", re.compile(r"abort\(\) was called")),
    (
        "assert",
        re.compile(r"(?:assert failed:|assertion\s+\"|ESP_ERROR_CHECK failed)"),
    ),
    (
        "watchdog",
        re.compile(
            r"(?:Task watchdog got triggered|Interrupt wdt timeout|"
            r"RTCWDT_RTC_RST|TG[01]WDT_SYS_RST)"
        ),
    ),
    (
        "stack_overflow",
        re.compile(
            r"(?:Stack canary watchpoint triggered|"
            r"\*\*\*ERROR\*\*\* A stack overflow in task)"
        ),
    ),
    ("corrupt_heap", re.compile(r"CORRUPT HEAP:")),
)


@dataclass(frozen=True)
class ChipQemuSpec:
    chip: str
    idf_tool_name: str
    binary_stem: str
    machine: str


CHIP_SPECS: dict[str, ChipQemuSpec] = {
    "esp32s3": ChipQemuSpec(
        chip="esp32s3",
        idf_tool_name="qemu-xtensa",
        binary_stem="qemu-system-xtensa",
        machine="esp32s3",
    ),
    "esp32": ChipQemuSpec(
        chip="esp32",
        idf_tool_name="qemu-xtensa",
        binary_stem="qemu-system-xtensa",
        machine="esp32",
    ),
    "esp32c3": ChipQemuSpec(
        chip="esp32c3",
        idf_tool_name="qemu-riscv32",
        binary_stem="qemu-system-riscv32",
        machine="esp32c3",
    ),
}


@dataclass(frozen=True)
class PartitionRecord:
    ptype: int
    subtype: int
    offset: int
    size: int
    label: str
    flags: int


@dataclass(frozen=True)
class FlashSegment:
    offset: int
    path: Path
    size: int


@dataclass
class SmokeRunResult:
    passed: bool
    skipped: bool
    chip: str
    build_dir: str
    flash_image: str
    flash_size_bytes: int
    qemu_binary: str
    elapsed_sec: float
    failure_kind: str
    failure_detail: str
    stack_min_free_bytes: int | None
    actor_lowest_stack_bytes: int | None
    min_stack_threshold_bytes: int
    rounds: int | None
    busy_rejections: int | None
    inflight_replays: int | None
    coalesced_batches: int | None
    heap_integrity: int | None
    return_code: int | None
    runtime_coalesced: int | None = None
    sensor_sequence: int | None = None
    sensor_offline: int | None = None


class QemuSmokeError(RuntimeError):
    """Raised when build artifacts, partition bounds, or QEMU discovery fail."""


class QemuNotInstalledError(QemuSmokeError):
    """Raised when the target QEMU emulator binary is not installed."""


def strip_ansi(text: str) -> str:
    return ANSI_ESCAPE_RE.sub("", text)


def parse_partition_table(raw: bytes, flash_size_bytes: int) -> list[PartitionRecord]:
    if not raw:
        raise QemuSmokeError("Partition table binary is empty")
    limit = min(len(raw), PARTITION_TABLE_MAX_BYTES)
    records: list[PartitionRecord] = []
    for index in range(0, limit - PARTITION_RECORD_SIZE + 1, PARTITION_RECORD_SIZE):
        magic, ptype, subtype, offset, size, raw_label, flags = struct.unpack_from(
            "<HBBII16sI", raw, index
        )
        if magic in (PARTITION_END_MAGIC, 0xFFFF):
            break
        if magic != PARTITION_MAGIC:
            raise QemuSmokeError(
                f"Invalid partition record magic {magic:#06x} at byte {index}"
            )
        label = raw_label.split(b"\x00", 1)[0].decode("ascii", "replace")
        if offset + size > flash_size_bytes:
            raise QemuSmokeError(
                f"Partition '{label}' ({offset:#x}..{offset + size:#x}) exceeds "
                f"flash image size {flash_size_bytes:#x}"
            )
        records.append(
            PartitionRecord(
                ptype=ptype,
                subtype=subtype,
                offset=offset,
                size=size,
                label=label,
                flags=flags,
            )
        )
    if not records:
        raise QemuSmokeError("Partition table contains zero valid partition entries")
    return records


def select_primary_app_partition(records: list[PartitionRecord]) -> PartitionRecord:
    for wanted_subtype in (APP_SUBTYPE_OTA_0, APP_SUBTYPE_FACTORY):
        for rec in records:
            if rec.ptype == APP_PARTITION_TYPE and rec.subtype == wanted_subtype:
                return rec
    for rec in records:
        if rec.ptype == APP_PARTITION_TYPE:
            return rec
    raise QemuSmokeError("Partition table declares no bootable app partition")


def detect_build_chip(build_dir: Path, explicit_chip: str | None = None) -> str:
    detected: str | None = None
    project_desc = build_dir / "project_description.json"
    if project_desc.is_file():
        data = json.loads(project_desc.read_text(encoding="utf-8"))
        target = data.get("target")
        if isinstance(target, str) and target.strip():
            detected = target.strip().lower()

    flasher_path = build_dir / "flasher_args.json"
    if detected is None and flasher_path.is_file():
        flasher = json.loads(flasher_path.read_text(encoding="utf-8"))
        extra = flasher.get("extra_esptool_args")
        if isinstance(extra, dict):
            chip_val = extra.get("chip")
            if isinstance(chip_val, str) and chip_val.strip():
                detected = chip_val.strip().lower()

    if explicit_chip is not None:
        normalized = explicit_chip.strip().lower()
        if normalized not in CHIP_SPECS:
            raise QemuSmokeError(
                f"Unsupported chip '{explicit_chip}'; "
                f"expected one of {sorted(CHIP_SPECS)}"
            )
        if detected is not None and detected != normalized:
            raise QemuSmokeError(
                f"Requested --chip '{normalized}' does not match build directory "
                f"target '{detected}' in {build_dir}"
            )
        return normalized

    if detected is None:
        raise QemuSmokeError(
            f"Cannot determine target chip from {build_dir}; "
            "provide project_description.json or --chip"
        )
    if detected not in CHIP_SPECS:
        raise QemuSmokeError(
            f"Build target '{detected}' is not supported by QEMU smoke runner "
            f"(supported: {sorted(CHIP_SPECS)})"
        )
    return detected


def _resolve_confined_path(base_dir: Path, rel_text: str, description: str) -> Path:
    rel_path = Path(rel_text)
    if rel_path.is_absolute() or ".." in rel_path.parts:
        raise QemuSmokeError(
            f"{description} '{rel_text}' must remain a relative path inside {base_dir}"
        )
    base_resolved = base_dir.resolve()
    candidate = (base_resolved / rel_path).resolve()
    if not candidate.is_relative_to(base_resolved):
        raise QemuSmokeError(
            f"{description} '{rel_text}' escapes build directory {base_resolved}"
        )
    if not candidate.is_file():
        raise QemuSmokeError(f"{description} does not exist: {candidate}")
    return candidate


def collect_flash_segments(
    build_dir: Path, flash_size_bytes: int
) -> tuple[list[FlashSegment], list[PartitionRecord]]:
    flasher_path = build_dir / "flasher_args.json"
    if not flasher_path.is_file():
        raise QemuSmokeError(f"Missing flasher_args.json in {build_dir}")
    flasher = json.loads(flasher_path.read_text(encoding="utf-8"))
    flash_files = flasher.get("flash_files")
    if not isinstance(flash_files, dict) or not flash_files:
        raise QemuSmokeError(
            f"flasher_args.json in {build_dir} has no valid 'flash_files' mapping"
        )

    part_rel = None
    part_section = flasher.get("partition-table") or flasher.get("partition_table")
    if isinstance(part_section, dict) and isinstance(part_section.get("file"), str):
        part_rel = part_section["file"]
    if part_rel is None:
        part_rel = "partition_table/partition-table.bin"
    part_bin_path = _resolve_confined_path(build_dir, part_rel, "Partition table file")
    partitions = parse_partition_table(part_bin_path.read_bytes(), flash_size_bytes)
    primary_app = select_primary_app_partition(partitions)

    app_rel: str | None = None
    app_section = flasher.get("app")
    if isinstance(app_section, dict) and isinstance(app_section.get("file"), str):
        app_rel = app_section["file"]

    segments: list[FlashSegment] = []
    app_segment: FlashSegment | None = None
    for raw_offset, raw_rel in flash_files.items():
        if not isinstance(raw_offset, str) or not isinstance(raw_rel, str):
            raise QemuSmokeError("Invalid flash_files entry in flasher_args.json")
        try:
            offset = int(raw_offset, 0)
        except ValueError as exc:
            raise QemuSmokeError(
                f"Invalid flash offset '{raw_offset}' in flasher_args.json"
            ) from exc
        if offset < 0:
            raise QemuSmokeError(f"Negative flash offset '{raw_offset}'")
        seg_path = _resolve_confined_path(
            build_dir, raw_rel, f"Flash segment at {offset:#x}"
        )
        size = seg_path.stat().st_size
        if size <= 0:
            raise QemuSmokeError(f"Flash segment is empty: {seg_path}")
        if offset + size > flash_size_bytes:
            raise QemuSmokeError(
                f"Flash segment '{raw_rel}' ({offset:#x}..{offset + size:#x}) "
                f"exceeds flash image size {flash_size_bytes:#x}"
            )
        segment = FlashSegment(offset=offset, path=seg_path, size=size)
        segments.append(segment)
        if (app_rel is not None and Path(raw_rel) == Path(app_rel)) or (
            offset == primary_app.offset
        ):
            app_segment = segment

    if app_segment is None:
        raise QemuSmokeError(
            f"flash_files does not include primary app partition '{primary_app.label}' "
            f"at {primary_app.offset:#x}"
        )
    if app_segment.offset != primary_app.offset:
        raise QemuSmokeError(
            f"App segment offset {app_segment.offset:#x} does not match partition "
            f"'{primary_app.label}' offset {primary_app.offset:#x}"
        )
    if app_segment.size > primary_app.size:
        raise QemuSmokeError(
            f"App binary ({app_segment.size} B) exceeds partition "
            f"'{primary_app.label}' capacity ({primary_app.size} B)"
        )

    segments.sort(key=lambda item: item.offset)
    for prev, curr in zip(segments, segments[1:]):
        if prev.offset + prev.size > curr.offset:
            raise QemuSmokeError(
                f"Overlapping flash segments: {prev.path.name} "
                f"({prev.offset:#x}..{prev.offset + prev.size:#x}) overlaps "
                f"{curr.path.name} at {curr.offset:#x}"
            )
    return segments, partitions


def assemble_flash_image(
    build_dir: Path,
    output_image: Path | None = None,
    *,
    flash_size_mb: int = DEFAULT_FLASH_SIZE_MB,
    allow_external_output: bool = False,
    inject_fault: str | None = None,
) -> tuple[Path, list[FlashSegment], list[PartitionRecord]]:
    if flash_size_mb not in SUPPORTED_FLASH_SIZES_MB:
        raise QemuSmokeError(
            f"Unsupported QEMU flash size {flash_size_mb} MiB; "
            f"expected one of {SUPPORTED_FLASH_SIZES_MB}"
        )
    if inject_fault is not None and inject_fault not in SUPPORTED_INJECT_FAULTS:
        raise QemuSmokeError(
            f"Unsupported --inject-fault '{inject_fault}'; "
            f"expected one of {SUPPORTED_INJECT_FAULTS}"
        )
    build_resolved = build_dir.resolve()
    if not build_resolved.is_dir():
        raise QemuSmokeError(f"Build directory does not exist: {build_dir}")

    target_image = (
        output_image.resolve()
        if output_image is not None
        else (build_resolved / f"qemu_flash_{flash_size_mb}m.bin")
    )
    if not allow_external_output and not target_image.is_relative_to(build_resolved):
        raise QemuSmokeError(
            f"Refusing to write flash image outside build directory: {target_image} "
            f"(build_dir={build_resolved})"
        )

    flash_size_bytes = flash_size_mb * 1024 * 1024
    segments, partitions = collect_flash_segments(build_resolved, flash_size_bytes)

    image = bytearray(b"\xff" * flash_size_bytes)
    for seg in segments:
        payload = seg.path.read_bytes()
        image[seg.offset : seg.offset + len(payload)] = payload

    if inject_fault is not None:
        marker = FAULT_MARKER_PREFIX + inject_fault.encode("ascii") + b"\x00"
        if FAULT_MARKER_FLASH_OFFSET + len(marker) > flash_size_bytes:
            raise QemuSmokeError("Flash size too small for fault marker offset")
        for seg in segments:
            seg_end = seg.offset + seg.size
            if not (
                FAULT_MARKER_FLASH_OFFSET + len(marker) <= seg.offset
                or FAULT_MARKER_FLASH_OFFSET >= seg_end
            ):
                raise QemuSmokeError(
                    f"Fault marker at {FAULT_MARKER_FLASH_OFFSET:#x} overlaps "
                    f"flash segment {seg.path.name}"
                )
        for rec in partitions:
            part_end = rec.offset + rec.size
            if not (
                FAULT_MARKER_FLASH_OFFSET + len(marker) <= rec.offset
                or FAULT_MARKER_FLASH_OFFSET >= part_end
            ):
                raise QemuSmokeError(
                    f"Fault marker at {FAULT_MARKER_FLASH_OFFSET:#x} overlaps "
                    f"partition '{rec.label}'"
                )
        image[
            FAULT_MARKER_FLASH_OFFSET : FAULT_MARKER_FLASH_OFFSET + len(marker)
        ] = marker

    target_image.parent.mkdir(parents=True, exist_ok=True)
    target_image.write_bytes(image)
    return target_image, segments, partitions


def _recommended_tool_version(idf_path: Path | None, tool_name: str) -> str | None:
    if idf_path is None:
        return None
    manifest_path = idf_path / "tools" / "tools.json"
    if not manifest_path.is_file():
        return None
    try:
        manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
    except (OSError, ValueError):
        return None
    for tool in manifest.get("tools", []):
        if isinstance(tool, dict) and tool.get("name") == tool_name:
            for ver in tool.get("versions", []):
                if isinstance(ver, dict) and ver.get("status") == "recommended":
                    name = ver.get("name")
                    if isinstance(name, str) and name:
                        return name
    return None


def _windows_mingw_dll_dirs(env: dict[str, str]) -> list[Path]:
    candidates: list[Path] = []
    git_exe = shutil.which("git", path=env.get("PATH"))
    if git_exe:
        git_root = Path(git_exe).resolve().parent.parent
        candidates.append(git_root / "mingw64" / "bin")
        candidates.append(git_root / "usr" / "bin")
    program_files = env.get("ProgramFiles")
    if program_files:
        candidates.append(Path(program_files) / "Git" / "mingw64" / "bin")
    found: list[Path] = []
    seen: set[str] = set()
    for directory in candidates:
        key = str(directory).lower()
        if key in seen:
            continue
        seen.add(key)
        if (directory / "libiconv-2.dll").is_file():
            found.append(directory)
    return found


def _qemu_argv_prefix(qemu_bin: Path) -> list[str]:
    if qemu_bin.suffix.lower() == ".py":
        return [sys.executable, "-u", str(qemu_bin)]
    return [str(qemu_bin)]


def prepare_qemu_env(
    qemu_bin: Path, base_env: dict[str, str] | None = None
) -> dict[str, str]:
    env = dict(os.environ if base_env is None else base_env)
    if os.name != "nt" or qemu_bin.suffix.lower() == ".py":
        return env
    if (qemu_bin.parent / "libiconv-2.dll").is_file():
        return env
    current_path = env.get("PATH", "")
    for entry in current_path.split(os.pathsep):
        if entry and (Path(entry) / "libiconv-2.dll").is_file():
            return env
    for dll_dir in _windows_mingw_dll_dirs(env):
        patched = dict(env)
        patched["PATH"] = (
            f"{current_path}{os.pathsep}{dll_dir}" if current_path else str(dll_dir)
        )
        return patched
    return env


def find_qemu_binary(
    chip: str,
    *,
    explicit_qemu_bin: Path | None = None,
    env: dict[str, str] | None = None,
) -> Path:
    if chip not in CHIP_SPECS:
        raise QemuSmokeError(f"Unsupported chip '{chip}'")
    spec = CHIP_SPECS[chip]
    active_env = dict(os.environ if env is None else env)

    if explicit_qemu_bin is not None:
        resolved = explicit_qemu_bin.resolve()
        if not resolved.is_file():
            raise QemuNotInstalledError(
                f"Explicit --qemu-bin does not exist: {explicit_qemu_bin}"
            )
        return resolved

    exe_names = (
        (f"{spec.binary_stem}.exe", spec.binary_stem)
        if os.name == "nt"
        else (spec.binary_stem,)
    )
    for exe in exe_names:
        hit = shutil.which(exe, path=active_env.get("PATH"))
        if hit:
            return Path(hit).resolve()

    idf_path_raw = active_env.get("IDF_PATH")
    idf_path = Path(idf_path_raw) if idf_path_raw else None
    recommended = _recommended_tool_version(idf_path, spec.idf_tool_name)

    tool_roots: list[Path] = []
    idf_tools_raw = active_env.get("IDF_TOOLS_PATH")
    if idf_tools_raw:
        idf_tools = Path(idf_tools_raw)
        tool_roots.append(idf_tools / "tools")
        tool_roots.append(idf_tools)

    home_dir = Path.home()
    tool_roots.append(home_dir / ".espressif" / "tools")
    if os.name == "nt":
        sys_drive = active_env.get("SYSTEMDRIVE", "C:")
        espressif_base = Path(f"{sys_drive}{os.sep}Espressif") / "tools"
        tool_roots.append(espressif_base / "tools")
        tool_roots.append(espressif_base)

    seen_roots: set[str] = set()
    for root in tool_roots:
        key = str(root).lower() if os.name == "nt" else str(root)
        if key in seen_roots or not root.is_dir():
            continue
        seen_roots.add(key)
        tool_dir = root / spec.idf_tool_name
        if not tool_dir.is_dir():
            continue

        version_dirs = sorted(
            (entry for entry in tool_dir.iterdir() if entry.is_dir()),
            key=lambda p: (0 if recommended and p.name == recommended else 1, p.name),
        )
        for ver_dir in version_dirs:
            bin_dir = ver_dir / "qemu" / "bin"
            for exe in exe_names:
                candidate = bin_dir / exe
                if candidate.is_file():
                    return candidate.resolve()

    raise QemuNotInstalledError(
        f"Espressif QEMU binary '{spec.binary_stem}' for chip '{chip}' was not found. "
        f"Activate ESP-IDF 6.0.2 and install it via: "
        f'python "$IDF_PATH/tools/idf_tools.py" install {spec.idf_tool_name}'
    )


def build_qemu_command(
    qemu_bin: Path,
    chip: str,
    flash_image: Path,
    extra_args: list[str] | None = None,
) -> list[str]:
    spec = CHIP_SPECS[chip]
    drive_spec = f"file={flash_image},if=mtd,format=raw"
    cmd = [
        *_qemu_argv_prefix(qemu_bin),
        "-nographic",
        "-machine",
        spec.machine,
        "-drive",
        drive_spec,
        "-global",
        f"driver=timer.{spec.machine}.timg,property=wdt_disable,value=true",
        "-nic",
        "none",
    ]
    # Host-clock jitter can stall the single-core C3 after boot. Advance guest
    # timers by instruction count while keeping the host deadline independent.
    if chip == "esp32c3" and "-icount" not in (extra_args or []):
        cmd.extend(["-icount", "shift=3,align=off,sleep=off"])
    if extra_args:
        cmd.extend(extra_args)
    return cmd


def _terminate_process(proc: subprocess.Popen[bytes]) -> int | None:
    if proc.poll() is not None:
        return proc.returncode
    try:
        proc.terminate()
        return proc.wait(timeout=2.0)
    except subprocess.TimeoutExpired:
        proc.kill()
        return proc.wait(timeout=2.0)
    except OSError:
        return proc.poll()


def _detect_fatal_marker(clean_line: str) -> tuple[str, str] | None:
    for name, pattern in FATAL_LINE_PATTERNS:
        match = pattern.search(clean_line)
        if match is not None:
            return name, clean_line.strip()
    return None


def _parse_metrics_line(message: str) -> dict[str, int]:
    parsed: dict[str, int] = {}
    for token in message.split()[1:]:
        match = KEY_VALUE_TOKEN_RE.fullmatch(token)
        if match is None:
            raise ValueError(f"Invalid metric {token!r}")
        name, value = match.groups()
        if name in parsed:
            raise ValueError(f"Duplicate metric {name!r}")
        parsed[name] = int(value)
    if not parsed:
        raise ValueError(f"Empty {METRICS_PREFIX} line")
    return parsed


def run_qemu_session(
    *,
    chip: str,
    build_dir: Path,
    flash_image: Path,
    qemu_bin: Path,
    timeout_sec: float = DEFAULT_TIMEOUT_SEC,
    min_stack_free_bytes: int = DEFAULT_MIN_STACK_FREE_BYTES,
    expected_rounds: int = DEFAULT_EXPECTED_ROUNDS,
    extra_qemu_args: list[str] | None = None,
    quiet: bool = False,
    log_file: Path | None = None,
    base_env: dict[str, str] | None = None,
) -> SmokeRunResult:
    if not math.isfinite(timeout_sec) or timeout_sec <= 0:
        raise QemuSmokeError("--timeout-sec must be finite and positive")
    if min_stack_free_bytes < DEFAULT_MIN_STACK_FREE_BYTES:
        raise QemuSmokeError(
            f"--min-stack-free-bytes must be at least {DEFAULT_MIN_STACK_FREE_BYTES}"
        )
    if expected_rounds < DEFAULT_EXPECTED_ROUNDS:
        raise QemuSmokeError(f"--expected-rounds must be at least {DEFAULT_EXPECTED_ROUNDS}")

    cmd = build_qemu_command(qemu_bin, chip, flash_image, extra_qemu_args)
    env = prepare_qemu_env(qemu_bin, base_env)
    flash_size_bytes = flash_image.stat().st_size

    chunk_queue: queue.Queue[bytes | None] = queue.Queue()
    started = time.monotonic()
    deadline = started + timeout_sec

    proc = subprocess.Popen(
        cmd,
        env=env,
        stdin=subprocess.DEVNULL,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
    )
    assert proc.stdout is not None
    stdout_pipe = proc.stdout

    def _reader_worker() -> None:
        fd = stdout_pipe.fileno()
        try:
            while True:
                data = os.read(fd, 4096)
                if not data:
                    break
                chunk_queue.put(data)
        except OSError:
            pass
        finally:
            chunk_queue.put(None)

    reader = threading.Thread(
        target=_reader_worker, name="qemu-smoke-stdout-reader", daemon=True
    )
    reader.start()

    captured_chunks: list[str] = []
    pending_line = ""
    eof_seen = False
    pass_seen = False
    fatal_hit: tuple[str, str] | None = None
    drain_deadline: float | None = None
    timed_out = False

    observed_stack_values: list[int] = []
    metrics: dict[str, int] = {}
    metrics_error = ""

    def _inspect_line(raw_line: str) -> None:
        nonlocal pass_seen, fatal_hit, drain_deadline, metrics, metrics_error
        clean = strip_ansi(raw_line).rstrip("\r\n")
        if not clean:
            return
        detected = _detect_fatal_marker(clean)
        if detected is not None:
            if fatal_hit is None:
                fatal_hit = detected
                drain_deadline = min(deadline, time.monotonic() + 0.25)
            elif detected[0] == fatal_hit[0] and detected[1].startswith(fatal_hit[1]):
                # The reader can split the fault marker from its reason across two reads.
                fatal_hit = detected

        message = ESP_LOG_PREFIX_RE.sub("", clean.strip())
        if message == METRICS_PREFIX or message.startswith(f"{METRICS_PREFIX} "):
            if metrics or pass_seen:
                metrics_error = f"Expected exactly one {METRICS_PREFIX} line before PASS"
                return
            try:
                metrics = _parse_metrics_line(message)
            except ValueError as exc:
                metrics_error = str(exc)
                return
        elif message == PASS_MARKER:
            if pass_seen:
                metrics_error = f"Duplicate {PASS_MARKER} line"
            pass_seen = True
            if drain_deadline is None:
                drain_deadline = min(deadline, time.monotonic() + 0.1)

        health_match = MAIN_HEALTH_STACK_RE.search(clean)
        if health_match is not None:
            observed_stack_values.append(int(health_match.group(1)))
            if health_match.group(2) is not None:
                observed_stack_values.append(int(health_match.group(2)))

        warn_match = ACTOR_LOW_STACK_WARN_RE.search(clean)
        if warn_match is not None:
            observed_stack_values.append(int(warn_match.group(1)))

    try:
        while not eof_seen:
            now = time.monotonic()
            active_deadline = (
                min(deadline, drain_deadline)
                if drain_deadline is not None
                else deadline
            )
            remaining = active_deadline - now
            if remaining <= 0:
                if fatal_hit is None and not pass_seen:
                    timed_out = True
                break

            try:
                item = chunk_queue.get(timeout=min(remaining, 0.1))
            except queue.Empty:
                if pass_seen:
                    break
                continue

            if item is None:
                eof_seen = True
                if pending_line:
                    _inspect_line(pending_line)
                    pending_line = ""
                break

            decoded = item.decode("utf-8", errors="replace")
            captured_chunks.append(decoded)
            if not quiet:
                sys.stdout.write(decoded)
                sys.stdout.flush()

            combined = pending_line + decoded
            lines = combined.splitlines(keepends=True)
            pending_line = ""
            for line in lines:
                if line.endswith("\n") or line.endswith("\r"):
                    _inspect_line(line)
                else:
                    pending_line = line
                    # Inspect partial lines for fatal markers so no-newline panics fail
                    if fatal_hit is None:
                        detected_partial = _detect_fatal_marker(strip_ansi(line))
                        if detected_partial is not None:
                            fatal_hit = detected_partial
                            drain_deadline = min(deadline, time.monotonic() + 0.2)

            if metrics_error and fatal_hit is None:
                break
    finally:
        return_code = _terminate_process(proc)
        reader.join(timeout=1.0)
        try:
            stdout_pipe.close()
        except OSError:
            pass

    elapsed = round(time.monotonic() - started, 3)
    full_log = "".join(captured_chunks)
    if log_file is not None:
        log_file.parent.mkdir(parents=True, exist_ok=True)
        log_file.write_text(full_log, encoding="utf-8")

    stack_min = metrics.get("stack_min_free")
    actor_lowest = metrics.get("actor_lowest_stack")

    failure_kind = ""
    failure_detail = ""
    if fatal_hit is not None:
        failure_kind = "fatal_marker"
        failure_detail = f"Detected {fatal_hit[0]}: {fatal_hit[1]}"
    elif metrics_error:
        failure_kind = "invalid_metrics"
        failure_detail = metrics_error
    elif timed_out:
        failure_kind = "timeout"
        failure_detail = (
            f"QEMU execution exceeded wall-clock timeout ({timeout_sec:.1f} s) "
            f"before emitting {PASS_MARKER}"
        )
    elif not pass_seen:
        failure_kind = "missing_pass_marker"
        failure_detail = (
            f"QEMU exited (code={return_code}) without emitting {PASS_MARKER}"
        )
    elif not metrics:
        failure_kind = "missing_metrics"
        failure_detail = (
            f"{PASS_MARKER} observed without structured {METRICS_PREFIX} line"
        )
    elif metrics.get("heap_integrity") != 1:
        failure_kind = "heap_integrity"
        failure_detail = (
            f"Expected heap_integrity=1, got {metrics.get('heap_integrity')!r}"
        )
    elif metrics.get("rounds", 0) < expected_rounds:
        failure_kind = "workload_rounds"
        failure_detail = (
            f"Expected rounds>={expected_rounds}, got {metrics.get('rounds')!r}"
        )
    elif any(
        metrics.get(counter) != metrics["rounds"]
        for counter in (
            "busy_rejections",
            "inflight_replays",
            "coalesced_batches",
            "runtime_coalesced",
        )
    ):
        failure_kind = "workload_coverage"
        failure_detail = (
            f"Inconsistent workload counters for {metrics['rounds']} rounds: "
            f"busy_rejections={metrics.get('busy_rejections')}, "
            f"inflight_replays={metrics.get('inflight_replays')}, "
            f"coalesced_batches={metrics.get('coalesced_batches')}, "
            f"runtime_coalesced={metrics.get('runtime_coalesced')}"
        )
    elif metrics.get("sensor_sequence", 0) < 1 or metrics.get("sensor_offline") != 1:
        failure_kind = "sensor_probe"
        failure_detail = (
            "Expected a completed offline sensor probe, got "
            f"sensor_sequence={metrics.get('sensor_sequence')}, "
            f"sensor_offline={metrics.get('sensor_offline')}"
        )
    elif stack_min is None or actor_lowest is None:
        failure_kind = "missing_stack_watermark"
        failure_detail = f"{METRICS_PREFIX} requires stack_min_free and actor_lowest_stack"
    elif (minimum := min(stack_min, actor_lowest, *observed_stack_values)) < min_stack_free_bytes:
        failure_kind = "stack_watermark"
        failure_detail = (
            f"Observed stack watermark {minimum} B is below hard gate "
            f"{min_stack_free_bytes} B"
        )

    return SmokeRunResult(
        passed=(failure_kind == ""),
        skipped=False,
        chip=chip,
        build_dir=str(build_dir.resolve()),
        flash_image=str(flash_image),
        flash_size_bytes=flash_size_bytes,
        qemu_binary=str(qemu_bin),
        elapsed_sec=elapsed,
        failure_kind=failure_kind,
        failure_detail=failure_detail,
        stack_min_free_bytes=stack_min,
        actor_lowest_stack_bytes=actor_lowest,
        min_stack_threshold_bytes=min_stack_free_bytes,
        rounds=metrics.get("rounds"),
        busy_rejections=metrics.get("busy_rejections"),
        inflight_replays=metrics.get("inflight_replays"),
        coalesced_batches=metrics.get("coalesced_batches"),
        runtime_coalesced=metrics.get("runtime_coalesced"),
        sensor_sequence=metrics.get("sensor_sequence"),
        sensor_offline=metrics.get("sensor_offline"),
        heap_integrity=metrics.get("heap_integrity"),
        return_code=return_code,
    )


def execute_target_smoke(
    build_dir: Path,
    *,
    chip: str | None = None,
    qemu_bin: Path | None = None,
    output_image: Path | None = None,
    flash_size_mb: int = DEFAULT_FLASH_SIZE_MB,
    timeout_sec: float = DEFAULT_TIMEOUT_SEC,
    min_stack_free_bytes: int = DEFAULT_MIN_STACK_FREE_BYTES,
    expected_rounds: int = DEFAULT_EXPECTED_ROUNDS,
    skip_if_qemu_missing: bool = False,
    assemble_only: bool = False,
    inject_fault: str | None = None,
    extra_qemu_args: list[str] | None = None,
    quiet: bool = False,
    json_report: Path | None = None,
    base_env: dict[str, str] | None = None,
) -> SmokeRunResult:
    build_resolved = build_dir.resolve()
    resolved_chip = detect_build_chip(build_resolved, chip)
    flash_image, _, _ = assemble_flash_image(
        build_resolved,
        output_image,
        flash_size_mb=flash_size_mb,
        inject_fault=inject_fault,
    )

    report_path = (
        json_report.resolve()
        if json_report is not None
        else (build_resolved / "qemu_smoke_report.json")
    )
    log_path = build_resolved / "qemu_smoke_serial.log"

    def skipped_result(reason: str) -> SmokeRunResult:
        result = SmokeRunResult(
            passed=False,
            skipped=True,
            chip=resolved_chip,
            build_dir=str(build_resolved),
            flash_image=str(flash_image),
            flash_size_bytes=flash_image.stat().st_size,
            qemu_binary="",
            elapsed_sec=0.0,
            failure_kind="",
            failure_detail=reason,
            stack_min_free_bytes=None,
            actor_lowest_stack_bytes=None,
            min_stack_threshold_bytes=min_stack_free_bytes,
            rounds=None,
            busy_rejections=None,
            inflight_replays=None,
            coalesced_batches=None,
            heap_integrity=None,
            return_code=None,
        )
        report_path.write_text(
            json.dumps(asdict(result), indent=2) + "\n", encoding="utf-8"
        )
        return result

    if assemble_only:
        return skipped_result("Assembled flash image only (--assemble-only)")

    try:
        resolved_qemu = find_qemu_binary(
            resolved_chip, explicit_qemu_bin=qemu_bin, env=base_env
        )
    except QemuNotInstalledError as exc:
        if skip_if_qemu_missing:
            return skipped_result(str(exc))
        raise

    result = run_qemu_session(
        chip=resolved_chip,
        build_dir=build_resolved,
        flash_image=flash_image,
        qemu_bin=resolved_qemu,
        timeout_sec=timeout_sec,
        min_stack_free_bytes=min_stack_free_bytes,
        expected_rounds=expected_rounds,
        extra_qemu_args=extra_qemu_args,
        quiet=quiet,
        log_file=log_path,
        base_env=base_env,
    )
    report_path.write_text(
        json.dumps(asdict(result), indent=2) + "\n", encoding="utf-8"
    )
    return result


def build_arg_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        description=(
            "Assemble an aligned 4 MiB ESP-IDF flash image inside <build_dir>/ "
            "and execute RodakOS Espressif QEMU boot and stack-watermark smoke tests."
        )
    )
    parser.add_argument(
        "--build-dir",
        type=Path,
        required=True,
        help="ESP-IDF target build directory (e.g. build/qemu/rymcu_esp32s3_devkitc_1)",
    )
    parser.add_argument(
        "--optional-build-dir",
        type=Path,
        action="append",
        default=[],
        help=(
            "Optional secondary build directory (e.g. build/qemu/rymcu_esp32c3_devkitm_1) "
            "that skips cleanly only if its target QEMU emulator is not installed"
        ),
    )
    parser.add_argument(
        "--chip",
        choices=sorted(CHIP_SPECS),
        default=None,
        help="Target chip check/override for --build-dir (esp32s3, esp32c3, esp32)",
    )
    parser.add_argument(
        "--qemu-bin",
        type=Path,
        default=None,
        help="Explicit path to qemu-system-xtensa or qemu-system-riscv32 binary",
    )
    parser.add_argument(
        "--output-image",
        type=Path,
        default=None,
        help="Output merged flash image path inside --build-dir",
    )
    parser.add_argument(
        "--flash-size-mb",
        type=int,
        choices=SUPPORTED_FLASH_SIZES_MB,
        default=DEFAULT_FLASH_SIZE_MB,
        help="Aligned SPI flash image size in MiB (default: 4)",
    )
    parser.add_argument(
        "--timeout-sec",
        type=float,
        default=DEFAULT_TIMEOUT_SEC,
        help="Strict wall-clock timeout per QEMU session in seconds",
    )
    parser.add_argument(
        "--min-stack-free-bytes",
        type=int,
        default=DEFAULT_MIN_STACK_FREE_BYTES,
        help="Stack watermark for app_main and Actor in bytes (minimum and default: 1536)",
    )
    parser.add_argument(
        "--expected-rounds",
        type=int,
        default=DEFAULT_EXPECTED_ROUNDS,
        help="Required AppActorLoop smoke rounds (minimum and default: 100)",
    )
    parser.add_argument(
        "--skip-if-qemu-missing",
        action="store_true",
        help="Exit 0 after image assembly if the target QEMU binary is not installed",
    )
    parser.add_argument(
        "--assemble-only",
        action="store_true",
        help="Assemble and validate the 4 MiB flash image without launching QEMU",
    )
    parser.add_argument(
        "--inject-fault",
        choices=SUPPORTED_INJECT_FAULTS,
        default=None,
        help="Optional negative-control fault marker injected into assembled flash",
    )
    parser.add_argument(
        "--qemu-arg",
        action="append",
        default=[],
        help="Extra argument forwarded to QEMU (repeatable)",
    )
    parser.add_argument(
        "--json-report",
        type=Path,
        default=None,
        help="Optional JSON report path (defaults to <build_dir>/qemu_smoke_report.json)",
    )
    parser.add_argument(
        "--quiet",
        action="store_true",
        help="Suppress live QEMU serial output streaming",
    )
    return parser


def main(argv: list[str] | None = None) -> int:
    parser = build_arg_parser()
    args = parser.parse_args(argv)

    targets: list[tuple[Path, str | None, Path | None, Path | None, bool]] = [
        (
            args.build_dir,
            args.chip,
            args.output_image,
            args.json_report,
            args.skip_if_qemu_missing,
        )
    ]
    for opt_dir in args.optional_build_dir:
        targets.append((opt_dir, None, None, None, True))

    all_passed = True
    for bdir, chip, out_img, report_path, allow_skip in targets:
        try:
            res = execute_target_smoke(
                bdir,
                chip=chip,
                qemu_bin=args.qemu_bin if bdir == args.build_dir else None,
                output_image=out_img,
                flash_size_mb=args.flash_size_mb,
                timeout_sec=args.timeout_sec,
                min_stack_free_bytes=args.min_stack_free_bytes,
                expected_rounds=args.expected_rounds,
                skip_if_qemu_missing=allow_skip,
                assemble_only=args.assemble_only,
                inject_fault=args.inject_fault if bdir == args.build_dir else None,
                extra_qemu_args=args.qemu_arg,
                quiet=args.quiet,
                json_report=report_path,
            )
        except QemuSmokeError as exc:
            print(f"[QEMU-SMOKE FAIL] {bdir}: {exc}", file=sys.stderr)
            return 2

        if res.skipped:
            print(f"[QEMU-SMOKE SKIP] {res.chip} ({res.build_dir}): {res.failure_detail}")
            continue

        if res.passed:
            print(
                f"[QEMU-SMOKE PASS] {res.chip} ({res.elapsed_sec:.2f}s) "
                f"rounds={res.rounds} stack_min_free={res.stack_min_free_bytes}B "
                f"actor_lowest_stack={res.actor_lowest_stack_bytes}B "
                f"(gate>={res.min_stack_threshold_bytes}B)"
            )
        else:
            all_passed = False
            print(
                f"[QEMU-SMOKE FAIL] {res.chip} [{res.failure_kind}]: "
                f"{res.failure_detail}",
                file=sys.stderr,
            )

    return 0 if all_passed else 1


if __name__ == "__main__":
    sys.exit(main())
