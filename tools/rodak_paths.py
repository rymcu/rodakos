"""Central logical-to-physical path and board/dependency manifest resolver for RodakOS tools and tests."""

from __future__ import annotations

import json
import re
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


# Value prefixes parse_manifest_dependencies gives non-Registry sources; no Registry version spec starts with one.
NON_REGISTRY_PREFIXES = ("override:", "path:", "git:")
# DependencyItem fields in idf-component-manager 3.0.3 manifest/models.py:164-193, which forbids extras.
_DEPENDENCY_FIELDS = frozenset({
    "version", "public", "path", "git", "registry_url", "service_url", "rules", "matches",
    "override_path", "require", "pre_release",
})
_CONTAINER_FIELDS = frozenset({"rules", "matches"})


def _quoted(text: str, where: str) -> tuple[str, int]:
    """Read a YAML quoted scalar at the start of `text`; return its value and the closing quote index."""
    quote = text[0]
    if quote == '"':
        end = text.find('"', 1)
        if end < 0 or "\\" in text[1:end]:
            raise ValueError(f"Unsupported double-quoted scalar {text!r} in {where}")
        return text[1:end], end
    parts: list[str] = []
    start = 1
    while True:
        end = text.find("'", start)
        if end < 0:
            raise ValueError(f"Unterminated single-quoted scalar {text!r} in {where}")
        parts.append(text[start:end])
        if text[end + 1:end + 2] != "'":
            return "'".join(parts), end
        start = end + 2


def _scalar(text: str, where: str) -> str | None:
    """Read the scalar after a mapping key: None when only a comment or nothing follows."""
    text = text.strip()
    if not text or text.startswith("#"):
        return None
    if text[0] in "\"'":
        value, end = _quoted(text, where)
        rest = text[end + 1:].strip()
        if rest and not rest.startswith("#"):
            raise ValueError(f"Unexpected text after quoted scalar {text!r} in {where}")
        return value
    value = re.split(r"\s#", text, maxsplit=1)[0].strip()
    if value[0] in "[]{},&*!|>%@`?" or value == "-" or value.startswith("- ") or re.search(r":(\s|$)", value):
        raise ValueError(f"Unsupported YAML value {text!r} in {where}")
    if value in ("~", "null", "Null", "NULL"):
        return None
    return value


def _mapping_key(stripped: str, where: str) -> tuple[str, str] | None:
    """Split a block-mapping line into its unquoted key and the text after the colon."""
    if stripped[0] in "\"'":
        key, end = _quoted(stripped, where)
        rest = stripped[end + 1:].lstrip()
        if not rest.startswith(":"):
            raise ValueError(f"Quoted key without a mapping colon {stripped!r} in {where}")
        rest = rest[1:]
    else:
        if stripped[0] in "-?[{&*!|>%@`":
            return None
        match = re.search(r":(?=\s|$)", stripped)
        if match is None:
            return None
        key, rest = stripped[:match.start()].rstrip(), stripped[match.end():]
        if re.search(r"\s#", key):
            return None
    if rest and not rest[0].isspace():
        raise ValueError(f"Malformed mapping line {stripped!r} in {where}")
    return key, rest


def _dependency_value(name: str, scalar: str | None, fields: dict[str, str | None], where: str) -> str:
    """Return the version pin, or the source-tagged value of a non-Registry dependency.

    Source precedence follows Source.from_dependency (idf-component-manager 3.0.3 sources/__init__.py:46-51):
    `idf` is the IDF source, then git, then path or override_path (LocalSource), else the Registry. A
    version beside a git or local source, before or after it, never makes the entry a Registry pin.
    """
    if scalar is not None:
        version = scalar
    else:
        version = fields.get("version") or ""
        if name != "idf":
            sources = {key: fields[key] for key in ("git", "path", "override_path") if key in fields}
            for key, value in sources.items():
                if not value:
                    raise ValueError(f"Dependency '{name}' in {where} has an empty '{key}' source")
            if "git" in sources:
                if "override_path" in sources:
                    raise ValueError(f"Dependency '{name}' in {where} declares both git and override_path")
                subpath = sources.get("path")
                return "git:" + sources["git"] + (f"#path={subpath}" if subpath else "")
            if "path" in sources and "override_path" in sources:
                raise ValueError(f"Dependency '{name}' in {where} declares both path and override_path")
            if "override_path" in sources:
                return "override:" + sources["override_path"]
            if "path" in sources:
                return "path:" + sources["path"]
    if version.startswith(NON_REGISTRY_PREFIXES):
        raise ValueError(f"Dependency '{name}' in {where} has a version that names a non-Registry source: "
                         f"{version!r}")
    return version


