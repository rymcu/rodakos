#!/usr/bin/env python3
"""Generate topological ComposeStandard(StandardCtx&) C++ code from products/<product>/product.json."""

from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import re
import sys
from typing import Any

REPO_ROOT = Path(__file__).resolve().parent.parent
if str(REPO_ROOT / "tools") not in sys.path:
    sys.path.insert(0, str(REPO_ROOT / "tools"))

import rodak_paths  # noqa: E402

PRODUCT_ID_RE = re.compile(r"^[a-z][a-z0-9_]*$")
COMPONENT_NAME_RE = re.compile(r"^[A-Za-z0-9_][A-Za-z0-9_-]*$")
VALID_TIERS = ("standard", "advanced")
# Canonical Stage A topological module order.
CANONICAL_STAGE_A_FEATURES = (
    "iot_kit",
    "storage",
    "usb_msc",
    "jpeg_alloc",
    "ui",
    "appearance",
    "motion",
    "audio",
    "voice",
    "camera",
    "rtc",
    "apps",
    "miniapp",
)
# A selected module REQUIRES these modules, which only exist in EXTRA_COMPONENT_DIRS when their
# own feature is selected, so the recipe would otherwise fail later inside ESP-IDF. The 'ui'
# children mirror the root CMakeLists.txt Stage A gate.
FEATURE_PREREQUISITES = {
    "usb_msc": ("storage",),
    "appearance": ("ui",),
    "motion": ("ui",),
    "voice": ("audio",),
    "camera": ("jpeg_alloc",),
    "apps": ("ui",),
    "miniapp": ("ui", "apps"),
}
# The root CMakeLists.txt Stage A chip rules, checked against the board's chip. First the hardware,
# from ESP-IDF 6.0.2 soc_caps.h SOC_USB_OTG_SUPPORTED / SOC_SPIRAM_SUPPORTED: these modules have no
# internal-RAM fallback, but a PSRAM-capable chip whose board fits no PSRAM is still accepted. Then
# each module's idf_component.yml resolves its managed components only for esp32s3 (rtc through
# esp_peer's esp_libsrtp), and screen_jpeg_allocation.cc rejects any other target with #error.
USB_OTG_TARGETS = ("esp32s2", "esp32s3", "esp32p4", "esp32h4")
PSRAM_TARGETS = ("esp32", "esp32s2", "esp32s3", "esp32p4")
MANAGED_COMPONENT_TARGETS = ("esp32s3",)
PSRAM_HARDWARE_ONLY_FEATURES = ("appearance", "miniapp")
FEATURE_CHIP_TARGETS = {
    "usb_msc": ("USB OTG", USB_OTG_TARGETS),
    "jpeg_alloc": ("PSRAM", PSRAM_TARGETS),
    "audio": ("PSRAM", PSRAM_TARGETS),
    "voice": ("PSRAM", PSRAM_TARGETS),
    "camera": ("PSRAM", PSRAM_TARGETS),
    "rtc": ("PSRAM", PSRAM_TARGETS),
}
CAPABILITY_REQUIRED_FEATURE = {
    "status_led": "iot_kit",
    "temp_humidity_sensor": "iot_kit",
    "relay_actuator": "iot_kit",
    "compact_display": "ui",
    "sd_storage": "storage",
    "audio_output": "audio",
    "motion_sensor": "motion",
}
CAPABILITY_KEYS = (
    "status_led",
    "temp_humidity_sensor",
    "board_buttons",
    "compact_display",
    "battery",
    "relay_actuator",
    "sd_storage",
    "audio_output",
    "motion_sensor",
)
# Stage A modules and exclusive managed dependencies that may enter main REQUIRES only when at
# least one owning Stage A feature is enabled in product.json.
STAGE_A_GUARDED_REQUIRES: tuple[tuple[tuple[str, ...], tuple[str, ...]], ...] = (
    (("iot_kit",), ("rodakos_iot_kit",)),
    (("ui",), ("rodakos_ui", "rodakos_fonts", "lvgl", "lvgl__lvgl", "esp_lvgl_port",
               "espressif__esp_lvgl_port")),
    (("appearance",), ("rodak_appearance",)),
    (("jpeg_alloc",), ("rodakos_jpeg_alloc", "esp_new_jpeg", "espressif__esp_new_jpeg")),
    (("voice",), ("rodakos_voice", "esp-sr", "espressif__esp-sr")),
    (("camera",), ("rodakos_camera", "quirc", "esp_video", "espressif__esp_video")),
    (("rtc",), ("rodakos_rtc", "esp_peer", "esp_libsrtp", "espressif__esp_libsrtp")),
    (("usb_msc",), ("rodakos_usb_msc", "esp_tinyusb", "espressif__esp_tinyusb", "tinyusb",
                    "espressif__tinyusb")),
    (("apps",), ("rodakos_apps",)),
    (("miniapp",), ("rodakos_miniapp",)),
    (("audio", "voice"), ("rodakos_audio", "esp_codec_dev", "espressif__esp_codec_dev")),
    (("storage", "usb_msc"), ("rodakos_storage",)),
)


