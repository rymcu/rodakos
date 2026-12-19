"""Convert EasyEDA Pro PCB .obj/.mtl exports into centered PBR .glb assets + 3D pin metadata."""

from __future__ import annotations

import argparse
from collections import defaultdict
import json
from pathlib import Path
import struct
from typing import Any

# Scale mm -> Three.js scene units (50 mm = 1.0 unit, matching rodakos-enclosure.glb viewport scale)
MM_TO_SCENE = 0.02

# Authoritative RYMCU silkscreen pin headers verified directly from the PCB vector silkscreen layers
# Ordered top-to-bottom (+Y antenna end -> -Y USB Type-C end) on Left (-X) and Right (+X) headers.
BOARD_HEADER_SPECS: dict[str, dict[str, Any]] = {
    "rymcu_esp32c3_devkitm_1": {
        "title": "RYMCU ESP32-C3-DevKitM-1 V2.0",
        "pins_per_side": 15,
        "left": [
            ("GND", None),
            ("3V3", None),
            ("3V3", None),
            ("IO2", 2),
            ("IO3", 3),
            ("GND", None),
            ("RST", None),
            ("GND", None),
            ("IO0", 0),
            ("IO1", 1),
            ("IO10", 10),
            ("GND", None),
            ("5V", None),
            ("5V", None),
            ("GND", None),
        ],
        "right": [
            ("GND", None),
            ("TX (IO21)", 21),
            ("RX (IO20)", 20),
            ("GND", None),
            ("IO9 (BOOT)", 9),
            ("IO8 (RGB)", 8),
            ("GND", None),
            ("IO7", 7),
            ("IO6", 6),
            ("IO5 (SCL)", 5),
            ("IO4 (SDA)", 4),
            ("GND", None),
            ("IO18 (D-)", 18),
            ("IO19 (D+)", 19),
            ("GND", None),
        ],
    },
    "rymcu_esp32_devkitc": {
        "title": "RYMCU ESP32-DevKitC V1.0",
        "pins_per_side": 19,
        "left": [
            ("3V3", None),
            ("RST", None),
            ("VP (IO36)", 36),
            ("VN (IO39)", 39),
            ("IO34", 34),
            ("IO35", 35),
            ("IO32", 32),
            ("IO33", 33),
            ("IO25", 25),
            ("IO26", 26),
            ("IO27", 27),
            ("IO14", 14),
            ("IO12", 12),
            ("GND", None),
            ("IO13", 13),
            ("SD2 (IO9)", 9),
            ("SD3 (IO10)", 10),
            ("CMD (IO11)", 11),
            ("5V", None),
        ],
        "right": [
            ("GND", None),
            ("IO23", 23),
            ("IO22 (SCL)", 22),
            ("TxD (IO1)", 1),
            ("RxD (IO3)", 3),
            ("IO21 (SDA)", 21),
            ("GND", None),
            ("IO19", 19),
            ("IO18", 18),
            ("IO5", 5),
            ("IO17 (RGB)", 17),
            ("IO16", 16),
            ("IO4", 4),
            ("IO0 (BOOT)", 0),
            ("IO2", 2),
            ("IO15", 15),
            ("SD1 (IO8)", 8),
            ("SD0 (IO7)", 7),
            ("CLK (IO6)", 6),
        ],
    },
    "rymcu_esp32s3_devkitc_1": {
        "title": "RYMCU ESP32-S3-DevKitC-1 V1.2",
        "pins_per_side": 22,
        "left": [
            ("3V3", None),
            ("3V3", None),
            ("RST", None),
            ("IO4", 4),
            ("IO5", 5),
            ("IO6", 6),
            ("IO7", 7),
            ("IO15", 15),
            ("IO16", 16),
            ("IO17", 17),
            ("IO18", 18),
            ("IO8 (SDA)", 8),
            ("IO3", 3),
            ("IO46", 46),
            ("IO9 (SCL)", 9),
            ("IO10", 10),
            ("IO11", 11),
            ("IO12", 12),
            ("IO13", 13),
            ("IO14", 14),
            ("5V", None),
            ("GND", None),
        ],
        "right": [
            ("GND", None),
            ("TX (IO43)", 43),
            ("RX (IO44)", 44),
            ("IO1", 1),
            ("IO2", 2),
            ("IO42", 42),
            ("IO41", 41),
            ("IO40", 40),
            ("IO39", 39),
            ("IO38 (RGB)", 38),
            ("IO37 (PSRAM)", 37),
            ("IO36 (PSRAM)", 36),
            ("IO35 (PSRAM)", 35),
            ("IO0 (BOOT)", 0),
            ("IO45", 45),
            ("IO48", 48),
            ("IO47", 47),
            ("IO21", 21),
            ("IO20 (D+)", 20),
            ("IO19 (D-)", 19),
            ("GND", None),
            ("GND", None),
        ],
    },
}


