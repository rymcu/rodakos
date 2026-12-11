#!/usr/bin/env python3
"""Verify that every managed RodakOS dependency is pinned in exactly one component manifest."""

from __future__ import annotations

import argparse
from pathlib import Path
import re
import sys

from rodak_paths import (
    REPO_ROOT,
    iter_rodakos_manifests,
    parse_manifest_dependencies,
)

# Direct dependencies in dependencies.lock owned exclusively by esp_board_manager / rodakos_hal_boards.
HAL_OWNED_DIRECT_DEPENDENCIES = frozenset({
    "esp_io_expander_pca9557",
    "espressif/esp_io_expander",
    "espressif/esp_lcd_touch",
})

# Reviewed patch/audit overlays that require exact version pins.
REVIEWED_OVERLAY_PINS = {
    "espressif/mqtt": "1.0.0",
    "espressif/cjson": "1.7.19~2",
    "lvgl/lvgl": "9.3.0",
    "espressif/esp_new_jpeg": "0.6.1",
    "espressif/esp_codec_dev": "1.5.7",
    "espressif/esp_websocket_client": "1.8.0",
    "espressif/esp_video": "2.3.0",
}


def parse_lock_direct_dependencies(lock_path: Path) -> set[str]:
    """Extract top-level direct_dependencies list from dependencies.lock using stdlib only."""
    text = lock_path.read_bytes().replace(b"\r\n", b"\n").decode("utf-8")
    match = re.search(r"(?m)^direct_dependencies:\n((?:- [^\n]+\n)+)", text)
    if match is None:
        raise ValueError(f"Missing direct_dependencies list in {lock_path}")
    items: set[str] = set()
    for line in match.group(1).splitlines():
        item = line[2:].strip().strip("\"'")
        if item:
            items.add(item)
    return items


def check_dependency_pins(repo_root: Path = REPO_ROOT, check_lock: bool = True) -> dict[str, tuple[Path, str]]:
    """Validate single-owner pinning across all RodakOS component manifests.

    Returns mapping of dependency_name -> (owning_manifest_path, pinned_version).
    Raises ValueError on duplicate pins, empty versions, or missing locked direct dependencies.
    """
    manifests = iter_rodakos_manifests(repo_root=repo_root)
    if not manifests:
        raise ValueError(f"No RodakOS idf_component.yml manifests found under {repo_root}")

    owners: dict[str, list[tuple[Path, str]]] = {}
    for manifest in manifests:
        deps = parse_manifest_dependencies(manifest)
        for dep_name, version in deps.items():
            if dep_name == "idf":
                if not version:
                    raise ValueError(f"Empty idf version constraint in {manifest}")
                continue
            if not version:
                rel = manifest.relative_to(repo_root).as_posix()
                raise ValueError(f"Dependency '{dep_name}' in {rel} is missing an explicit version pin")
            owners.setdefault(dep_name, []).append((manifest, version))

    duplicates: list[str] = []
    resolved: dict[str, tuple[Path, str]] = {}
    for dep_name, entries in sorted(owners.items()):
        if len(entries) > 1:
            locs = ", ".join(
                f"{m.relative_to(repo_root).as_posix()} ({ver})" for m, ver in entries
            )
            duplicates.append(f"{dep_name}: pinned in {len(entries)} manifests [{locs}]")
        else:
            resolved[dep_name] = entries[0]

    if duplicates:
        raise ValueError("Duplicate managed dependency pins detected:\n  " + "\n  ".join(duplicates))

    def canonical_registry_name(dep_name: str, version: str) -> str:
        if "/" not in dep_name and not version.startswith("override:") and dep_name != "idf":
            return f"espressif/{dep_name}"
        return dep_name

    if check_lock:
        lock_path = repo_root / "dependencies.lock"
        if not lock_path.is_file():
            raise ValueError(f"Missing dependencies.lock at {lock_path}")
        direct_deps = parse_lock_direct_dependencies(lock_path)
        expected_managed = direct_deps - HAL_OWNED_DIRECT_DEPENDENCIES - {"idf"}
        actual_managed = {
            canonical_registry_name(dep, ver) for dep, (_, ver) in resolved.items()
        }
        missing = sorted(expected_managed - actual_managed)
        unexpected = sorted(actual_managed - expected_managed)
        if missing:
            raise ValueError(
                f"Locked direct dependencies missing from RodakOS manifests: {', '.join(missing)}"
            )
        if unexpected:
            raise ValueError(
                f"Unlocked dependencies added to RodakOS manifests without lock update: {', '.join(unexpected)}"
            )

        for dep_name, expected_ver in sorted(REVIEWED_OVERLAY_PINS.items()):
            if dep_name not in resolved:
                raise ValueError(f"Reviewed overlay dependency '{dep_name}' is not pinned in any manifest")
            manifest, actual_ver = resolved[dep_name]
            if actual_ver != expected_ver:
                rel = manifest.relative_to(repo_root).as_posix()
                raise ValueError(
                    f"Reviewed overlay dependency '{dep_name}' in {rel} has '{actual_ver}', expected '{expected_ver}'"
                )

    return resolved


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--repo", type=Path, default=REPO_ROOT, help="Repository root path")
    parser.add_argument("--no-lock-check", action="store_true", help="Skip dependencies.lock parity check")
    args = parser.parse_args()
    try:
        resolved = check_dependency_pins(repo_root=args.repo.resolve(), check_lock=not args.no_lock_check)
    except (OSError, ValueError) as exc:
        print(f"Dependency pin check failed: {exc}", file=sys.stderr)
        return 1
    print(f"Verified {len(resolved)} single-owner managed dependency pins across RodakOS manifests.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
