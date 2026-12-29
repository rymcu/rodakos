"""Build BigSmart LVGL for the local site. Requires CMake, Ninja, Node 24 and Emscripten."""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
PUBLIC = ROOT / "site/public/simulator"
FILES = ("rodakos_simulator.mjs", "rodakos_simulator.wasm")
VERSION = PUBLIC / "version.json"
CACHE = Path.home() / ".cache/rodakos-simulator"
LOCK = ROOT / "dependencies.lock"


def cache_directory(root: Path) -> Path:
    # Ninja's build graph contains absolute paths. Share the SDK, never the graph.
    identity = os.fsencode(os.path.normcase(root.resolve()))
    return CACHE / "builds" / hashlib.sha256(identity).hexdigest()[:20]


def check_build_directory(folder: Path):
    cache = folder / "CMakeCache.txt"
    if not cache.exists() and not (folder / "build.ninja").exists():
        return
    if cache.is_file():
        entries = cache.read_text(encoding="utf-8").splitlines()
        for line in entries:
            if line.startswith("CMAKE_HOME_DIRECTORY:INTERNAL="):
                if Path(line.split("=", 1)[1]).resolve() == HERE:
                    return
                break
    raise RuntimeError(
        f"Cannot verify that {folder} belongs to {HERE}. "
        "Use --cache or a different --out directory."
    )


def cmake_linked_sources(cmake_file: Path) -> list[Path]:
    variables = {
        "root": ".",
        "CMAKE_CURRENT_SOURCE_DIR": "tools/simulator",
    }

    def expand(value: str) -> str:
        return re.sub(
            r"\$\{([A-Za-z0-9_]+)\}",
            lambda m: variables.get(m.group(1), m.group(0)),
            value,
        )

    linked: list[Path] = []
    for raw_line in cmake_file.read_text(encoding="utf-8").splitlines():
        line = raw_line.split("#", 1)[0].strip()
        if not line:
            continue
        assigned = re.match(r'^set\(([A-Za-z0-9_]+)\s+"([^"]+)"\)$', line)
        if assigned:
            variables[assigned.group(1)] = expand(assigned.group(2))
            continue
        for token in re.findall(r'[^\s"()]+', line):
            if not token.endswith((".cc", ".c")) or "*" in token:
                continue
            resolved = expand(token)
            if "${" in resolved:
                continue
            candidate = (
                (ROOT / resolved).resolve()
                if resolved.startswith((".", "rodakos_modules/", "components/", "third_party/", "tools/"))
                else (HERE / resolved).resolve()
            )
            if candidate.is_relative_to(ROOT) and candidate.is_file():
                linked.append(candidate)
    return linked


def sources():
    # Track the host target, LodePNG security overlay, and repository-owned UI inputs
    # even on machines without ESP-IDF.
    cmake_file = HERE / "CMakeLists.txt"
    paths = [HERE / name for name in ("CMakeLists.txt", "simulator.cc", "lv_conf.h")]
    paths += [
        ROOT / "tools/icon_preview/lv_conf.h",
        ROOT / "tools/prepare_lodepng_patch.py",
        ROOT / "cmake/lodepng_patch.cmake",
        ROOT / "patches/lvgl/9.3.0/provenance.json",
        ROOT / "rodakos_modules/rodakos_ui/idf_component.yml",
        ROOT / "tests/cmake/rodak_sources.cmake",
        LOCK,
    ]
    modules = ROOT / "rodakos_modules"
    for folder in (
        HERE / "port",
        HERE / "samples",
        modules / "rodakos_apps/apps",
        modules / "rodakos_ui/phone_ui",
        modules / "rodakos_ui/phone_os",
        modules / "rodakos_fonts",
        ROOT / "third_party/cjson",
    ):
        paths.extend(
            p
            for p in folder.rglob("*")
            if p.suffix in {".cc", ".c", ".h", ".inc", ".jpg"}
            and p.name not in {"font_edix_36_4.c", "home_hardware_test_population.cc"}
        )
    for folder in [
        *(m for m in modules.glob("rodakos_*") if m.name != "rodakos_miniapp"),
        ROOT / "components/rodakos_core",
        ROOT / "components/rodakos_cloud",
        modules / "rodak_appearance/include",
    ]:
        paths.extend(folder.rglob("*.h"))
    paths.extend(cmake_linked_sources(cmake_file))
    return sorted(set(paths))


def digest(paths):
    result = hashlib.sha256()
    for path in paths:
        result.update(path.relative_to(ROOT).as_posix().encode() + b"\0")
        data = path.read_bytes()
        if path.suffix not in (".wasm", ".jpg"):
            data = data.replace(b"\r\n", b"\n")
        if path == LOCK:
            # The host target consumes LVGL only. Board-specific dependencies are unrelated.
            entry = re.search(rb"^  lvgl/lvgl:\n(?:    .*\n)+", data, re.MULTILINE)
            if not entry:
                raise ValueError("Missing LVGL dependency in dependencies.lock")
            data = entry.group()
        result.update(hashlib.sha256(data).digest())
    return result.hexdigest()


def check():
    if not VERSION.exists() or not all((PUBLIC / f).is_file() for f in FILES):
        raise SystemExit("Missing simulator files. Build tools/simulator first.")
    saved = json.loads(VERSION.read_text(encoding="utf-8"))
    if saved != {
        "sources": digest(sources()),
        "build": digest(PUBLIC / f for f in FILES),
    }:
        raise SystemExit(
            "The site simulator is stale. Run python tools/simulator/build.py"
        )
    print("Site simulator matches the local source snapshot.")


