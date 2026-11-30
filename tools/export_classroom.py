"""Export unified Stand-Seat-Chair + Classroom GLBs for both School and Maid outfits."""

import argparse
import json
import math
import os
from pathlib import Path
import shutil
import struct
import sys
import zlib

import bpy
import bmesh
from mathutils import Matrix, Quaternion, Vector
import numpy as np


REPO_ROOT = Path(__file__).resolve().parent.parent
DEFAULT_CLASSROOM_BLEND = REPO_ROOT / "out/classroom/daylight/hair-stability/Ellen-Classroom-HairStable.blend"
DEFAULT_MAID_BLEND = REPO_ROOT / "out/seat-transition/Maid-Gentle-Seat.blend"
DEFAULT_SCHOOL_PMX = Path(os.environ["ELLEN_SCHOOL_PMX"]) if os.environ.get("ELLEN_SCHOOL_PMX") else None
DEFAULT_MAID_PMX = Path(os.environ["ELLEN_MAID_PMX"]) if os.environ.get("ELLEN_MAID_PMX") else None

# Convert Blender Z-up (X right, Y forward, Z up) to glTF Y-up (X right, Y up, Z backward = -Y_blender).
C_BLENDER_TO_GLTF = Matrix((
    (1.0, 0.0, 0.0, 0.0),
    (0.0, 0.0, 1.0, 0.0),
    (0.0, -1.0, 0.0, 0.0),
    (0.0, 0.0, 0.0, 1.0),
))
C_GLTF_TO_BLENDER = C_BLENDER_TO_GLTF.inverted()


def vec_to_gltf(v):
    return (float(v[0]), float(v[2]), float(-v[1]))


def mat_to_gltf(m):
    return C_BLENDER_TO_GLTF @ m @ C_GLTF_TO_BLENDER


def mat_to_col_major_list(m):
    return [float(m[row][col]) for col in range(4) for row in range(4)]


def agx_approx_srgb(rgb_linear, exposure_ev=0.20):
    """Apply exposure and a smooth photographic filmic/AgX curve to sRGB [0, 1]."""
    x = np.maximum(rgb_linear * (2.0 ** exposure_ev), 0.0)
    a, b, c, d, e = 2.43, 0.59, 0.14, 0.54, 0.04
    mapped = np.clip((x * (a * x + c * b)) / (x * (a * x + b) + d * e), 0.0, 1.0)
    srgb = np.where(mapped <= 0.0031308, mapped * 12.92, 1.055 * np.power(mapped, 1.0 / 2.4) - 0.055)
    return np.clip(srgb, 0.0, 1.0)


def write_rgba8_png(path, width, height, rgb_or_rgba_uint8):
    """Write a top-to-bottom uint8 RGB or RGBA array as a standard PNG file."""
    arr = np.asarray(rgb_or_rgba_uint8, dtype=np.uint8)
    if arr.shape[2] == 3:
        rgba = np.full((height, width, 4), 255, dtype=np.uint8)
        rgba[:, :, :3] = arr
        arr = rgba
    raw_rows = b"".join(b"\x00" + arr[y].tobytes() for y in range(height))
    compressed = zlib.compress(raw_rows, level=6)

    def chunk(tag, data):
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)

    ihdr = struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0)
    png_bytes = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", ihdr) + chunk(b"IDAT", compressed) + chunk(b"IEND", b"")
    path.write_bytes(png_bytes)


def bake_equirect_sky_png(out_path, width=2048, height=1024):
    """Bake the packed HDRI sky with the exact World shader node graph into an sRGB PNG."""
    hdri = bpy.data.images.get("kloofendal_48d_partly_cloudy_puresky_4k.exr")
    if hdri is None:
        raise RuntimeError("Missing packed HDRI kloofendal_48d_partly_cloudy_puresky_4k.exr in blend")
    src_w, src_h = hdri.size
    src = np.array(hdri.pixels[:], dtype=np.float32).reshape((src_h, src_w, 4))[:, :, :3]

    u_grid = (np.arange(width, dtype=np.float32) + 0.5) / width
    v_grid = (np.arange(height, dtype=np.float32) + 0.5) / height
    uu, vv = np.meshgrid(u_grid, v_grid)

    phi = (uu - 0.5) * (2.0 * math.pi)
    theta = vv * math.pi
    sin_t = np.sin(theta)
    dx = sin_t * np.cos(phi)
    dy = sin_t * np.sin(phi)
    dz = np.cos(theta)

    vx = dx
    vy = dy
    vz = dz + 0.148
    inv_len = 1.0 / np.maximum(np.sqrt(vx * vx + vy * vy + vz * vz), 1e-8)
    vx *= inv_len
    vy *= inv_len
    vz *= inv_len

    u_target = 0.818
    rz = math.radians((0.5 - u_target) * 360.0 - 60.0)
    cos_z, sin_z = math.cos(rz), math.sin(rz)
    rx = vx * cos_z - vy * sin_z
    ry = vx * sin_z + vy * cos_z
    rz_v = vz

    u_env = (-np.arctan2(ry, rx) / (2.0 * math.pi) + 0.5) % 1.0
    v_env = np.arctan2(rz_v, np.hypot(rx, ry)) / math.pi + 0.5

    fx = u_env * src_w - 0.5
    fy = np.clip(v_env * src_h - 0.5, 0.0, src_h - 1.001)
    x0 = np.floor(fx).astype(np.int32) % src_w
    x1 = (x0 + 1) % src_w
    y0 = np.floor(fy).astype(np.int32)
    y1 = np.minimum(y0 + 1, src_h - 1)
    wx = (fx - np.floor(fx))[..., None]
    wy = (fy - y0)[..., None]

    c00 = src[y0, x0]
    c10 = src[y0, x1]
    c01 = src[y1, x0]
    c11 = src[y1, x1]
    sampled = (c00 * (1.0 - wx) + c10 * wx) * (1.0 - wy) + (c01 * (1.0 - wx) + c11 * wx) * wy

    luma = sampled[:, :, 0:1] * 0.2126 + sampled[:, :, 1:2] * 0.7152 + sampled[:, :, 2:3] * 0.0722
    saturated = np.maximum(luma + (sampled - luma) * 1.08, 0.0)
    cam_linear = saturated * 0.80
    srgb = agx_approx_srgb(cam_linear, exposure_ev=0.20)
    write_rgba8_png(out_path, width, height, (np.clip(srgb * 255.0 + 0.5, 0, 255)).astype(np.uint8))


def extract_packed_image_png(image_name, out_path):
    """Extract a packed Blender image to a top-to-bottom RGBA8 PNG file."""
    img = bpy.data.images.get(image_name)
    if img is None:
        raise RuntimeError(f"Missing image in blend: {image_name}")
    if img.packed_file is not None and img.file_format == "PNG":
        out_path.write_bytes(img.packed_file.data)
        return
    w, h = img.size
    pixels = np.array(img.pixels[:], dtype=np.float32).reshape((h, w, 4))
    top_down = np.clip(pixels[::-1, :, :] * 255.0 + 0.5, 0, 255).astype(np.uint8)
    write_rgba8_png(out_path, w, h, top_down)


def compute_shape_key_normals(me, coords):
    """Compute smooth vertex normals for a given list of Blender-space vertex coordinates."""
    bm = bmesh.new()
    bm.from_mesh(me)
    bm.verts.ensure_lookup_table()
    for i, co in enumerate(coords):
        bm.verts[i].co = co
    bm.normal_update()
    normals = [vec_to_gltf(v.normal) for v in bm.verts]
    bm.free()
    return normals


def extract_material_properties(bl_mat, is_character=False):
    """Read Principled BSDF properties from a Blender material."""
    name = bl_mat.name if bl_mat else "Default"
    if is_character and name.endswith(".001"):
        name = name[:-4]
    base_color = [0.8, 0.8, 0.8, 1.0]
    roughness = 0.5
    metallic = 0.0
    emission = 0.0
    alpha_mode = "OPAQUE"
    img_name = None
    surface = 2 if is_character else 1

    if name == "Window_Clear_Glass":
        surface = 5
        img_name = "__sky__"
        base_color = [0.99, 0.995, 1.0, 1.0]
        roughness = 0.1
    elif name == "Curtain_Sheer_White":
        surface = 3
        base_color = [0.97, 0.965, 0.95, 1.0]
        roughness = 0.68
    elif name == "Window_Frame_OffWhite":
        surface = 4
        base_color = [0.88, 0.89, 0.90, 1.0]
        roughness = 0.34
        metallic = 0.15
    elif bl_mat and bl_mat.node_tree:
        for n in bl_mat.node_tree.nodes:
            if n.type == "TEX_IMAGE" and n.image:
                img_name = n.image.name
            elif n.type == "BSDF_PRINCIPLED":
                bc = n.inputs["Base Color"].default_value
                base_color = [float(bc[0]), float(bc[1]), float(bc[2]), float(bc[3])]
                roughness = float(n.inputs["Roughness"].default_value)
                metallic = float(n.inputs["Metallic"].default_value)
                if "Emission Strength" in n.inputs:
                    emission = float(n.inputs["Emission Strength"].default_value)
                alpha_val = float(n.inputs["Alpha"].default_value)
                if alpha_val < 0.99:
                    base_color[3] = alpha_val
                    alpha_mode = "BLEND"

    if img_name is not None and is_character:
        base_color = [1.0, 1.0, 1.0, 1.0]

    return {
        "name": name,
        "base_color": base_color,
        "roughness": roughness,
        "metallic": metallic,
        "emission": emission,
        "alpha_mode": alpha_mode,
        "img_name": img_name,
        "surface": surface,
    }


