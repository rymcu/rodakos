"""Create a portable V6 scene from a simulator ZIP, replay folder or gesture track."""

from __future__ import annotations

import argparse
import json
import os
import re
import shutil
import struct
import subprocess
import tempfile
import zipfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
DEFAULT_PROMO = HERE.parents[3] / "BigSmart-Open/enclosure/v6_parametric/out/promo"
SCENES = {
    150: "bigsmart_v6_vertical_24s.blend",
    420: "bigsmart_v6_vertical_9x16.blend",
    480: "bigsmart_v6_promo.blend",
    720: "bigsmart_v6_vertical_24s.blend",
}
GESTURES = "gestures.json"
OUTPUT = "BigSmart-LVGL.blend"


def find_blender():
    exe = shutil.which("blender")
    if exe:
        return exe
    if os.name == "nt":
        folder = (
            Path(os.environ.get("ProgramFiles", "C:/Program Files"))
            / "Blender Foundation"
        )
        files = list(folder.glob("Blender */blender.exe"))
        if files:
            return str(
                max(
                    files,
                    key=lambda p: tuple(map(int, re.findall(r"\d+", p.parent.name))),
                )
            )
    mac = Path("/Applications/Blender.app/Contents/MacOS/Blender")
    return str(mac) if mac.is_file() else "blender"


def validate(raw):
    if len(raw) > 2_000_000:
        raise ValueError("Unexpected gesture file size")
    data = json.loads(raw)
    frames = data.get("frames")
    if (
        data.get("format") not in ("RodakOS-LCD/2", "BigSmart-LCD/1")
        or data.get("fps") != 30
        or not isinstance(frames, list)
        or len(frames) not in SCENES
    ):
        raise ValueError(
            "Expected a 5, 14, 16 or 24 second BigSmart recording at 30 fps"
        )
    previous = -1
    for i, app, color in data.get("cues", []):
        if (
            type(i) is not int
            or not previous < i < len(frames)
            or not isinstance(app, str)
            or not re.fullmatch(r"[a-z0-9_-]{1,64}", app)
            or type(color) is not int
            or not 0 <= color <= 0xFFFFFF
        ):
            raise ValueError("Invalid app/LED timeline")
        previous = i
    return len(frames)


def prepare(src, staging, replay):
    """Unpack only expected LCD frames, or render inputs again using the current module."""
    out = staging / "scene"
    archive = (
        zipfile.ZipFile(src) if src.suffix.lower() == ".zip" and src.is_file() else None
    )

    def read(name, limit):
        if archive:
            if archive.getinfo(name).file_size > limit:
                raise ValueError(f"Unexpected size for {name}")
            return archive.read(name)
        path = src if src.is_file() else src / name
        if path.stat().st_size > limit:
            raise ValueError(f"Unexpected size for {path}")
        return path.read_bytes()

    try:
        raw = read(GESTURES, 2_000_000)
        count = validate(raw)
        if replay or (not archive and src.is_file()):
            path = staging / GESTURES
            path.write_bytes(raw)
            subprocess.run(
                [
                    "node",
                    "--experimental-strip-types",
                    str(HERE.parent / "replay.mjs"),
                    str(path),
                    str(out),
                ],
                check=True,
            )
        else:
            files = [f"lcd/scr_{i:04}.png" for i in range(1, count + 1)]
            if archive and sorted(archive.namelist()) != sorted([*files, GESTURES]):
                raise ValueError(
                    "Unexpected files or incomplete LCD sequence in the ZIP"
                )
            (out / "lcd").mkdir(parents=True)
            (out / GESTURES).write_bytes(raw)
            for name in files:
                frame = read(name, 400_000)
                if (
                    frame[:8] != b"\x89PNG\r\n\x1a\n"
                    or frame[12:16] != b"IHDR"
                    or frame[16:24] != struct.pack(">II", 320, 240)
                ):
                    raise ValueError(f"Invalid LCD frame {name}")
                (out / name).write_bytes(frame)
        return out, count
    finally:
        if archive:
            archive.close()


def attach(args):
    src = args.recording.resolve(strict=True)
    target = (args.out or src.with_name(src.stem + "-Blender")).resolve()
    if target.exists():
        raise FileExistsError(
            f"Choose a new destination with --out. Already exists: {target}"
        )
    target.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix=".lcd-", dir=target.parent) as temp:
        work, count = prepare(src, Path(temp), args.replay)
        scene = (args.promo / SCENES[count]).resolve(strict=True)
        subprocess.run(
            [
                args.blender,
                "-b",
                "--factory-startup",
                "-t",
                "4",
                "-noaudio",
                "-Y",
                "--python-exit-code",
                "1",
                str(scene),
                "--python",
                str(HERE / "bind.py"),
                "--",
                str(work),
            ],
            check=True,
        )
        if not (work / OUTPUT).is_file() or target.exists():
            raise RuntimeError("Missing Blender output or destination already in use")
        work.rename(target)
    print(f"Created {target / OUTPUT} ({count} frames at 30 fps)")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "recording", type=Path, help="Viewer ZIP, gestures.json or replay directory"
    )
    parser.add_argument(
        "--promo", type=Path, default=DEFAULT_PROMO, help="Original V6 promo directory"
    )
    parser.add_argument("--blender", default=find_blender(), help="Path to Blender 5.3")
    parser.add_argument(
        "--replay",
        action="store_true",
        help="Recreate the LCD with the current site WASM",
    )
    parser.add_argument(
        "--out", type=Path, help="New output folder for the scene, recording and LCD"
    )
    attach(parser.parse_args())