def _c_escape(text: str) -> str:
    return text.replace("\\", "\\\\").replace('"', '\\"')


def _reject_duplicate_keys(pairs: list[tuple[str, Any]]) -> dict[str, Any]:
    result: dict[str, Any] = {}
    for key, value in pairs:
        if key in result:
            raise ValueError(f"repeats key {key!r}, which JSON readers resolve differently")
        result[key] = value
    return result


def _reject_constant(name: str) -> Any:
    raise ValueError(f"non-standard JSON constant {name}")


def _load_manifest_json(product_json_path: Path) -> Any:
    try:
        return json.loads(
            product_json_path.read_text(encoding="utf-8"),
            object_pairs_hook=_reject_duplicate_keys,
            parse_constant=_reject_constant,
        )
    except ValueError as error:
        raise ValueError(f"{product_json_path}: {error}") from error


def _validate_feature_recipe(product_json_path: Path, features: list[str]) -> None:
    # Same order as the root CMakeLists.txt: the 'ui' children, then the rtc peers, then the
    # module prerequisites, so a recipe that breaks several rules names the same one in both.
    ui_children = [f for f in features if FEATURE_PREREQUISITES.get(f) == ("ui",)]
    module_owners = [f for f in features if f in FEATURE_PREREQUISITES and f not in ui_children]
    for feature in ui_children:
        _require_prerequisites(product_json_path, features, feature)
    # The two WebRTC peers, as root CMakeLists.txt and rodakos_rtc select them.
    if "rtc" in features:
        if "ui" in features and "jpeg_alloc" not in features:
            raise ValueError(
                f"{product_json_path}: Stage A features 'ui' and 'rtc' select the display peer, "
                f"which requires 'jpeg_alloc' (got {features})"
            )
        if "camera" not in features and "ui" not in features:
            raise ValueError(
                f"{product_json_path}: Stage A feature 'rtc' has no transport; add 'camera' or "
                f"'ui' with 'jpeg_alloc' (got {features})"
            )
    for feature in module_owners:
        _require_prerequisites(product_json_path, features, feature)


def _require_prerequisites(product_json_path: Path, features: list[str], feature: str) -> None:
    missing = [req for req in FEATURE_PREREQUISITES[feature] if req not in features]
    if missing:
        raise ValueError(
            f"{product_json_path}: Stage A feature '{feature}' requires {missing} "
            f"(got {features})"
        )


def _load_amend_yaml(text: str) -> Any:
    try:
        import yaml  # noqa: PLC0415
    except ImportError:
        try:
            from ruamel.yaml import YAML  # noqa: PLC0415
        except ImportError:
            return None
        parser = YAML(typ="safe")
        parser.allow_duplicate_keys = False
        return parser.load(text)

    class _Loader(yaml.SafeLoader):
        def construct_mapping(self, node: Any, deep: bool = False) -> dict[Any, Any]:
            seen: set[Any] = set()
            for key_node, _ in node.value:
                if key_node.tag == "tag:yaml.org,2002:merge":
                    raise ValueError(f"merge key at {key_node.start_mark}")
                key = self.construct_object(key_node, deep=True)
                if key in seen:
                    raise ValueError(f"repeats {key!r} at {key_node.start_mark}")
                seen.add(key)
            return super().construct_mapping(node, deep)

    return yaml.load(text, Loader=_Loader)