def _srgb_to_linear(c: float) -> float:
    c = max(0.0, min(1.0, c))
    return c / 12.92 if c <= 0.04045 else ((c + 0.055) / 1.055) ** 2.4


def _classify_pbr_material(name: str, kd: tuple[float, float, float], ks: tuple[float, float, float]) -> dict[str, Any]:
    r, g, b = kd
    sr, sg, sb = ks
    spec_avg = (sr + sg + sb) / 3.0

    # 1. Gold / ENIG pads, copper traces, yellow capacitors
    if (r > 0.55 and g > 0.42 and b < 0.40) and (r - b) > 0.22:
        if b < 0.20 and r > 0.85 and g > 0.85:
            # Bright yellow tantalum/LED marker
            rgba = [_srgb_to_linear(0.95), _srgb_to_linear(0.78), _srgb_to_linear(0.18), 1.0]
            return {"name": name, "baseColor": rgba, "metallic": 0.25, "roughness": 0.42}
        # ENIG immersion gold pad / trace
        rgba = [_srgb_to_linear(0.88), _srgb_to_linear(0.71), _srgb_to_linear(0.26), 1.0]
        return {"name": name, "baseColor": rgba, "metallic": 0.88, "roughness": 0.24}

    # 2. Matte black PCB solder mask (Kd ~ 0.06)
    if max(r, g, b) <= 0.08:
        if max(r, g, b) == 0.0:
            # Drill hole / deep IC shadow
            rgba = [_srgb_to_linear(0.05), _srgb_to_linear(0.06), _srgb_to_linear(0.08), 1.0]
            return {"name": name, "baseColor": rgba, "metallic": 0.05, "roughness": 0.72}
        # Rich dark charcoal-slate PCB solder mask so edges catch light cleanly
        rgba = [_srgb_to_linear(0.11), _srgb_to_linear(0.13), _srgb_to_linear(0.16), 1.0]
        return {"name": name, "baseColor": rgba, "metallic": 0.08, "roughness": 0.44}

    # 3. White silkscreen & LED diffusers
    if min(r, g, b) >= 0.92:
        rgba = [_srgb_to_linear(0.96), _srgb_to_linear(0.97), _srgb_to_linear(0.99), 1.0]
        return {"name": name, "baseColor": rgba, "metallic": 0.02, "roughness": 0.62}

    # 4. Brushed silver RF shield cans, Type-C shells & solder leads
    if min(r, g, b) >= 0.55 and (max(r, g, b) - min(r, g, b)) < 0.09 and spec_avg >= 0.35:
        rgba = [_srgb_to_linear(min(1.0, r * 1.04)), _srgb_to_linear(min(1.0, g * 1.04)), _srgb_to_linear(min(1.0, b * 1.06)), 1.0]
        return {"name": name, "baseColor": rgba, "metallic": 0.84, "roughness": 0.27}

    # 5. Dark epoxy IC packages / tactile button housings
    if max(r, g, b) <= 0.32:
        rgba = [_srgb_to_linear(max(0.14, r)), _srgb_to_linear(max(0.14, g)), _srgb_to_linear(max(0.16, b)), 1.0]
        return {"name": name, "baseColor": rgba, "metallic": 0.06, "roughness": 0.55}

    # 6. Ceramic SMD capacitor bodies / FR4 / beige connectors
    rgba = [_srgb_to_linear(r), _srgb_to_linear(g), _srgb_to_linear(b), 1.0]
    return {"name": name, "baseColor": rgba, "metallic": 0.15, "roughness": 0.48}


def parse_mtl(mtl_path: Path) -> dict[str, dict[str, Any]]:
    raw_mtls: dict[str, dict[str, tuple[float, float, float]]] = {}
    cur = None
    for ln in mtl_path.read_text(encoding="utf-8", errors="ignore").splitlines():
        s = ln.strip()
        if s.startswith("newmtl "):
            cur = s.split()[1]
            raw_mtls[cur] = {"Kd": (0.7, 0.7, 0.7), "Ks": (0.2, 0.2, 0.2)}
        elif cur and s.startswith(("Kd ", "Ks ")):
            parts = s.split()
            raw_mtls[cur][parts[0]] = (float(parts[1]), float(parts[2]), float(parts[3]))
    return {
        name: _classify_pbr_material(name, vals["Kd"], vals["Ks"])
        for name, vals in raw_mtls.items()
    }