def collect_classroom_environment():
    """Collect static classroom geometry (excluding Ellen's chair), curtains, breeze tracks, and camera track."""
    scene = bpy.context.scene
    scene.frame_set(1)
    deps = bpy.context.evaluated_depsgraph_get()
    fps = float(scene.render.fps)

    skip_names = {
        "艾莲_mesh", "White lollipop stick", "Cherry lollipop",
        "Curtain_BackCorner", "Curtain_MidPier", "Curtain_FrontPier",
        "Seamless studio floor", "Puzzle-shaped maple display base",
        "Maple board seam", "Maple board seam.001", "Maple board seam.002",
    }

    room_groups = {}  # mat_key -> dict(mat_props, positions, normals, uvs, indices)
    for obj in sorted(scene.objects, key=lambda o: o.name):
        if obj.type != "MESH" or obj.hide_render or not obj.visible_camera or obj.name in skip_names:
            continue
        # Exclude the 16 chair parts parented to "Chair side-sit orientation" from Classroom_Static
        # so the chair is exported separately as part of the always-visible avatar+chair set.
        if obj.parent and obj.parent.name == "Chair side-sit orientation":
            continue

        ev = obj.evaluated_get(deps)
        me = ev.to_mesh()
        me.calc_loop_triangles()
        mw = ev.matrix_world
        normal_mat = mw.to_3x3().inverted().transposed()
        has_uv = len(me.uv_layers) > 0
        uv_data = me.uv_layers.active.data if has_uv else None

        verts_world_b = [mw @ v.co for v in me.vertices]
        if verts_world_b:
            b_min = Vector((min(v.x for v in verts_world_b), min(v.y for v in verts_world_b), min(v.z for v in verts_world_b)))
            b_span = Vector((
                max(1e-5, max(v.x for v in verts_world_b) - b_min.x),
                max(1e-5, max(v.y for v in verts_world_b) - b_min.y),
                max(1e-5, max(v.z for v in verts_world_b) - b_min.z),
            ))

        by_slot = {}
        for lt in me.loop_triangles:
            by_slot.setdefault(lt.material_index, []).append(lt)

        for slot_idx, tris in by_slot.items():
            bl_mat = obj.material_slots[slot_idx].material if slot_idx < len(obj.material_slots) else None
            mprops = extract_material_properties(bl_mat, is_character=False)
            mat_has_tex = mprops["img_name"] is not None and mprops["surface"] != 5

            grp = room_groups.setdefault(
                mprops["name"],
                {"mat_props": mprops, "positions": [], "normals": [], "uvs": [], "indices": []},
            )
            base_v = len(grp["positions"])
            obj_pos, obj_norm, obj_uv, obj_indices = [], [], [], []
            v_map = {}

            for lt in tris:
                for li in lt.loops:
                    vi = me.loops[li].vertex_index
                    cn = me.corner_normals[li].vector
                    wn = (normal_mat @ cn).normalized()
                    ng = vec_to_gltf(wn)
                    if has_uv:
                        uv = uv_data[li].uv
                        ug = (float(uv[0]), float(1.0 - uv[1]))
                    elif mat_has_tex:
                        vw = verts_world_b[vi]
                        ug = (float((vw.x - b_min.x) / b_span.x), float((vw.y - b_min.y) / b_span.y))
                    else:
                        ug = (0.0, 0.0)
                    key = (vi, round(ng[0], 4), round(ng[1], 4), round(ng[2], 4), round(ug[0], 4), round(ug[1], 4))
                    local_i = v_map.get(key)
                    if local_i is None:
                        local_i = len(obj_pos)
                        v_map[key] = local_i
                        obj_pos.append(vec_to_gltf(verts_world_b[vi]))
                        obj_norm.append(ng)
                        obj_uv.append(ug)
                    obj_indices.append(local_i)

            grp["positions"].extend(obj_pos)
            grp["normals"].extend(obj_norm)
            grp["uvs"].extend(obj_uv)
            grp["indices"].extend(base_v + idx for idx in obj_indices)

        ev.to_mesh_clear()

    # Collect 3 animated curtains
    curtain_names = ("Curtain_BackCorner", "Curtain_MidPier", "Curtain_FrontPier")
    curtains = []
    for cname in curtain_names:
        cobj = bpy.data.objects[cname]
        cme = cobj.data
        cme.calc_loop_triangles()
        mw = cobj.matrix_world
        sk_blocks = cme.shape_keys.key_blocks
        basis_kb = sk_blocks["Basis"]
        inward_kb = sk_blocks["Inward breeze"]
        crest_kb = sk_blocks["Breeze crest"]
        trough_kb = sk_blocks["Breeze trough"]

        base_local_b = [inward_kb.data[i].co.copy() for i in range(len(cme.vertices))]
        crest_local_b = [base_local_b[i] + (crest_kb.data[i].co - basis_kb.data[i].co) for i in range(len(cme.vertices))]
        trough_local_b = [base_local_b[i] + (trough_kb.data[i].co - basis_kb.data[i].co) for i in range(len(cme.vertices))]

        base_co_b = [mw @ p for p in base_local_b]
        crest_co_b = [mw @ p for p in crest_local_b]
        trough_co_b = [mw @ p for p in trough_local_b]

        base_norm_g = compute_shape_key_normals(cme, base_co_b)
        crest_norm_g = compute_shape_key_normals(cme, crest_co_b)
        trough_norm_g = compute_shape_key_normals(cme, trough_co_b)

        base_pos_g = [vec_to_gltf(p) for p in base_co_b]
        crest_dp_g = [(c[0] - b[0], c[1] - b[1], c[2] - b[2]) for b, c in zip(base_pos_g, (vec_to_gltf(p) for p in crest_co_b))]
        trough_dp_g = [(t[0] - b[0], t[1] - b[1], t[2] - b[2]) for b, t in zip(base_pos_g, (vec_to_gltf(p) for p in trough_co_b))]
        crest_dn_g = [(c[0] - b[0], c[1] - b[1], c[2] - b[2]) for b, c in zip(base_norm_g, crest_norm_g)]
        trough_dn_g = [(t[0] - b[0], t[1] - b[1], t[2] - b[2]) for b, t in zip(base_norm_g, trough_norm_g)]

        curtains.append({
            "name": cname,
            "mat_props": extract_material_properties(cobj.material_slots[0].material, is_character=False),
            "base_pos": base_pos_g,
            "base_norm": base_norm_g,
            "indices": [vi for lt in cme.loop_triangles for vi in lt.vertices],
            "crest_dp": crest_dp_g,
            "crest_dn": crest_dn_g,
            "trough_dp": trough_dp_g,
            "trough_dn": trough_dn_g,
        })

    # Sample camera across frames 1..110
    cam_obj = bpy.data.objects["Classroom Motion Camera"]
    transition_frames = list(range(1, 111))
    transition_times = [(f - 1) / fps for f in transition_frames]
    cam_pos_track = []
    cam_rot_track = []
    for f in transition_frames:
        scene.frame_set(f)
        m_cam = mat_to_gltf(cam_obj.matrix_world)
        tc, qc, _ = m_cam.decompose()
        cam_pos_track.extend([float(tc.x), float(tc.y), float(tc.z)])
        cam_rot_track.extend([float(qc.x), float(qc.y), float(qc.z), float(qc.w)])

    # Sample curtain breeze across frames 1..254
    breeze_frames = list(range(1, 255))
    breeze_times = [(f - 1) / fps for f in breeze_frames]
    breeze_tracks = {cname: [] for cname in curtain_names}
    for f in breeze_frames:
        scene.frame_set(f)
        for cname in curtain_names:
            c_sk = bpy.data.objects[cname].data.shape_keys.key_blocks
            breeze_tracks[cname].extend([
                float(c_sk["Breeze crest"].value),
                float(c_sk["Breeze trough"].value),
                0.0,
            ])

    sun_obj = bpy.data.objects["Classroom_Sun_Light"]
    sun_dir_g = vec_to_gltf((sun_obj.matrix_world.col[2].xyz).normalized())

    return {
        "fps": fps,
        "room_groups": room_groups,
        "curtains": curtains,
        "transition_times": transition_times,
        "cam_pos_track": cam_pos_track,
        "cam_rot_track": cam_rot_track,
        "cam_lens": float(cam_obj.data.lens),
        "cam_sensor_w": float(cam_obj.data.sensor_width),
        "cam_sensor_h": float(cam_obj.data.sensor_height),
        "breeze_times": breeze_times,
        "breeze_tracks": breeze_tracks,
        "sun_dir_g": sun_dir_g,
        "sun_color": [float(c) for c in sun_obj.data.color],
        "sun_energy": float(sun_obj.data.energy),
        "exposure": float(scene.view_settings.exposure),
    }