def _validate_confined_amend_dir(
    product_json_path: Path, raw_amend_dir: str, resolved_amend: Path
) -> None:
    if resolved_amend.is_symlink():
        raise ValueError(
            f"{product_json_path}: amend_dir '{raw_amend_dir}' must not be a symbolic link"
        )
    if not (resolved_amend / "board_amend.yaml").is_file():
        raise FileNotFoundError(
            f"{product_json_path}: amend_dir '{raw_amend_dir}' is missing board_amend.yaml"
        )
    for walk_root, dirnames, filenames in os.walk(resolved_amend, followlinks=False):
        root_path = Path(walk_root)
        for entry_name in (*dirnames, *filenames):
            entry_path = root_path / entry_name
            if entry_path.is_symlink():
                raise ValueError(
                    f"{product_json_path}: amend_dir '{raw_amend_dir}' contains symbolic link "
                    f"'{entry_path.name}'"
                )
    amend_root = resolved_amend.resolve(strict=True)
    manifest_text = (amend_root / "board_amend.yaml").read_text(encoding="utf-8")
    manifest = _load_amend_yaml(manifest_text)
    if manifest is None:
        return
    if not isinstance(manifest, dict):
        raise ValueError(
            f"{product_json_path}: board_amend.yaml in '{raw_amend_dir}' must be a YAML mapping"
        )
    apply_items = manifest.get("apply")
    if not isinstance(apply_items, list) or not apply_items:
        raise ValueError(
            f"{product_json_path}: board_amend.yaml in '{raw_amend_dir}' must declare a non-empty "
            "'apply' list"
        )
    for idx, item in enumerate(apply_items):
        if not isinstance(item, str) or not item.strip():
            raise ValueError(
                f"{product_json_path}: board_amend.yaml apply[{idx}] in '{raw_amend_dir}' must be "
                "a non-empty string"
            )
        item_path = Path(item)
        if item.startswith("~") or os.path.isabs(item) or item_path.is_absolute() or ".." in item_path.parts:
            raise ValueError(
                f"{product_json_path}: board_amend.yaml apply[{idx}] '{item}' escapes amend_dir "
                f"'{raw_amend_dir}'"
            )
        target = (amend_root / item_path).resolve(strict=False)
        try:
            target.relative_to(amend_root)
        except ValueError as err:
            raise ValueError(
                f"{product_json_path}: board_amend.yaml apply[{idx}] '{item}' escapes amend_dir "
                f"'{raw_amend_dir}'"
            ) from err
        if target == amend_root or not target.is_file():
            raise ValueError(
                f"{product_json_path}: board_amend.yaml apply[{idx}] '{item}' must name an "
                f"existing file inside '{raw_amend_dir}'"
            )


def _validate_feature_chip(product_json_path: Path, features: list[str], chip: str) -> None:
    for feature in features:
        if feature not in FEATURE_CHIP_TARGETS:
            continue
        capability, targets = FEATURE_CHIP_TARGETS[feature]
        if chip not in targets:
            raise ValueError(
                f"{product_json_path}: Stage A feature '{feature}' requires a chip with "
                f"{capability}; board chip '{chip}' has none (supported: {list(targets)})"
            )
        if chip not in MANAGED_COMPONENT_TARGETS:
            raise ValueError(
                f"{product_json_path}: Stage A feature '{feature}' is restricted to "
                f"{list(MANAGED_COMPONENT_TARGETS)}, the only targets its managed components and "
                f"ABI resolve for; board chip '{chip}' is not supported"
            )
    for feature in PSRAM_HARDWARE_ONLY_FEATURES:
        if feature in features and chip not in PSRAM_TARGETS:
            raise ValueError(
                f"{product_json_path}: Stage A feature '{feature}' requires a chip with "
                f"PSRAM; board chip '{chip}' has none (supported: {list(PSRAM_TARGETS)})"
            )


