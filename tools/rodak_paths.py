"""Central logical-to-physical path and board/dependency manifest resolver for RodakOS tools and tests."""

from __future__ import annotations

import json
from pathlib import Path
from typing import Any

REPO_ROOT = Path(__file__).resolve().parent.parent
MAIN_DIR = REPO_ROOT / "main"
COMPONENTS_DIR = REPO_ROOT / "components"
MODULES_DIR = REPO_ROOT / "rodakos_modules"
THIRD_PARTY_DIR = REPO_ROOT / "third_party"
THIRD_PARTY_CJSON_DIR = THIRD_PARTY_DIR / "cjson"
THIRD_PARTY_CJSON_SOURCE = THIRD_PARTY_CJSON_DIR / "cJSON.c"
HAL_BOARDS_DIR = COMPONENTS_DIR / "rodakos_hal_boards"
BOARDS_ROOT = HAL_BOARDS_DIR / "boards"
OTA_STATE_DIR = COMPONENTS_DIR / "rodak_ota_state"

RELOCATABLE_COMPONENTS = (
    "rodak_appearance",
    "rodakos_fonts",
    "quirc",
    "esp_peer",
    "rodak_ota_state",
    "rodakos_hal_boards",
)


def resolve_component_dir(component_name: str, repo_root: Path = REPO_ROOT) -> Path:
    """Resolve a local RodakOS/helper component directory across rodakos_modules/ and components/."""
    for base in (repo_root / "rodakos_modules", repo_root / "components"):
        candidate = base / component_name
        if candidate.is_dir():
            return candidate
    raise FileNotFoundError(
        f"Component '{component_name}' was not found under rodakos_modules/ or components/ in {repo_root}"
    )


def resolve_include_roots(repo_root: Path = REPO_ROOT) -> list[Path]:
    """Return all active RodakOS C/C++ source roots in deterministic priority order."""
    roots: list[Path] = []
    for candidate in (
        repo_root / "main",
        repo_root / "components" / "rodakos_core",
        repo_root / "components" / "rodakos_cloud",
    ):
        if candidate.is_dir():
            roots.append(candidate)
    modules_dir = repo_root / "rodakos_modules"
    if modules_dir.is_dir():
        for mod_dir in sorted(modules_dir.glob("rodakos_*")):
            if mod_dir.is_dir():
                roots.append(mod_dir)
    return roots


def resolve_source(logical_path: str, repo_root: Path = REPO_ROOT) -> Path:
    """Resolve a logical RodakOS source path (e.g. 'phone_os/ota_direct_ab.cc') to its physical file."""
    normalized = logical_path.replace("\\", "/").lstrip("/")
    if normalized == "third_party/cjson/cJSON.c":
        candidate = repo_root / "third_party" / "cjson" / "cJSON.c"
        if not candidate.exists():
            raise FileNotFoundError(f"Missing vendored cJSON source: {candidate}")
        return candidate

    if normalized.startswith(("recovery/", "third_party/")):
        candidate = repo_root / normalized
        if not candidate.exists():
            raise FileNotFoundError(f"Logical source '{logical_path}' did not resolve: {candidate}")
        return candidate

    for prefix in ("components/", "rodakos_modules/"):
        if normalized.startswith(prefix):
            rest = normalized[len(prefix):]
            parts = rest.split("/", 1)
            if len(parts) == 2:
                comp_name, comp_rel = parts
                for base in (repo_root / "rodakos_modules", repo_root / "components"):
                    candidate = base / comp_name / comp_rel
                    if candidate.exists():
                        return candidate
            candidate = repo_root / normalized
            if candidate.exists():
                return candidate
            raise FileNotFoundError(
                f"Logical component source '{logical_path}' did not resolve under {repo_root}"
            )

    first_segment = normalized.split("/", 1)[0]
    if first_segment in RELOCATABLE_COMPONENTS and "/" in normalized:
        comp_rel = normalized.split("/", 1)[1]
        comp_dir = resolve_component_dir(first_segment, repo_root=repo_root)
        candidate = comp_dir / comp_rel
        if candidate.exists():
            return candidate
        raise FileNotFoundError(
            f"Logical component source '{logical_path}' did not resolve inside {comp_dir}"
        )

    rel = normalized[len("main/"):] if normalized.startswith("main/") else normalized
    for root_dir in resolve_include_roots(repo_root=repo_root):
        candidate = root_dir / rel
        if candidate.exists():
            return candidate

    raise FileNotFoundError(
        f"Logical source '{logical_path}' did not resolve to an existing file in {repo_root}"
    )


