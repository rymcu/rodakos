"""Internal Blender script invoked by attach.py on the original, unsaved V6 scene."""

import json
import sys
from pathlib import Path

import bpy


def bind_screen(root, start, count):
    lcd = bpy.data.objects["Screen_Display_Plane"]
    if lcd.data.uv_layers.active is None:
        raise ValueError("The V6 LCD has no UVs")
    tree = lcd.active_material.node_tree
    screen = tree.nodes.get("Tex_RodakOS_Seq")
    if screen is None:
        # The horizontal promo originally selects between three packed still images.
        screen = tree.nodes.new("ShaderNodeTexImage")
        screen.name = "Tex_RodakOS_Seq"
        screen.location = (-350, 450)
    tree.links.new(
        screen.outputs["Color"], tree.nodes["Principled BSDF"].inputs["Emission Color"]
    )
    first = root / "lcd/scr_0001.png"
    image = bpy.data.images.load(str(first), check_existing=False)
    if tuple(image.size) != (320, 240):
        raise ValueError(f"Wrong LCD resolution in {first}")
    image.name = "RodakOS LVGL 320x240"
    image.source = "SEQUENCE"
    image.colorspace_settings.name = "sRGB"
    screen.image = image
    screen.interpolation = "Linear"
    seq = screen.image_user
    seq.frame_start = start
    seq.frame_offset = 0
    seq.frame_duration = count
    seq.use_auto_refresh = True
    seq.use_cyclic = False
    image.filepath = "//lcd/scr_0001.png"


def linear(byte):
    srgb = byte / 255
    return srgb / 12.92 if srgb <= 0.04045 else ((srgb + 0.055) / 1.055) ** 2.4


def bind_led(name, source, intensity, start, cues):
    # Retain the original lighting envelope (e.g. no shell glow during an explosion).
    tree = bpy.data.objects[name].active_material.node_tree
    original = tree.nodes[source]
    rgb = tree.nodes.new("ShaderNodeRGB")
    rgb.name = "RodakOS_LED"
    rgb.location = (original.location.x, original.location.y - 220)
    for link in list(original.outputs[0].links):
        tree.links.new(rgb.outputs[0], link.to_socket)
    # The V6 shell darkens its base color under an emitting LED. Fade that mask
    # together with the lamp or a low-power/off state leaves a black spot.
    strength = tree.nodes[intensity]
    gain = tree.nodes.new("ShaderNodeMath")
    gain.name = "RodakOS_LED_Level"
    gain.operation = "MULTIPLY"
    gain.location = (strength.location.x + 175, strength.location.y - 110)
    for link in list(strength.outputs[0].links):
        tree.links.new(gain.outputs[0], link.to_socket)
    tree.links.new(strength.outputs[0], gain.inputs[0])
    level = gain.inputs[1]
    socket = rgb.outputs[0]
    previous = None
    for index, _, color in cues:
        if previous == color:
            continue
        frame = start + index
        if previous is not None:
            socket.keyframe_insert("default_value", frame=frame - 1)
            level.keyframe_insert("default_value", frame=frame - 1)
        channels = [(color >> shift) & 255 for shift in (16, 8, 0)]
        peak = max(channels) / 255
        level.default_value = peak
        socket.default_value = [linear(c / (peak or 1)) for c in channels] + [1]
        level.keyframe_insert("default_value", frame=frame)
        socket.keyframe_insert("default_value", frame=frame)
        previous = color


def main(root):
    scene = bpy.context.scene
    output = root / "BigSmart-LVGL.blend"
    data = json.loads((root / "gestures.json").read_bytes())
    count = len(data["frames"])
    if output.exists() or Path(bpy.data.filepath).resolve() == output:
        raise FileExistsError(output)
    if not all((root / f"lcd/scr_{i:04}.png").is_file() for i in range(1, count + 1)):
        raise FileNotFoundError("Missing LCD frames")
    if scene.render.fps / scene.render.fps_base != 30 or (
        count != 150 and (scene.frame_start != 1 or scene.frame_end != count)
    ):
        raise ValueError("Recording duration does not match the source promo")
    start = 30 if count == 150 else 1
    bind_screen(root, start, count)
    cues = data.get("cues")
    if cues:
        bind_led("Front_Shell", "RGB_Color", "RGB_Intensity", start, cues)
        bind_led("LED1_Chip_Glow", "LED1_Color", "LED1_Strength", start, cues)
        previous = None
        for i, app, _ in cues:
            if previous != app:
                scene.timeline_markers.new("LVGL / " + app, frame=start + i)
                previous = app
    scene.frame_start = start
    scene.frame_end = start + count - 1
    scene.use_preview_range = False
    # The short preset uses the original opening dolly shot with a square crop.
    if count == 150:
        scene.render.resolution_x = scene.render.resolution_y = 1080
        scene.render.resolution_percentage = 100
        scene.camera.data.sensor_width = 42
        scene.eevee.taa_render_samples = 36
        settings = scene.render.image_settings
        if hasattr(settings, "media_type"):
            settings.media_type = "IMAGE"
        settings.file_format = "PNG"
        settings.color_mode = "RGB"
    scene.render.use_sequencer = False
    scene.render.filepath = (
        "//render/BigSmart-LVGL" if scene.render.is_movie_format else "//render/frame_"
    )
    scene.render.use_file_extension = True
    scene.frame_set(start)
    for area in bpy.context.screen.areas if bpy.context.screen else []:
        if area.type == "VIEW_3D":
            view = area.spaces.active
            view.region_3d.view_perspective = "CAMERA"
            view.region_3d.view_camera_zoom = 8
            view.overlay.show_overlays = False
            view.shading.type = "MATERIAL"
    bpy.context.preferences.filepaths.save_version = 0
    bpy.ops.wm.save_as_mainfile(filepath=str(output), relative_remap=False)


if __name__ == "__main__":
    main(Path(sys.argv[sys.argv.index("--") + 1]).resolve())
