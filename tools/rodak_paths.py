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
_NULL_SCALARS = ("~", "null", "Null", "NULL")
# A plain scalar cannot start a flow collection, anchor, alias, tag, block scalar, directive, or quote.
_INDICATOR_FIRST = re.compile(r"""^([\[\]{},#&*!|>'"%@`]|[-?:](\s|$))""")
# YAML also breaks lines at NEL, LS, and PS, which a line-based reader would not see.
_CONTROL = re.compile("[\x00-\x08\x0b-\x1f\x7f-\x9f\u2028\u2029\ufeff]")
# Plain scalars the YAML 1.1 resolvers PyYAML uses turn into null, bool, int, float, timestamp, merge, or
# value nodes. As keys they would alias (`true` and `True`, `1` and `01`); as source or version text they
# would reach the component manager as something other than the spelled string.
_TYPED = re.compile(r"""~|null|Null|NULL|<<|=
    |yes|Yes|YES|no|No|NO|true|True|TRUE|false|False|FALSE|on|On|ON|off|Off|OFF
    |[-+]?(0b[01_]+|0x[0-9a-fA-F_]+|0[0-7_]*|[1-9][0-9_]*(:[0-5]?[0-9])*)
    |[-+]?([0-9][0-9_]*)?\.[0-9_]*([eE][-+][0-9]+)?|[-+]?[0-9][0-9_]*(:[0-5]?[0-9])+\.[0-9_]*
    |[-+]?\.(inf|Inf|INF)|\.(nan|NaN|NAN)|[0-9]{4}-[0-9]{1,2}-[0-9]{1,2}([Tt\x20].*)?""", re.X)
# Dependency fields the component manager reads as strings; bool fields such as `public` may stay plain.
_STRING_FIELDS = frozenset({"version", "path", "git", "override_path", "registry_url", "service_url", "require"})
# Outside quoted scalars and comments the subset has no flow collection, anchor, alias, tag, explicit key, or
# merge key, so plain text carrying one of these indicators anywhere is rejected rather than read past.
_FORBIDDEN = re.compile(r"<<|[{}\[\]&*!?]")
_FORBIDDEN_KINDS = {"<<": "merge key", "&": "anchor", "*": "alias", "!": "tag", "?": "explicit key"}
# Unquoted keys are Registry, local component, and manifest field names; a key starting with `-`, `.`, or `@`,
# or holding whitespace, quotes, or a document marker, is a fragment of something the reader does not parse.
_PLAIN_KEY = re.compile(r"[A-Za-z0-9_][A-Za-z0-9_./@-]*")
_PLAIN_KEY_END = re.compile(r" #|:(?= |$)")
_COMMENT = re.compile(r" #")


class _Plain(str):
    """A plain (unquoted) scalar, which YAML may resolve to a non-string type."""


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


def _is_plain(text: str) -> bool:
    """Whether `text` is one complete single-line plain scalar with no comment."""
    return not _INDICATOR_FIRST.match(text) and not re.search(r":(\s|$)|\s#", text)


def _scalar(text: str, where: str) -> tuple[str | None, bool]:
    """Read the non-empty scalar text after a key or dash: its value, and whether a plain line may continue it."""
    if text[0] in "\"'":
        value, end = _quoted(text, where)
        rest = text[end + 1:]
        if rest.strip() and not re.match(r"\s+#", rest):
            raise ValueError(f"Unexpected text after quoted scalar {text!r} in {where}")
        return value, False
    value = re.split(r"\s#", text, maxsplit=1)[0].rstrip()
    if not _is_plain(value):
        raise ValueError(f"Unsupported YAML value {text!r} in {where}: flow collections, anchors, aliases, tags, "
                         "block scalars, and ': ' inside plain scalars are outside the manifest subset")
    if value in ("<<", "="):
        raise ValueError(f"Unsupported YAML merge or value indicator {text!r} in {where}")
    return (None if value in _NULL_SCALARS else _Plain(value)), value == text


def _plain_key(key: str, where: str) -> str:
    if not _PLAIN_KEY.fullmatch(key) or "---" in key or "..." in key or _TYPED.fullmatch(key):
        raise ValueError(f"Unsupported YAML key {key!r} in {where}")
    return key


