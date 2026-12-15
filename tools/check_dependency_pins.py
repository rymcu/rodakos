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

# Direct dependencies in dependencies.lock that only Board Manager declares: esp_board_manager's own
# manifest and the board_devices.yaml edges it generates into gen_bmgr_codes, never a RodakOS manifest.
HAL_OWNED_DIRECT_DEPENDENCIES = frozenset({
    "esp_io_expander_pca9557",
    "espressif/esp_io_expander",
    "espressif/esp_lcd_touch",
})

# The board layer's own exact pins: canonical registry name -> (owning manifest, locked version).
HAL_BOARD_MANIFEST = "components/rodakos_hal_boards/idf_component.yml"
REVIEWED_HAL_PINS = {
    "espressif/esp_lcd_touch_gt911": (HAL_BOARD_MANIFEST, "1.2.0~3"),
}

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


def canonical_registry_name(dep_name: str, version: str = "") -> str:
    """The name the component manager resolves a dependency under.

    Registry names follow WebServiceSource.normalized_name (idf-component-manager 3.0.3
    sources/web_service.py:275-279): a bare name takes the espressif namespace and the whole name is
    lowercased. A local override keeps its own spelling (LocalSource), and `idf` is the IDF source.
    """
    if dep_name == "idf" or version.startswith("override:"):
        return dep_name
    if "/" not in dep_name:
        dep_name = f"espressif/{dep_name}"
    return dep_name.lower()


def parse_lock_versions(lock_path: Path) -> dict[str, str]:
    """Map each top-level lock entry to its resolved version using stdlib only."""
    text = lock_path.read_bytes().replace(b"\r\n", b"\n").decode("utf-8")
    match = re.search(r"(?ms)^dependencies:\n(.*?)(?=^\S)", text)
    if match is None:
        raise ValueError(f"Missing dependencies map in {lock_path}")
    versions: dict[str, str] = {}
    current: str | None = None
    for line in match.group(1).splitlines():
        if re.match(r"^  \S[^:]*:\s*$", line):
            current = line.strip()[:-1].strip("\"'")
        elif current is not None and line.startswith("    version:"):
            versions[current] = line.split(":", 1)[1].strip().strip("\"'")
    return versions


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

    # Keyed by canonical Registry name, so `esp_lvgl_port` and `espressif/esp_lvgl_port` in two
    # manifests are one dependency pinned twice, not two single-owner pins.
    owners: dict[str, list[tuple[Path, str, str]]] = {}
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
            owners.setdefault(canonical_registry_name(dep_name, version), []).append(
                (manifest, dep_name, version))

    duplicates: list[str] = []
    resolved: dict[str, tuple[Path, str]] = {}
    spelled: dict[str, str] = {}
    for canonical, entries in sorted(owners.items()):
        if len(entries) > 1:
            locs = ", ".join(
                f"{m.relative_to(repo_root).as_posix()} ({name}: {ver})" for m, name, ver in entries
            )
            duplicates.append(f"{canonical}: pinned in {len(entries)} manifests [{locs}]")
        else:
            manifest, dep_name, version = entries[0]
            resolved[dep_name] = (manifest, version)
            spelled[canonical] = dep_name

    if duplicates:
        raise ValueError("Duplicate managed dependency pins detected:\n  " + "\n  ".join(duplicates))

    hal_manifest = (repo_root / HAL_BOARD_MANIFEST).resolve()
    hal_owned = sorted(
        canonical for canonical, dep_name in spelled.items()
        if canonical in HAL_OWNED_DIRECT_DEPENDENCIES or dep_name in HAL_OWNED_DIRECT_DEPENDENCIES
    )
    if hal_owned:
        raise ValueError(
            "Board Manager owned dependencies pinned in a RodakOS manifest: " + ", ".join(hal_owned)
        )
    for canonical, (owner_rel, expected_ver) in sorted(REVIEWED_HAL_PINS.items()):
        if canonical not in spelled:
            if hal_manifest.is_file():
                raise ValueError(f"Reviewed board dependency '{canonical}' is not pinned in {owner_rel}")
            continue
        manifest, actual_ver = resolved[spelled[canonical]]
        rel = manifest.relative_to(repo_root).as_posix()
        if rel != owner_rel:
            raise ValueError(f"Reviewed board dependency '{canonical}' is pinned in {rel}, expected {owner_rel}")
        if actual_ver != expected_ver:
            raise ValueError(
                f"Reviewed board dependency '{canonical}' in {rel} has '{actual_ver}', expected '{expected_ver}'"
            )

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

        lock_versions = parse_lock_versions(lock_path)
        for canonical, (_, expected_ver) in sorted(REVIEWED_HAL_PINS.items()):
            if lock_versions.get(canonical) != expected_ver:
                raise ValueError(
                    f"Reviewed board dependency '{canonical}' is locked at "
                    f"'{lock_versions.get(canonical)}', expected '{expected_ver}'"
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
