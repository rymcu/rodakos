"""Generate a checked cJSON overlay without the parse-error global; never edit managed sources."""

from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import re
import sys


PATCH_DIR = Path(__file__).resolve().parents[1] / "patches" / "cjson" / "1.7.19~2"
TARGET_SOURCE = "cJSON/cJSON.c"

# Every cJSON_Parse* call wrote this file-static error position, so concurrent parses on
# different threads or cores raced even on unrelated inputs. Callers get the same position
# through return_parse_end; cJSON_GetErrorPtr keeps its ABI as a stateless NULL.
BOUNDARIES = (
    ("} error;\n"
     "static error global_error = { NULL, 0 };\n"
     "\n"
     "CJSON_PUBLIC(const char *) cJSON_GetErrorPtr(void)\n"
     "{\n"
     "    return (const char*) (global_error.json + global_error.position);\n"
     "}\n",
     "} error;\n"
     "\n"
     "/* RodakOS overlay: parse errors are reported only through return_parse_end. */\n"
     "CJSON_PUBLIC(const char *) cJSON_GetErrorPtr(void)\n"
     "{\n"
     "    return NULL;\n"
     "}\n"),
    ("    cJSON *item = NULL;\n"
     "\n"
     "    /* reset error position */\n"
     "    global_error.json = NULL;\n"
     "    global_error.position = 0;\n"
     "\n"
     "    if (value == NULL || 0 == buffer_length)\n",
     "    cJSON *item = NULL;\n"
     "\n"
     "    if (value == NULL || 0 == buffer_length)\n"),
    ("            *return_parse_end = (const char*)local_error.json + local_error.position;\n"
     "        }\n"
     "\n"
     "        global_error = local_error;\n"
     "    }\n",
     "            *return_parse_end = (const char*)local_error.json + local_error.position;\n"
     "        }\n"
     "    }\n"),
)


def read_lf(path: Path) -> bytes:
    return path.read_bytes().replace(b"\r\n", b"\n")


def require(condition: bool, message: str) -> None:
    if not condition:
        raise ValueError(message)


def require_hash(path: Path, expected: str) -> str:
    content = read_lf(path)
    actual = hashlib.sha256(content).hexdigest()
    require(actual == expected, f"Unreviewed cJSON source/metadata: {path} (SHA-256 {actual})")
    return content.decode("utf-8")


def scalar(text: str, key: str, indent: int) -> str:
    matches = re.findall(rf"(?m)^{' ' * indent}{re.escape(key)}: ([^\n]+)$", text)
    require(len(matches) == 1, f"Expected exactly one {key} at indentation {indent}")
    return matches[0].strip().strip("\"'")


def transform(source: str) -> str:
    for original, replacement in BOUNDARIES:
        require(source.count(original) == 1, f"Reviewed cJSON boundary differs: {original[:90]!r}")
        source = source.replace(original, replacement, 1)
    require("global_error" not in source, "cJSON overlay left a global_error access")
    return source


def write_if_changed(path: Path, text: str) -> bool:
    content = text.encode("utf-8")
    if path.exists() and path.read_bytes() == content:
        return False
    path.parent.mkdir(parents=True, exist_ok=True)
    temporary = path.with_suffix(path.suffix + ".tmp")
    temporary.write_bytes(content)
    temporary.replace(path)
    return True


def generate(component_dir: Path, lock_file: Path, project_manifest: Path) -> str:
    provenance = json.loads((PATCH_DIR / "provenance.json").read_text(encoding="utf-8"))
    name, version = provenance["component"], provenance["version"]
    require(scalar(read_lf(project_manifest).decode(), name, 2) == version,
            "Project cJSON version differs from reviewed pin")
    lock = read_lf(lock_file).decode()
    blocks = re.findall(rf"(?m)^  {re.escape(name)}:\n((?:    [^\n]*\n)+)", lock)
    require(len(blocks) == 1, "cJSON dependency missing or ambiguous in lock file")
    for key, expected, indent in (("version", version, 4),
                                  ("component_hash", provenance["component_hash"], 4),
                                  ("registry_url", provenance["registry_url"], 6),
                                  ("type", "service", 6)):
        require(scalar(blocks[0], key, indent) == expected, f"Unreviewed locked cJSON {key}")
    require((component_dir / ".component_hash").read_text().strip()
            == provenance["component_hash"], "Managed cJSON package hash differs")
    reviewed = {name: require_hash(component_dir / name, digest)
                for name, digest in provenance["source_hashes_lf"].items()}
    metadata = reviewed["idf_component.yml"]
    for key, expected, indent in (("version", version, 0),
                                  ("repository", provenance["repository"], 0),
                                  ("commit_sha", provenance["repository_commit"], 2),
                                  ("path", provenance["repository_path"], 2)):
        require(scalar(metadata, key, indent) == expected, f"Managed cJSON {key} differs")
    source = transform(reviewed[TARGET_SOURCE])
    actual = hashlib.sha256(source.encode("utf-8")).hexdigest()
    require(actual == provenance["generated_sha256_lf"],
            f"Generated cJSON overlay differs from reviewed output (SHA-256 {actual})")
    return source


def prepare(component_dir: Path, lock_file: Path, project_manifest: Path, output: Path,
            vendored: Path | None = None) -> bool:
    component_dir, output = component_dir.resolve(), output.resolve()
    require(component_dir not in output.parents,
            "Generated cJSON overlay must be outside managed component sources")
    source = generate(component_dir, lock_file, project_manifest)
    # Appearance compiles the tracked copy directly; it must carry the same overlay.
    if vendored is not None:
        require(read_lf(vendored) == source.encode("utf-8"),
                f"Vendored cJSON copy differs from the generated overlay: {vendored}")
    return write_if_changed(output, source)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("component-dir", "lock-file", "project-manifest", "output"):
        parser.add_argument("--" + name, required=True, type=Path)
    parser.add_argument("--vendored", type=Path)
    args = parser.parse_args()
    try:
        changed = prepare(args.component_dir, args.lock_file, args.project_manifest,
                          args.output, args.vendored)
    except (OSError, UnicodeError, ValueError, KeyError) as error:
        print(f"cJSON overlay refused: {error}", file=sys.stderr)
        return 1
    print(f"cJSON overlay {'generated' if changed else 'verified'}: {args.output}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
