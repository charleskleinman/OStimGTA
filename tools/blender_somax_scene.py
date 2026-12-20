#!/usr/bin/env python3
"""
Headless Blender 5.3 script: build an editable SOMA-X 77-bone Armature + clean clay
mannequin capsule mesh from soma_native77_*.npz, save .blend, and render a 6-timestamp
multi-angle studio verification contact sheet (Front, Side, 3/4) on CPU (0 MB VRAM).
"""

from __future__ import annotations

import math
import os
import sys
from pathlib import Path

import bpy
from mathutils import Matrix, Vector
import numpy as np


# Exact right-handed proper rotation SOMA-X (+X left, +Y up, +Z fwd) -> Blender/OStim (+X right, +Y fwd, +Z up)
M_SOMA_TO_BLENDER = np.array([
    [-1.0, 0.0, 0.0],
    [ 0.0, 0.0, 1.0],
    [ 0.0, 1.0, 0.0],
], dtype=np.float64)


# Clean anatomical mannequin capsule radii (meters) for SOMA-X body segments
BODY_SEGMENTS = [
    ("Hips", "Spine1", 0.135),
    ("Spine1", "Spine2", 0.125),
    ("Spine2", "Chest", 0.135),
    ("Chest", "Neck1", 0.130),
    ("Neck1", "Head", 0.058),
    ("Head", "HeadEnd", 0.095),
    ("Chest", "LeftShoulder", 0.065),
    ("LeftShoulder", "LeftArm", 0.060),
    ("LeftArm", "LeftForeArm", 0.048),
    ("LeftForeArm", "LeftHand", 0.038),
    ("LeftHand", "LeftHandMiddle2", 0.032),
    ("Chest", "RightShoulder", 0.065),
    ("RightShoulder", "RightArm", 0.060),
    ("RightArm", "RightForeArm", 0.048),
    ("RightForeArm", "RightHand", 0.038),
    ("RightHand", "RightHandMiddle2", 0.032),
    ("Hips", "LeftLeg", 0.095),
    ("LeftLeg", "LeftShin", 0.082),
    ("LeftShin", "LeftFoot", 0.052),
    ("LeftFoot", "LeftToeBase", 0.038),
    ("LeftToeBase", "LeftToeEnd", 0.028),
    ("Hips", "RightLeg", 0.095),
    ("RightLeg", "RightShin", 0.082),
    ("RightShin", "RightFoot", 0.052),
    ("RightFoot", "RightToeBase", 0.038),
    ("RightToeBase", "RightToeEnd", 0.028),
]


def clear_scene() -> None:
    bpy.ops.wm.read_factory_settings(use_empty=True)


def make_material(name: str, rgba: tuple[float, float, float, float], roughness: float = 0.55):
    mat = bpy.data.materials.new(name)
    mat.use_nodes = True
    bsdf = mat.node_tree.nodes.get("Principled BSDF")
    if bsdf:
        bsdf.inputs["Base Color"].default_value = rgba
        bsdf.inputs["Roughness"].default_value = roughness
    return mat


def add_capsule_bone(name: str, radius: float, length: float, mat, collection):
    """Create a smooth cylinder+spheres capsule along local +Y from 0..length."""
    bpy.ops.mesh.primitive_cylinder_add(vertices=16, radius=radius, depth=max(length, 0.01), location=(0, 0, 0))
    obj = bpy.context.active_object
    obj.name = name
    # Cylinder default is along Z centered at 0; rotate -90 X so it runs along +Y from 0..length
    for v in obj.data.vertices:
        x, y, z = v.co.x, v.co.y, v.co.z
        v.co.x = x
        v.co.y = z + 0.5 * max(length, 0.01)
        v.co.z = -y
    obj.data.update()
    obj.data.materials.append(mat)
    # Move to collection
    for c in list(obj.users_collection):
        c.objects.unlink(obj)
    collection.objects.link(obj)
    return obj


