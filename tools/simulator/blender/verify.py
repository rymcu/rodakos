"""Reopen portable scenes in background Blender and check every evaluated frame."""

import json
import sys
from pathlib import Path

import bpy


def material(name):
    depsgraph = bpy.context.evaluated_depsgraph_get()
    return bpy.data.objects[name].active_material.evaluated_get(depsgraph).node_tree


def srgb(linear, level):
    value = (
        12.92 * linear if linear < 0.0031308 else 1.055 * linear ** (1 / 2.4) - 0.055
    )
    return round(255 * value * level)


def check(path):
    path = path.resolve(strict=True)
    bpy.ops.wm.open_mainfile(filepath=str(path), load_ui=False, use_scripts=False)
    scene = bpy.context.scene
    data = json.loads((path.parent / "gestures.json").read_bytes())
    cues = {frame: (app, color) for frame, app, color in data.get("cues", [])}
    count = len(data["frames"])
    if (
        count != scene.frame_end - scene.frame_start + 1
        or scene.render.fps / scene.render.fps_base != 30
    ):
        raise ValueError(f"Wrong timebase in {path}")
    app = None
    for i in range(count):
        frame = scene.frame_start + i
        scene.frame_set(frame)
        tree = material("Screen_Display_Plane")
        screen = tree.nodes["Tex_RodakOS_Seq"]
        if not screen.image.filepath.startswith("//"):
            raise ValueError("Non-portable image sequence")
        filename = screen.image.filepath_from_user(image_user=screen.image_user)
        actual = Path(bpy.path.abspath(filename)).resolve(strict=True)
        expected = path.parent / f"lcd/scr_{i + 1:04}.png"
        if actual != expected or screen.image_user.frame_current != i + 1:
            raise ValueError(f"LCD mismatch at {frame}: {actual}")
        if i not in cues:
            continue
        next_app, color = cues[i]
        if next_app != app:
            app = next_app
            if not any(
                m.frame == frame and m.name.startswith("LVGL / " + app)
                for m in scene.timeline_markers
            ):
                raise ValueError(f"No {app} marker at {frame}")
        for part in ["Front_Shell", "LED1_Chip_Glow"]:
            nodes = material(part).nodes
            output = nodes["RodakOS_LED"].outputs[0]
            gain = nodes.get("RodakOS_LED_Level")
            level = gain.inputs[1].default_value if gain else 1.0
            red, green, blue = (srgb(v, level) for v in output.default_value[:3])
            if (red << 16 | green << 8 | blue) != color:
                raise ValueError(f"LED mismatch on {part} at {frame}")
    print(f"Verified all {count} LCD frames and {len(cues)} cues in {path}")


if __name__ == "__main__":
    files = sys.argv[sys.argv.index("--") + 1 :]
    if not files:
        raise SystemExit("Pass one or more BigSmart-LVGL.blend files after --")
    for filename in files:
        check(Path(filename))