def run(*args):
    subprocess.run([str(arg) for arg in args], cwd=ROOT, check=True)


def notices():
    lvgl = ROOT / "managed_components/lvgl__lvgl"
    licenses = {
        "LVGL": lvgl / "LICENCE.txt",
        "TJpgDec": lvgl / "src/libs/tjpgd/LICENSE.txt",
        "LodePNG": lvgl / "src/libs/lodepng/LICENSE.txt",
        "cJSON": ROOT / "third_party/cjson/LICENSE",
        "RodakOS UI fonts (boot logo excluded)": ROOT
        / "rodakos_modules/rodakos_fonts/NOTICE.md",
    }
    return (
        "\n\n".join(
            f"{name}\n{path.read_text(encoding='utf-8').strip()}"
            for name, path in licenses.items()
        )
        + "\n"
    )


def build(args):
    before = digest(sources())
    for target in ["native", "wasm"] if args.native else ["wasm"]:
        folder = args.out / target
        check_build_directory(folder)
        prefix = [shutil.which("emcmake") or "emcmake"] if target == "wasm" else []
        needs_configure = (
            args.reconfigure
            or not (folder / "build.ninja").exists()
            or not (folder / "rodak_patches/lvgl/lodepng.c").exists()
        )
        if needs_configure:
            run(
                *prefix,
                "cmake",
                "-S",
                HERE,
                "-B",
                folder,
                "-G",
                "Ninja",
                "-DCMAKE_BUILD_TYPE=" + ("MinSizeRel" if target == "wasm" else "Debug"),
            )
        run("cmake", "--build", folder, "--parallel", args.jobs)
        if target == "native":
            run("ctest", "--test-dir", folder, "--output-on-failure", "--timeout", "30")
        else:
            native = [args.out / "native/rodakos_simulator"] if args.native else []
            run(
                "node",
                "--experimental-strip-types",
                HERE / "test.mjs",
                folder / FILES[0],
                *native,
            )
    if digest(sources()) != before:
        raise RuntimeError("Sources changed during compilation. Build again.")
    PUBLIC.mkdir(parents=True, exist_ok=True)
    (PUBLIC / "NOTICES.txt").write_text(notices(), encoding="utf-8", newline="\n")
    for name in FILES:
        stage = PUBLIC / (name + ".tmp")
        shutil.copyfile(args.out / "wasm" / name, stage)
        stage.replace(PUBLIC / name)
    meta = {"sources": before, "build": digest(PUBLIC / f for f in FILES)}
    draft = VERSION.with_suffix(".tmp")
    draft.write_text(json.dumps(meta, indent=2) + "\n", encoding="utf-8")
    draft.replace(VERSION)
    print(f"Published local simulator {meta['build'][:12]} to {PUBLIC}", flush=True)


def timestamps():
    return [(p, p.stat().st_mtime_ns) for p in sources()]


def toolchain():
    if shutil.which("emcmake"):
        return
    # wsl.exe --exec does not source shell profiles. Respect an active SDK first,
    # then support either a cached portable toolchain or a standard emsdk install.
    local = CACHE / "compiler"
    if (local / "config").is_file() and (local / "emsdk/emscripten/emcmake").is_file():
        paths = [local / "node/bin", local / "emsdk/bin", local / "emsdk/emscripten"]
        os.environ["EM_CONFIG"] = str(local / "config")
    else:
        sdk = Path(os.environ.get("EMSDK", str(Path.home() / "emsdk")))
        paths = [
            sdk / "upstream/emscripten",
            *sorted(sdk.glob("node/*/bin"), reverse=True),
        ]
        if (sdk / ".emscripten").is_file():
            os.environ.setdefault("EM_CONFIG", str(sdk / ".emscripten"))
    os.environ["PATH"] = os.pathsep.join([*map(str, paths), os.environ["PATH"]])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--check", action="store_true", help="Verify the checked-in site's UI snapshot"
    )
    parser.add_argument(
        "--native", action="store_true", help="Also build and run the native smoke test"
    )
    parser.add_argument(
        "--watch", action="store_true", help="Rebuild on local firmware source changes"
    )
    parser.add_argument(
        "--reconfigure", action="store_true", help="Force CMake reconfiguration"
    )
    location = parser.add_mutually_exclusive_group()
    location.add_argument("--out", type=Path, default=ROOT / "build/simulator")
    location.add_argument(
        "--cache", action="store_true", help="Cache builds separately for each checkout"
    )
    parser.add_argument("-j", "--jobs", type=int, default=6)
    args = parser.parse_args()
    args.out = cache_directory(ROOT) if args.cache else args.out.resolve()
    if args.check:
        check()
        return
    if not (ROOT / "managed_components/lvgl__lvgl/CMakeLists.txt").exists():
        raise SystemExit(
            "Run idf.py reconfigure for BigSmart to fetch managed LVGL first."
        )
    toolchain()
    os.environ.setdefault("EMCC_CORES", str(max(1, args.jobs)))
    if not shutil.which("emcmake"):
        raise SystemExit(
            "Activate Emscripten with emsdk_env.sh or emsdk_env.bat first."
        )
    if not args.watch:
        build(args)
        return
    previous = None
    while True:
        current = timestamps()
        if current != previous:
            previous = current
            try:
                build(args)
            except (RuntimeError, subprocess.CalledProcessError) as err:
                print(err, file=sys.stderr, flush=True)
        time.sleep(1)


if __name__ == "__main__":
    try:
        main()
    except KeyboardInterrupt:
        pass