def build_somax_armature(
    npz_path: Path,
    actor_name: str,
    color_rgba: tuple[float, float, float, float],
    step: int = 1,
    shared_yaw: float | None = None,
    shared_center_xy: np.ndarray | None = None,
):
    z = np.load(npz_path, allow_pickle=False)
    names = [str(x) for x in z["names"].tolist()]
    parents = z["parents"].astype(int)
    bind_s = z["bind"].astype(np.float64)
    pos_s = z["positions"].astype(np.float64)
    rot_s = z["rotations"].astype(np.float64)
    fps = float(z["fps"]) if "fps" in z else 30.0

    M = M_SOMA_TO_BLENDER
    bind = bind_s @ M.T
    pos = pos_s @ M.T
    rot = np.einsum("ab,tnbc,dc->tnad", M, rot_s, M)

    if shared_yaw is None:
        fwd_xy = np.mean(rot[:, 0, :2, 1], axis=0)
        yaw = math.pi * 0.5 - math.atan2(fwd_xy[1], fwd_xy[0]) if np.linalg.norm(fwd_xy) > 1e-4 else 0.0
    else:
        yaw = shared_yaw
    c, s = math.cos(yaw), math.sin(yaw)
    Rz = np.array([[c, -s, 0.0], [s, c, 0.0], [0.0, 0.0, 1.0]], dtype=np.float64)
    pos = pos @ Rz.T
    rot = np.einsum("ab,tnbc->tnac", Rz, rot)
    center_xy = np.mean(pos[:, 0, :2], axis=0) if shared_center_xy is None else shared_center_xy
    pos[:, :, 0] -= center_xy[0]
    pos[:, :, 1] -= center_xy[1]

    sidx = {n: i for i, n in enumerate(names)}
    N = len(pos)

    # Create Armature
    arm_data = bpy.data.armatures.new(f"{actor_name}_Armature")
    arm_obj = bpy.data.objects.new(actor_name, arm_data)
    bpy.context.scene.collection.objects.link(arm_obj)
    bpy.context.view_layer.objects.active = arm_obj
    bpy.ops.object.mode_set(mode="EDIT")

    ebones = {}
    for i, nm in enumerate(names):
        eb = arm_data.edit_bones.new(nm)
        eb.head = Vector(bind[i])
        children = [j for j, p in enumerate(parents) if p == i]
        if children:
            tail = np.mean(bind[children], axis=0)
            if np.linalg.norm(tail - bind[i]) < 0.01:
                tail = bind[i] + np.array([0.0, 0.0, 0.04])
        else:
            p = parents[i]
            d = bind[i] - bind[p] if p >= 0 else np.array([0.0, 0.0, 0.04])
            if np.linalg.norm(d) < 0.01:
                d = np.array([0.0, 0.0, 0.04])
            tail = bind[i] + 0.35 * d
        eb.tail = Vector(tail)
        ebones[i] = eb
    for i, p in enumerate(parents):
        if p >= 0:
            ebones[i].parent = ebones[p]

    bpy.ops.object.mode_set(mode="OBJECT")

    # Record rest world 3x3 rotations for each edit bone (armature local = world here)
    rest_mat3 = [np.array(arm_obj.data.bones[nm].matrix_local.to_3x3(), dtype=np.float64) for nm in names]

    # Keyframe animation (world matrix -> pose bone matrix)
    arm_obj.animation_data_create()
    action = bpy.data.actions.new(f"{actor_name}_Action")
    arm_obj.animation_data.action = action
    bpy.context.scene.render.fps = int(round(fps))
    bpy.context.scene.frame_start = 1
    bpy.context.scene.frame_end = (N + step - 1) // step

    pbones = [arm_obj.pose.bones[nm] for nm in names]
    for pb in pbones:
        pb.rotation_mode = "QUATERNION"

    # Fast keyframing at `step` stride using exact local bone rotations (keeps child bone heads 100% attached!)
    out_frame = 1
    for fi in range(0, N, step):
        bpy.context.scene.frame_set(out_frame)
        # Set root (Hips) location + rotation directly in armature space
        R_root = rot[fi, 0] @ rest_mat3[0]
        M_root = Matrix.Identity(4)
        for r in range(3):
            for cc in range(3):
                M_root[r][cc] = float(R_root[r, cc])
            M_root[r][3] = float(pos[fi, 0, r])
        pbones[0].matrix = M_root
        pbones[0].keyframe_insert("location", frame=out_frame)
        pbones[0].keyframe_insert("rotation_quaternion", frame=out_frame)
        # For every child bone i >= 1, compute exact local rotation relative to parent bone's rest/anim frame!
        # Since W_i = rot[fi,i] @ rest_i and W_p = rot[fi,p] @ rest_p,
        # bone local basis rotation = (rest_p^T @ rest_i)^T @ (W_p^T @ W_i) = rest_i^T @ rot[fi,p]^T @ rot[fi,i] @ rest_i
        for i in range(1, len(pbones)):
            p = int(parents[i])
            R_loc = rest_mat3[i].T @ rot[fi, p].T @ rot[fi, i] @ rest_mat3[i]
            M3 = Matrix((
                (float(R_loc[0, 0]), float(R_loc[0, 1]), float(R_loc[0, 2])),
                (float(R_loc[1, 0]), float(R_loc[1, 1]), float(R_loc[1, 2])),
                (float(R_loc[2, 0]), float(R_loc[2, 1]), float(R_loc[2, 2])),
            ))
            pbones[i].rotation_quaternion = M3.to_quaternion()
            pbones[i].keyframe_insert("rotation_quaternion", frame=out_frame)
        out_frame += 1

    # Add clean clay capsules using exact Copy-Transforms bone constraint on pose bone head (ZERO tail-offset bug!)
    bpy.context.scene.frame_set(1)
    col = bpy.data.collections.new(f"{actor_name}_Clay")
    bpy.context.scene.collection.children.link(col)
    mat = make_material(f"{actor_name}_ClayMat", color_rgba, roughness=0.55)
    mat_j = make_material(f"{actor_name}_JointMat", (0.95, 0.40, 0.25, 1.0), roughness=0.4)

    def attach_to_bone_head(obj, bname: str, local_rot_m4: Matrix):
        # Set child-of / bone parent with exact rest bone matrix (head origin, not tail!)
        bone_rest = arm_obj.data.bones[bname].matrix_local.copy()
        obj.parent = arm_obj
        obj.parent_type = "BONE"
        obj.parent_bone = bname
        # Blender BONE parent space has origin at bone TAIL = bone_rest @ Translation(0, length, 0)
        tail_m = bone_rest @ Matrix.Translation((0.0, arm_obj.data.bones[bname].length, 0.0))
        obj.matrix_parent_inverse = tail_m.inverted() @ Matrix.Translation(bone_rest.translation) @ local_rot_m4
        obj.matrix_basis = Matrix.Identity(4)

    for a, b, rad in BODY_SEGMENTS:
        if a not in sidx or b not in sidx:
            continue
        ia, ib = sidx[a], sidx[b]
        v = bind[ib] - bind[ia]
        L = float(np.linalg.norm(v))
        if L < 0.01:
            continue
        cap_obj = add_capsule_bone(f"{actor_name}_{a}_{b}", rad, L, mat, col)
        v_dir = Vector(v).normalized()
        rot_q = Vector((0, 1, 0)).rotation_difference(v_dir)
        attach_to_bone_head(cap_obj, a, rot_q.to_matrix().to_4x4())

    for jn, rad in [("Head", 0.095), ("LeftHand", 0.042), ("RightHand", 0.042), ("LeftFoot", 0.045), ("RightFoot", 0.045)]:
        if jn not in sidx:
            continue
        bpy.ops.mesh.primitive_uv_sphere_add(segments=12, ring_count=8, radius=rad, location=(0, 0, 0))
        sp = bpy.context.active_object
        sp.name = f"{actor_name}_Sphere_{jn}"
        sp.data.materials.append(mat_j if "Hand" in jn else mat)
        for c in list(sp.users_collection):
            c.objects.unlink(sp)
        col.objects.link(sp)
        attach_to_bone_head(sp, jn, Matrix.Identity(4))

    return arm_obj, pos, fps, yaw, center_xy