def export_outfit_glb(
    glb_path: Path,
    outfit_name: str,
    arm_obj_name: str,
    mesh_obj_name: str,
    fit_shape_keys: tuple[str, str],
    png_blobs: list[tuple[str, bytes]],
    image_name_to_idx: dict[str, int],
    env_data: dict,
):
    """Build a unified GLB containing Chair + Character + Lollipop + Classroom Environment + Animations."""
    scene = bpy.context.scene
    scene.frame_set(1)
    deps = bpy.context.evaluated_depsgraph_get()

    gltf_materials = []
    mat_key_to_idx = {}

    def get_mat_idx(mprops):
        key = (mprops["name"], mprops["surface"], mprops["img_name"])
        if key in mat_key_to_idx:
            return mat_key_to_idx[key]
        pbr = {
            "baseColorFactor": mprops["base_color"],
            "roughnessFactor": mprops["roughness"],
            "metallicFactor": mprops["metallic"],
        }
        img_name = mprops["img_name"]
        if img_name is not None and img_name in image_name_to_idx:
            pbr["baseColorTexture"] = {"index": image_name_to_idx[img_name]}
        mat_def = {
            "name": mprops["name"],
            "pbrMetallicRoughness": pbr,
            "alphaMode": mprops["alpha_mode"],
            "extras": {
                "surface": mprops["surface"],
                "emission": mprops["emission"],
            },
        }
        idx = len(gltf_materials)
        gltf_materials.append(mat_def)
        mat_key_to_idx[key] = idx
        return idx

    binary = bytearray()
    buffer_views = []
    accessors = []

    def align4():
        pad = (-len(binary)) % 4
        if pad:
            binary.extend(b"\x00" * pad)

    def add_raw_view(data_bytes):
        align4()
        offset = len(binary)
        binary.extend(data_bytes)
        buffer_views.append({"buffer": 0, "byteOffset": offset, "byteLength": len(data_bytes)})
        return len(buffer_views) - 1

    def add_float_accessor(values_flat, num_components, bounds=False):
        count = len(values_flat) // num_components
        arr = np.asarray(values_flat, dtype=np.float32)
        view_idx = add_raw_view(arr.tobytes())
        acc = {
            "bufferView": view_idx,
            "componentType": 5126,
            "count": count,
            "type": {1: "SCALAR", 2: "VEC2", 3: "VEC3", 4: "VEC4", 16: "MAT4"}[num_components],
        }
        if bounds and count > 0:
            reshaped = arr.reshape((count, num_components))
            acc["min"] = [float(x) for x in reshaped.min(axis=0)]
            acc["max"] = [float(x) for x in reshaped.max(axis=0)]
        accessors.append(acc)
        return len(accessors) - 1

    def add_uint32_accessor(values_flat):
        arr = np.asarray(values_flat, dtype=np.uint32)
        view_idx = add_raw_view(arr.tobytes())
        accessors.append({
            "bufferView": view_idx,
            "componentType": 5125,
            "count": len(values_flat),
            "type": "SCALAR",
        })
        return len(accessors) - 1

    def add_uint16_vec4_accessor(values_flat):
        arr = np.asarray(values_flat, dtype=np.uint16)
        view_idx = add_raw_view(arr.tobytes())
        accessors.append({
            "bufferView": view_idx,
            "componentType": 5123,
            "count": len(values_flat) // 4,
            "type": "VEC4",
        })
        return len(accessors) - 1

    gltf_images = []
    gltf_textures = []
    for filename, png_bytes in png_blobs:
        v_idx = add_raw_view(png_bytes)
        img_idx = len(gltf_images)
        gltf_images.append({"name": filename, "bufferView": v_idx, "mimeType": "image/png"})
        gltf_textures.append({"source": img_idx})

    gltf_meshes = []
    gltf_nodes = []
    scene_root_nodes = []

    # 1. Export Chair objects (parent == "Chair side-sit orientation")
    # Keep "Plywood backrest" as its own node so ActorRig::backrest can tuck Maid's ribbon.
    chair_objs = [
        o for o in sorted(scene.objects, key=lambda x: x.name)
        if o.type == "MESH" and not o.hide_render and o.parent and o.parent.name == "Chair side-sit orientation"
    ]
    chair_groups = {}
    backrest_data = None

    for obj in chair_objs:
        ev = obj.evaluated_get(deps)
        me = ev.to_mesh()
        me.calc_loop_triangles()
        mw = ev.matrix_world
        normal_mat = mw.to_3x3().inverted().transposed()
        verts_world_b = [mw @ v.co for v in me.vertices]

        bl_mat = obj.material_slots[0].material if obj.material_slots else None
        mprops = extract_material_properties(bl_mat, is_character=False)
        obj_pos, obj_norm, obj_uv, obj_indices = [], [], [], []
        v_map = {}

        for lt in me.loop_triangles:
            for li in lt.loops:
                vi = me.loops[li].vertex_index
                cn = me.corner_normals[li].vector
                wn = (normal_mat @ cn).normalized()
                ng = vec_to_gltf(wn)
                key = (vi, round(ng[0], 4), round(ng[1], 4), round(ng[2], 4))
                local_i = v_map.get(key)
                if local_i is None:
                    local_i = len(obj_pos)
                    v_map[key] = local_i
                    obj_pos.append(vec_to_gltf(verts_world_b[vi]))
                    obj_norm.append(ng)
                    obj_uv.append((0.0, 0.0))
                obj_indices.append(local_i)
        ev.to_mesh_clear()

        if obj.name == "Plywood backrest":
            backrest_data = (mprops, obj_pos, obj_norm, obj_uv, obj_indices)
        else:
            grp = chair_groups.setdefault(
                mprops["name"],
                {"mat_props": mprops, "positions": [], "normals": [], "uvs": [], "indices": []},
            )
            base_v = len(grp["positions"])
            grp["positions"].extend(obj_pos)
            grp["normals"].extend(obj_norm)
            grp["uvs"].extend(obj_uv)
            grp["indices"].extend(base_v + idx for idx in obj_indices)

    if backrest_data is not None:
        mprops, b_pos, b_norm, b_uv, b_idx = backrest_data
        b_mesh_idx = len(gltf_meshes)
        gltf_meshes.append({
            "name": "Plywood backrest",
            "primitives": [{
                "attributes": {
                    "POSITION": add_float_accessor([c for p in b_pos for c in p], 3, bounds=True),
                    "NORMAL": add_float_accessor([c for n in b_norm for c in n], 3),
                    "TEXCOORD_0": add_float_accessor([c for u in b_uv for c in u], 2),
                },
                "indices": add_uint32_accessor(b_idx),
                "material": get_mat_idx(mprops),
                "mode": 4,
            }],
        })
        b_node_idx = len(gltf_nodes)
        gltf_nodes.append({"name": "Plywood backrest", "mesh": b_mesh_idx})
        scene_root_nodes.append(b_node_idx)

    chair_prims = []
    for _, grp in sorted(chair_groups.items()):
        chair_prims.append({
            "attributes": {
                "POSITION": add_float_accessor([c for p in grp["positions"] for c in p], 3, bounds=True),
                "NORMAL": add_float_accessor([c for n in grp["normals"] for c in n], 3),
                "TEXCOORD_0": add_float_accessor([c for u in grp["uvs"] for c in u], 2),
            },
            "indices": add_uint32_accessor(grp["indices"]),
            "material": get_mat_idx(grp["mat_props"]),
            "mode": 4,
        })
    if chair_prims:
        chair_mesh_idx = len(gltf_meshes)
        gltf_meshes.append({"name": "Chair_Static", "primitives": chair_prims})
        chair_node_idx = len(gltf_nodes)
        gltf_nodes.append({"name": "Chair_Static", "mesh": chair_mesh_idx})
        scene_root_nodes.append(chair_node_idx)

    # 2. Export Classroom_Static (classroomOnly in C++)
    room_prims = []
    for _, grp in sorted(env_data["room_groups"].items()):
        room_prims.append({
            "attributes": {
                "POSITION": add_float_accessor([c for p in grp["positions"] for c in p], 3, bounds=True),
                "NORMAL": add_float_accessor([c for n in grp["normals"] for c in n], 3),
                "TEXCOORD_0": add_float_accessor([c for u in grp["uvs"] for c in u], 2),
            },
            "indices": add_uint32_accessor(grp["indices"]),
            "material": get_mat_idx(grp["mat_props"]),
            "mode": 4,
        })
    room_mesh_idx = len(gltf_meshes)
    gltf_meshes.append({"name": "Classroom_Static_Mesh", "primitives": room_prims})
    room_node_idx = len(gltf_nodes)
    gltf_nodes.append({"name": "Classroom_Static", "mesh": room_mesh_idx})
    scene_root_nodes.append(room_node_idx)

    # 3. Export the 3 Animated Curtains (classroomOnly in C++)
    curtain_weight_nodes = {}
    for cdata in env_data["curtains"]:
        cname = cdata["name"]
        c_prim = {
            "attributes": {
                "POSITION": add_float_accessor([x for p in cdata["base_pos"] for x in p], 3, bounds=True),
                "NORMAL": add_float_accessor([x for n in cdata["base_norm"] for x in n], 3),
            },
            "indices": add_uint32_accessor(cdata["indices"]),
            "material": get_mat_idx(cdata["mat_props"]),
            "mode": 4,
            "targets": [
                {
                    "POSITION": add_float_accessor([x for p in cdata["crest_dp"] for x in p], 3, bounds=True),
                    "NORMAL": add_float_accessor([x for n in cdata["crest_dn"] for x in n], 3),
                },
                {
                    "POSITION": add_float_accessor([x for p in cdata["trough_dp"] for x in p], 3, bounds=True),
                    "NORMAL": add_float_accessor([x for n in cdata["trough_dn"] for x in n], 3),
                },
            ],
        }
        c_mesh_idx = len(gltf_meshes)
        gltf_meshes.append({
            "name": cname,
            "primitives": [c_prim],
            "extras": {"targetNames": ["Breeze crest", "Breeze trough"]},
        })
        c_node_idx = len(gltf_nodes)
        gltf_nodes.append({"name": cname, "mesh": c_mesh_idx})
        scene_root_nodes.append(c_node_idx)

        w_node_idx = len(gltf_nodes)
        gltf_nodes.append({"name": f"{cname}_Weights", "translation": [0.0, 0.0, 0.0]})
        scene_root_nodes.append(w_node_idx)
        curtain_weight_nodes[cname] = w_node_idx

    # 4. Export Character Armature, Skin, Lollipop, and Mesh
    arm_obj = bpy.data.objects[arm_obj_name]
    ellen_obj = bpy.data.objects[mesh_obj_name]
    ellen_me = ellen_obj.data
    scene.frame_set(1)
    deps = bpy.context.evaluated_depsgraph_get()
    eval_arm_1 = arm_obj.evaluated_get(deps)

    arm_root_node = len(gltf_nodes)
    m_arm_1 = mat_to_gltf(eval_arm_1.matrix_world)
    t_arm, q_arm, s_arm = m_arm_1.decompose()
    gltf_nodes.append({
        "name": "艾莲_arm",
        "translation": [float(t_arm.x), float(t_arm.y), float(t_arm.z)],
        "rotation": [float(q_arm.x), float(q_arm.y), float(q_arm.z), float(q_arm.w)],
        "scale": [float(s_arm.x), float(s_arm.y), float(s_arm.z)],
        "children": [],
    })
    scene_root_nodes.append(arm_root_node)

    bones_ordered = []
    visited_bones = set()

    def visit_bone(b):
        if b.name in visited_bones:
            return
        if b.parent is not None:
            visit_bone(b.parent)
        visited_bones.add(b.name)
        bones_ordered.append(b)

    for b in arm_obj.data.bones:
        visit_bone(b)

    bone_name_to_node = {}
    bone_name_to_joint = {}
    skin_joints = []
    ibm_flat = []

    for b in bones_ordered:
        pb = eval_arm_1.pose.bones[b.name]
        if b.parent is None:
            local_m = mat_to_gltf(pb.matrix)
            parent_node = arm_root_node
        else:
            parent_pb = eval_arm_1.pose.bones[b.parent.name]
            local_m = mat_to_gltf(parent_pb.matrix.inverted() @ pb.matrix)
            parent_node = bone_name_to_node[b.parent.name]
        t_b, q_b, s_b = local_m.decompose()
        node_idx = len(gltf_nodes)
        gltf_nodes.append({
            "name": b.name,
            "translation": [float(t_b.x), float(t_b.y), float(t_b.z)],
            "rotation": [float(q_b.x), float(q_b.y), float(q_b.z), float(q_b.w)],
            "scale": [float(s_b.x), float(s_b.y), float(s_b.z)],
        })
        gltf_nodes[parent_node].setdefault("children", []).append(node_idx)
        bone_name_to_node[b.name] = node_idx

        joint_idx = len(skin_joints)
        skin_joints.append(node_idx)
        bone_name_to_joint[b.name] = joint_idx
        ibm = mat_to_gltf(b.matrix_local.inverted())
        ibm_flat.extend(mat_to_col_major_list(ibm))

    gltf_skins = [{
        "name": "艾莲_skin",
        "joints": skin_joints,
        "inverseBindMatrices": add_float_accessor(ibm_flat, 16),
    }]

    # Lollipop on 手首.L
    hand_node_idx = bone_name_to_node["手首.L"]
    w_hand_1 = eval_arm_1.matrix_world @ eval_arm_1.pose.bones["手首.L"].matrix
    w_hand_1_inv = w_hand_1.inverted()

    for lolli_name in ("White lollipop stick", "Cherry lollipop"):
        lobj = bpy.data.objects.get(lolli_name)
        if lobj is None:
            continue
        lev = lobj.evaluated_get(deps)
        lme = lev.to_mesh()
        lme.calc_loop_triangles()
        rel_m = w_hand_1_inv @ lev.matrix_world
        rel_n = rel_m.to_3x3().inverted().transposed()
        l_pos, l_norm, l_indices = [], [], []
        for lt in lme.loop_triangles:
            for li in lt.loops:
                vi = lme.loops[li].vertex_index
                p_b = rel_m @ lme.vertices[vi].co
                n_b = (rel_n @ lme.corner_normals[li].vector).normalized()
                l_indices.append(len(l_pos))
                l_pos.append(vec_to_gltf(p_b))
                l_norm.append(vec_to_gltf(n_b))
        l_mprops = extract_material_properties(lobj.material_slots[0].material, is_character=True)
        l_mesh_idx = len(gltf_meshes)
        gltf_meshes.append({
            "name": lolli_name,
            "primitives": [{
                "attributes": {
                    "POSITION": add_float_accessor([x for p in l_pos for x in p], 3, bounds=True),
                    "NORMAL": add_float_accessor([x for n in l_norm for x in n], 3),
                },
                "indices": add_uint32_accessor(l_indices),
                "material": get_mat_idx(l_mprops),
                "mode": 4,
            }],
        })
        l_node_idx = len(gltf_nodes)
        gltf_nodes.append({"name": lolli_name, "mesh": l_mesh_idx})
        gltf_nodes[hand_node_idx].setdefault("children", []).append(l_node_idx)
        lev.to_mesh_clear()

    # Character mesh (supports shared vertex stream across non-ribbon primitives + dedicated stream for Studio 带)
    ellen_me.calc_loop_triangles()
    sk_blocks = ellen_me.shape_keys.key_blocks
    basis_kb = sk_blocks[0]
    raw_base_co_b = [basis_kb.data[i].co.copy() for i in range(len(ellen_me.vertices))]
    raw_base_pos_g = [vec_to_gltf(co) for co in raw_base_co_b]
    raw_base_norm_g = compute_shape_key_normals(ellen_me, raw_base_co_b)

    vg_to_joint = {
        vg.index: bone_name_to_joint[vg.name]
        for vg in ellen_obj.vertex_groups
        if vg.name in bone_name_to_joint
    }
    raw_joints = []
    raw_weights = []
    for v in ellen_me.vertices:
        ws = [(vg_to_joint[g.group], float(g.weight)) for g in v.groups if g.group in vg_to_joint and g.weight > 1e-6]
        ws.sort(key=lambda x: x[1], reverse=True)
        ws4 = ws[:4]
        s4 = sum(w for _, w in ws4) or 1.0
        raw_joints.append([j for j, _ in ws4] + [0] * (4 - len(ws4)))
        raw_weights.append([w / s4 for _, w in ws4] + [0.0] * (4 - len(ws4)))

    target_names = ["まばたき", "あ", "い", "う", "え", "お", fit_shape_keys[0], fit_shape_keys[1]]
    raw_morph_dp = []
    raw_morph_dn = []
    for tname in target_names:
        kb = sk_blocks.get(tname)
        if kb is None:
            raise RuntimeError(f"Missing shape key {tname} on {mesh_obj_name}")
        rel_kb = kb.relative_key
        deltas_b = [kb.data[i].co - rel_kb.data[i].co for i in range(len(ellen_me.vertices))]
        raw_morph_dp.append([vec_to_gltf(d) for d in deltas_b])
        if tname in fit_shape_keys:
            deformed_co_b = [raw_base_co_b[i] + deltas_b[i] for i in range(len(ellen_me.vertices))]
            def_norm_g = compute_shape_key_normals(ellen_me, deformed_co_b)
            raw_morph_dn.append([(d[0] - b[0], d[1] - b[1], d[2] - b[2]) for b, d in zip(raw_base_norm_g, def_norm_g)])
        else:
            raw_morph_dn.append(None)

    uv_layer = ellen_me.uv_layers["UVMap"].data

    def build_stream_accessors(orig_indices, stream_uvs):
        pos_acc = add_float_accessor([c for vi in orig_indices for c in raw_base_pos_g[vi]], 3, bounds=True)
        norm_acc = add_float_accessor([c for vi in orig_indices for c in raw_base_norm_g[vi]], 3)
        uv_acc = add_float_accessor([c for u in stream_uvs for c in u], 2)
        j_acc = add_uint16_vec4_accessor([c for vi in orig_indices for c in raw_joints[vi]])
        w_acc = add_float_accessor([c for vi in orig_indices for c in raw_weights[vi]], 4)
        targets = []
        for t_i in range(len(target_names)):
            dp_list = raw_morph_dp[t_i]
            dn_list = raw_morph_dn[t_i]
            t_dict = {
                "POSITION": add_float_accessor([c for vi in orig_indices for c in dp_list[vi]], 3, bounds=True),
            }
            if dn_list is not None:
                t_dict["NORMAL"] = add_float_accessor([c for vi in orig_indices for c in dn_list[vi]], 3)
            targets.append(t_dict)
        return {
            "POSITION": pos_acc,
            "NORMAL": norm_acc,
            "TEXCOORD_0": uv_acc,
            "JOINTS_0": j_acc,
            "WEIGHTS_0": w_acc,
        }, targets

    shared_orig = []
    shared_uvs = []
    shared_v_map = {}
    shared_slot_prims = []
    ribbon_slot_prims = []

    for slot_idx, ms in enumerate(ellen_obj.material_slots):
        if ms.material is None:
            continue
        # Skip duplicate hair highlight overlay slot on MaidSeatedMesh
        if ms.material.name == "Studio 髮+":
            continue
        tris = [lt for lt in ellen_me.loop_triangles if lt.material_index == slot_idx]
        if not tris:
            continue
        mprops = extract_material_properties(ms.material, is_character=True)
        mat_idx = get_mat_idx(mprops)

        if ms.material.name == "Studio 带":
            rib_orig, rib_uvs, rib_indices = [], [], []
            rib_map = {}
            for lt in tris:
                for li in lt.loops:
                    vi = ellen_me.loops[li].vertex_index
                    uv = uv_layer[li].uv
                    ug = (float(uv[0]), float(1.0 - uv[1]))
                    key = (vi, round(ug[0], 5), round(ug[1], 5))
                    idx = rib_map.get(key)
                    if idx is None:
                        idx = len(rib_orig)
                        rib_map[key] = idx
                        rib_orig.append(vi)
                        rib_uvs.append(ug)
                    rib_indices.append(idx)
            rib_attrs, rib_targets = build_stream_accessors(rib_orig, rib_uvs)
            ribbon_slot_prims.append({
                "attributes": rib_attrs,
                "indices": add_uint32_accessor(rib_indices),
                "material": mat_idx,
                "mode": 4,
                "targets": rib_targets,
            })
        else:
            slot_indices = []
            for lt in tris:
                for li in lt.loops:
                    vi = ellen_me.loops[li].vertex_index
                    uv = uv_layer[li].uv
                    ug = (float(uv[0]), float(1.0 - uv[1]))
                    key = (vi, round(ug[0], 5), round(ug[1], 5))
                    idx = shared_v_map.get(key)
                    if idx is None:
                        idx = len(shared_orig)
                        shared_v_map[key] = idx
                        shared_orig.append(vi)
                        shared_uvs.append(ug)
                    slot_indices.append(idx)
            shared_slot_prims.append((mat_idx, slot_indices))

    shared_attrs, shared_targets = build_stream_accessors(shared_orig, shared_uvs)
    ellen_prims = []
    for mat_idx, slot_indices in shared_slot_prims:
        ellen_prims.append({
            "attributes": shared_attrs,
            "indices": add_uint32_accessor(slot_indices),
            "material": mat_idx,
            "mode": 4,
            "targets": shared_targets,
        })
    ellen_prims.extend(ribbon_slot_prims)

    ellen_mesh_idx = len(gltf_meshes)
    gltf_meshes.append({
        "name": "艾莲_mesh",
        "primitives": ellen_prims,
        "extras": {"targetNames": target_names},
    })
    ellen_node_idx = len(gltf_nodes)
    gltf_nodes.append({"name": "艾莲_mesh", "mesh": ellen_mesh_idx, "skin": 0})
    scene_root_nodes.append(ellen_node_idx)

    ellen_weight_node_idx = len(gltf_nodes)
    gltf_nodes.append({"name": "Ellen_Morph_Weights", "translation": [0.0, 0.0, 0.0]})
    scene_root_nodes.append(ellen_weight_node_idx)

    cam_node_idx = len(gltf_nodes)
    gltf_nodes.append({
        "name": "Classroom Motion Camera",
        "translation": env_data["cam_pos_track"][:3],
        "rotation": env_data["cam_rot_track"][:4],
    })
    scene_root_nodes.append(cam_node_idx)

    # 5. Sample frames 1..110 for "classroom_transition"
    # Build bone children map so Phase-1 hand-to-knee IK and skirt physics propagate cleanly through descendants.
    bone_children = {b.name: [] for b in bones_ordered}
    for b in bones_ordered:
        if b.parent is not None and b.parent.name in bone_children:
            bone_children[b.parent.name].append(b.name)

    def _sstep(a, b, x):
        t = max(0.0, min(1.0, (x - a) / (b - a)))
        return t * t * (3.0 - 2.0 * t)

    def _rotate_subtree(mats, root_name, pivot, quat):
        rot_m = quat.to_matrix().to_4x4()
        xform = Matrix.Translation(pivot) @ rot_m @ Matrix.Translation(-pivot)
        stack = [root_name]
        while stack:
            cur = stack.pop()
            mats[cur] = xform @ mats[cur]
            stack.extend(bone_children.get(cur, ()))

    # 5a. Bake skirt physics across frames 1..110 using the official PMX MMD Rigid Bodies & 6-DOF Spring Joints
    # via mmd_tools + MMD-Physics (MiaoBox), colliding against Ellen's official leg/hip rigid bodies and the wooden chair.
    # Falls back to Blender Cloth proxy bake if mmd_tools or the source PMX is unavailable (e.g., --factory-startup).
    import bmesh as _bmesh

    is_maid_outfit = (outfit_name == "Maid")
    skirt_root_prefix = "Q_0_" if is_maid_outfit else "裙_0_"
    skirt_chain_prefix = "Q_" if is_maid_outfit else "裙_"
    active_skirt_rows = 10 if is_maid_outfit else 6
    pmx_source_path = DEFAULT_MAID_PMX if is_maid_outfit else DEFAULT_SCHOOL_PMX

    skirt_chains = []
    skirt_full_chains = []
    if "下半身" in arm_obj.data.bones:
        s_roots = sorted(
            [c.name for c in arm_obj.data.bones["下半身"].children if c.name.startswith(skirt_root_prefix)],
            key=lambda n: int(n.split("_")[-1]),
        )
        for rname in s_roots:
            ch = []
            cur_b = arm_obj.data.bones[rname]
            while True:
                ch.append(cur_b.name)
                nxt = [c for c in cur_b.children if c.name.startswith(skirt_chain_prefix)]
                if not nxt:
                    break
                cur_b = nxt[0]
            skirt_full_chains.append(ch)
            skirt_chains.append(ch[:active_skirt_rows])

    mmd_physics_bake = None
    has_mmd_tools = hasattr(bpy.ops, "mmd_tools") and hasattr(bpy.ops.mmd_tools, "import_model")
    if skirt_full_chains and has_mmd_tools and pmx_source_path is not None and pmx_source_path.is_file():
        print(f"Baking official MMD Rigid Body + 6-DOF Spring Joint skirt physics for {outfit_name} from {pmx_source_path.name}...")
        skirt_bone_set = {bn for ch in skirt_full_chains for bn in ch}
        non_skirt_bones = [b.name for b in bones_ordered if b.name not in skirt_bone_set]

        # Snapshot exact evaluated armature world & bone local poses across frames 1..110
        src_mw_track = {}
        src_basis_track = {}
        deps_snap = bpy.context.evaluated_depsgraph_get()
        for f_s in range(1, 111):
            scene.frame_set(f_s)
            deps_snap.update()
            ev_s = arm_obj.evaluated_get(deps_snap)
            src_mw_track[f_s] = ev_s.matrix_world.copy()
            f_basis = {}
            for bn in non_skirt_bones:
                b_data = arm_obj.data.bones[bn]
                pb_m = ev_s.pose.bones[bn].matrix
                if b_data.parent is None:
                    f_basis[bn] = b_data.matrix_local.inverted() @ pb_m
                else:
                    p_rest_rel = b_data.parent.matrix_local.inverted() @ b_data.matrix_local
                    p_pose_rel = ev_s.pose.bones[b_data.parent.name].matrix.inverted() @ pb_m
                    f_basis[bn] = p_rest_rel.inverted() @ p_pose_rel
            src_basis_track[f_s] = f_basis

        # If MMD deform-shadow leg bones (足D/ひざD/足首D) are frozen while FK leg bones (足/ひざ/足首) animate,
        # mirror the FK local rotation onto the *D bones so official thigh/shin rigid bodies move with Ellen's legs!
        leg_d_to_fk = {
            "足D.L": "足.L", "足D.R": "足.R",
            "ひざD.L": "ひざ.L", "ひざD.R": "ひざ.R",
            "足首D.L": "足首.L", "足首D.R": "足首.R",
        }
        frozen_d_bones = {}
        for d_bn, fk_bn in leg_d_to_fk.items():
            if d_bn in src_basis_track[55] and fk_bn in src_basis_track[55]:
                _, qd, _ = src_basis_track[55][d_bn].decompose()
                _, qr, _ = src_basis_track[55][fk_bn].decompose()
                if qd.angle < 0.05 and qr.angle > 0.20:
                    frozen_d_bones[d_bn] = fk_bn
        if frozen_d_bones:
            print(f"  Syncing frozen MMD leg collider bones for {outfit_name}: {frozen_d_bones}")
            for f_s in range(1, 111):
                for d_bn, fk_bn in frozen_d_bones.items():
                    # Align FK bone's world rotation difference into the *D bone's local basis space
                    b_d = arm_obj.data.bones[d_bn]
                    b_fk = arm_obj.data.bones[fk_bn]
                    r_d = b_d.matrix_local.to_3x3()
                    r_fk = b_fk.matrix_local.to_3x3()
                    _, q_fk, _ = src_basis_track[f_s][fk_bn].decompose()
                    r_world_delta = r_fk @ q_fk.to_matrix() @ r_fk.transposed()
                    r_d_local = r_d.transposed() @ r_world_delta @ r_d
                    src_basis_track[f_s][d_bn] = r_d_local.to_4x4()

        # Import official PMX armature + rigid bodies + 6-DOF spring joints
        before_objs = set(bpy.data.objects.keys())
        bpy.ops.mmd_tools.import_model(
            filepath=str(pmx_source_path),
            types={'ARMATURE', 'PHYSICS'},
            scale=0.08,
        )
        new_obj_names = set(bpy.data.objects.keys()) - before_objs
        new_objs = [bpy.data.objects[n] for n in new_obj_names]
        pmx_root = [o for o in new_objs if getattr(o, "mmd_type", "") == "ROOT"][0]
        pmx_arm = [o for o in new_objs if o.type == "ARMATURE"][0]

        # Clear existing constraints on pmx_arm before keyframing exact evaluated body poses
        for pb in pmx_arm.pose.bones:
            for c in list(pb.constraints):
                pb.constraints.remove(c)

        saved_start, saved_end = scene.frame_start, scene.frame_end
        preroll = 20
        scene.frame_start = 1
        scene.frame_end = 110 + preroll

        for f_sim in range(1, 111 + preroll):
            f_src = max(1, f_sim - preroll)
            t_r, q_r, s_r = src_mw_track[f_src].decompose()
            pmx_root.location = t_r
            pmx_root.rotation_mode = 'QUATERNION'
            pmx_root.rotation_quaternion = q_r
            pmx_root.scale = s_r
            pmx_root.keyframe_insert("location", frame=f_sim)
            pmx_root.keyframe_insert("rotation_quaternion", frame=f_sim)
            pmx_root.keyframe_insert("scale", frame=f_sim)
            for bn in non_skirt_bones:
                if bn in pmx_arm.pose.bones:
                    pb = pmx_arm.pose.bones[bn]
                    pb.rotation_mode = 'QUATERNION'
                    tb, qb, sb = src_basis_track[f_src][bn].decompose()
                    pb.location = tb
                    pb.rotation_quaternion = qb
                    pb.scale = sb
                    pb.keyframe_insert("location", frame=f_sim)
                    pb.keyframe_insert("rotation_quaternion", frame=f_sim)
                    pb.keyframe_insert("scale", frame=f_sim)

        # Give School's thigh colliders a radial safety margin (+40%) so pleated skirt ridges glide cleanly
        # over the upper thighs during early sit-down (t=1.0..1.8) without any thigh poke-through.
        if not is_maid_outfit:
            thigh_rb_bones = {"足D.L", "足D.R", "足.L", "足.R"}
            inflated_rbs = 0
            for o in new_objs:
                if getattr(o, "mmd_type", "") == "RIGID_BODY":
                    mr = o.mmd_rigid
                    if mr.type == '0' and mr.bone in thigh_rb_bones:
                        sz = list(mr.size)
                        if mr.shape == 'BOX':
                            sz[0] *= 1.40
                            sz[2] *= 1.40
                        else:
                            sz[0] *= 1.40
                        mr.size = sz
                        inflated_rbs += 1
            if inflated_rbs:
                print(f"  Inflated {inflated_rbs} thigh rigid-body colliders (+40% radius) for {outfit_name}")

        scene.frame_set(1)
        bpy.context.view_layer.update()

        bpy.ops.object.select_all(action='DESELECT')
        pmx_root.select_set(True)
        bpy.context.view_layer.objects.active = pmx_root
        bpy.ops.mmd_tools.build_rig(non_collision_distance_scale=1.5)

        # Apply MiaoBox MMD-Physics stabilization (locks linear joint drift, keeps rotational springs, zero bounce)
        if hasattr(bpy.ops, "mmdphysics") and hasattr(bpy.ops.mmdphysics, "apply"):
            scene.mmdphysics_settings.lock_linear = True
            scene.mmdphysics_settings.disable_spring = True
            scene.mmdphysics_settings.zero_bounce = True
            scene.mmdphysics_settings.uniform_mass = True
            scene.mmdphysics_settings.mass = 1.0
            bpy.ops.mmdphysics.apply()

        # Keep dynamic skirt rigid bodies well-damped so fast leg-crossing never kicks an outer panel upward
        for o in new_objs:
            if getattr(o, "mmd_type", "") == "RIGID_BODY" and o.rigid_body is not None:
                if o.mmd_rigid.type != '0' and o.mmd_rigid.bone in skirt_bone_set:
                    o.rigid_body.angular_damping = max(o.rigid_body.angular_damping, 0.78)
                    o.rigid_body.linear_damping = max(o.rigid_body.linear_damping, 0.65)

        # Add passive rigid body colliders for the wooden chair seat & backrest
        chair_rb_objs = []
        for cname in ("Plywood seat", "Plywood backrest"):
            cobj = bpy.data.objects.get(cname)
            if cobj is not None and cobj.rigid_body is None:
                bpy.ops.object.select_all(action='DESELECT')
                cobj.select_set(True)
                bpy.context.view_layer.objects.active = cobj
                bpy.ops.rigidbody.object_add(type='PASSIVE')
                cobj.rigid_body.collision_shape = 'CONVEX_HULL'
                cobj.rigid_body.restitution = 0.0
                cobj.rigid_body.friction = 0.5
                cobj.rigid_body.collision_collections = [True] * 20
                chair_rb_objs.append(cobj)

        rbw = scene.rigidbody_world
        rbw.enabled = True
        rbw.substeps_per_frame = 10
        rbw.solver_iterations = 20
        rbw.point_cache.frame_start = 1
        rbw.point_cache.frame_end = 110 + preroll

        # Step Bullet simulation and record solved skirt bone local transforms for frames 1..110
        baked_skirt_locals = {}
        deps_rb = bpy.context.evaluated_depsgraph_get()
        for f_sim in range(1, 111 + preroll):
            scene.frame_set(f_sim)
            if f_sim > preroll:
                f_src = f_sim - preroll
                deps_rb.update()
                ev_p = pmx_arm.evaluated_get(deps_rb)
                pelv_m = ev_p.pose.bones["下半身"].matrix
                frame_locals = {}
                for full_ch in skirt_full_chains:
                    parent_m = pelv_m
                    for bname in full_ch:
                        if bname in ev_p.pose.bones:
                            bm_cur = ev_p.pose.bones[bname].matrix
                            frame_locals[bname] = (parent_m.inverted() @ bm_cur).copy()
                            parent_m = bm_cur
                baked_skirt_locals[f_src] = frame_locals

        # Disable Bullet world, cleanly tear down MMD physics rig (so Blender exit doesn't hit dangling
        # Bullet constraints in BKE_main_free), and restore the original timeline.
        rbw.enabled = False
        bpy.ops.object.select_all(action='DESELECT')
        pmx_root.select_set(True)
        bpy.context.view_layer.objects.active = pmx_root
        if hasattr(bpy.ops.mmd_tools, "clean_rig"):
            bpy.ops.mmd_tools.clean_rig()
        scene.frame_start = saved_start
        scene.frame_end = saved_end
        scene.frame_set(1)
        bpy.context.view_layer.update()

        mmd_physics_bake = {
            "full_chains": skirt_full_chains,
            "n_segs": active_skirt_rows,
            "locals": baked_skirt_locals,
        }

    cloth_bake = None
    if skirt_chains and mmd_physics_bake is None:
        n_chains = len(skirt_chains)
        n_segs = len(skirt_chains[0])
        n_rows = n_segs + 1

        # Record rest local bone matrices and segment lengths at frame 1 before cloth bake
        scene.frame_set(1)
        deps_s1 = bpy.context.evaluated_depsgraph_get()
        ev_s1 = arm_obj.evaluated_get(deps_s1)
        mw1 = ev_s1.matrix_world.copy()
        pelv1_w = mw1 @ ev_s1.pose.bones["下半身"].matrix
        rest_local_mats = {}
        rest_lens = []
        for ch in skirt_full_chains:
            lens = []
            parent_w = pelv1_w
            for bname in ch:
                pb = ev_s1.pose.bones[bname]
                bw = mw1 @ pb.matrix
                rest_local_mats[bname] = parent_w.inverted() @ bw
                lens.append(((mw1 @ pb.tail) - (mw1 @ pb.head)).length)
                parent_w = bw
            rest_lens.append(lens)

        # Build 1-to-1 proxy cloth cylinder in armature REST space (head_local / tail_local -> zero double-transform)
        bm = _bmesh.new()
        grid = []
        for k in range(n_rows):
            row = []
            for c in range(n_chains):
                if k < n_segs:
                    pt = arm_obj.data.bones[skirt_chains[c][k]].head_local.copy()
                else:
                    pt = arm_obj.data.bones[skirt_chains[c][-1]].tail_local.copy()
                row.append(bm.verts.new(pt))
            grid.append(row)
        for k in range(n_segs):
            for c in range(n_chains):
                cn = (c + 1) % n_chains
                bm.faces.new((grid[k][c], grid[k][cn], grid[k + 1][cn], grid[k + 1][c]))
        _bmesh.ops.recalc_face_normals(bm, faces=bm.faces)

        proxy_me = bpy.data.meshes.new("_TmpProxySkirtMesh")
        bm.to_mesh(proxy_me)
        bm.free()
        proxy_obj = bpy.data.objects.new("_TmpProxySkirt", proxy_me)
        bpy.context.collection.objects.link(proxy_obj)
        proxy_obj.parent = arm_obj
        proxy_obj.matrix_parent_inverse = Matrix.Identity(4)
        proxy_obj.matrix_basis = Matrix.Identity(4)

        vg_pelv = proxy_obj.vertex_groups.new(name="下半身")
        vg_pin = proxy_obj.vertex_groups.new(name="_ClothPin")
        for k in range(n_rows):
            for c in range(n_chains):
                vi = k * n_chains + c
                vg_pelv.add([vi], 1.0, 'REPLACE')
                if k == 0:
                    vg_pin.add([vi], 1.0, 'REPLACE')
                elif k == 1:
                    vg_pin.add([vi], 0.30 if is_maid_outfit else 0.20, 'REPLACE')
        am = proxy_obj.modifiers.new(name="Arm", type='ARMATURE')
        am.object = arm_obj

        # Build clean leg + lower-hip collider mesh strictly below waistband so waist never pinches cloth
        waist_z = min(arm_obj.data.bones[skirt_chains[c][0]].head_local.z for c in range(n_chains)) - 0.035
        col_obj = ellen_obj.copy()
        col_obj.data = ellen_obj.data.copy()
        col_obj.name = "_TmpBodyCollider"
        col_obj.animation_data_clear()
        bpy.context.collection.objects.link(col_obj)
        if col_obj.data.shape_keys:
            col_obj.shape_key_clear()

        leg_vgs = {
            vg.index for vg in col_obj.vertex_groups
            if any(k in vg.name for k in ("足.L", "足.R", "足D.", "ひざ", "足首", "下半身", "尻"))
        }
        skirt_vg_ids = {
            vg.index for vg in col_obj.vertex_groups
            if vg.name.startswith(skirt_chain_prefix) or vg.name.startswith("D_")
        }
        body_keep = set()
        for v in col_obj.data.vertices:
            if v.co.z > waist_z:
                continue
            if any(g.group in skirt_vg_ids and g.weight > 0.05 for g in v.groups):
                continue
            if any(g.group in leg_vgs and g.weight > 0.10 for g in v.groups):
                body_keep.add(v.index)
        bm = _bmesh.new()
        bm.from_mesh(col_obj.data)
        bm.verts.ensure_lookup_table()
        del_f = [face for face in bm.faces if not all(v.index in body_keep for v in face.verts)]
        _bmesh.ops.delete(bm, geom=del_f, context='FACES')
        iso = [v for v in bm.verts if not v.link_faces]
        if iso:
            _bmesh.ops.delete(bm, geom=iso, context='VERTS')
        bm.to_mesh(col_obj.data)
        bm.free()

        added_chair_mods = []
        col_targets = [(col_obj, 0.008)]
        for chair_name in ("Plywood seat", "Plywood backrest"):
            cobj = bpy.data.objects.get(chair_name)
            if cobj is not None:
                col_targets.append((cobj, 0.006))
        for cobj, thick in col_targets:
            cm = cobj.modifiers.new(name="_TmpClothCol", type='COLLISION')
            cobj.collision.thickness_outer = thick
            cobj.collision.thickness_inner = 0.02
            cobj.collision.damping = 0.6
            cobj.collision.cloth_friction = 10.0
            if cobj != col_obj:
                added_chair_mods.append((cobj, cm))

        cl = proxy_obj.modifiers.new(name="SkirtCloth", type='CLOTH')
        cl.settings.quality = 10
        cl.settings.mass = 0.35 if is_maid_outfit else 0.30
        cl.settings.tension_stiffness = 35.0 if is_maid_outfit else 30.0
        cl.settings.compression_stiffness = 35.0 if is_maid_outfit else 30.0
        cl.settings.shear_stiffness = 20.0 if is_maid_outfit else 18.0
        cl.settings.bending_stiffness = 4.5 if is_maid_outfit else 4.0
        cl.settings.tension_damping = 10.0 if is_maid_outfit else 8.0
        cl.settings.compression_damping = 10.0 if is_maid_outfit else 8.0
        cl.settings.bending_damping = 3.0 if is_maid_outfit else 2.0
        cl.settings.vertex_group_mass = "_ClothPin"
        cl.settings.pin_stiffness = 1.0
        cl.collision_settings.use_collision = True
        cl.collision_settings.distance_min = 0.007 if is_maid_outfit else 0.008
        cl.collision_settings.collision_quality = 5
        cl.point_cache.frame_start = 1
        cl.point_cache.frame_end = 110

        baked_world_frames = {}
        deps_sim = bpy.context.evaluated_depsgraph_get()
        for f_sim in range(1, 111):
            scene.frame_set(f_sim)
            deps_sim.update()
            ev_p = proxy_obj.evaluated_get(deps_sim)
            p_me = ev_p.to_mesh()
            p_mw = ev_p.matrix_world
            grid_w = [
                [(p_mw @ p_me.vertices[k * n_chains + c].co).copy() for k in range(n_rows)]
                for c in range(n_chains)
            ]
            ev_p.to_mesh_clear()
            baked_world_frames[f_sim] = grid_w

        # Clean up temporary cloth bake objects & collision modifiers
        for cobj, cm in added_chair_mods:
            cobj.modifiers.remove(cm)
        bpy.data.objects.remove(proxy_obj, do_unlink=True)
        bpy.data.meshes.remove(proxy_me, do_unlink=True)
        col_me_tmp = col_obj.data
        bpy.data.objects.remove(col_obj, do_unlink=True)
        bpy.data.meshes.remove(col_me_tmp, do_unlink=True)

        cloth_bake = {
            "chains": skirt_chains,
            "full_chains": skirt_full_chains,
            "n_chains": n_chains,
            "n_segs": n_segs,
            "rest_local_mats": rest_local_mats,
            "rest_lens": rest_lens,
            "frames": baked_world_frames,
        }

    def apply_baked_cloth_skirt(mats, arm_mw, frame_num):
        if mmd_physics_bake is not None:
            full_chains = mmd_physics_bake["full_chains"]
            n_segs = mmd_physics_bake["n_segs"]
            frame_locals = mmd_physics_bake["locals"][frame_num]
            baked_blend = _sstep(78.0 if is_maid_outfit else 76.0, 106.0 if is_maid_outfit else 105.0, frame_num)
            world_nodes_out = []

            for full_ch in full_chains:
                orig_locals = []
                orig_parent = mats["下半身"]
                for bname in full_ch:
                    orig_locals.append(orig_parent.inverted() @ mats[bname])
                    orig_parent = mats[bname]

                cur_parent_arm = mats["下半身"]
                for k, bname in enumerate(full_ch):
                    sim_local = frame_locals.get(bname, orig_locals[k])
                    if baked_blend <= 1e-4:
                        final_local = sim_local
                    elif baked_blend >= 1.0 - 1e-4:
                        final_local = orig_locals[k]
                    else:
                        ts, qs, ss = sim_local.decompose()
                        to, qo, so = orig_locals[k].decompose()
                        if qs.dot(qo) < 0.0:
                            qo = -qo
                        final_local = Matrix.LocRotScale(
                            ts.lerp(to, baked_blend),
                            qs.slerp(qo, baked_blend),
                            ss.lerp(so, baked_blend),
                        )
                    cur_m = cur_parent_arm @ final_local
                    mats[bname] = cur_m
                    cur_parent_arm = cur_m
                    # Record lower-skirt nodes AND actual hemline tail tips so hand/forearm IK never clips the hem
                    if 2 <= k < n_segs:
                        b_len = arm_obj.data.bones[bname].length
                        head_w = (arm_mw @ cur_m).translation.copy()
                        tail_w = arm_mw @ (cur_m @ Vector((0.0, b_len, 0.0)))
                        world_nodes_out.append(head_w)
                        world_nodes_out.append(head_w.lerp(tail_w, 0.5))
                        world_nodes_out.append(tail_w)
            return world_nodes_out

        if cloth_bake is None:
            return []
        full_chains = cloth_bake["full_chains"]
        n_segs = cloth_bake["n_segs"]
        rest_local_mats = cloth_bake["rest_local_mats"]
        rest_lens = cloth_bake["rest_lens"]
        grid_w = cloth_bake["frames"][frame_num]
        pelv_w = arm_mw @ mats["下半身"]

        # Smoothly blend into original frame-110 baked skirt pose as Seated_SkirtFit ramps 0->1.
        baked_blend = _sstep(86.0 if is_maid_outfit else 80.0, 109.0, frame_num)
        world_nodes_out = []

        for c, full_ch in enumerate(full_chains):
            orig_locals = []
            orig_parent = mats["下半身"]
            for bname in full_ch:
                orig_locals.append(orig_parent.inverted() @ mats[bname])
                orig_parent = mats[bname]

            sim_parent_w = pelv_w
            cur_parent_arm = mats["下半身"]
            cur_head_w = grid_w[c][0].copy()

            for k, bname in enumerate(full_ch):
                pred_w = sim_parent_w @ rest_local_mats[bname]
                if k < n_segs:
                    cur_y = pred_w.to_3x3().col[1].normalized()
                    seg_vec = grid_w[c][k + 1] - grid_w[c][k]
                    des_y = seg_vec.normalized() if seg_vec.length > 1e-6 else cur_y
                    dq = cur_y.rotation_difference(des_y)
                    sim_w = (dq.to_matrix() @ pred_w.to_3x3()).to_4x4()
                    sim_w.translation = cur_head_w
                    cur_head_w = cur_head_w + des_y * rest_lens[c][k]
                else:
                    # Unweighted dummy leaf bone rides passively on its parent
                    sim_w = pred_w
                sim_local = sim_parent_w.inverted() @ sim_w
                sim_parent_w = sim_w

                if baked_blend <= 1e-4:
                    final_local = sim_local
                elif baked_blend >= 1.0 - 1e-4:
                    final_local = orig_locals[k]
                else:
                    ts, qs, ss = sim_local.decompose()
                    to, qo, so = orig_locals[k].decompose()
                    if qs.dot(qo) < 0.0:
                        qo = -qo
                    final_local = Matrix.LocRotScale(
                        ts.lerp(to, baked_blend),
                        qs.slerp(qo, baked_blend),
                        ss.lerp(so, baked_blend),
                    )

                cur_m = cur_parent_arm @ final_local
                mats[bname] = cur_m
                cur_parent_arm = cur_m
                if k < n_segs:
                    world_nodes_out.append((arm_mw @ cur_m).translation.copy())
            world_nodes_out.append(cur_head_w.copy())

        return world_nodes_out

    def apply_phase1_hands_to_knees(mats, arm_mw, frame_num, is_maid, skirt_world_pts):
        # Smooth bell weight peaking across Phase 1 (feet planted, knees together through t=2.6s / frame 80)
        # and releasing smoothly as Phase 2 leg crossing starts (frames 80..96).
        w = _sstep(14.0, 40.0, frame_num) * (1.0 - _sstep(80.0, 96.0, frame_num))
        # Also lift the left forearm slightly during Phase 2 leg-cross transition (frames 82..104) so it arcs
        # cleanly over the skirt instead of cutting across the pleated/ruffled hem at t=3.0s.
        w_arc = _sstep(80.0, 89.0, frame_num) * (1.0 - _sstep(93.0, 105.0, frame_num))
        if w <= 1e-4 and w_arc <= 1e-4:
            return
        if not all(k in mats for k in ("足.L", "足.R", "ひざ.L", "ひざ.R")):
            return
        up_dir = Vector((0.0, 0.0, 1.0))
        lr_dir = (mats["足.L"].translation - mats["足.R"].translation).normalized()
        arm_mw_inv = arm_mw.inverted()
        base_clearance = 0.084 if is_maid else 0.068
        skirt_margin = 0.052 if is_maid else 0.038

        for side, sign in ((".L", 1.0), (".R", -1.0)):
            if w <= 1e-4:
                break
            sh_name, el_name, wr_name = f"腕{side}", f"ひじ{side}", f"手首{side}"
            if not all(k in mats for k in (sh_name, el_name, wr_name)):
                continue
            p_sh = mats[sh_name].translation.copy()
            p_el = mats[el_name].translation.copy()
            p_wr = mats[wr_name].translation.copy()
            l1 = (p_el - p_sh).length
            l2 = (p_wr - p_el).length
            if l1 < 1e-4 or l2 < 1e-4:
                continue

            p_hip = mats[f"足{side}"].translation.copy()
            p_knee = mats[f"ひざ{side}"].translation.copy()
            thigh_fwd = (p_knee - p_hip)
            thigh_fwd = (thigh_fwd - up_dir * thigh_fwd.dot(up_dir)).normalized()
            if thigh_fwd.length < 1e-4:
                thigh_fwd = Vector((0.0, -1.0, 0.0))

            # Target palm resting naturally on top of each knee, clearly ahead of and outside the skirt hem.
            thigh_frac = 0.86 if is_maid else 0.82
            side_sep = 0.070 if is_maid else 0.056
            target_wr = p_hip.lerp(p_knee, thigh_frac) + up_dir * base_clearance + lr_dir * (sign * side_sep)

            def _solve_arm_ik(tgt):
                to_t = tgt - p_sh
                d = max(abs(l1 - l2) + 0.02, min(to_t.length, (l1 + l2) * 0.975))
                u_dir = to_t.normalized()
                ca = max(-1.0, min(1.0, (l1 * l1 + d * d - l2 * l2) / (2.0 * l1 * d)))
                a = math.acos(ca)
                pole = (lr_dir * (sign * 0.85) - thigh_fwd * 0.25 - up_dir * 0.20).normalized()
                np_dir = pole - u_dir * pole.dot(u_dir)
                if np_dir.length < 1e-4:
                    np_dir = lr_dir * sign
                np_dir.normalize()
                return p_sh + (u_dir * math.cos(a) + np_dir * math.sin(a)) * l1, p_sh + u_dir * d

            new_el, new_wr = _solve_arm_ik(target_wr)

            # Guarantee forearm, wrist, thumb & palm sit cleanly ABOVE all draped lower-skirt hem points (zero clipping!).
            if skirt_world_pts:
                for _ in range(2):
                    probes = [
                        (arm_mw @ new_el.lerp(new_wr, 0.55), skirt_margin * 0.95),
                        (arm_mw @ new_el.lerp(new_wr, 0.78), skirt_margin),
                        (arm_mw @ new_wr, skirt_margin),
                        (arm_mw @ (new_wr + thigh_fwd * 0.045), skirt_margin * 0.85),
                        (arm_mw @ (new_wr + thigh_fwd * 0.030 - lr_dir * (sign * 0.025)), skirt_margin * 0.90),
                    ]
                    needed_lift = 0.0
                    for p_w, req_m in probes:
                        for sp in skirt_world_pts:
                            dh = math.hypot(sp.x - p_w.x, sp.y - p_w.y)
                            if dh < 0.085 and sp.z < p_w.z + 0.095:
                                req_z = sp.z + req_m
                                if req_z - p_w.z > needed_lift:
                                    needed_lift = req_z - p_w.z
                    if needed_lift > 1e-4:
                        tw_w = arm_mw @ target_wr
                        tw_w.z += min(needed_lift, 0.09)
                        target_wr = arm_mw_inv @ tw_w
                        new_el, new_wr = _solve_arm_ik(target_wr)
                    else:
                        break

            # 1) Upper arm rotation toward IK elbow
            orig_u1 = (p_el - p_sh).normalized()
            ik_u1 = (new_el - p_sh).normalized()
            dq1 = orig_u1.rotation_difference(ik_u1)
            q_id = dq1.copy()
            q_id.identity()
            _rotate_subtree(mats, sh_name, p_sh, q_id.slerp(dq1, w))

            # 2) Forearm rotation toward IK wrist
            cur_el = mats[el_name].translation.copy()
            cur_wr = mats[wr_name].translation.copy()
            orig_u2 = (cur_wr - cur_el).normalized()
            ik_u2 = (new_wr - cur_el).normalized()
            dq2 = orig_u2.rotation_difference(ik_u2)
            _rotate_subtree(mats, el_name, cur_el, q_id.slerp(dq2, w))

            # 3) Wrist alignment so PALM rests DOWN on the thigh (back-of-hand facing UP!)
            mid_name, idx_name, pnk_name = f"中指１{side}", f"人指１{side}", f"小指１{side}"
            if all(k in mats for k in (mid_name, idx_name, pnk_name)):
                wr_pos = mats[wr_name].translation.copy()
                el_pos = mats[el_name].translation.copy()
                forearm_axis = (wr_pos - el_pos).normalized()
                h_fwd = (mats[mid_name].translation - wr_pos).normalized()
                # Across-hand vector pointing from pinky -> index
                h_in = (mats[idx_name].translation - mats[pnk_name].translation).normalized()
                # Back-of-hand normal (verified in Blender: L = in×fwd, R = fwd×in -> points UP when palm is DOWN!)
                h_back = (h_in.cross(h_fwd) if sign > 0 else h_fwd.cross(h_in)).normalized()
                h_in = (h_fwd.cross(h_back) if sign > 0 else h_back.cross(h_fwd)).normalized()

                des_fwd = (thigh_fwd * 0.94 - lr_dir * (sign * 0.06) - up_dir * 0.28).normalized()
                des_back = (up_dir * 0.92 + thigh_fwd * 0.28 + lr_dir * (sign * 0.16)).normalized()
                des_in = (des_fwd.cross(des_back) if sign > 0 else des_back.cross(des_fwd)).normalized()
                des_back = (des_in.cross(des_fwd) if sign > 0 else des_fwd.cross(des_in)).normalized()

                r_cur = Matrix((h_fwd, h_in, h_back)).transposed()
                r_des = Matrix((des_fwd, des_in, des_back)).transposed()
                dq_wr = (r_des @ r_cur.transposed()).to_quaternion()
                if q_id.dot(dq_wr) < 0.0:
                    dq_wr = -dq_wr
                dq_wr_w = q_id.slerp(dq_wr, w)
                _rotate_subtree(mats, wr_name, wr_pos, dq_wr_w)

                # Distribute wrist pronation twist smoothly across forearm/cuff twist bones (手捩1/2/3 on Maid).
                twist_axis, twist_ang = dq_wr_w.to_axis_angle()
                axial_ang = twist_ang * twist_axis.dot(forearm_axis)
                for t_idx, frac_t in (("1", 0.30), ("2", 0.58), ("3", 0.85)):
                    tname = f"手捩{t_idx}{side}"
                    if tname in mats:
                        qt = Matrix.Rotation(axial_ang * frac_t, 3, forearm_axis).to_quaternion()
                        _rotate_subtree(mats, tname, mats[tname].translation.copy(), qt)

                # Gentle natural finger drape DOWNWARD toward the knee/thigh (-des_back direction)
                curl_axis = (-h_in if sign > 0 else h_in)
                curl_axis = (dq_wr_w @ curl_axis).normalized()
                for prefix in ("人指", "中指", "薬指", "小指"):
                    for j_idx, deg in (("１", 14.0), ("２", 16.0), ("３", 10.0)):
                        fname = f"{prefix}{j_idx}{side}"
                        if fname in mats:
                            q_curl = Matrix.Rotation(math.radians(deg * w), 3, curl_axis).to_quaternion()
                            _rotate_subtree(mats, fname, mats[fname].translation.copy(), q_curl)
                # Softly relax thumb inward/downward
                for j_idx, deg in (("１", 10.0), ("２", 8.0)):
                    tname = f"親指{j_idx}{side}"
                    if tname in mats:
                        q_th = Matrix.Rotation(math.radians(deg * w), 3, curl_axis).to_quaternion()
                        _rotate_subtree(mats, tname, mats[tname].translation.copy(), q_th)

        # Seamless Phase-2 left-arm clearance arc over the skirt around t=3.0s (frames 80..105)
        if w_arc > 1e-4:
            sh_name, el_name, wr_name = "腕.L", "ひじ.L", "手首.L"
            if all(k in mats for k in (sh_name, el_name, wr_name)):
                p_sh = mats[sh_name].translation.copy()
                p_el = mats[el_name].translation.copy()
                p_wr = mats[wr_name].translation.copy()
                l1 = (p_el - p_sh).length
                l2 = (p_wr - p_el).length
                if l1 > 1e-4 and l2 > 1e-4:
                    lift = (0.085 if is_maid else 0.060) * w_arc
                    tgt = p_wr + up_dir * lift + lr_dir * (0.045 * w_arc)
                    to_t = tgt - p_sh
                    d = max(abs(l1 - l2) + 0.02, min(to_t.length, (l1 + l2) * 0.975))
                    u_dir = to_t.normalized()
                    ca = max(-1.0, min(1.0, (l1 * l1 + d * d - l2 * l2) / (2.0 * l1 * d)))
                    a = math.acos(ca)
                    pole = (lr_dir * 0.85 + up_dir * 0.30).normalized()
                    np_dir = pole - u_dir * pole.dot(u_dir)
                    np_dir = np_dir.normalized() if np_dir.length > 1e-4 else lr_dir
                    new_el = p_sh + (u_dir * math.cos(a) + np_dir * math.sin(a)) * l1
                    new_wr = p_sh + u_dir * d
                    dq1 = (p_el - p_sh).normalized().rotation_difference((new_el - p_sh).normalized())
                    _rotate_subtree(mats, sh_name, p_sh, dq1)
                    cur_el = mats[el_name].translation.copy()
                    cur_wr = mats[wr_name].translation.copy()
                    dq2 = (cur_wr - cur_el).normalized().rotation_difference((new_wr - cur_el).normalized())
                    _rotate_subtree(mats, el_name, cur_el, dq2)

    def apply_phase2_cheek_cup(mats, frame_num):
        # Smoothly transition Ellen's right hand into cupping her right cheek with her PALM (leaving a clean ~5-7mm
        # breathing gap from cheek & hair, zero clipping) as she settles into the seated pose (frames 86..108).
        w_cup = _sstep(86.0, 108.0, frame_num)
        if w_cup <= 1e-4:
            return
        req = ("腕.R", "ひじ.R", "手首.R", "中指１.R", "人指１.R", "小指１.R")
        if not all(k in mats for k in req):
            return

        p_sh = mats["腕.R"].translation.copy()
        p_el = mats["ひじ.R"].translation.copy()
        p_wr = mats["手首.R"].translation.copy()
        l1 = (p_el - p_sh).length
        l2 = (p_wr - p_el).length
        if l1 < 1e-4 or l2 < 1e-4:
            return

        q_id = Quaternion((1.0, 0.0, 0.0, 0.0))
        target_wr = p_wr + Vector((0.012, 0.011, 0.002))
        to_t = target_wr - p_sh
        dist = max(abs(l1 - l2) + 0.015, min(to_t.length, (l1 + l2) * 0.985))
        u = to_t.normalized()
        ca = max(-1.0, min(1.0, (l1 * l1 + dist * dist - l2 * l2) / (2.0 * l1 * dist)))
        ang = math.acos(ca)
        orig_pole = (p_el - p_sh) - u * (p_el - p_sh).dot(u)
        n_pole = orig_pole.normalized() if orig_pole.length > 1e-4 else Vector((-1.0, -1.0, 0.0)).normalized()
        new_el = p_sh + (u * math.cos(ang) + n_pole * math.sin(ang)) * l1
        new_wr = p_sh + u * dist

        dq1 = (p_el - p_sh).normalized().rotation_difference((new_el - p_sh).normalized())
        _rotate_subtree(mats, "腕.R", p_sh, q_id.slerp(dq1, w_cup))
        cur_el = mats["ひじ.R"].translation.copy()
        cur_wr = mats["手首.R"].translation.copy()
        dq2 = (cur_wr - cur_el).normalized().rotation_difference((new_wr - cur_el).normalized())
        _rotate_subtree(mats, "ひじ.R", cur_el, q_id.slerp(dq2, w_cup))

        # Orient right hand so PALM cups her right cheek/jaw from below (back-of-hand facing outward/down)
        wr_pos = mats["手首.R"].translation.copy()
        el_pos = mats["ひじ.R"].translation.copy()
        forearm_axis = (wr_pos - el_pos).normalized()
        h_fwd = (mats["中指１.R"].translation - wr_pos).normalized()
        h_in = (mats["人指１.R"].translation - mats["小指１.R"].translation).normalized()
        h_back = h_fwd.cross(h_in).normalized()
        h_in = h_back.cross(h_fwd).normalized()

        des_fwd = Vector((-0.84, 0.22, 0.49)).normalized()
        des_palm = Vector((0.46, 0.36, 0.81)).normalized()
        des_back = -des_palm
        des_in = des_back.cross(des_fwd).normalized()
        des_back = des_fwd.cross(des_in).normalized()

        r_cur = Matrix((h_fwd, h_in, h_back)).transposed()
        r_des = Matrix((des_fwd, des_in, des_back)).transposed()
        dq_wr = (r_des @ r_cur.transposed()).to_quaternion()
        if q_id.dot(dq_wr) < 0.0:
            dq_wr = -dq_wr
        dq_wr_w = q_id.slerp(dq_wr, w_cup)

        _rotate_subtree(mats, "手首.R", mats["手首.R"].translation.copy(), dq_wr_w)

        # Exact swing-twist forearm distribution: compute the TOTAL local-Y twist between ひじ.R and 手首.R
        # and distribute 25%/50%/75%/100% across 手捩1/2/3.R -> 手捩.R so the wrist ring never candy-wrapper pinches.
        b_el = arm_obj.data.bones["ひじ.R"]
        b_wr = arm_obj.data.bones["手首.R"]
        m_wr_target = mats["手首.R"].copy()
        rest_el_to_wr = b_el.matrix_local.inverted() @ b_wr.matrix_local
        pose_el_to_wr = mats["ひじ.R"].inverted() @ m_wr_target
        _, q_total, _ = (rest_el_to_wr.inverted() @ pose_el_to_wr).decompose()
        qt_len = math.hypot(q_total.w, q_total.y)
        if qt_len > 1e-6:
            twist_ang = 2.0 * math.atan2(q_total.y / qt_len, q_total.w / qt_len)
        else:
            twist_ang = 0.0
        if twist_ang > math.pi:
            twist_ang -= 2.0 * math.pi
        if twist_ang < -math.pi:
            twist_ang += 2.0 * math.pi

        def _set_bone_local_rot(bname, q_des, blend_w):
            if bname not in mats:
                return
            b = arm_obj.data.bones[bname]
            p = b.parent
            if p is None or p.name not in mats:
                return
            rest_rel = p.matrix_local.inverted() @ b.matrix_local
            cur_basis = rest_rel.inverted() @ (mats[p.name].inverted() @ mats[bname])
            tc, qc, sc = cur_basis.decompose()
            qd = q_des
            if qc.dot(qd) < 0.0:
                qd = -qd
            q_final = qc.slerp(qd, blend_w)
            new_m = mats[p.name] @ rest_rel @ Matrix.LocRotScale(tc, q_final, sc)
            delta = new_m @ mats[bname].inverted()
            stk = [bname]
            while stk:
                cur = stk.pop()
                mats[cur] = delta @ mats[cur]
                stk.extend(bone_children.get(cur, ()))

        for tname, frac in (("手捩1.R", 0.25), ("手捩2.R", 0.50), ("手捩3.R", 0.75), ("手捩.R", 1.0)):
            q_f = Quaternion((math.cos(twist_ang * frac * 0.5), 0.0, math.sin(twist_ang * frac * 0.5), 0.0))
            _set_bone_local_rot(tname, q_f, w_cup)

        # Re-seat 手首.R exactly back to m_wr_target (now purely smooth swing relative to untwisted 手捩.R!)
        p_wr_b = b_wr.parent
        if p_wr_b is not None and p_wr_b.name in mats:
            rest_p_to_wr = p_wr_b.matrix_local.inverted() @ b_wr.matrix_local
            pose_p_to_wr = mats[p_wr_b.name].inverted() @ m_wr_target
            _, q_wr_clean, _ = (rest_p_to_wr.inverted() @ pose_p_to_wr).decompose()
            _set_bone_local_rot("手首.R", q_wr_clean, 1.0)

        # Blend fingers smoothly into a relaxed cheek-cradling curve
        wr_pos2 = mats["手首.R"].translation.copy()
        hf = (mats["中指１.R"].translation - wr_pos2).normalized()
        hi = (mats["人指１.R"].translation - mats["小指１.R"].translation).normalized()
        hb = hf.cross(hi).normalized()
        hi = hb.cross(hf).normalized()

        finger_curls = {
            "人指": (15.0, 18.0, 12.0),
            "中指": (16.0, 20.0, 13.0),
            "薬指": (18.0, 22.0, 14.0),
            "小指": (20.0, 24.0, 15.0),
        }
        def _blend_finger_bone(fname, deg):
            if fname not in mats:
                return
            b = arm_obj.data.bones[fname]
            p = b.parent
            if p is None or p.name not in mats:
                return
            cur_local = mats[p.name].inverted() @ mats[fname]
            rest_mat = mats[p.name] @ (p.matrix_local.inverted() @ b.matrix_local)
            q_c = Matrix.Rotation(math.radians(deg), 3, hi).to_quaternion()
            r4 = q_c.to_matrix().to_4x4()
            piv = rest_mat.translation
            des_mat = Matrix.Translation(piv) @ r4 @ Matrix.Translation(-piv) @ rest_mat
            des_local = mats[p.name].inverted() @ des_mat
            tc, qc, sc = cur_local.decompose()
            td, qd, sd = des_local.decompose()
            if qc.dot(qd) < 0.0:
                qd = -qd
            blended_local = Matrix.LocRotScale(tc.lerp(td, w_cup), qc.slerp(qd, w_cup), sc.lerp(sd, w_cup))
            new_m = mats[p.name] @ blended_local
            delta = new_m @ mats[fname].inverted()
            stk = [fname]
            while stk:
                cur = stk.pop()
                mats[cur] = delta @ mats[cur]
                stk.extend(bone_children.get(cur, ()))

        for pfx, degs in finger_curls.items():
            for j_idx, deg in zip(("１", "２", "３"), degs):
                _blend_finger_bone(f"{pfx}{j_idx}.R", deg)
        for j_idx, deg in (("０", -8.0), ("１", 6.0), ("２", 10.0)):
            _blend_finger_bone(f"親指{j_idx}.R", deg)

    transition_frames = list(range(1, 111))
    node_trs_tracks = {arm_root_node: {"t": [], "r": [], "s": []}}
    for b in bones_ordered:
        node_trs_tracks[bone_name_to_node[b.name]] = {"t": [], "r": [], "s": []}
    ellen_morph_track = []

    for f in transition_frames:
        scene.frame_set(f)
        deps = bpy.context.evaluated_depsgraph_get()
        eval_arm = arm_obj.evaluated_get(deps)

        m_arm = mat_to_gltf(eval_arm.matrix_world)
        ta, qa, sa = m_arm.decompose()
        node_trs_tracks[arm_root_node]["t"].extend([float(ta.x), float(ta.y), float(ta.z)])
        node_trs_tracks[arm_root_node]["r"].extend([float(qa.x), float(qa.y), float(qa.z), float(qa.w)])
        node_trs_tracks[arm_root_node]["s"].extend([float(sa.x), float(sa.y), float(sa.z)])

        pose_mats = {b.name: eval_arm.pose.bones[b.name].matrix.copy() for b in bones_ordered}
        skirt_world_pts = apply_baked_cloth_skirt(pose_mats, eval_arm.matrix_world, f)
        apply_phase1_hands_to_knees(pose_mats, eval_arm.matrix_world, f, is_maid_outfit, skirt_world_pts)
        apply_phase2_cheek_cup(pose_mats, f)

        for b in bones_ordered:
            pb_m = pose_mats[b.name]
            if b.parent is None:
                local_m = mat_to_gltf(pb_m)
            else:
                local_m = mat_to_gltf(pose_mats[b.parent.name].inverted() @ pb_m)
            tb, qb, sb = local_m.decompose()
            tr = node_trs_tracks[bone_name_to_node[b.name]]
            tr["t"].extend([float(tb.x), float(tb.y), float(tb.z)])
            tr["r"].extend([float(qb.x), float(qb.y), float(qb.z), float(qb.w)])
            tr["s"].extend([float(sb.x), float(sb.y), float(sb.z)])

        w0 = float(sk_blocks[fit_shape_keys[0]].value)
        w1 = float(sk_blocks[fit_shape_keys[1]].value)
        ellen_morph_track.extend([w0, w1, 0.0])

    trans_time_acc = add_float_accessor(env_data["transition_times"], 1, bounds=True)
    trans_samplers, trans_channels = [], []

    def add_anim_channel(samplers, channels, time_acc, node_idx, path, values, width):
        if len(values) > width:
            first = values[:width]
            if all(abs(values[i] - first[i % width]) < 1e-6 for i in range(len(values))):
                return
        samp_idx = len(samplers)
        samplers.append({
            "input": time_acc,
            "output": add_float_accessor(values, width),
            "interpolation": "LINEAR",
        })
        channels.append({
            "sampler": samp_idx,
            "target": {"node": node_idx, "path": path},
        })

    for node_idx, tr in node_trs_tracks.items():
        add_anim_channel(trans_samplers, trans_channels, trans_time_acc, node_idx, "translation", tr["t"], 3)
        add_anim_channel(trans_samplers, trans_channels, trans_time_acc, node_idx, "rotation", tr["r"], 4)
        add_anim_channel(trans_samplers, trans_channels, trans_time_acc, node_idx, "scale", tr["s"], 3)

    add_anim_channel(trans_samplers, trans_channels, trans_time_acc, ellen_weight_node_idx, "translation", ellen_morph_track, 3)
    add_anim_channel(trans_samplers, trans_channels, trans_time_acc, cam_node_idx, "translation", env_data["cam_pos_track"], 3)
    add_anim_channel(trans_samplers, trans_channels, trans_time_acc, cam_node_idx, "rotation", env_data["cam_rot_track"], 4)

    breeze_time_acc = add_float_accessor(env_data["breeze_times"], 1, bounds=True)
    breeze_samplers, breeze_channels = [], []
    for cname, w_node_idx in curtain_weight_nodes.items():
        add_anim_channel(breeze_samplers, breeze_channels, breeze_time_acc, w_node_idx, "translation", env_data["breeze_tracks"][cname], 3)

    gltf_animations = [
        {"name": "classroom_transition", "samplers": trans_samplers, "channels": trans_channels},
        {"name": "classroom_breeze", "samplers": breeze_samplers, "channels": breeze_channels},
    ]

    align4()
    gltf = {
        "asset": {"version": "2.0", "generator": f"ZZZ-Ellen-DesktopPet {outfit_name} Unified Exporter"},
        "scene": 0,
        "scenes": [{"name": outfit_name, "nodes": scene_root_nodes}],
        "nodes": gltf_nodes,
        "meshes": gltf_meshes,
        "skins": gltf_skins,
        "materials": gltf_materials,
        "textures": gltf_textures,
        "images": gltf_images,
        "animations": gltf_animations,
        "bufferViews": buffer_views,
        "accessors": accessors,
        "buffers": [{"byteLength": len(binary)}],
    }

    header = json.dumps(gltf, ensure_ascii=False, separators=(",", ":")).encode("utf-8")
    header += b" " * ((-len(header)) % 4)
    total_len = 28 + len(header) + len(binary)
    glb_path.write_bytes(
        struct.pack("<4sIII4s", b"glTF", 2, total_len, len(header), b"JSON")
        + header
        + struct.pack("<I4s", len(binary), b"BIN\0")
        + binary
    )
    print(f"Exported {glb_path.name} ({total_len:,} bytes): {len(shared_orig)} shared character verts, {len(ellen_prims)} character prims")