def load_and_validate_product(
    product_json_path: Path,
    *,
    repo_root: Path = REPO_ROOT,
    boards_root: Path | None = None,
    idf_target: str | None = None,
) -> dict[str, Any]:
    """Load, validate, and normalize a RodakOS product.json manifest.

    idf_target is the target a build directory or shell already selected; like the root
    CMakeLists.txt, it must be the board's chip, checked after every recipe and chip rule.
    """
    if not product_json_path.is_file():
        raise FileNotFoundError(f"Missing product manifest: {product_json_path}")

    raw = _load_manifest_json(product_json_path)
    if not isinstance(raw, dict):
        raise ValueError(f"{product_json_path}: root must be a JSON object")

    product = raw.get("product")
    if not isinstance(product, str) or not PRODUCT_ID_RE.match(product):
        raise ValueError(
            f"{product_json_path}: 'product' must match {PRODUCT_ID_RE.pattern}, got {product!r}"
        )

    tier = raw.get("tier", "standard")
    if tier not in VALID_TIERS:
        raise ValueError(f"{product_json_path}: 'tier' must be one of {VALID_TIERS}, got {tier!r}")

    board_name = raw.get("board")
    if not isinstance(board_name, str) or not board_name:
        raise ValueError(f"{product_json_path}: missing required string 'board'")

    effective_boards_root = boards_root or (repo_root / "components" / "rodakos_hal_boards" / "boards")
    board_meta = rodak_paths.load_board_manifest(board_name, boards_root=effective_boards_root)

    raw_features = raw.get("features")
    if not isinstance(raw_features, list) or not all(isinstance(f, str) for f in raw_features):
        raise ValueError(f"{product_json_path}: 'features' must be a list of Stage A feature names")
    unknown_features = [f for f in raw_features if f not in CANONICAL_STAGE_A_FEATURES]
    if unknown_features:
        raise ValueError(
            f"{product_json_path}: unknown Stage A features {unknown_features}; "
            f"valid={CANONICAL_STAGE_A_FEATURES}"
        )
    if len(set(raw_features)) != len(raw_features):
        raise ValueError(f"{product_json_path}: duplicate entries in 'features': {raw_features}")
    # main/CMakeLists.txt fails configure on an empty RODAKOS_FEATURES_CSV.
    if not raw_features:
        raise ValueError(f"{product_json_path}: 'features' must select at least one Stage A feature")

    # Canonicalize features into deterministic Stage A topological order.
    ordered_features = [f for f in CANONICAL_STAGE_A_FEATURES if f in raw_features]
    _validate_feature_recipe(product_json_path, ordered_features)
    _validate_feature_chip(product_json_path, ordered_features, str(board_meta["chip"]))
    if idf_target and idf_target != board_meta["chip"]:
        raise ValueError(
            f"{product_json_path}: IDF_TARGET '{idf_target}' does not match board '{board_name}' "
            f"chip '{board_meta['chip']}'"
        )

    raw_caps = raw.get("capabilities", {})
    if not isinstance(raw_caps, dict):
        raise ValueError(f"{product_json_path}: 'capabilities' must be a JSON object")
    unknown_caps = [k for k in raw_caps if k not in CAPABILITY_KEYS]
    if unknown_caps:
        raise ValueError(
            f"{product_json_path}: unknown capability keys {unknown_caps}; valid={CAPABILITY_KEYS}"
        )

    # bool("false") is True, so only a JSON boolean is a declaration; root CMakeLists.txt rejects
    # any other JSON type the same way.
    non_boolean = [k for k, v in raw_caps.items() if type(v) is not bool]
    if non_boolean:
        raise ValueError(
            f"{product_json_path}: capabilities {non_boolean} must be JSON booleans"
        )
    # Undeclared capabilities take the same defaults as the root CMakeLists.txt capability claim.
    capability_defaults = {
        "status_led": "iot_kit" in ordered_features,
        "temp_humidity_sensor": "iot_kit" in ordered_features,
        "board_buttons": True,
        "compact_display": False,
        "battery": False,
        "relay_actuator": False,
        "sd_storage": False,
        "audio_output": False,
        "motion_sensor": False,
    }
    capabilities = {key: raw_caps.get(key, capability_defaults[key]) for key in CAPABILITY_KEYS}
    for cap_name, req_feat in CAPABILITY_REQUIRED_FEATURE.items():
        if capabilities[cap_name] and req_feat not in ordered_features:
            raise ValueError(
                f"{product_json_path}: capability '{cap_name}' requires Stage A feature "
                f"'{req_feat}' in 'features' (got {ordered_features})"
            )

    ota_mode_wire = "direct-ab" if board_meta.get("ota_mode") == "direct_ab" else "sd-recovery"
    profile = str(raw.get("profile") or board_meta.get("profile") or "headless-aiot")
    product_key = str(raw.get("product_key") or board_meta.get("product_key") or product)
    device_name = str(raw.get("device_name") or board_meta.get("device_name") or product)

    product_dir = product_json_path.resolve().parent
    amend_dir = ""
    if "amend_dir" in raw:
        raw_amend = raw["amend_dir"]
        if not isinstance(raw_amend, str) or not raw_amend.strip():
            raise ValueError(f"{product_json_path}: 'amend_dir' must be a non-empty string path")
        amend_dir = raw_amend
        cand = Path(amend_dir)
        resolved_amend = cand if cand.is_absolute() else (repo_root / cand)
        if not resolved_amend.exists() and not resolved_amend.is_symlink():
            alt_amend = product_dir / cand
            if alt_amend.exists() or alt_amend.is_symlink():
                resolved_amend = alt_amend
        _validate_confined_amend_dir(product_json_path, amend_dir, resolved_amend)

    user_defaults = raw.get("sdkconfig_defaults_user", "")
    if user_defaults:
        if not isinstance(user_defaults, str):
            raise ValueError(f"{product_json_path}: 'sdkconfig_defaults_user' must be a string path")
        cand = Path(user_defaults)
        resolved_defaults = cand if cand.is_absolute() else (repo_root / cand)
        if not resolved_defaults.is_file():
            resolved_defaults = product_dir / cand
        if not resolved_defaults.is_file():
            raise FileNotFoundError(
                f"{product_json_path}: sdkconfig_defaults_user '{user_defaults}' does not exist"
            )

    sources = raw.get("sources", ["main/app_main.cc"])
    if not isinstance(sources, list) or not sources or not all(isinstance(s, str) for s in sources):
        raise ValueError(f"{product_json_path}: 'sources' must be a non-empty list of source paths")

    extra_component_dirs = raw.get("extra_component_dirs", [])
    if not isinstance(extra_component_dirs, list) or not all(
        isinstance(d, str) for d in extra_component_dirs
    ):
        raise ValueError(f"{product_json_path}: 'extra_component_dirs' must be a list of paths")

    requires = raw.get("requires", [])
    if not isinstance(requires, list) or not all(isinstance(r, str) for r in requires):
        raise ValueError(f"{product_json_path}: 'requires' must be a list of component names")
    invalid_requires = [r for r in requires if not COMPONENT_NAME_RE.match(r)]
    if invalid_requires:
        raise ValueError(
            f"{product_json_path}: invalid component names in 'requires': {invalid_requires}"
        )
    if len(set(requires)) != len(requires):
        raise ValueError(f"{product_json_path}: duplicate entries in 'requires': {requires}")
    if "rodakos_release_diag" in requires:
        raise ValueError(
            f"{product_json_path}: 'rodakos_release_diag' is gated by RODAKOS_RELEASE_TESTS and "
            "cannot be listed in 'requires'"
        )
    for owner_features, guarded_components in STAGE_A_GUARDED_REQUIRES:
        if not any(feat in ordered_features for feat in owner_features):
            for req_comp in requires:
                if req_comp in guarded_components:
                    owners_text = " or ".join(f"'{f}'" for f in owner_features)
                    raise ValueError(
                        f"{product_json_path}: 'requires' component '{req_comp}' requires Stage A "
                        f"feature {owners_text} in 'features' (got {ordered_features})"
                    )

    return {
        "product": product,
        "tier": tier,
        "board": board_name,
        "chip": board_meta["chip"],
        "profile": profile,
        "ota_mode": ota_mode_wire,
        "product_key": product_key,
        "device_name": device_name,
        "features": ordered_features,
        "capabilities": capabilities,
        "amend_dir": amend_dir,
        "sdkconfig_defaults_user": user_defaults,
        "sources": sources,
        "extra_component_dirs": extra_component_dirs,
        "requires": requires,
    }


