"""Fail-closed ROM TJpgDec vs LVGL TJpgDec symbol and header isolation audit.

On ESP32, ESP32-S3, and ESP32-C3, ROM linker scripts PROVIDE `jd_prepare` and
`jd_decomp` using ESP-ROM's `JDEC` layout (`<rom/tjpgd.h>`). When
`CONFIG_LV_USE_TJPGD=y`, LVGL compiles its own `tjpgd.c` with an incompatible
`JDEC` struct layout and global `jd_prepare`/`jd_decomp` symbols that silently
override the ROM `PROVIDE` entries for every caller in the image.

This tool enforces two fail-closed checks whenever `CONFIG_LV_USE_TJPGD=y` on
chips with ROM TJpgDec:
1. Preflight source/header scan rejecting `#include <rom/tjpgd.h>` or
   `<esp32*/rom/tjpgd.h>` across project and resolved third-party components.
2. Post-build linked ELF + GNU ld `--cref` map verification proving that
   `jd_prepare` and `jd_decomp` are defined exclusively by `lvgl__lvgl`'s
   `tjpgd.c.obj`, referenced exclusively by `lvgl__lvgl` (`lv_tjpgd.c.obj` /
   `tjpgd.c.obj`), and never resolved to chip ROM addresses.
"""

from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import re
import subprocess
import sys

from ld_cref import parse_cref_table

ROM_TJPGD_TARGETS = frozenset(("esp32", "esp32s3", "esp32c3"))
TJPGD_SYMBOLS = ("jd_prepare", "jd_decomp")
ROM_ADDR_RANGES = {
    "esp32": (0x40000000, 0x40060000),
    "esp32s3": (0x40000000, 0x40060000),
    "esp32c3": (0x40000000, 0x40060000),
}
SOURCE_SUFFIXES = frozenset((".c", ".cc", ".cpp", ".cxx", ".h", ".hh", ".hpp", ".hxx", ".inc"))
SKIP_DIR_NAMES = frozenset((".git", "build", "managed_components", "__pycache__", "node_modules"))

_COMMENT_AND_STRING_RE = re.compile(
    r"//[^\n]*|/\*.*?\*/|\"(?:\\.|[^\"\\])*\"|'(?:\\.|[^'\\])*'",
    re.DOTALL,
)
_ROM_TJPGD_INCLUDE_RE = re.compile(
    r"^\s*#\s*include\s*[<\"](?:[^>\"]*/)?rom/tjpgd\.h[>\"]",
    re.MULTILINE,
)
_ALLOWED_DEF_RE = re.compile(
    r"(?:^|[/\\])liblvgl__lvgl\.a\((?:[^)]*[/\\])?tjpgd\.c\.obj\)$",
    re.IGNORECASE,
)
_ALLOWED_REF_RE = re.compile(
    r"(?:^|[/\\])liblvgl__lvgl\.a\((?:[^)]*[/\\])?(?:lv_tjpgd|tjpgd)\.c\.obj\)$",
    re.IGNORECASE,
)


def require(condition: bool, message: str) -> None:
    if not condition:
        raise ValueError(message)