def export_all(out_dir: Path, classroom_blend: Path, maid_blend: Path, assets_dir: Path = None):
    out_dir.mkdir(parents=True, exist_ok=True)
    if Path(bpy.data.filepath).resolve() != classroom_blend.resolve():
        bpy.ops.wm.open_mainfile(filepath=str(classroom_blend.resolve()))

    # Verify deduplicated hair in authoritative School classroom source
    ellen_obj = bpy.data.objects["艾莲_mesh"]
    ellen_me = ellen_obj.data
    hair_polys_13 = sum(1 for p in ellen_me.polygons if p.material_index == 13)
    hair_polys_14 = sum(1 for p in ellen_me.polygons if p.material_index == 14)
    if len(ellen_me.vertices) != 13827 or hair_polys_13 != 3480 or hair_polys_14 != 0:
        raise RuntimeError(f"Unexpected School hair topology: verts={len(ellen_me.vertices)}, s13={hair_polys_13}, s14={hair_polys_14}")

    # Export School & Environment textures
    school_tex_files = [
        ("颜.png", "ellen_face.png"),
        ("尾.png", "ellen_tail.png"),
        ("髮.png", "ellen_hair.png"),
        ("体.png", "ellen_body.png"),
        ("Tex_Notebook_Pages", "notebook_pages.png"),
    ]
    school_img_map = {}
    school_png_blobs = []
    for bl_name, filename in school_tex_files:
        dst = out_dir / filename
        extract_packed_image_png(bl_name, dst)
        school_img_map[bl_name] = len(school_png_blobs)
        school_png_blobs.append((filename, dst.read_bytes()))

    sky_path = out_dir / "sky.png"
    bake_equirect_sky_png(sky_path, width=2048, height=1024)
    school_img_map["__sky__"] = len(school_png_blobs)
    school_png_blobs.append(("sky.png", sky_path.read_bytes()))

    # Copy both School and Maid stocking dependency textures when exporting to a standalone folder
    if assets_dir is None:
        candidate = REPO_ROOT / "assets"
        if (candidate / "ellen/textures/stockings/MatCap.png").is_file():
            assets_dir = candidate
    if assets_dir is not None:
        src_stockings = assets_dir / "ellen/textures/stockings"
        if (src_stockings / "MatCap.png").is_file() and out_dir.resolve() != (assets_dir / "ellen/models/classroom").resolve():
            for sub_src, sub_dst in (("school", "School"), ("maid", "Maid")):
                dst_sub = out_dir / "Stockings" / sub_dst
                dst_sub.mkdir(parents=True, exist_ok=True)
                for name in ("A.png", "M.png", "N.png"):
                    shutil.copy2(src_stockings / sub_src / name, dst_sub / name)
            shutil.copy2(src_stockings / "MatCap.png", out_dir / "Stockings/MatCap.png")

    print("Collecting classroom environment, curtains, and camera motion...")
    env_data = collect_classroom_environment()

    school_glb = out_dir / "School.glb"
    export_outfit_glb(
        school_glb,
        "School",
        "艾莲_arm",
        "艾莲_mesh",
        ("Seated_HipSeatFit", "Seated_SkirtFit"),
        school_png_blobs,
        school_img_map,
        env_data,
    )
    classroom_glb = out_dir / "Classroom.glb"
    shutil.copy2(school_glb, classroom_glb)

    # Open Maid-Gentle-Seat.blend and export Maid.glb with the same classroom environment & camera motion
    print(f"Opening {maid_blend} for Maid unified Stand-Seat-Chair export...")
    bpy.ops.wm.open_mainfile(filepath=str(maid_blend.resolve()))
    maid_obj = bpy.data.objects["MaidSeatedMesh"]
    used_maid_images = []
    for ms in maid_obj.material_slots:
        if ms.material and ms.material.node_tree:
            for n in ms.material.node_tree.nodes:
                if n.type == "TEX_IMAGE" and n.image and n.image.name not in used_maid_images:
                    used_maid_images.append(n.image.name)

    maid_name_map = {
        "颜": "maid_face.png",
        "体": "maid_body.png",
        "髮": "maid_hair.png",
    }
    maid_img_map = {}
    maid_png_blobs = []
    for bl_name in used_maid_images:
        filename = next((v for k, v in maid_name_map.items() if bl_name.startswith(k)), f"maid_{bl_name}.png")
        dst = out_dir / filename
        extract_packed_image_png(bl_name, dst)
        maid_img_map[bl_name] = len(maid_png_blobs)
        maid_png_blobs.append((filename, dst.read_bytes()))

    maid_img_map["Tex_Notebook_Pages"] = len(maid_png_blobs)
    maid_png_blobs.append(("notebook_pages.png", (out_dir / "notebook_pages.png").read_bytes()))
    maid_img_map["__sky__"] = len(maid_png_blobs)
    maid_png_blobs.append(("sky.png", sky_path.read_bytes()))

    maid_glb = out_dir / "Maid.glb"
    export_outfit_glb(
        maid_glb,
        "Maid",
        "MaidSeatedRig",
        "MaidSeatedMesh",
        ("Seated_MaidContact", "Seated_MaidSkirtFit"),
        maid_png_blobs,
        maid_img_map,
        env_data,
    )

    meta = {
        "sourceClassroomBlend": str(classroom_blend.resolve()),
        "sourceMaidSeatBlend": str(maid_blend.resolve()),
        "fps": env_data["fps"],
        "transitionFrames": [1, 110],
        "transitionDurationSeconds": env_data["transition_times"][-1],
        "curtainLoopFrames": [1, 254],
        "curtainLoopDurationSeconds": env_data["breeze_times"][-1],
        "outfits": {
            "school": {
                "glb": "School.glb",
                "uniqueHairPolygons": hair_polys_13,
                "morphTargets": ["まばたき", "あ", "い", "う", "え", "お", "Seated_HipSeatFit", "Seated_SkirtFit"],
            },
            "maid": {
                "glb": "Maid.glb",
                "morphTargets": ["まばたき", "あ", "い", "う", "え", "お", "Seated_MaidContact", "Seated_MaidSkirtFit"],
            },
        },
        "camera": {
            "name": "Classroom Motion Camera",
            "lensMm": env_data["cam_lens"],
            "sensorWidthMm": env_data["cam_sensor_w"],
            "sensorHeightMm": env_data["cam_sensor_h"],
            "focalBySensorWidth": float(2.0 * env_data["cam_lens"] / env_data["cam_sensor_w"]),
            "frame1PositionGltf": env_data["cam_pos_track"][:3],
            "frame110PositionGltf": env_data["cam_pos_track"][-3:],
        },
        "lighting": {
            "sunToSkyDirectionGltf": list(env_data["sun_dir_g"]),
            "sunColor": env_data["sun_color"],
            "sunEnergy": env_data["sun_energy"],
            "exposureEv": env_data["exposure"],
        },
        "files": [
            "School.glb",
            "Maid.glb",
            "Classroom.glb",
            "classroom.json",
            "sky.png",
            "ellen_face.png",
            "ellen_tail.png",
            "ellen_hair.png",
            "ellen_body.png",
            "maid_face.png",
            "maid_body.png",
            "maid_hair.png",
            "notebook_pages.png",
            "Stockings/School/A.png",
            "Stockings/School/M.png",
            "Stockings/School/N.png",
            "Stockings/Maid/A.png",
            "Stockings/Maid/M.png",
            "Stockings/Maid/N.png",
            "Stockings/MatCap.png",
        ],
    }
    meta_path = out_dir / "classroom.json"
    meta_path.write_text(json.dumps(meta, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    print(f"Successfully exported unified School.glb, Maid.glb, Classroom.glb, and {meta_path}")


def main():
    global DEFAULT_SCHOOL_PMX, DEFAULT_MAID_PMX
    argv = sys.argv[sys.argv.index("--") + 1:] if "--" in sys.argv else []
    parser = argparse.ArgumentParser(description="Export unified School & Maid Stand-Seat-Chair + Classroom assets")
    parser.add_argument("output", nargs="?", type=Path, default=Path("assets/ellen/models/classroom"))
    parser.add_argument("--blend", type=Path, default=DEFAULT_CLASSROOM_BLEND)
    parser.add_argument("--maid-blend", type=Path, default=DEFAULT_MAID_BLEND)
    parser.add_argument("--assets", type=Path, default=None)
    parser.add_argument("--school-pmx", type=Path, default=DEFAULT_SCHOOL_PMX)
    parser.add_argument("--maid-pmx", type=Path, default=DEFAULT_MAID_PMX)
    args = parser.parse_args(argv)
    DEFAULT_SCHOOL_PMX = args.school_pmx.resolve() if args.school_pmx else None
    DEFAULT_MAID_PMX = args.maid_pmx.resolve() if args.maid_pmx else None

    export_all(
        args.output.resolve(),
        args.blend.resolve(),
        args.maid_blend.resolve(),
        args.assets.resolve() if args.assets else None,
    )


if __name__ == "__main__":
    main()