def convert_obj_to_glb(
    obj_path: Path,
    out_glb_path: Path,
    board_id: str,
) -> dict[str, Any]:
    pbr_mtls = parse_mtl(obj_path.with_suffix(".mtl"))
    raw_verts: list[tuple[float, float, float]] = []
    raw_norms: list[tuple[float, float, float]] = []
    faces_by_mtl: dict[str, list[list[tuple[int, int]]]] = defaultdict(list)

    # Also track pad connectivity to locate exact 3D header hole centers
    pad_mtls = {
        k
        for k, m in pbr_mtls.items()
        if m["metallic"] > 0.8 and m["baseColor"][0] > m["baseColor"][2] * 2.0
    }
    pad_adj: dict[int, set[int]] = defaultdict(set)
    pad_vis: set[int] = set()

    cur_mtl = "default"
    with obj_path.open("r", encoding="utf-8", errors="ignore") as f:
        for ln in f:
            if ln.startswith("v "):
                p = ln.split()
                raw_verts.append((float(p[1]), float(p[2]), float(p[3])))
            elif ln.startswith("vn "):
                p = ln.split()
                raw_norms.append((float(p[1]), float(p[2]), float(p[3])))
            elif ln.startswith("usemtl "):
                cur_mtl = ln.split()[1]
            elif ln.startswith("f "):
                toks = ln.split()[1:]
                poly: list[tuple[int, int]] = []
                vis_only: list[int] = []
                for t in toks:
                    sp = t.split("/")
                    vi = int(sp[0]) - 1
                    ni = (int(sp[2]) - 1) if len(sp) >= 3 and sp[2] else -1
                    poly.append((vi, ni))
                    vis_only.append(vi)
                # Fan-triangulate polygons with >= 3 vertices
                for i in range(1, len(poly) - 1):
                    faces_by_mtl[cur_mtl].append([poly[0], poly[i], poly[i + 1]])
                if cur_mtl in pad_mtls:
                    for a in vis_only:
                        pad_vis.add(a)
                        for b in vis_only:
                            if a != b:
                                pad_adj[a].add(b)

    min_x = min(v[0] for v in raw_verts)
    max_x = max(v[0] for v in raw_verts)
    min_y = min(v[1] for v in raw_verts)
    max_y = max(v[1] for v in raw_verts)
    min_z = min(v[2] for v in raw_verts)
    max_z = max(v[2] for v in raw_verts)
    cx = (min_x + max_x) * 0.5
    cy = (min_y + max_y) * 0.5

    def to_three_pos(v: tuple[float, float, float]) -> tuple[float, float, float]:
        # Rx(-90 deg): x' = x - cx, y' = z, z' = -(y - cy), det = +1
        return (
            (v[0] - cx) * MM_TO_SCENE,
            v[2] * MM_TO_SCENE,
            -(v[1] - cy) * MM_TO_SCENE,
        )

    def to_three_norm(n: tuple[float, float, float]) -> tuple[float, float, float]:
        nx, ny, nz = n[0], n[2], -n[1]
        length = (nx * nx + ny * ny + nz * nz) ** 0.5
        if length > 1e-8:
            return (nx / length, ny / length, nz / length)
        return (0.0, 1.0, 0.0)

    # Extract exact through-hole pin pad centers
    seen_pad: set[int] = set()
    through_holes: list[tuple[float, float]] = []
    for vi in pad_vis:
        if vi in seen_pad:
            continue
        q = [vi]
        seen_pad.add(vi)
        pts = []
        while q:
            u = q.pop()
            pts.append(raw_verts[u])
            for w in pad_adj[u]:
                if w not in seen_pad:
                    seen_pad.add(w)
                    q.append(w)
        px = sum(v[0] for v in pts) / len(pts)
        py = sum(v[1] for v in pts) / len(pts)
        pz_span = max(v[2] for v in pts) - min(v[2] for v in pts)
        if pz_span > 1.0 and (abs(px - min_x) < 3.0 or abs(px - max_x) < 3.0):
            through_holes.append((px, py))

    spec = BOARD_HEADER_SPECS[board_id]
    n_side = int(spec["pins_per_side"])
    left_holes = sorted(
        [pt for pt in through_holes if abs(pt[0] - min_x) < 2.2], key=lambda t: -t[1]
    )[:n_side]
    right_holes = sorted(
        [pt for pt in through_holes if abs(pt[0] - max_x) < 2.2], key=lambda t: -t[1]
    )[:n_side]

    pins_meta: list[dict[str, Any]] = []
    for side_key, holes, labels in (
        ("left", left_holes, spec["left"]),
        ("right", right_holes, spec["right"]),
    ):
        for idx, ((hx, hy), (silk_label, gpio_num)) in enumerate(zip(holes, labels, strict=True), start=1):
            tx, ty, tz = to_three_pos((hx, hy, 0.0))
            pins_meta.append(
                {
                    "side": side_key,
                    "header_index": idx,
                    "label": silk_label,
                    "gpio": gpio_num,
                    "pos": [round(tx, 5), round(ty, 5), round(tz, 5)],
                }
            )

    # Assemble binary glTF 2.0 buffer & JSON
    bin_blob = bytearray()
    buffer_views: list[dict[str, Any]] = []
    accessors: list[dict[str, Any]] = []
    materials_gltf: list[dict[str, Any]] = []
    primitives_gltf: list[dict[str, Any]] = []

    def append_aligned(data: bytes, target: int) -> int:
        while len(bin_blob) % 4 != 0:
            bin_blob.append(0)
        offset = len(bin_blob)
        bin_blob.extend(data)
        bv_idx = len(buffer_views)
        buffer_views.append(
            {
                "buffer": 0,
                "byteOffset": offset,
                "byteLength": len(data),
                "target": target,
            }
        )
        return bv_idx

    for mtl_name in sorted(faces_by_mtl):
        tris = faces_by_mtl[mtl_name]
        if not tris:
            continue
        mat_info = pbr_mtls.get(
            mtl_name,
            {"name": mtl_name, "baseColor": [0.5, 0.5, 0.5, 1.0], "metallic": 0.1, "roughness": 0.5},
        )
        mat_idx = len(materials_gltf)
        materials_gltf.append(
            {
                "name": mat_info["name"],
                "doubleSided": True,
                "pbrMetallicRoughness": {
                    "baseColorFactor": [round(c, 5) for c in mat_info["baseColor"]],
                    "metallicFactor": mat_info["metallic"],
                    "roughnessFactor": mat_info["roughness"],
                },
            }
        )

        vmap: dict[tuple[int, int], int] = {}
        pos_list: list[tuple[float, float, float]] = []
        norm_list: list[tuple[float, float, float]] = []
        idx_list: list[int] = []

        for tri in tris:
            # Compute geometric face normal if vertex normal is missing
            p0 = to_three_pos(raw_verts[tri[0][0]])
            p1 = to_three_pos(raw_verts[tri[1][0]])
            p2 = to_three_pos(raw_verts[tri[2][0]])
            ux, uy, uz = p1[0] - p0[0], p1[1] - p0[1], p1[2] - p0[2]
            vx, vy, vz = p2[0] - p0[0], p2[1] - p0[1], p2[2] - p0[2]
            fnx, fny, fnz = uy * vz - uz * vy, uz * vx - ux * vz, ux * vy - uy * vx
            flen = (fnx * fnx + fny * fny + fnz * fnz) ** 0.5
            fallback_n = (fnx / flen, fny / flen, fnz / flen) if flen > 1e-9 else (0.0, 1.0, 0.0)

            for vi, ni in tri:
                key = (vi, ni)
                out_i = vmap.get(key)
                if out_i is None:
                    out_i = len(pos_list)
                    vmap[key] = out_i
                    pos_list.append(to_three_pos(raw_verts[vi]))
                    if 0 <= ni < len(raw_norms):
                        norm_list.append(to_three_norm(raw_norms[ni]))
                    else:
                        norm_list.append(fallback_n)
                idx_list.append(out_i)

        v_count = len(pos_list)
        pos_bytes = b"".join(struct.pack("<3f", *pt) for pt in pos_list)
        norm_bytes = b"".join(struct.pack("<3f", *nm) for nm in norm_list)
        use_u16 = v_count <= 65535
        idx_bytes = (
            b"".join(struct.pack("<H", ix) for ix in idx_list)
            if use_u16
            else b"".join(struct.pack("<I", ix) for ix in idx_list)
        )

        pmin = [min(p[c] for p in pos_list) for c in range(3)]
        pmax = [max(p[c] for p in pos_list) for c in range(3)]

        pos_bv = append_aligned(pos_bytes, 34962)
        pos_acc = len(accessors)
        accessors.append(
            {
                "bufferView": pos_bv,
                "componentType": 5126,
                "count": v_count,
                "type": "VEC3",
                "min": pmin,
                "max": pmax,
            }
        )

        norm_bv = append_aligned(norm_bytes, 34962)
        norm_acc = len(accessors)
        accessors.append(
            {
                "bufferView": norm_bv,
                "componentType": 5126,
                "count": v_count,
                "type": "VEC3",
            }
        )

        idx_bv = append_aligned(idx_bytes, 34963)
        idx_acc = len(accessors)
        accessors.append(
            {
                "bufferView": idx_bv,
                "componentType": 5123 if use_u16 else 5125,
                "count": len(idx_list),
                "type": "SCALAR",
            }
        )

        primitives_gltf.append(
            {
                "attributes": {"POSITION": pos_acc, "NORMAL": norm_acc},
                "indices": idx_acc,
                "material": mat_idx,
            }
        )

    while len(bin_blob) % 4 != 0:
        bin_blob.append(0)

    gltf_doc = {
        "asset": {"version": "2.0", "generator": "RodakOS PCB OBJ-to-GLB Converter"},
        "scene": 0,
        "scenes": [{"nodes": [0]}],
        "nodes": [{"mesh": 0, "name": board_id}],
        "meshes": [{"name": board_id, "primitives": primitives_gltf}],
        "materials": materials_gltf,
        "accessors": accessors,
        "bufferViews": buffer_views,
        "buffers": [{"byteLength": len(bin_blob)}],
    }

    json_bytes = json.dumps(gltf_doc, separators=(",", ":")).encode("utf-8")
    while len(json_bytes) % 4 != 0:
        json_bytes += b" "

    total_len = 12 + 8 + len(json_bytes) + 8 + len(bin_blob)
    glb_header = struct.pack("<III", 0x46546C67, 2, total_len)
    json_chunk_hdr = struct.pack("<II", len(json_bytes), 0x4E4F534A)
    bin_chunk_hdr = struct.pack("<II", len(bin_blob), 0x004E4942)

    out_glb_path.parent.mkdir(parents=True, exist_ok=True)
    out_glb_path.write_bytes(glb_header + json_chunk_hdr + json_bytes + bin_chunk_hdr + bytes(bin_blob))

    return {
        "board": board_id,
        "title": spec["title"],
        "kind": "devkit_pcb",
        "model_url": f"/models/{board_id}.glb",
        "dimensions_mm": {
            "width": round(max_x - min_x, 2),
            "length": round(max_y - min_y, 2),
            "height": round(max_z - min_z, 2),
        },
        "scene_scale": MM_TO_SCENE,
        "pins": pins_meta,
    }


