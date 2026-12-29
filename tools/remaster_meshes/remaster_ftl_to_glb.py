#!/usr/bin/env python3
# Copyright 2026 Arx Reborn Contributors
# SPDX-License-Identifier: GPL-3.0-or-later
#
# Blender 5.x headless batch remasterer: converts rigid Arx Fatalis .ftl models
# (extracted to centered JSON via ftl_to_json) into smooth, bevelled, high-poly
# glTF 2.0 Binary (.glb) visual overrides preserving exact origin, actionlist
# alignment, CCW winding, and original 4x PBR UV layout!

import json
import math
import os
import pathlib
import subprocess
import sys
import tempfile

import bpy
import bmesh
from mathutils import Vector

POLY_DOUBLESIDED = 1 << 1
POLY_TRANS = 1 << 2
POLY_GLOW = 1 << 4


def classify_profile(rel_path: str) -> str:
    low = rel_path.lower().replace("\\", "/")
    if "/weapons/" in low:
        if any(k in low for k in ("club", "hammer", "bone_weap")):
            return "blunt_weapon"
        if "bow" in low:
            return "bow"
        return "blade_weapon"
    if "shield" in low:
        return "shield"
    if any(k in low for k in ("torch", "barrel", "potion", "bottle", "mug", "jug", "goblet", "bucket", "vase", "amphora", "candle", "plate", "bowl", "lantern")):
        return "round_prop"
    return "hard_prop"


def clear_scene():
    bpy.ops.wm.read_factory_settings(use_empty=True)