def _split_key(text: str, where: str) -> tuple[str, str] | None:
    """Split `key: rest` into the key and the text after the colon, or None when `text` is not a mapping entry."""
    if text[0] in "\"'":
        key, end = _quoted(text, where)
        match = re.match(r" *:(?=\s|$)", text[end + 1:])
        return (key, text[end + 1 + match.end():]) if match else None
    match = re.search(r":(?=\s|$)", text)
    if match is None or re.search(r"\s#", text[:match.start()]):
        return None
    return _plain_key(text[:match.start()].rstrip(), where), text[match.end():]


def _scan_line(body: str, number: int, where: str) -> None:
    """Check one physical line, indentation removed, token by token where the block reader splits it.

    A quote opens a quoted scalar only where a key or value starts, as in _split_key and _scalar; anywhere
    else it is plain text and cannot hide what follows it. Plain keys must match _PLAIN_KEY, and plain text
    outside comments must not carry any _FORBIDDEN indicator.
    """
    pos, key_allowed = 0, True
    while True:
        while body.startswith(" ", pos):
            pos += 1
        if pos == len(body) or body[pos] == "#":
            return
        if key_allowed and body[pos] == "-" and body[pos + 1:pos + 2] in ("", " "):
            pos += 1
            continue
        if body[pos] in "\"'":
            _, end = _quoted(body[pos:], where)
            pos += end + 1
            separator = re.match(r" *:(?= |$)", body[pos:]) if key_allowed else None
            if separator:
                pos, key_allowed = pos + separator.end(), False
                continue
            if body[pos:].strip() and not re.match(r" +#", body[pos:]):
                raise ValueError(f"Unexpected text after quoted scalar {body!r} at line {number} in {where}")
            return
        match = (_PLAIN_KEY_END if key_allowed else _COMMENT).search(body, pos)
        token = body[pos:match.start() if match else len(body)]
        is_key = key_allowed and match is not None and match.group() != " #"
        bad = _FORBIDDEN.search(token)
        if bad:
            role = "key" if is_key else "line" if key_allowed else "value"
            kind = _FORBIDDEN_KINDS.get(bad.group(), "flow collection")
            raise ValueError(f"Unsupported YAML {role} {token!r} at line {number} in {where}: "
                             f"{kind} indicator {bad.group()!r} is outside the manifest subset")
        if not is_key:
            return
        _plain_key(token.rstrip(" "), where)
        pos, key_allowed = match.end(), False


def _context(path: tuple[Any, ...]) -> str:
    if path[:1] == ("dependencies",):
        return {1: "dependency", 2: "dependency field"}.get(len(path), "dependency rule")
    return "YAML"


