"""Render the simulator's virtual SD card from the horizontal V6 product scene."""

from pathlib import Path

import bpy

scene = bpy.context.scene
out = Path(__file__).resolve().parents[1] / "samples"
out.mkdir(exist_ok=True)
scene.render.resolution_x = 320
scene.render.resolution_y = 240
scene.render.resolution_percentage = 100
if hasattr(scene.render.image_settings, "media_type"):
    scene.render.image_settings.media_type = "IMAGE"
scene.render.image_settings.file_format = "JPEG"
scene.render.image_settings.color_mode = "RGB"
scene.render.image_settings.quality = 90
scene.render.film_transparent = False
scene.render.use_stamp = False

# Product samples should not depend on the source artist's external GUI textures.
for obj in scene.objects:
    if obj.type == "FONT":
        obj.hide_render = True
    if obj.name == "Screen_Display_Plane":
        obj.hide_render = True

for name, frame in [("front", 75), ("rear", 218), ("assembly", 293)]:
    scene.frame_set(frame)
    scene.render.filepath = str(out / f"{name}.jpg")
    bpy.ops.render.render(write_still=True)
