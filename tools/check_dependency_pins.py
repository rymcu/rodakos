#!/usr/bin/env python3
"""Verify that every managed RodakOS dependency is pinned in exactly one component manifest."""

from __future__ import annotations

import argparse
from pathlib import Path
import re
import sys

from rodak_paths import (
    NON_REGISTRY_PREFIXES,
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
# Every manifest spelling that names BigSmart's local-only PCA9557 board device: the bare local name, and
# the Registry package and build-component forms a manifest could use to pull a substitute for it.
BOARD_ONLY_DEVICE_SPELLINGS = frozenset({
    "esp_io_expander_pca9557",
    "espressif/esp_io_expander_pca9557",
    "espressif__esp_io_expander_pca9557",
    "idf::esp_io_expander_pca9557",
    "idf::espressif__esp_io_expander_pca9557",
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
    lowercased. A local override, local path, or git source keeps its own spelling, and `idf` is the IDF
    source.
    """
    if dep_name == "idf" or is_non_registry(version):
        return dep_name
    return registry_identity(dep_name)


def registry_identity(dep_name: str) -> str:
    """The Registry package a name denotes if read as a Registry dependency, local overrides included.

    A local override sharing this identity with a Registry pin replaces that package for the whole
    build, so the two are one dependency declared twice.
    """
    if "/" not in dep_name:
        dep_name = f"espressif/{dep_name}"
    return dep_name.lower()


def is_local(version: str) -> bool:
    """Whether the parsed value is a LocalSource (override_path or path)."""
    return version.startswith(("override:", "path:"))


def is_non_registry(version: str) -> bool:
    return version.startswith(NON_REGISTRY_PREFIXES)


def local_root_key(dep_name: str) -> str:
    """The key VersionSolver records a root LocalSource under: its build_name (`/` becomes `__`)."""
    return dep_name.replace("/", "__").lower()


def registry_match_keys(identity: str) -> set[str]:
    """The names VersionSolver tries against local roots for a Registry dependency.

    idf-component-manager 3.0.3 version_solver.py:325-335 replaces a dependency with a root local
    component recorded under its build_name, name, or short_name, so a bare local `lvgl` takes the place
    of Registry `lvgl/lvgl` although the default namespace differs. Compared case-insensitively to fail
    closed on spellings that only differ in case.
    """
    return {identity.replace("/", "__"), identity, identity.rsplit("/", 1)[-1]}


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

    # A local or git source the component manager would put in place of an already pinned Registry package
    # replaces it, so it joins that package's group before anything is indexed by raw name. A root
    # LocalSource replaces a Registry dependency whose build_name, name, or short_name equals its own
    # build_name, so bare local `lvgl` replaces Registry `lvgl/lvgl` although its default namespace differs.
    registry_groups = {key: registry_match_keys(key) for key, entries in owners.items()
                       if any(not is_non_registry(ver) for _, _, ver in entries)}
    for canonical in sorted(key for key, entries in owners.items()
                            if all(is_non_registry(ver) for _, _, ver in entries)):
        entries = owners[canonical]
        replaced = sorted(
            identity for identity, keys in registry_groups.items()
            if identity != canonical and (
                registry_identity(canonical) == identity
                or (all(is_local(ver) for _, _, ver in entries) and local_root_key(canonical) in keys)))
        for identity in replaced:
            owners[identity].extend(entries)
        if replaced:
            del owners[canonical]

    def location(entry: tuple[Path, str, str]) -> str:
        manifest, name, ver = entry
        return f"{manifest.relative_to(repo_root).as_posix()} ({name}: {ver})"

    duplicates: list[str] = []
    by_name: dict[str, list[tuple[Path, str, str]]] = {}
    for canonical, entries in sorted(owners.items()):
        if len(entries) > 1:
            duplicates.append(
                f"{canonical}: pinned in {len(entries)} manifests [{', '.join(map(location, entries))}]")
        else:
            by_name.setdefault(entries[0][1], []).append(entries[0])
    duplicates.extend(f"{name}: pinned in {len(entries)} manifests [{', '.join(map(location, entries))}]"
                      for name, entries in sorted(by_name.items()) if len(entries) > 1)

    if duplicates:
        raise ValueError("Duplicate managed dependency pins detected:\n  " + "\n  ".join(duplicates))

    resolved: dict[str, tuple[Path, str]] = {}
    spelled: dict[str, str] = {}
    for canonical, [(manifest, dep_name, version)] in sorted(owners.items()):
        resolved[dep_name] = (manifest, version)
        spelled[canonical] = dep_name

    def substitutes(identity: str) -> list[tuple[Path, str, str]]:
        """Non-Registry entries the component manager would use in place of Registry `identity`."""
        keys = registry_match_keys(identity)
        return [(manifest, dep_name, version) for dep_name, (manifest, version) in sorted(resolved.items())
                if is_non_registry(version) and (registry_identity(dep_name) == identity
                                                 or (is_local(version) and local_root_key(dep_name) in keys))]

    hal_manifest = (repo_root / HAL_BOARD_MANIFEST).resolve()
    hal_owned = sorted(
        canonical for canonical, dep_name in spelled.items()
        if canonical in HAL_OWNED_DIRECT_DEPENDENCIES or dep_name in HAL_OWNED_DIRECT_DEPENDENCIES
        or canonical in BOARD_ONLY_DEVICE_SPELLINGS or dep_name in BOARD_ONLY_DEVICE_SPELLINGS
    )
    if hal_owned:
        raise ValueError(
            "Board Manager owned dependencies pinned in a RodakOS manifest: " + ", ".join(hal_owned)
        )
    for canonical, (owner_rel, expected_ver) in sorted(REVIEWED_HAL_PINS.items()):
        for manifest, dep_name, version in substitutes(canonical):
            kind = {"override:": "local override", "path:": "local path source", "git:": "git source"}[
                next(prefix for prefix in NON_REGISTRY_PREFIXES if version.startswith(prefix))]
            raise ValueError(
                f"Reviewed board dependency '{canonical}' is a {kind} '{dep_name}' in "
                f"{manifest.relative_to(repo_root).as_posix()}, expected the Registry pin in {owner_rel}"
            )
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