class _BlockYaml:
    """Recursive-descent reader for the block-YAML subset RodakOS manifests use.

    Accepts block mappings with plain or quoted keys, block sequences (including compact `- key: value`
    items), single-line plain and quoted scalars, plain scalars folded over directly following
    more-indented lines, and comments. Everything else (flow collections, anchors, aliases, merges, tags,
    block scalars, directives, document markers, explicit keys, tabs, duplicate keys, indentless sequences,
    and non-mapping roots) raises ValueError, so no input is skipped or partly read. Every physical line is
    checked whole before any indentation or key is read from it.
    """

    def __init__(self, text: str, where: str):
        if "\t" in text:
            raise ValueError(f"Tab indentation or tab character in {where}")
        if _CONTROL.search(text):
            raise ValueError(f"Control character in {where}")
        self.where = where
        self.lines: list[tuple[int, int, str]] = []
        for number, raw in enumerate(text.split("\n"), 1):
            # A column-zero marker ends or starts a document whatever follows it, and text after `--- ` is
            # a node of the next document, so the marker is rejected before the line could read as a key.
            if raw.startswith(("---", "...")):
                raise ValueError(f"Unsupported YAML document marker {raw!r} at line {number} in {where}")
            if raw.startswith("%"):
                raise ValueError(f"Unsupported YAML directive {raw!r} at line {number} in {where}")
            body = raw.strip(" ")
            if body:
                _scan_line(body, number, where)
            if body and not body.startswith("#"):
                self.lines.append((number, len(raw) - len(raw.lstrip(" ")), body))
        self.index = 0

    def document(self) -> dict[str, Any]:
        if not self.lines or self.lines[0][1] != 0 or self.lines[0][2].startswith("-"):
            raise ValueError(f"Manifest {self.where} is not a block mapping at column 0")
        root = self.mapping(0, ())
        if self.index != len(self.lines):
            raise ValueError(f"Unconsumed manifest line {self.lines[self.index][2]!r} in {self.where}")
        return root

    def peek_indent(self) -> int:
        return self.lines[self.index][1] if self.index < len(self.lines) else -1

    def node(self, indent: int, path: tuple[Any, ...]) -> Any:
        text = self.lines[self.index][2]
        return self.sequence(indent, path) if text == "-" or text.startswith("- ") else self.mapping(indent, path)

    def mapping(self, indent: int, path: tuple[Any, ...]) -> dict[str, Any]:
        result: dict[str, Any] = {}
        while self.peek_indent() >= indent:
            number, line_indent, text = self.lines[self.index]
            if line_indent > indent:
                raise ValueError(f"Inconsistent {_context(path + (next(reversed(result), None),))} indentation "
                                 f"{text!r} at line {number} in {self.where}")
            split = _split_key(text, self.where)
            if split is None:
                raise ValueError(f"Unsupported YAML line {text!r} at line {number} in {self.where}, "
                                 "expected a block mapping entry")
            key, rest = split
            if key in result:
                raise ValueError(self.duplicate(path, key))
            self.index += 1
            result[key] = self.value(rest.strip(), indent, path + (key,))
        return result

    def sequence(self, indent: int, path: tuple[Any, ...]) -> list[Any]:
        items: list[Any] = []
        while self.peek_indent() >= indent:
            number, line_indent, text = self.lines[self.index]
            if line_indent > indent or not (text == "-" or text.startswith("- ")):
                raise ValueError(f"Inconsistent {_context(path)} sequence line {text!r} at line {number} "
                                 f"in {self.where}")
            body = text[1:].lstrip(" ")
            item_path = path + (len(items),)
            if body and not body.startswith("#") and (body.startswith("- ") or _split_key(body, self.where)):
                # A compact nested node starts at the column of its first character after the dash.
                self.lines[self.index] = (number, indent + len(text) - len(body), body)
                items.append(self.node(self.lines[self.index][1], item_path))
            else:
                self.index += 1
                items.append(self.value(body, indent, item_path))
        return items

    def value(self, text: str, indent: int, path: tuple[Any, ...]) -> Any:
        if not text or text.startswith("#"):
            return self.node(self.peek_indent(), path) if self.peek_indent() > indent else None
        value, continuable = _scalar(text, self.where)
        previous = self.lines[self.index - 1][0]
        while self.peek_indent() > indent:
            number, _, line = self.lines[self.index]
            if not continuable or value is None or number != previous + 1 or not _is_plain(line):
                if path[:1] == ("dependencies",) and len(path) == 2:
                    raise ValueError(f"Dependency '{path[1]}' in {self.where} mixes a scalar pin with nested lines")
                raise ValueError(f"Unexpected nested line {line!r} under '{path[-1]}' in {self.where}")
            value, previous = _Plain(f"{value} {line}"), number
            self.index += 1
        return value

    def duplicate(self, path: tuple[Any, ...], key: str) -> str:
        if path == () and key == "dependencies":
            return f"Duplicate top-level 'dependencies' mapping in {self.where}"
        if path == ("dependencies",):
            return f"Duplicate dependency '{key}' in {self.where}"
        if len(path) == 2 and path[0] == "dependencies":
            return f"Duplicate field '{key}' for dependency '{path[1]}' in {self.where}"
        return f"Duplicate key '{key}' under {'/'.join(map(str, path)) or 'the manifest root'} in {self.where}"