def sha256_file(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def strip_c_comments(text: str) -> str:
    """Remove C/C++ comments while preserving string literals and newlines."""

    def _replace(match: re.Match[str]) -> str:
        token = match.group(0)
        if token.startswith("//"):
            return ""
        if token.startswith("/*"):
            return "\n" * token.count("\n")
        return token

    return _COMMENT_AND_STRING_RE.sub(_replace, text)


def find_rom_tjpgd_includes_in_text(text: str) -> list[tuple[int, str]]:
    """Return 1-based line numbers and matching lines that include rom/tjpgd.h."""
    stripped = strip_c_comments(text)
    hits: list[tuple[int, str]] = []
    for match in _ROM_TJPGD_INCLUDE_RE.finditer(stripped):
        line_no = stripped.count("\n", 0, match.start()) + 1
        hits.append((line_no, match.group(0).strip()))
    return hits


def scan_directories_for_rom_tjpgd(
    directories: list[Path],
    *,
    exclude_paths: tuple[Path, ...] = (),
) -> tuple[int, list[dict[str, object]]]:
    """Scan C/C++ source and header files under directories for rom/tjpgd.h includes."""
    resolved_excludes = tuple(p.resolve() for p in exclude_paths if p.exists())
    scanned = 0
    violations: list[dict[str, object]] = []
    seen_files: set[Path] = set()

    for root in directories:
        if not root.exists():
            continue
        root_resolved = root.resolve()
        if any(
            root_resolved == ex or root_resolved.is_relative_to(ex)
            for ex in resolved_excludes
        ):
            continue
        for path in sorted(root_resolved.rglob("*")):
            if path.is_dir():
                continue
            if path.suffix.lower() not in SOURCE_SUFFIXES:
                continue
            rel_parts = path.relative_to(root_resolved).parts[:-1]
            if any(part in SKIP_DIR_NAMES for part in rel_parts):
                continue
            if any(path == ex or path.is_relative_to(ex) for ex in resolved_excludes):
                continue
            if path in seen_files:
                continue
            seen_files.add(path)
            scanned += 1
            text = path.read_text(encoding="utf-8", errors="ignore")
            if "tjpgd.h" not in text:
                continue
            for line_no, directive in find_rom_tjpgd_includes_in_text(text):
                violations.append(
                    {
                        "file": path.as_posix(),
                        "line": line_no,
                        "directive": directive,
                    }
                )
    return scanned, violations


def scan_compile_commands_for_rom_tjpgd(
    compile_commands_path: Path,
    *,
    exclude_paths: tuple[Path, ...] = (),
) -> tuple[int, list[dict[str, object]]]:
    """Scan every compiled TU in compile_commands.json (outside excluded trees)."""
    data = json.loads(compile_commands_path.read_text(encoding="utf-8"))
    require(isinstance(data, list), f"compile_commands.json is not a list: {compile_commands_path}")
    resolved_excludes = tuple(p.resolve() for p in exclude_paths if p.exists())
    scanned = 0
    violations: list[dict[str, object]] = []
    seen_files: set[Path] = set()

    for entry in data:
        raw_file = entry.get("file") if isinstance(entry, dict) else None
        if not raw_file:
            continue
        source_path = Path(raw_file)
        if not source_path.is_absolute():
            directory = entry.get("directory") or "."
            source_path = Path(directory) / source_path
        if not source_path.is_file():
            continue
        resolved = source_path.resolve()
        if any(resolved == ex or resolved.is_relative_to(ex) for ex in resolved_excludes):
            continue
        if resolved in seen_files:
            continue
        seen_files.add(resolved)
        scanned += 1
        text = resolved.read_text(encoding="utf-8", errors="ignore")
        if "tjpgd.h" not in text:
            continue
        for line_no, directive in find_rom_tjpgd_includes_in_text(text):
            violations.append(
                {
                    "file": resolved.as_posix(),
                    "line": line_no,
                    "directive": directive,
                }
            )
    return scanned, violations


def check_header_dependencies(build_dir: Path, ninja: str | None) -> int:
    """Check resolved header paths, including indirect and macro includes."""
    def check_path(path: str, owner: str) -> None:
        if ("/" + path).replace("\\", "/").lower().endswith("/rom/tjpgd.h"):
            raise ValueError(f"ROM TJpgDec dependency in {owner}: {path}")

    count = 0
    if ninja:
        # Ninja consumes GCC's .d files. Only inspect objects in the current graph.
        with subprocess.Popen(
            [ninja, "-t", "deps"], cwd=build_dir, stdout=subprocess.PIPE,
            text=True, encoding="utf-8", errors="replace",
        ) as process:
            assert process.stdout is not None
            owner = None
            for line in process.stdout:
                if ": #deps " in line and not line.startswith(" "):
                    owner = line.split(": #deps ", 1)[0] if line.rstrip().endswith("(VALID)") else None
                    if owner:
                        count += 1
                elif owner and "tjpgd.h" in line.lower():
                    check_path(line.strip(), owner)
            require(process.wait() == 0, "Could not read Ninja header dependencies")
    else:
        for dep in build_dir.rglob("*.obj.d"):
            if "bootloader" in dep.relative_to(build_dir).parts:
                continue
            count += 1
            for token in dep.read_text(encoding="utf-8", errors="replace").split():
                if token == "\\":
                    continue
                check_path(token, str(dep))
    require(count > 0, f"No compiler dependency records in {build_dir}")
    return count


def query_elf_symbols(
    tool_prefix: str,
    elf_path: Path,
    symbols: tuple[str, ...] = TJPGD_SYMBOLS,
) -> dict[str, dict[str, object]]:
    """Read defined symbol addresses and types from the final ELF using `<prefix>nm`."""
    binary = f"{tool_prefix}nm"
    if not Path(binary).exists() and Path(f"{binary}.exe").exists():
        binary = f"{binary}.exe"
    result = subprocess.run(
        [binary, "--defined-only", "-n", str(elf_path)],
        capture_output=True,
        text=True,
        check=True,
    )
    wanted = set(symbols)
    found: dict[str, dict[str, object]] = {}
    for line in result.stdout.splitlines():
        parts = line.split()
        if len(parts) < 3:
            continue
        addr_hex, sym_type, name = parts[0], parts[1], parts[2]
        if name in wanted:
            found[name] = {
                "address": int(addr_hex, 16),
                "type": sym_type,
            }
    return found


def audit_linked_tjpgd(
    *,
    target: str,
    map_text: str,
    elf_symbols: dict[str, dict[str, object]],
) -> dict[str, object]:
    """Validate that `jd_prepare` and `jd_decomp` stay isolated inside `lvgl__lvgl`."""
    require(
        target in ROM_TJPGD_TARGETS,
        f"Unexpected target '{target}' for ROM tjpgd isolation audit",
    )
    rom_lo, rom_hi = ROM_ADDR_RANGES[target]
    cref = parse_cref_table(map_text, TJPGD_SYMBOLS)

    symbol_reports: dict[str, dict[str, object]] = {}
    for sym in TJPGD_SYMBOLS:
        files = cref.get(sym, [])
        elf_info = elf_symbols.get(sym)
        if elf_info is not None:
            addr = int(elf_info["address"])
            require(
                not (rom_lo <= addr < rom_hi),
                f"Symbol '{sym}' resolved to chip ROM address 0x{addr:08x} while "
                "CONFIG_LV_USE_TJPGD=y; mixed ROM/LVGL TJpgDec ABI is forbidden",
            )

        if not files:
            if elf_info is not None:
                raise ValueError(
                    f"Symbol '{sym}' is present in ELF at 0x{int(elf_info['address']):08x} "
                    "but missing from linker Cross Reference Table"
                )
            symbol_reports[sym] = {
                "defined_by": None,
                "referenced_by": [],
                "elf": None,
            }
            continue

        defined_by = files[0]
        referenced_by = files[1:]
        require(
            _ALLOWED_DEF_RE.search(defined_by) is not None,
            f"Symbol '{sym}' is defined by '{defined_by}', expected "
            "liblvgl__lvgl.a(tjpgd.c.obj); duplicate or ROM TJpgDec definitions are forbidden",
        )
        disallowed_callers = [
            ref for ref in referenced_by if _ALLOWED_REF_RE.search(ref) is None
        ]
        require(
            not disallowed_callers,
            f"Symbol '{sym}' is referenced outside lvgl__lvgl by: "
            + ", ".join(disallowed_callers)
            + "; callers must not mix <rom/tjpgd.h> with CONFIG_LV_USE_TJPGD=y",
        )
        symbol_reports[sym] = {
            "defined_by": defined_by,
            "referenced_by": referenced_by,
            "elf": elf_info,
        }

    return {
        "target": target,
        "symbols": symbol_reports,
    }


def write_report(path: Path | None, payload: dict[str, object]) -> None:
    if path is None:
        return
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(payload, indent=2, sort_keys=True) + "\n", encoding="utf-8")


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--mode", choices=("preflight", "linked"), required=True)
    parser.add_argument("--target", required=True)
    parser.add_argument("--scan-dir", action="append", default=[], type=Path)
    parser.add_argument("--exclude-dir", action="append", default=[], type=Path)
    parser.add_argument("--elf", type=Path)
    parser.add_argument("--map", dest="map_path", type=Path)
    parser.add_argument("--tool-prefix", default="")
    parser.add_argument("--ninja")
    parser.add_argument("--compile-commands", type=Path)
    parser.add_argument("--output", type=Path)
    args = parser.parse_args(argv)

    if args.target not in ROM_TJPGD_TARGETS:
        report = {
            "success": True,
            "mode": args.mode,
            "target": args.target,
            "skipped_reason": "target has no ROM TJpgDec symbols",
        }
        write_report(args.output, report)
        return 0

    excludes = tuple(args.exclude_dir)
    scanned_files, include_violations = scan_directories_for_rom_tjpgd(
        args.scan_dir, exclude_paths=excludes
    )
    if args.compile_commands is not None and args.compile_commands.is_file():
        cc_scanned, cc_violations = scan_compile_commands_for_rom_tjpgd(
            args.compile_commands, exclude_paths=excludes
        )
        scanned_files += cc_scanned
        seen_keys = {(v["file"], v["line"]) for v in include_violations}
        for item in cc_violations:
            key = (item["file"], item["line"])
            if key not in seen_keys:
                seen_keys.add(key)
                include_violations.append(item)

    if include_violations:
        formatted = "; ".join(
            f"{v['file']}:{v['line']} ({v['directive']})" for v in include_violations
        )
        raise ValueError(
            "ROM TJpgDec header inclusion is forbidden while CONFIG_LV_USE_TJPGD=y "
            f"on target '{args.target}': {formatted}"
        )

    if args.mode == "preflight":
        report = {
            "success": True,
            "mode": "preflight",
            "target": args.target,
            "scanned_files": scanned_files,
            "include_violations": [],
        }
        write_report(args.output, report)
        return 0

    require(args.elf is not None and args.elf.is_file(), f"Missing linked ELF: {args.elf}")
    require(
        args.map_path is not None and args.map_path.is_file(),
        f"Missing linker map: {args.map_path}",
    )
    require(bool(args.tool_prefix), "--tool-prefix is required in linked mode")

    dependency_records = check_header_dependencies(args.elf.parent, args.ninja)
    map_text = args.map_path.read_text(encoding="utf-8", errors="replace")
    elf_symbols = query_elf_symbols(args.tool_prefix, args.elf, TJPGD_SYMBOLS)
    linked_summary = audit_linked_tjpgd(
        target=args.target,
        map_text=map_text,
        elf_symbols=elf_symbols,
    )
    report = {
        "success": True,
        "mode": "linked",
        "target": args.target,
        "dependency_records": dependency_records,
        "elf_sha256": sha256_file(args.elf),
        "map_sha256": sha256_file(args.map_path),
        "scanned_files": scanned_files,
        "include_violations": [],
        **linked_summary,
    }
    write_report(args.output, report)
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except Exception as exc:  # noqa: BLE001
        sys.stderr.write(f"ROM TJpgDec isolation gate failed: {exc}\n")
        sys.exit(1)