def main() -> None:
    parser = argparse.ArgumentParser(description="Convert EasyEDA Pro PCB OBJ/MTL exports to GLB")
    parser.add_argument("--src", default=r"D:\3d", help="Source directory containing exported OBJ folders")
    parser.add_argument(
        "--out",
        default=str(Path(__file__).resolve().parent / "static" / "models"),
        help="Output directory for .glb models and boards_3d_meta.json",
    )
    args = parser.parse_args()
    src_root = Path(args.src)
    out_root = Path(args.out)

    mapping = [
        ("rymcu_esp32c3_devkitm_1", src_root / "ESP32-C3-DevKitM-1" / "3D_PCB_C3_2026-12-19.obj"),
        ("rymcu_esp32_devkitc", src_root / "ESP32-DevKitC" / "3D_PCB_ESP32_2026-12-19.obj"),
        ("rymcu_esp32s3_devkitc_1", src_root / "ESP32-S3-DevKitC1" / "ESP32-S3-DevKitC1.obj"),
    ]

    meta_by_board: dict[str, Any] = {}

    for board_id, obj_file in mapping:
        if not obj_file.is_file():
            raise FileNotFoundError(f"Missing source OBJ file: {obj_file}")
        glb_file = out_root / f"{board_id}.glb"
        info = convert_obj_to_glb(obj_file, glb_file, board_id)
        meta_by_board[board_id] = info
        print(
            f"Converted {board_id}: {obj_file.stat().st_size:,} B -> {glb_file.stat().st_size:,} B "
            f"({len(info['pins'])} pins mapped)"
        )

    meta_path = out_root / "boards_3d_meta.json"
    meta_path.write_text(json.dumps(meta_by_board, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    print(f"Wrote {meta_path}")


if __name__ == "__main__":
    main()