def iter_rodakos_manifests(repo_root: Path = REPO_ROOT) -> list[Path]:
    """Return all RodakOS core, HAL, module, and app idf_component.yml files managed for single-pin ownership."""
    manifests: list[Path] = []
    for fixed in (
        repo_root / "components" / "rodakos_core" / "idf_component.yml",
        repo_root / "components" / "rodakos_cloud" / "idf_component.yml",
        repo_root / "components" / "rodakos_hal_boards" / "idf_component.yml",
    ):
        if fixed.is_file():
            manifests.append(fixed)
    modules_dir = repo_root / "rodakos_modules"
    if modules_dir.is_dir():
        for manifest in sorted(modules_dir.glob("*/idf_component.yml")):
            if manifest.is_file():
                manifests.append(manifest)
    main_manifest = repo_root / "main" / "idf_component.yml"
    if main_manifest.is_file():
        manifests.append(main_manifest)
    return manifests


def parse_manifest_dependencies(manifest_path: Path) -> dict[str, str]:
    """Parse 2-space dependency keys and version pins from an idf_component.yml without requiring PyYAML."""
    text = manifest_path.read_bytes().replace(b"\r\n", b"\n").decode("utf-8")
    lines = text.splitlines()
    in_deps = False
    deps: dict[str, str] = {}
    current_dep: str | None = None
    # override_path makes the dependency a LocalSource whatever else it declares, so a version beside it,
    # before or after, must not turn the entry back into a Registry pin.
    local: set[str] = set()

    for raw_line in lines:
        stripped = raw_line.strip()
        if not stripped or stripped.startswith("#"):
            continue
        indent = len(raw_line) - len(raw_line.lstrip(" "))
        if indent == 0:
            in_deps = stripped == "dependencies:" or stripped.startswith("dependencies:")
            current_dep = None
            continue
        if not in_deps:
            continue
        if indent == 2 and ":" in stripped:
            key, rest = stripped.split(":", 1)
            dep_name = key.strip().strip("\"'")
            val = rest.split("#", 1)[0].strip().strip("\"'")
            deps[dep_name] = val
            current_dep = dep_name if not val else None
        elif indent == 4 and current_dep is not None and stripped.startswith("version:"):
            if current_dep not in local:
                _, rest = stripped.split(":", 1)
                deps[current_dep] = rest.split("#", 1)[0].strip().strip("\"'")
        elif indent == 4 and current_dep is not None and stripped.startswith("override_path:"):
            _, rest = stripped.split(":", 1)
            deps[current_dep] = "override:" + rest.split("#", 1)[0].strip().strip("\"'")
            local.add(current_dep)
    return deps


def resolve_manifest_for_dependency(dep_name: str, repo_root: Path = REPO_ROOT) -> Path:
    """Locate the single RodakOS idf_component.yml manifest that pins `dep_name`."""
    matches: list[Path] = []
    for manifest in iter_rodakos_manifests(repo_root=repo_root):
        deps = parse_manifest_dependencies(manifest)
        if dep_name in deps:
            matches.append(manifest)
    if len(matches) != 1:
        rels = [m.relative_to(repo_root).as_posix() for m in matches]
        raise LookupError(
            f"Expected exactly 1 RodakOS manifest pinning '{dep_name}', found {len(matches)}: {rels}"
        )
    return matches[0]


def discover_board_manifests(boards_root: Path = BOARDS_ROOT) -> dict[str, tuple[Path, dict[str, Any]]]:
    """Discover all board.json manifests under components/rodakos_hal_boards/boards/<vendor>/<board>/."""
    manifests: dict[str, tuple[Path, dict[str, Any]]] = {}
    if not boards_root.is_dir():
        return manifests
    for manifest_path in sorted(boards_root.glob("*/*/board.json")):
        data = json.loads(manifest_path.read_text(encoding="utf-8"))
        board_name = data.get("board")
        if not isinstance(board_name, str) or not board_name:
            raise ValueError(f"Invalid or missing 'board' key in {manifest_path}")
        if board_name in manifests:
            raise ValueError(f"Duplicate board '{board_name}' in {manifest_path}")
        manifests[board_name] = (manifest_path.parent, data)
    return manifests


def list_boards(boards_root: Path = BOARDS_ROOT) -> list[str]:
    """Return sorted board names discovered from board.json manifests."""
    return sorted(discover_board_manifests(boards_root).keys())


def load_board_manifest(board_name: str, boards_root: Path = BOARDS_ROOT) -> dict[str, Any]:
    """Load the board.json manifest for a single board name."""
    manifests = discover_board_manifests(boards_root)
    if board_name not in manifests:
        valid = ", ".join(sorted(manifests.keys()))
        raise KeyError(f"Unsupported board '{board_name}' (supported: {valid})")
    board_dir_path, data = manifests[board_name]
    enriched = dict(data)
    try:
        enriched["board_dir"] = board_dir_path.relative_to(REPO_ROOT).as_posix()
    except ValueError:
        enriched["board_dir"] = board_dir_path.as_posix()
    return enriched


def resolve_board_dir(board_name: str, boards_root: Path = BOARDS_ROOT) -> Path:
    """Return the physical directory of a supported board."""
    manifests = discover_board_manifests(boards_root)
    if board_name not in manifests:
        valid = ", ".join(sorted(manifests.keys()))
        raise KeyError(f"Unsupported board '{board_name}' (supported: {valid})")
    return manifests[board_name][0]