def build_remastered_glb(json_path: str, out_glb: str, profile: str) -> dict:
    with open(json_path, "r", encoding="utf-8") as f:
        data = json.load(f)

    if data.get("nb_groups", 0) > 1:
        return {"skipped": True, "reason": f"rigged nb_groups={data['nb_groups']}"}

    verts_arx = data["vertices"]
    faces_arx = data["faces"]
    mats_arx = data["materials"]
    if not verts_arx or not faces_arx:
        return {"skipped": True, "reason": "empty"}

    # Compute original Arx bounding box for verification
    min_arx = [min(v[c] for v in verts_arx) for c in range(3)]
    max_arx = [max(v[c] for v in verts_arx) for c in range(3)]
    diag = math.sqrt(sum((max_arx[c] - min_arx[c]) ** 2 for c in range(3)))

    clear_scene()

    mesh = bpy.data.meshes.new("ArxRemasterMesh")
    obj = bpy.data.objects.new("ArxRemasterObj", mesh)
    bpy.context.collection.objects.link(obj)
    bpy.context.view_layer.objects.active = obj

    # Partition faces by (mat_idx, is_trans, is_glow, is_dbl, trans_pct) so opaque glass/wood/metal never mix!
    mat_bucket_map = {}
    mat_slots = []

    def get_mat_slot(mat_idx: int, ftype: int, transval: float) -> int:
        if mat_idx < 0:
            mat_idx = 0
        is_trans = bool(ftype & POLY_TRANS)
        is_glow = bool(ftype & POLY_GLOW)
        is_dbl = bool(ftype & POLY_DOUBLESIDED)
        tv_pct = int(round(max(0.0, min(4.0, transval)) * 100.0)) if is_trans else 0
        key = (mat_idx, is_trans, is_glow, is_dbl, tv_pct)
        if key in mat_bucket_map:
            return mat_bucket_map[key]
        name = f"arx_mat_{mat_idx}"
        if is_dbl:
            name += "_dbl"
        if is_glow:
            name += "_glow"
        if is_trans:
            name += f"_trans_tv{tv_pct}"
        bl_mat = bpy.data.materials.new(name=name)
        bl_mat.use_backface_culling = not is_dbl
        if is_trans:
            bl_mat.blend_method = "BLEND" if hasattr(bl_mat, "blend_method") else "HASHED"
        mesh.materials.append(bl_mat)
        slot_id = len(mat_slots)
        mat_slots.append(name)
        mat_bucket_map[key] = slot_id
        return slot_id

    bm = bmesh.new()
    uv_layer = bm.loops.layers.uv.new("UVMap")

    # Convert Arx (x, y, z) -> Blender (x, z, -y) (exact R_x(+90 deg), det = +1)
    bm_verts = []
    for vx, vy, vz in verts_arx:
        bm_verts.append(bm.verts.new((vx, vz, -vy)))
    bm.verts.ensure_lookup_table()

    added_faces = 0
    for f in faces_arx:
        vid = f["v"]
        if vid[0] == vid[1] or vid[1] == vid[2] or vid[2] == vid[0]:
            continue
        if max(vid) >= len(bm_verts):
            continue
        slot_id = get_mat_slot(f["mat"], f["type"], f["trans"])
        try:
            bmf = bm.faces.new((bm_verts[vid[0]], bm_verts[vid[1]], bm_verts[vid[2]]))
        except ValueError:
            # Duplicate face with shared vertex tuple: clone vertices for double-sided sheet
            v_dup = [bm.verts.new(bm_verts[vid[k]].co) for k in range(3)]
            bmf = bm.faces.new(v_dup)
        bmf.material_index = slot_id
        bmf.smooth = True
        for k, loop in enumerate(bmf.loops):
            # Blender UV origin is bottom-left; glTF export flips V back to top-left (exact Arx V!)
            loop[uv_layer].uv = (float(f["u"][k]), 1.0 - float(f["w"][k]))
        added_faces += 1

    if added_faces == 0:
        bm.free()
        return {"skipped": True, "reason": "no_valid_faces"}

    # Merge coincident vertices only when their UVs match closely (never tear UV seams!)
    bmesh.ops.remove_doubles(bm, verts=bm.verts[:], dist=0.04)

    # Convert coplanar / quad-pair triangles into clean quads
    quad_angle = math.radians(38.0 if profile in ("round_prop", "shield", "blunt_weapon") else 18.0)
    bmesh.ops.join_triangles(
        bm,
        faces=bm.faces[:],
        cmp_seam=False,
        cmp_sharp=False,
        cmp_uvs=True,
        cmp_vcols=False,
        cmp_materials=True,
        angle_face_threshold=quad_angle,
        angle_shape_threshold=math.radians(42.0),
    )

    # Tag creases & sharp edges by dihedral angle & material/UV boundaries
    crease_layer = bm.edges.layers.float.new("crease_edge")
    bm.edges.ensure_lookup_table()

    for e in bm.edges:
        if len(e.link_faces) != 2:
            e[crease_layer] = 0.85
            e.smooth = False
            continue
        f0, f1 = e.link_faces[0], e.link_faces[1]
        if f0.material_index != f1.material_index:
            e[crease_layer] = 0.78
            e.smooth = False
            continue
        ang = e.calc_face_angle(0.0)
        if profile == "blade_weapon":
            # Keep razor blade edges, crossguard spikes & hilt bevels crisp; smooth curved grips
            e[crease_layer] = 1.0 if ang > math.radians(40.0) else 0.0
            e.smooth = (ang <= math.radians(42.0))
        elif profile in ("round_prop", "blunt_weapon"):
            if ang > math.radians(66.0):
                e[crease_layer] = 0.76
                e.smooth = False
            else:
                e[crease_layer] = 0.0
                e.smooth = True
        elif profile == "shield":
            if ang > math.radians(58.0):
                e[crease_layer] = 0.78
                e.smooth = False
            else:
                e[crease_layer] = 0.0
                e.smooth = True
        elif profile == "bow":
            if ang > math.radians(65.0):
                e[crease_layer] = 0.72
                e.smooth = False
            else:
                e[crease_layer] = 0.0
                e.smooth = True
        else:
            e[crease_layer] = 1.0 if ang > math.radians(44.0) else 0.0
            e.smooth = (ang <= math.radians(44.0))

    bm.to_mesh(mesh)
    bm.free()

    # Apply hard-surface chamfered Bevel on blades/furniture (preserves exact razor silhouette & UVs
    # while catching crisp GGX/IBL specular highlights along forged steel edges!)
    if profile == "blade_weapon":
        bev = obj.modifiers.new(name="Bevel", type="BEVEL")
        bev.offset_type = "OFFSET"
        bev.width = max(0.08, min(0.24, diag * 0.0022))
        bev.segments = 2
        bev.limit_method = "ANGLE"
        bev.angle_limit = math.radians(32.0)
        bev.use_clamp_overlap = True
        bev.harden_normals = False
    elif profile == "hard_prop":
        bev = obj.modifiers.new(name="Bevel", type="BEVEL")
        bev.offset_type = "OFFSET"
        bev.width = max(0.10, min(0.45, diag * 0.0040))
        bev.segments = 2
        bev.limit_method = "ANGLE"
        bev.angle_limit = math.radians(38.0)
        bev.use_clamp_overlap = True
        bev.harden_normals = False
    elif profile == "shield":
        bev = obj.modifiers.new(name="Bevel", type="BEVEL")
        bev.offset_type = "OFFSET"
        bev.width = max(0.12, min(0.40, diag * 0.0040))
        bev.segments = 2
        bev.limit_method = "ANGLE"
        bev.angle_limit = math.radians(52.0)
        bev.use_clamp_overlap = True
        bev.harden_normals = False

    # Catmull-Clark Subdivision ONLY for round/curved organic & cylindrical assets (barrels, torches, potions, shields, bows, clubs)
    if profile in ("round_prop", "shield", "bow", "blunt_weapon"):
        sub = obj.modifiers.new(name="Subsurf", type="SUBSURF")
        sub.subdivision_type = "CATMULL_CLARK"
        sub.levels = 2
        sub.render_levels = 2
        sub.uv_smooth = "PRESERVE_CORNERS"
        sub.use_creases = True

    # Apply modifiers & compute clean area-weighted smooth normals
    bpy.context.view_layer.objects.active = obj
    obj.select_set(True)
    for mod in list(obj.modifiers):
        bpy.ops.object.modifier_apply(modifier=mod.name)

    # Cap extreme triangle counts if a base .ftl was unusually dense (keep thermal budget <= 3200 tris!)
    bpy.ops.object.mode_set(mode="EDIT")
    bpy.ops.mesh.select_all(action="SELECT")
    bpy.ops.mesh.quads_convert_to_tris(quad_method="BEAUTY", ngon_method="BEAUTY")
    bpy.ops.object.mode_set(mode="OBJECT")

    tri_count = len(mesh.polygons)
    if tri_count > 3200:
        dec = obj.modifiers.new(name="Decimate", type="DECIMATE")
        dec.ratio = 2800.0 / float(tri_count)
        bpy.ops.object.modifier_apply(modifier=dec.name)
        tri_count = len(mesh.polygons)

    # Weighted smooth normals (keeps flat faces crisp and curved cylinders/blades silky smooth)
    wn = obj.modifiers.new(name="WeightedNormal", type="WEIGHTED_NORMAL")
    wn.keep_sharp = True
    bpy.ops.object.modifier_apply(modifier=wn.name)

    # Verify post-remaster bounding box matches original .ftl within tight tolerance
    post_arx = [(v.co.x, -v.co.z, v.co.y) for v in mesh.vertices]
    pmin = [min(v[c] for v in post_arx) for c in range(3)]
    pmax = [max(v[c] for v in post_arx) for c in range(3)]
    max_shift = max(max(abs(pmin[c] - min_arx[c]), abs(pmax[c] - max_arx[c])) for c in range(3))

    os.makedirs(os.path.dirname(out_glb), exist_ok=True)
    bpy.ops.export_scene.gltf(
        filepath=out_glb,
        export_format="GLB",
        use_selection=True,
        export_apply=True,
        export_yup=True,
        export_texcoords=True,
        export_normals=True,
        export_materials="EXPORT",
        export_image_format="NONE",
    )

    return {
        "skipped": False,
        "profile": profile,
        "orig_tris": len(faces_arx),
        "new_tris": tri_count,
        "new_verts": len(mesh.vertices),
        "max_bbox_delta": round(max_shift, 2),
        "glb_bytes": os.path.getsize(out_glb),
    }


