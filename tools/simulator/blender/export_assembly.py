"""Extract evaluated BigSmart geometry from the V6 vertical 24 s product scene.

Run in Blender's background mode. The small JSON manifest and its vertex stream
are inputs for site/scripts/pack-assembly.mjs. The source scene is never saved.
"""

import json
import math
from pathlib import Path

import bpy
import numpy as np

ROOT = Path(__file__).resolve().parents[3]
OUT = ROOT / "build" / "simulator" / "assembly"
SCENE = bpy.context.scene
HANDSET = bpy.data.objects["Handset_Root"]
CRADLE = bpy.data.objects["Desktop_Cradle_Group"]
LAYERS = sorted([*HANDSET.children, CRADLE], key=lambda obj: obj.name)
ASSEMBLED = 45
EXPLODED = 529
DISPLAY = "Screen_Display_Plane"


def material(obj):
    mat = obj.active_material
    # The front shell uses a procedural printed-layer shader over the same orange as the rear.
    source = (
        bpy.data.materials["Mat_RearShell_Orange"] if obj.name == "Front_Shell" else mat
    )
    shader = next(n for n in source.node_tree.nodes if n.type == "BSDF_PRINCIPLED")
    color, roughness, metallic = (
        shader.inputs[key].default_value
        for key in ("Base Color", "Roughness", "Metallic")
    )
    return {
        "name": mat.name,
        "pbrMetallicRoughness": {
            "baseColorFactor": list(color),
            "roughnessFactor": roughness,
            "metallicFactor": metallic,
        },
    }


def read_array(collection, field, width, dtype=np.float32):
    a = np.empty((len(collection), width), dtype=dtype)
    collection.foreach_get(field, a.ravel())
    return a


def write_mesh(obj, depsgraph, inverse, binary):
    item = obj.evaluated_get(depsgraph)
    mesh = item.to_mesh()
    try:
        mesh.calc_loop_triangles()
        if not mesh.loop_triangles or len(mesh.materials) != 1:
            raise ValueError(
                f"Expected one material and non-empty triangles on {obj.name}"
            )
        transform = np.asarray(inverse @ item.matrix_world, dtype=np.float64)
        m = transform[:3, :3]
        p = read_array(mesh.vertices, "co", 3) @ m.T + transform[:3, 3]
        if not np.all(np.isfinite(p)) or abs(p).max() > 1:
            raise ValueError(f"{obj.name} exceeds the quantization range")
        n = read_array(mesh.corner_normals, "vector", 3) @ np.linalg.inv(m)
        n /= np.maximum(np.linalg.norm(n, axis=1)[:, None], 1e-12)
        triangles = read_array(mesh.loop_triangles, "loops", 3, np.int32)
        if np.linalg.det(m) < 0:
            triangles = triangles[:, ::-1]
        layout = [
            ("xyz", "<i2", 3),
            ("pad", "<i2"),
            ("normal", "i1", 3),
            ("pad2", "u1"),
        ]
        if obj.name == DISPLAY:
            layout.append(("uv", "<u2", 2))
        packed = np.zeros(len(mesh.loops), dtype=layout)
        vertices = read_array(mesh.loops, "vertex_index", 1, np.int32).ravel()
        packed["xyz"] = np.rint(p[vertices] * 32767)
        packed["normal"] = np.rint(n * 127)
        if obj.name == DISPLAY:
            uv = read_array(mesh.uv_layers.active.data, "uv", 2)
            if abs(uv.min()) > 0.0001 or abs(uv.max() - 1) > 0.0001:
                raise ValueError("LCD requires full-frame texture coordinates")
            packed["uv"] = np.rint(uv * 65535)
        unique, index = np.unique(packed, return_inverse=True)
        corners = index.reshape(-1)[triangles].astype("<u4")
        offset = binary.tell()
        binary.write(unique.tobytes())
        binary.write(corners.tobytes())
        return {
            "name": obj.name,
            "offset": offset,
            "material": material(obj),
            "count": len(unique),
            "indices": corners.size,
            "stride": unique.itemsize,
            "min": unique["xyz"].min(axis=0).tolist(),
            "max": unique["xyz"].max(axis=0).tolist(),
            "bounds": [p.min(axis=0).tolist(), p.max(axis=0).tolist()],
        }
    finally:
        item.to_mesh_clear()


def main():
    OUT.mkdir(parents=True, exist_ok=True)
    SCENE.frame_set(EXPLODED)
    exploded_z = {layer.name: layer.location.z for layer in LAYERS}
    hidden = {
        obj.name
        for layer in LAYERS
        for obj in layer.children_recursive
        if obj.hide_render
    }
    SCENE.frame_set(ASSEMBLED)
    graph = bpy.context.evaluated_depsgraph_get()
    inverse = HANDSET.evaluated_get(graph).matrix_world.inverted()
    result = {
        "source": Path(bpy.data.filepath).name,
        "assembled": ASSEMBLED,
        "exploded": EXPLODED,
        "tilt": HANDSET.rotation_euler.x - math.pi / 2,
        "layers": [],
    }
    names = set()
    with (OUT / "meshes.bin").open("wb") as binary:
        for layer in LAYERS:
            z = 0 if layer == CRADLE else exploded_z[layer.name] - layer.location.z
            output = {"name": layer.name, "explodeZ": round(z, 6), "parts": []}
            for obj in sorted(layer.children_recursive, key=lambda child: child.name):
                if obj.type != "MESH":
                    continue
                info = write_mesh(obj, graph, inverse, binary)
                info["hideExploded"] = obj.name in hidden
                names.add(obj.name)
                output["parts"].append(info)
            result["layers"].append(output)
    required = {
        DISPLAY,
        "Desktop_Cradle",
        "MainBoard_PCB_Substrate_Blue",
        "MicsKeys_MK_PCB_Substrate_Blue",
        "Battery_104050_Pouch",
        "Camera_GC0308_Body",
        "Camera_GC0308_Lens",
        "Speaker_3525_Body",
        "Speaker_3525_Cone",
        "Speaker_3525_Gasket",
    }
    counts = {group["name"]: len(group["parts"]) for group in result["layers"]}
    if (
        not required <= names
        or counts["Layer_MainBoard"] < 42
        or counts["Layer_MicsKeys"] < 17
        or exploded_z["Layer_FrontShell"] < 0.6
    ):
        raise ValueError(
            f"Wrong V6 scene or frames. Missing {required - names}, got {len(names)} meshes"
        )
    (OUT / "assembly.json").write_text(json.dumps(result, indent=2), encoding="utf-8")
    print(f"Exported {len(names)} meshes in {len(LAYERS)} groups to {OUT}")


if __name__ == "__main__":
    main()