def render_compose_files(spec: dict[str, Any]) -> tuple[str, str]:
    """Render deterministic (header_text, source_text) for rodakos_compose_generated.{h,cc}."""
    product = _c_escape(spec["product"])
    board = _c_escape(spec["board"])
    profile = _c_escape(spec["profile"])
    ota_mode = _c_escape(spec["ota_mode"])
    product_key = _c_escape(spec["product_key"])
    device_name = _c_escape(spec["device_name"])
    caps = spec["capabilities"]
    features = spec["features"]

    header_lines = [
        "// Auto-generated by tools/generate_product_compose.py. Do not edit manually.",
        "#pragma once",
        "",
        '#include "phone_os/standard_product_runner.h"',
        "",
        "namespace rodak::generated {",
        "",
        "const StandardProductSpec& GetProductSpec();",
        "bool ComposeStandard(StandardCtx& ctx);",
        "",
        "}  // namespace rodak::generated",
        "",
    ]

    feature_array_lines: list[str] = []
    if features:
        feature_literals = ", ".join(f'"{_c_escape(f)}"' for f in features)
        feature_array_lines = [
            f"constexpr const char* kStageAFeatures[] = {{{feature_literals}}};",
            "constexpr std::span<const char* const> kStageAFeaturesSpan{kStageAFeatures};",
        ]
    else:
        feature_array_lines = [
            "constexpr std::span<const char* const> kStageAFeaturesSpan{};",
        ]

    # Topologically ordered composition steps matching Blueprint Sections 3 & 4.1-4.2.
    step_calls: list[tuple[str, bool]] = [
        ("init_cloud_config", True),
        ("init_wifi", True),
        ("init_light", True),
        ("init_status_led", caps["status_led"]),
        ("init_temp_humidity_sensor", caps["temp_humidity_sensor"]),
        ("init_actuator_hub", caps["relay_actuator"]),
        ("init_sd_storage", caps["sd_storage"]),
        ("init_audio_output", caps["audio_output"]),
        ("init_motion_sensor", caps["motion_sensor"]),
        ("init_ota_direct_ab", True),
        ("init_unified_mqtt", True),
        ("init_board_buttons", caps["board_buttons"]),
        ("init_lan_onboarding", True),
        ("init_serial_provisioning", True),
        ("bind_user_app_runtime", True),
    ]

    active_steps = [name for name, enabled in step_calls if enabled]

    source_lines = [
        "// Auto-generated by tools/generate_product_compose.py. Do not edit manually.",
        '#include "rodakos_compose_generated.h"',
        "",
        "namespace rodak::generated {",
        "namespace {",
        "",
        *feature_array_lines,
        "",
        "const StandardProductSpec kProductSpec{",
        f'    .product_name = "{product}",',
        f'    .board_name = "{board}",',
        f'    .profile = "{profile}",',
        f'    .ota_mode = "{ota_mode}",',
        f'    .product_key = "{product_key}",',
        f'    .device_name = "{device_name}",',
        "    .stage_a_features = kStageAFeaturesSpan,",
        "    .capabilities = {",
        f'        .status_led = {"true" if caps["status_led"] else "false"},',
        f'        .temp_humidity_sensor = {"true" if caps["temp_humidity_sensor"] else "false"},',
        f'        .board_buttons = {"true" if caps["board_buttons"] else "false"},',
        f'        .compact_display = {"true" if caps["compact_display"] else "false"},',
        f'        .battery = {"true" if caps["battery"] else "false"},',
        f'        .relay_actuator = {"true" if caps["relay_actuator"] else "false"},',
        f'        .sd_storage = {"true" if caps["sd_storage"] else "false"},',
        f'        .audio_output = {"true" if caps["audio_output"] else "false"},',
        f'        .motion_sensor = {"true" if caps["motion_sensor"] else "false"},',
        "    },",
        "};",
        "",
        "}  // namespace",
        "",
        "const StandardProductSpec& GetProductSpec() {",
        "    return kProductSpec;",
        "}",
        "",
        "bool ComposeStandard(StandardCtx& ctx) {",
        "    if (ctx.ops == nullptr) {",
        "        return false;",
        "    }",
        "    ctx.spec = &kProductSpec;",
    ]

    for step in active_steps:
        source_lines.extend([
            f"    if (ctx.ops->{step} == nullptr || !ctx.ops->{step}(ctx)) {{",
            "        return false;",
            "    }",
        ])

    source_lines.extend([
        "    return true;",
        "}",
        "",
        "}  // namespace rodak::generated",
        "",
    ])

    return "\n".join(header_lines), "\n".join(source_lines)