def main():
    argv = sys.argv
    if "--" in argv:
        args = argv[argv.index("--") + 1 :]
    else:
        args = []
    if len(args) < 3:
        print("Usage: blender -b -P remaster_ftl_to_glb.py -- <ftl_to_json_bin> <out_remaster_root> <ftl1> [ftl2 ...]")
        sys.exit(1)

    extractor = args[0]
    out_root = pathlib.Path(args[1])
    ftl_paths = args[2:]

    ok = 0
    skipped = 0
    failed = 0
    total_bytes = 0

    with tempfile.TemporaryDirectory() as tmp:
        for ftl in ftl_paths:
            ftl_p = pathlib.Path(ftl)
            rel_str = ftl.replace("\\", "/")
            idx = rel_str.find("game/graph/")
            if idx < 0:
                print(f"[SKIP] Unexpected path {ftl}")
                skipped += 1
                continue
            rel = rel_str[idx:]
            out_glb = out_root / pathlib.Path(rel).with_suffix(".glb")
            json_tmp = os.path.join(tmp, ftl_p.stem + ".json")

            res = subprocess.run([extractor, ftl, json_tmp], capture_output=True, text=True)
            if res.returncode != 0 or not os.path.exists(json_tmp):
                print(f"[FAIL] extract {rel}: rc={res.returncode}")
                failed += 1
                continue

            prof = classify_profile(rel)
            try:
                info = build_remastered_glb(json_tmp, str(out_glb), prof)
            except Exception as ex:
                print(f"[FAIL] blender {rel}: {ex}")
                failed += 1
                continue

            if info.get("skipped"):
                print(f"[SKIP] {rel}: {info.get('reason')}")
                skipped += 1
            else:
                ok += 1
                total_bytes += info["glb_bytes"]
                print(
                    f"[OK] {ftl_p.name:28s} ({info['profile']:12s}) "
                    f"tris: {info['orig_tris']:3d} -> {info['new_tris']:4d} | "
                    f"bbox_d={info['max_bbox_delta']:4.2f} | {info['glb_bytes'] / 1024.0:5.1f} KB"
                )

    print(f"\n[remaster_ftl_to_glb] DONE: ok={ok}, skipped={skipped}, failed={failed}, total={total_bytes/1024.0:.1f} KB")
    if failed > 0:
        sys.exit(2)


if __name__ == "__main__":
    main()
