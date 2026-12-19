"""Safe persistence for declarative RodakOS products and isolated ephemeral build recipes."""

from __future__ import annotations

import json
from pathlib import Path
import sys
from typing import Any

from . import model

REPO_ROOT = Path(__file__).resolve().parents[2]
if str(REPO_ROOT / "tools") not in sys.path:
    sys.path.insert(0, str(REPO_ROOT / "tools"))

import generate_product_compose  # noqa: E402


def _ensure_safe_product_dir(base_dir: Path, product_id: str) -> Path:
    if not generate_product_compose.PRODUCT_ID_RE.match(product_id):
        raise ValueError(
            f"Invalid product identifier {product_id!r}; expected lowercase snake_case "
            f"matching {generate_product_compose.PRODUCT_ID_RE.pattern}"
        )
    resolved_base = base_dir.resolve()
    target_dir = (resolved_base / product_id).resolve()
    if not target_dir.is_relative_to(resolved_base) or target_dir == resolved_base:
        raise ValueError(f"Refusing path outside {resolved_base}: {target_dir}")
    return target_dir


def save_declarative_product(
    draft: dict[str, Any],
    *,
    repo_root: Path = REPO_ROOT,
) -> dict[str, Any]:
    """Validate and persist a declarative product under products/<product_id>/."""
    forced_draft = {**draft, "mode": "product"}
    evaluation = model.evaluate_recipe(forced_draft, repo_root=repo_root)
    if not evaluation["valid"]:
        messages = "; ".join(f"[{e['stage']}] {e['message']}" for e in evaluation["errors"])
        raise ValueError(f"Configuration has blocking errors: {messages}")

    product_id = evaluation["product"]
    products_root = repo_root / "products"
    products_root.mkdir(parents=True, exist_ok=True)
    product_dir = _ensure_safe_product_dir(products_root, product_id)
    is_new = not (product_dir / "product.json").is_file()

    product_dir.mkdir(parents=True, exist_ok=True)
    defaults_path = product_dir / "sdkconfig.defaults.user"
    manifest_path = product_dir / "product.json"

    # Preserve existing sources list if updating an existing product unless explicitly provided.
    manifest_obj = dict(evaluation["preview"]["manifest_object"])
    periph_dirty = bool(draft.get("peripherals_dirty", False))
    if not is_new:
        try:
            existing_raw = json.loads(manifest_path.read_text(encoding="utf-8"))
            if "sources" not in draft and isinstance(existing_raw.get("sources"), list) and existing_raw["sources"]:
                manifest_obj["sources"] = existing_raw["sources"]
            if "requires" not in draft and isinstance(existing_raw.get("requires"), list) and existing_raw["requires"]:
                manifest_obj["requires"] = existing_raw["requires"]
            if (
                "extra_component_dirs" not in draft
                and isinstance(existing_raw.get("extra_component_dirs"), list)
                and existing_raw["extra_component_dirs"]
            ):
                manifest_obj["extra_component_dirs"] = existing_raw["extra_component_dirs"]
            if (
                "amend_dir" in existing_raw
                and "amend_dir" not in draft
                and "peripherals" not in draft
            ):
                manifest_obj["amend_dir"] = existing_raw["amend_dir"]
        except (OSError, ValueError):
            pass

    # Persist Board Manager amend/ files when configured (preserving hand-authored amend/ unless edited)
    amend_files: dict[str, str] = evaluation["preview"].get("amend_files") or {}
    amend_dir_path = product_dir / "amend"
    written_amend_files: list[str] = []
    if evaluation["peripherals"]["has_amend"]:
        should_write_amend = is_new or periph_dirty or not (amend_dir_path / "board_amend.yaml").is_file()
        if should_write_amend:
            amend_dir_path.mkdir(parents=True, exist_ok=True)
            for fname in ("board_amend.yaml", "peripherals_amend.yaml", "devices_amend.yaml", "setup_panel.c"):
                fpath = amend_dir_path / fname
                if fname in amend_files:
                    fpath.write_text(amend_files[fname], encoding="utf-8")
                    written_amend_files.append(fpath.relative_to(repo_root).as_posix())
                elif fpath.is_file() and periph_dirty:
                    fpath.unlink()
        manifest_obj["amend_dir"] = f"products/{product_id}/amend"
    elif periph_dirty and "amend_dir" in manifest_obj:
        del manifest_obj["amend_dir"]

    defaults_text = evaluation["preview"]["sdkconfig_defaults_user"]
    defaults_path.write_text(defaults_text, encoding="utf-8")

    # Create starter sources only if missing so user business code is never overwritten.
    created_files: list[str] = []
    for src_rel in manifest_obj.get("sources", ["main/app_main.cc"]):
        src_cand = Path(src_rel)
        if src_cand.is_absolute():
            continue
        src_target = (product_dir / src_cand).resolve()
        if not src_target.is_relative_to(product_dir.resolve()):
            raise ValueError(f"Refusing source path outside product directory: {src_rel}")
        if not src_target.exists():
            src_target.parent.mkdir(parents=True, exist_ok=True)
            src_target.write_text(evaluation["preview"]["app_main_cc"], encoding="utf-8")
            created_files.append(src_target.relative_to(repo_root).as_posix())

    manifest_text = json.dumps(manifest_obj, ensure_ascii=False, indent=2) + "\n"
    manifest_path.write_text(manifest_text, encoding="utf-8")

    # Run authoritative compose manifest validator to guarantee CMake compatibility.
    validated_spec = generate_product_compose.load_and_validate_product(
        manifest_path, repo_root=repo_root
    )

    return {
        "saved": True,
        "is_new": is_new,
        "product": product_id,
        "product_dir": product_dir.relative_to(repo_root).as_posix(),
        "manifest_path": manifest_path.relative_to(repo_root).as_posix(),
        "defaults_path": defaults_path.relative_to(repo_root).as_posix(),
        "created_source_files": created_files,
        "written_amend_files": written_amend_files,
        "spec": validated_spec,
    }