def write_if_changed(path: Path, content: str) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    encoded = content.encode("utf-8")
    if path.is_file() and path.read_bytes() == encoded:
        return
    path.write_bytes(encoded)


def generate_product_compose(
    product_json_path: Path,
    output_dir: Path,
    *,
    repo_root: Path = REPO_ROOT,
    boards_root: Path | None = None,
    idf_target: str | None = None,
) -> dict[str, Any]:
    spec = load_and_validate_product(
        product_json_path, repo_root=repo_root, boards_root=boards_root, idf_target=idf_target
    )
    header_text, source_text = render_compose_files(spec)
    write_if_changed(output_dir / "rodakos_compose_generated.h", header_text)
    write_if_changed(output_dir / "rodakos_compose_generated.cc", source_text)
    return spec


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--product-json", type=Path, required=True)
    parser.add_argument("--output-dir", type=Path, required=True)
    parser.add_argument("--repo-root", type=Path, default=REPO_ROOT)
    parser.add_argument("--boards-root", type=Path, default=None)
    parser.add_argument("--idf-target", default=None,
                        help="target already selected for the build; must be the board's chip")
    args = parser.parse_args(argv)
    generate_product_compose(
        args.product_json.resolve(),
        args.output_dir.resolve(),
        repo_root=args.repo_root.resolve(),
        boards_root=args.boards_root.resolve() if args.boards_root else None,
        idf_target=args.idf_target,
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