def setup_studio_scene() -> None:
    scene = bpy.context.scene
    scene.render.engine = "CYCLES"
    scene.cycles.device = "CPU"
    scene.cycles.samples = 16
    scene.cycles.use_denoising = True
    scene.render.resolution_x = 512
    scene.render.resolution_y = 512
    scene.render.image_settings.file_format = "PNG"

    # Neutral light grey world
    world = bpy.data.worlds.new("StudioWorld")
    scene.world = world
    world.use_nodes = True
    bg = world.node_tree.nodes.get("Background")
    if bg:
        bg.inputs["Color"].default_value = (0.16, 0.17, 0.19, 1.0)
        bg.inputs["Strength"].default_value = 0.8

    # Checkerboard/matte floor plane at Z=0
    bpy.ops.mesh.primitive_plane_add(size=6.0, location=(0, 0, 0))
    floor = bpy.context.active_object
    floor.name = "Floor_Z0"
    floor.data.materials.append(make_material("FloorMat", (0.28, 0.30, 0.33, 1.0), roughness=0.85))

    # 3-point soft studio lights
    for nm, loc, energy in [
        ("KeyLight", (2.2, 2.5, 2.8), 180.0),
        ("FillLight", (-2.4, 1.6, 2.0), 90.0),
        ("RimLight", (0.0, -2.5, 2.4), 110.0),
    ]:
        ldata = bpy.data.lights.new(nm, type="AREA")
        ldata.energy = energy
        ldata.size = 1.5
        lobj = bpy.data.objects.new(nm, ldata)
        lobj.location = loc
        direction = Vector((0, 0, 0.7)) - Vector(loc)
        lobj.rotation_euler = direction.to_track_quat("-Z", "Y").to_euler()
        scene.collection.objects.link(lobj)