def parse_manifest_dependencies(manifest_path: Path) -> dict[str, str]:
    """Parse the dependencies mapping of an idf_component.yml without requiring PyYAML.

    Returns each dependency's version pin; a git, path, or override_path source instead maps to
    `git:<url>[#path=<subpath>]`, `path:<path>`, or `override:<path>` with the path spelled exactly as
    declared. Duplicate keys, ambiguous sources, and YAML forms this reader cannot interpret raise
    ValueError rather than being read as something else.
    """
    text = manifest_path.read_bytes().replace(b"\r\n", b"\n").decode("utf-8")
    where = str(manifest_path)
    deps: dict[str, str] = {}
    seen_dependencies = False
    in_deps = False
    key_indent: int | None = None
    entry: dict[str, Any] | None = None

    def finish() -> None:
        nonlocal entry
        if entry is not None:
            deps[entry["name"]] = _dependency_value(entry["name"], entry["scalar"], entry["fields"], where)
        entry = None

    for raw_line in text.splitlines():
        stripped = raw_line.strip()
        if not stripped or stripped.startswith("#"):
            continue
        body = raw_line.lstrip(" ")
        indent = len(raw_line) - len(body)
        if in_deps and body.startswith("\t"):
            raise ValueError(f"Tab indentation in the dependencies of {where}")
        if indent == 0:
            finish()
            in_deps = False
            if stripped.startswith(("---", "...")):
                continue
            try:
                split = _mapping_key(stripped, where)
            except ValueError:
                if "dependencies" in stripped:
                    raise
                continue
            if split is None or split[0] != "dependencies":
                continue
            if seen_dependencies:
                raise ValueError(f"Duplicate top-level 'dependencies' mapping in {where}")
            seen_dependencies = True
            if split[1].split("#", 1)[0].strip() == "{}":
                continue
            if _scalar(split[1], where) is not None:
                raise ValueError(f"Unsupported inline dependencies value in {where}")
            in_deps = True
            key_indent = None
            continue
        if not in_deps:
            continue
        if key_indent is None:
            key_indent = indent
        if indent < key_indent:
            raise ValueError(f"Inconsistent dependency indentation {raw_line!r} in {where}")
        if indent == key_indent:
            finish()
            split = _mapping_key(stripped, where)
            if split is None or not split[0]:
                raise ValueError(f"Unsupported dependency entry {raw_line!r} in {where}")
            name, rest = split
            if name == "<<":
                raise ValueError(f"Unsupported YAML merge key in the dependencies of {where}")
            if name in deps:
                raise ValueError(f"Duplicate dependency '{name}' in {where}")
            entry = {"name": name, "scalar": _scalar(rest, where), "fields": {}, "indent": None, "last": None}
            continue
        if entry is None:
            raise ValueError(f"Unexpected nested line {raw_line!r} in the dependencies of {where}")
        if entry["scalar"] is not None:
            raise ValueError(f"Dependency '{entry['name']}' in {where} mixes a scalar pin with nested lines")
        if entry["indent"] is None:
            entry["indent"] = indent
        if indent < entry["indent"]:
            raise ValueError(f"Inconsistent dependency field indentation {raw_line!r} in {where}")
        last = entry["last"]
        container = last is not None and last in _CONTAINER_FIELDS and entry["fields"][last] is None
        if indent > entry["indent"] or stripped == "-" or stripped.startswith("- "):
            if not container:
                raise ValueError(f"Unexpected nested line {raw_line!r} under '{entry['name']}' in {where}")
            item = stripped[1:].lstrip() if stripped.startswith("-") else stripped
            split = _mapping_key(item, where) if item else None
            if split is not None and split[0] == "version":
                raise ValueError(f"Unsupported conditional version under '{entry['name']}' in {where}")
            continue
        split = _mapping_key(stripped, where)
        if split is None:
            raise ValueError(f"Unsupported dependency field {raw_line!r} under '{entry['name']}' in {where}")
        field, rest = split
        if field not in _DEPENDENCY_FIELDS:
            raise ValueError(f"Unknown field '{field}' for dependency '{entry['name']}' in {where}")
        if field in entry["fields"]:
            raise ValueError(f"Duplicate field '{field}' for dependency '{entry['name']}' in {where}")
        if field in _CONTAINER_FIELDS:
            value = None if not rest.strip() or rest.strip().startswith("#") else rest.strip()
        else:
            value = _scalar(rest, where)
        entry["fields"][field] = value
        entry["last"] = field
    finish()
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
