"""Central logical-to-physical path and board manifest resolver for RodakOS tools and tests."""

from __future__ import annotations

import json
from pathlib import Path
from typing import Any

REPO_ROOT = Path(__file__).resolve().parent.parent
MAIN_DIR = REPO_ROOT / "main"
COMPONENTS_DIR = REPO_ROOT / "components"
THIRD_PARTY_DIR = REPO_ROOT / "third_party"
THIRD_PARTY_CJSON_DIR = THIRD_PARTY_DIR / "cjson"
THIRD_PARTY_CJSON_SOURCE = THIRD_PARTY_CJSON_DIR / "cJSON.c"
HAL_BOARDS_DIR = COMPONENTS_DIR / "rodakos_hal_boards"
BOARDS_ROOT = HAL_BOARDS_DIR / "boards"
OTA_STATE_DIR = COMPONENTS_DIR / "rodak_ota_state"


def resolve_source(logical_path: str) -> Path:
    """Resolve a logical RodakOS source path (e.g. 'phone_os/ota_direct_ab.cc') to its file."""
    normalized = logical_path.replace("\\", "/").lstrip("/")
    if normalized == "third_party/cjson/cJSON.c":
        candidate = THIRD_PARTY_CJSON_SOURCE
    elif normalized.startswith(("components/", "recovery/", "third_party/", "main/")):
        candidate = REPO_ROOT / normalized
    else:
        candidate = MAIN_DIR / normalized
    if not candidate.exists():
        raise FileNotFoundError(
            f"Logical source '{logical_path}' did not resolve to an existing file: {candidate}"
        )
    return candidate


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
    enriched["board_dir"] = board_dir_path.relative_to(REPO_ROOT).as_posix()
    return enriched


def resolve_board_dir(board_name: str, boards_root: Path = BOARDS_ROOT) -> Path:
    """Return the physical directory of a supported board."""
    manifests = discover_board_manifests(boards_root)
    if board_name not in manifests:
        valid = ", ".join(sorted(manifests.keys()))
        raise KeyError(f"Unsupported board '{board_name}' (supported: {valid})")
    return manifests[board_name][0]