def stage_ephemeral_recipe(
    draft: dict[str, Any],
    *,
    repo_root: Path = REPO_ROOT,
) -> dict[str, Any]:
    """Write a temporary isolated product recipe under build/_studio_recipes/<product_id>/."""
    forced_draft = {**draft, "mode": "ephemeral"}
    evaluation = model.evaluate_recipe(forced_draft, repo_root=repo_root)
    if not evaluation["valid"]:
        messages = "; ".join(f"[{e['stage']}] {e['message']}" for e in evaluation["errors"])
        raise ValueError(f"Configuration has blocking errors: {messages}")

    product_id = evaluation["product"]
    recipes_root = repo_root / "build" / "_studio_recipes"
    recipes_root.mkdir(parents=True, exist_ok=True)
    recipe_dir = _ensure_safe_product_dir(recipes_root, product_id)
    recipe_dir.mkdir(parents=True, exist_ok=True)

    defaults_path = recipe_dir / "sdkconfig.defaults.user"
    defaults_path.write_text(evaluation["preview"]["sdkconfig_defaults_user"], encoding="utf-8")

    app_main_path = recipe_dir / "main" / "app_main.cc"
    app_main_path.parent.mkdir(parents=True, exist_ok=True)
    if "apps" in evaluation["features"] and "ui" in evaluation["features"]:
        # Include built-in app registry reference so trimmed app leaves are link-exercised.
        app_main_text = "\n".join(
            [
                '#include "apps/built_in_apps.h"',
                '#include "phone_os/phone_app_registry.h"',
                '#include "rodakos_compose_generated.h"',
                '#include "standard_product_runtime.h"',
                "",
                "namespace {",
                "constexpr rodak::UserAppDescriptor kStudioRecipeApp{",
                f'    .app_name = "{product_id}",',
                "};",
                "}  // namespace",
                "",
                'extern "C" void app_main(void) {',
                "    PhoneAppRegistry registry;",
                "    RegisterRodakBuiltInApps(registry);",
                "    (void)registry.Finalize();",
                "    (void)rodak::RunStandardProduct(kStudioRecipeApp, nullptr,",
                "                                    rodak::generated::ComposeStandard,",
                "                                    rodak::generated::GetProductSpec());",
                "}",
                "",
            ]
        )
    else:
        app_main_text = evaluation["preview"]["app_main_cc"]
    app_main_path.write_text(app_main_text, encoding="utf-8")

    manifest_obj = dict(evaluation["preview"]["manifest_object"])
    manifest_obj["sources"] = ["main/app_main.cc"]
    manifest_obj["sdkconfig_defaults_user"] = defaults_path.as_posix()

    amend_files: dict[str, str] = evaluation["preview"].get("amend_files") or {}
    amend_dir_path = recipe_dir / "amend"
    if evaluation["peripherals"]["has_amend"] and amend_files:
        amend_dir_path.mkdir(parents=True, exist_ok=True)
        for fname in ("board_amend.yaml", "peripherals_amend.yaml", "devices_amend.yaml", "setup_panel.c"):
            fpath = amend_dir_path / fname
            if fname in amend_files:
                fpath.write_text(amend_files[fname], encoding="utf-8")
            elif fpath.is_file():
                fpath.unlink()
        manifest_obj["amend_dir"] = amend_dir_path.as_posix()
    elif "amend_dir" in manifest_obj:
        del manifest_obj["amend_dir"]

    manifest_path = recipe_dir / "product.json"
    manifest_path.write_text(
        json.dumps(manifest_obj, ensure_ascii=False, indent=2) + "\n",
        encoding="utf-8",
    )

    validated_spec = generate_product_compose.load_and_validate_product(
        manifest_path, repo_root=repo_root
    )
    build_dir = repo_root / "build" / f"studio_{product_id}"
    return {
        "product": product_id,
        "recipe_dir": recipe_dir,
        "manifest_path": manifest_path,
        "defaults_path": defaults_path,
        "build_dir": build_dir,
        "spec": validated_spec,
        "evaluation": evaluation,
    }