def render_contact_sheet(out_png: Path, pos: np.ndarray, step: int, fps: float) -> None:
    scene = bpy.context.scene
    cam_data = bpy.data.cameras.new("Cam")
    cam_data.lens = 45.0
    cam_obj = bpy.data.objects.new("Cam", cam_data)
    scene.collection.objects.link(cam_obj)
    scene.camera = cam_obj

    N_anim = scene.frame_end
    timestamps_frac = [0.02, 0.22, 0.45, 0.68, 0.85, 0.96]
    mid_z = float(np.clip(np.median(pos[:, 0, 2]), 0.35, 1.05))
    target = Vector((0.0, 0.0, mid_z))

    views = [
        ("Front", Vector((0.0, 2.35, mid_z + 0.35))),
        ("Side",  Vector((2.35, 0.0, mid_z + 0.25))),
        ("3_4",   Vector((1.75, 1.75, mid_z + 0.55))),
    ]

    tmp_dir = out_png.parent / "_blender_tiles"
    tmp_dir.mkdir(parents=True, exist_ok=True)
    tile_paths = []

    for frac in timestamps_frac:
        f_idx = max(1, min(N_anim, int(round(1 + frac * (N_anim - 1)))))
        scene.frame_set(f_idx)
        row_paths = []
        for vname, loc in views:
            cam_obj.location = loc
            cam_obj.rotation_euler = (target - loc).to_track_quat("-Z", "Y").to_euler()
            p_tile = tmp_dir / f"f{f_idx:04d}_{vname}.png"
            scene.render.filepath = str(p_tile)
            bpy.ops.render.render(write_still=True)
            row_paths.append(p_tile)
        tile_paths.append(row_paths)

    # Assemble 6x3 sheet natively with Blender Image API + numpy (zero external PIL needed!)
    first_im = bpy.data.images.load(str(tile_paths[0][0]))
    tw, th = first_im.size[0], first_im.size[1]
    bpy.data.images.remove(first_im)
    nrows, ncols = len(tile_paths), 3
    canvas = np.zeros((nrows * th, ncols * tw, 4), dtype=np.float32)
    for r, row in enumerate(tile_paths):
        # Blender images are bottom-up, so row 0 goes at the top (highest y)
        y0 = (nrows - 1 - r) * th
        for c, p_tile in enumerate(row):
            im = bpy.data.images.load(str(p_tile))
            px = np.array(im.pixels[:], dtype=np.float32).reshape(th, tw, 4)
            canvas[y0 : y0 + th, c * tw : (c + 1) * tw, :] = px
            bpy.data.images.remove(im)

    out_png.parent.mkdir(parents=True, exist_ok=True)
    sheet_im = bpy.data.images.new("ContactSheet", width=ncols * tw, height=nrows * th, alpha=False)
    sheet_im.pixels.foreach_set(canvas.ravel())
    sheet_im.filepath_raw = str(out_png)
    sheet_im.file_format = "PNG"
    sheet_im.save()
    bpy.data.images.remove(sheet_im)
    print(f"Saved Blender 3D clay verification sheet: {out_png}", flush=True)


def main() -> None:
    argv = sys.argv[sys.argv.index("--") + 1 :] if "--" in sys.argv else []
    # Usage: blender --background --python blender_somax_scene.py -- out.blend out.png step npz0 [npz1 ...]
    out_blend = Path(argv[0])
    out_png = Path(argv[1])
    step = int(argv[2])
    npz_paths = [Path(p) for p in argv[3:]]

    clear_scene()
    setup_studio_scene()
    colors = [
        (0.32, 0.55, 0.85, 1.0),  # Actor 0: clean studio blue clay
        (0.85, 0.42, 0.55, 1.0),  # Actor 1: clean studio rose clay
        (0.45, 0.78, 0.48, 1.0),
    ]
    shared_yaw, shared_center = None, None
    pos0, fps0 = None, 30.0
    for ai, npz_p in enumerate(npz_paths):
        _, pos, fps, yaw, ctr = build_somax_armature(
            npz_p, f"Actor{ai}_SOMAX", colors[ai % len(colors)],
            step=step, shared_yaw=shared_yaw, shared_center_xy=shared_center,
        )
        if ai == 0:
            shared_yaw, shared_center, pos0, fps0 = yaw, ctr, pos, fps

    out_blend.parent.mkdir(parents=True, exist_ok=True)
    bpy.ops.wm.save_as_mainfile(filepath=str(out_blend))
    print(f"Saved editable Blender scene ({len(npz_paths)} actors): {out_blend}", flush=True)
    render_contact_sheet(out_png, pos0, step, fps0)


if __name__ == "__main__":
    main()