def load_manifest(manifest_path: Path) -> dict[str, Any]:
    """Read a whole idf_component.yml through the strict block-YAML subset, without requiring PyYAML."""
    text = manifest_path.read_bytes().replace(b"\r\n", b"\n").decode("utf-8-sig")
    return _BlockYaml(text, str(manifest_path)).document()


def _check_string(name: str, field: str, value: str | None, where: str) -> None:
    if isinstance(value, _Plain) and _TYPED.fullmatch(value):
        raise ValueError(f"Dependency '{name}' in {where} has a plain {field} {value!r} that YAML reads as a "
                         "non-string scalar; quote it")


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
                return f"git:{sources['git']}" + (f"#path={subpath}" if subpath else "")
            if "path" in sources and "override_path" in sources:
                raise ValueError(f"Dependency '{name}' in {where} declares both path and override_path")
            if "override_path" in sources:
                return f"override:{sources['override_path']}"
            if "path" in sources:
                return f"path:{sources['path']}"
    if version.startswith(NON_REGISTRY_PREFIXES):
        raise ValueError(f"Dependency '{name}' in {where} has a version that names a non-Registry source: "
                         f"{version!r}")
    return str(version)


def _dependency_fields(name: str, body: dict[str, Any], where: str) -> dict[str, str | None]:
    """Validate one dependency's mapping and return its scalar fields."""
    fields: dict[str, str | None] = {}
    for field, value in body.items():
        if field not in _DEPENDENCY_FIELDS:
            raise ValueError(f"Unknown field '{field}' for dependency '{name}' in {where}")
        if field not in _CONTAINER_FIELDS:
            if not (value is None or isinstance(value, str)):
                raise ValueError(f"Unsupported YAML value for field '{field}' of dependency '{name}' in {where}")
            # idf-component-manager 3.0.3 also takes the bool `require: false` to keep a dependency out of
            # REQUIRES. Only a local path or override_path component may spell it plain, and only as `false`.
            local = "git" not in body and ("path" in body or "override_path" in body)
            if field in _STRING_FIELDS and not (field == "require" and value == "false" and local):
                _check_string(name, field, value, where)
            fields[field] = value
            continue
        # A rule or match carrying its own version would make the pin depend on the build configuration.
        if not isinstance(value, list) or not value:
            raise ValueError(f"Field '{field}' of dependency '{name}' in {where} is not a block sequence")
        for item in value:
            if isinstance(item, dict) and "version" in item:
                raise ValueError(f"Unsupported conditional version under '{name}' in {where}")
            if not isinstance(item, dict) or set(item) != {"if"} or not isinstance(item["if"], str):
                raise ValueError(f"Unsupported '{field}' item {item!r} under '{name}' in {where}")
            _check_string(name, f"{field} condition", item["if"], where)
    return fields


def parse_manifest_dependencies(manifest_path: Path) -> dict[str, str]:
    """Parse the dependencies mapping of an idf_component.yml without requiring PyYAML.

    Returns each dependency's version pin; a git, path, or override_path source instead maps to
    `git:<url>[#path=<subpath>]`, `path:<path>`, or `override:<path>` with the path spelled exactly as
    declared. The whole manifest must fit the strict block-YAML subset of load_manifest; duplicate keys,
    ambiguous sources, conditional versions, and forms outside that subset raise ValueError rather than
    being skipped or read as something else.
    """
    where = str(manifest_path)
    root = load_manifest(manifest_path)
    entries = root.get("dependencies")
    if entries is None:
        return {}
    if isinstance(entries, str):
        raise ValueError(f"Unsupported inline dependencies value in {where}")
    if not isinstance(entries, dict):
        raise ValueError(f"Unsupported dependency entry: the dependencies of {where} are not a block mapping")
    deps: dict[str, str] = {}
    for name, body in entries.items():
        if not name or isinstance(body, list):
            raise ValueError(f"Unsupported dependency entry '{name}' in {where}")
        if isinstance(body, dict):
            deps[name] = _dependency_value(name, None, _dependency_fields(name, body, where), where)
        else:
            _check_string(name, "version", body, where)
            deps[name] = _dependency_value(name, body, {}, where)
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
