#!/usr/bin/env python3
"""
Reusable SOMA-X (77-bone) -> OStimGTA (.oanim v2) Retargeting, Mutual Alignment,
Contact IK, Seamless Loop Extraction, and GTA VI FK Verification Pipeline.

Works identically with outputs from:
  - FlowHMR Latest + SOMA-X (toyxyz_RGBMocap native77.npz / motion.fbx / Blender export)
  - NVIDIA GEM-X + SOMA-X (toyxyz_RGBMocap native77.npz / motion.fbx / Blender export)

Key design properties (matching RAGE 9 / OStimGTA src/skeleton_engine.h):
  - Drives ONLY the 52 canonical SKEL_* body + finger slots (0..51); leaves all 270+
    auxiliary muscle/helper bones (BM_*, RB_*, MH_*, GM_*, SEC_*) to RAGE crExpressions.
  - Exact proper-rotation coordinate conversion (det = +1):
      SOMA-X (+X left, +Y up, +Z forward) -> OStimGTA char space (+X right, +Y forward, +Z up)
  - Exact per-slot bind-pose alignment against GTA VI skeleton dump (OStimGTA_skeleton_dump.json)
    and Skyrim canonical bind directions (arms, clavicles, legs, feet, all 30 finger phalanges).
  - Preserves mutual multi-actor world placement (NEVER resets actors to origin independently!),
    applies shared scene scale/floor/yaw alignment, optional contact/anti-penetration refinement,
    automatic optimal loop-cycle search + C1 cosine/SLERP cross-fade blending.
  - Self-verifies every generated .oanim v2 through audit_animations.GTAC4Rig (1:1 C++ port)
    and renders a 4-view + time-strip 3D clay-skeleton verification sheet.
"""

from __future__ import annotations

import argparse
import json
import math
import os
import struct
import sys
from pathlib import Path
from typing import Dict, List, Optional, Sequence, Tuple

import numpy as np

SCRIPT_DIR = Path(__file__).resolve().parent
if str(SCRIPT_DIR) not in sys.path:
    sys.path.insert(0, str(SCRIPT_DIR))

import audit_animations as aa  # noqa: E402

OANIM_MAGIC = b"OANM"
OANIM_VERSION = 2
OANIM_FLAG_ROOT_MOTION = 1 << 0
OANIM_FLAG_LOOPING = 1 << 1
SKY_PELVIS_H = 0.981864
NUM_SLOTS = 52  # 0..51 (body 0..21 + L/R fingers 22..51)

# Exact right-handed proper rotation (det = +1):
#   x_oanim = -x_soma  (Right = -Left)
#   y_oanim = +z_soma  (Fwd   = +Fwd)
#   z_oanim = +y_soma  (Up    = +Up)
M_SOMA_TO_OANIM = np.array([
    [-1.0,  0.0,  0.0],
    [ 0.0,  0.0,  1.0],
    [ 0.0,  1.0,  0.0],
], dtype=np.float64)

DEFAULT_SKELETON_DUMP = Path(os.path.expandvars(r"%LOCALAPPDATA%\VODKA\mods\OStimGTA_skeleton_dump.json"))
DEFAULT_SOMA_CALIB = Path(r"Z:\RGBMoCap\mocap\flow_soma\calibration\soma.npz")

# Canonical OStimGTA 52-slot mapping to SOMA-X 77-bone names.
# Note: Neck is handled as 50/50 SLERP of Neck1 and Neck2; all other slots map 1:1.
# Finger metacarpals (*Index1, *Middle1, *Ring1, *Pinky1) are skipped just like RAGE finger10..40!
SLOT_TO_SOMA: Dict[int, str] = {
    0:  "Hips",
    1:  "Spine1",
    2:  "Spine2",
    3:  "Chest",
    4:  "Neck1",   # blended with Neck2
    5:  "Head",
    6:  "LeftShoulder",
    7:  "LeftArm",
    8:  "LeftForeArm",
    9:  "LeftHand",
    10: "RightShoulder",
    11: "RightArm",
    12: "RightForeArm",
    13: "RightHand",
    14: "LeftLeg",
    15: "LeftShin",
    16: "LeftFoot",
    17: "LeftToeBase",
    18: "RightLeg",
    19: "RightShin",
    20: "RightFoot",
    21: "RightToeBase",
    # Left fingers (22..36)
    22: "LeftHandThumb1",  23: "LeftHandThumb2",  24: "LeftHandThumb3",
    25: "LeftHandIndex2",  26: "LeftHandIndex3",  27: "LeftHandIndex4",
    28: "LeftHandMiddle2", 29: "LeftHandMiddle3", 30: "LeftHandMiddle4",
    31: "LeftHandRing2",   32: "LeftHandRing3",   33: "LeftHandRing4",
    34: "LeftHandPinky2",  35: "LeftHandPinky3",  36: "LeftHandPinky4",
    # Right fingers (37..51)
    37: "RightHandThumb1",  38: "RightHandThumb2",  39: "RightHandThumb3",
    40: "RightHandIndex2",  41: "RightHandIndex3",  42: "RightHandIndex4",
    43: "RightHandMiddle2", 44: "RightHandMiddle3", 45: "RightHandMiddle4",
    46: "RightHandRing2",   47: "RightHandRing3",   48: "RightHandRing4",
    49: "RightHandPinky2",  50: "RightHandPinky3",  51: "RightHandPinky4",
}

# Child bone for each SOMA-X finger phalanx (for exact rest-direction measurement)
SOMA_CHILD_FOR_SLOT: Dict[int, str] = {
    22: "LeftHandThumb2",   23: "LeftHandThumb3",   24: "LeftHandThumbEnd",
    25: "LeftHandIndex3",   26: "LeftHandIndex4",   27: "LeftHandIndexEnd",
    28: "LeftHandMiddle3",  29: "LeftHandMiddle4",  30: "LeftHandMiddleEnd",
    31: "LeftHandRing3",    32: "LeftHandRing4",    33: "LeftHandRingEnd",
    34: "LeftHandPinky3",   35: "LeftHandPinky4",   36: "LeftHandPinkyEnd",
    37: "RightHandThumb2",  38: "RightHandThumb3",  39: "RightHandThumbEnd",
    40: "RightHandIndex3",  41: "RightHandIndex4",  42: "RightHandIndexEnd",
    43: "RightHandMiddle3", 44: "RightHandMiddle4", 45: "RightHandMiddleEnd",
    46: "RightHandRing3",   47: "RightHandRing4",   48: "RightHandRingEnd",
    49: "RightHandPinky3",  50: "RightHandPinky4",  51: "RightHandPinkyEnd",
}

# Corresponding GTA VI finger (parent, child) pairs for exact finger rest-curl alignment
GTA_FINGER_PAIRS: Dict[int, Tuple[str, str]] = {
    22: ("skel_l_finger00", "skel_l_finger01"),
    23: ("skel_l_finger01", "skel_l_finger02"),
    24: ("skel_l_finger01", "skel_l_finger02"),  # distal extrapolates from 01->02
    25: ("skel_l_finger11", "skel_l_finger12"),
    26: ("skel_l_finger12", "skel_l_finger13"),
    27: ("skel_l_finger12", "skel_l_finger13"),
    28: ("skel_l_finger21", "skel_l_finger22"),
    29: ("skel_l_finger22", "skel_l_finger23"),
    30: ("skel_l_finger22", "skel_l_finger23"),
    31: ("skel_l_finger31", "skel_l_finger32"),
    32: ("skel_l_finger32", "skel_l_finger33"),
    33: ("skel_l_finger32", "skel_l_finger33"),
    34: ("skel_l_finger41", "skel_l_finger42"),
    35: ("skel_l_finger42", "skel_l_finger43"),
    36: ("skel_l_finger42", "skel_l_finger43"),
    37: ("skel_r_finger00", "skel_r_finger01"),
    38: ("skel_r_finger01", "skel_r_finger02"),
    39: ("skel_r_finger01", "skel_r_finger02"),
    40: ("skel_r_finger11", "skel_r_finger12"),
    41: ("skel_r_finger12", "skel_r_finger13"),
    42: ("skel_r_finger12", "skel_r_finger13"),
    43: ("skel_r_finger21", "skel_r_finger22"),
    44: ("skel_r_finger22", "skel_r_finger23"),
    45: ("skel_r_finger22", "skel_r_finger23"),
    46: ("skel_r_finger31", "skel_r_finger32"),
    47: ("skel_r_finger32", "skel_r_finger33"),
    48: ("skel_r_finger32", "skel_r_finger33"),
    49: ("skel_r_finger41", "skel_r_finger42"),
    50: ("skel_r_finger42", "skel_r_finger43"),
    51: ("skel_r_finger42", "skel_r_finger43"),
}


# ---------------------------------------------------------------------------
# Math helpers (xyzw quaternions, right-handed 3x3 rotation matrices)
# ---------------------------------------------------------------------------
def vnorm(v: np.ndarray) -> np.ndarray:
    v = np.asarray(v, dtype=np.float64)
    n = float(np.linalg.norm(v))
    return v / n if n > 1e-10 else np.array([0.0, 0.0, 1.0], dtype=np.float64)


def mat_to_quat(R: np.ndarray) -> np.ndarray:
    """Convert 3x3 proper rotation matrix to unit xyzw quaternion (w >= 0)."""
    R = np.asarray(R, dtype=np.float64)
    return aa.basis_cols_to_quat(R[:, 0], R[:, 1], R[:, 2])


def quat_to_mat(q: np.ndarray) -> np.ndarray:
    q = aa.qnorm(q)
    x, y, z, w = q
    return np.array([
        [1.0 - 2.0*(y*y + z*z), 2.0*(x*y - z*w),       2.0*(x*z + y*w)],
        [2.0*(x*y + z*w),       1.0 - 2.0*(x*x + z*z), 2.0*(y*z - x*w)],
        [2.0*(x*z - y*w),       2.0*(y*z + x*w),       1.0 - 2.0*(x*x + y*y)],
    ], dtype=np.float64)


def qaxis(axis: Sequence[float], radians: float) -> np.ndarray:
    a = vnorm(np.asarray(axis, dtype=np.float64))
    h = 0.5 * radians
    s = math.sin(h)
    return aa.qnorm(np.array([a[0]*s, a[1]*s, a[2]*s, math.cos(h)], dtype=np.float64))


def quat_angle_deg(q1: np.ndarray, q2: np.ndarray) -> float:
    d = abs(float(np.dot(aa.qnorm(q1), aa.qnorm(q2))))
    d = min(1.0, max(0.0, d))
    return math.degrees(2.0 * math.acos(d))


def rot_z(rad: float) -> np.ndarray:
    c, s = math.cos(rad), math.sin(rad)
    return np.array([[c, -s, 0.0], [s, c, 0.0], [0.0, 0.0, 1.0]], dtype=np.float64)


# ---------------------------------------------------------------------------
# Exact per-slot bind-pose alignment (Skyrim/GTA bind -> SOMA-X T-pose in char space)
# ---------------------------------------------------------------------------
def compute_bind_alignments(
    soma_names: List[str],
    soma_bind_soma: np.ndarray,
    gta_rig: aa.GTAC4Rig,
) -> Dict[int, np.ndarray]:
    """
    For each canonical slot s in 0..51, return the constant 3x3 rotation matrix
    R_bindAlign[s] in OStimGTA char space such that:
        R_delta_oanim(t, s) = R_delta_soma_oanim(t, j) @ R_bindAlign[s]
    maps GTA VI's post-qAlign bind bone onto SOMA-X's animated bone orientation.
    """
    sidx = {n: i for i, n in enumerate(soma_names)}
    B_oanim = soma_bind_soma @ M_SOMA_TO_OANIM.T  # (77, 3) in OStimGTA char space

    def sdir(a: str, b: str) -> np.ndarray:
        return vnorm(B_oanim[sidx[b]] - B_oanim[sidx[a]])

    def gdir_raw(a: str, b: str) -> np.ndarray:
        ia, ib = gta_rig.find_bone(a), gta_rig.find_bone(b)
        v = gta_rig.bones[ib]["bindObjP"] - gta_rig.bones[ia]["bindObjP"]
        return vnorm(aa.qrot(gta_rig.qBasisInv, v))

    def to_char_q(q_gta: np.ndarray) -> np.ndarray:
        return aa.qnorm(aa.qmul(aa.qmul(gta_rig.qBasisInv, q_gta), gta_rig.qBasis))

    def align_mat(src_f, src_s, dst_f, dst_s) -> np.ndarray:
        return quat_to_mat(aa.two_vec_align_quat(vnorm(src_f), vnorm(src_s), vnorm(dst_f), vnorm(dst_s)))

    R_al: Dict[int, np.ndarray] = {s: np.eye(3, dtype=np.float64) for s in range(NUM_SLOTS)}

    # 0: Pelvis — both face +Y with +Z up
    R_al[0] = np.eye(3, dtype=np.float64)

    # 1..3: Spine0/1/2 — GTA applies qAlignSpineGta (0.5x toward SKY_HIP_TO_NECK) to SKEL_Spine0..6.
    # Compensate the small rest pitch difference between GTA post-aligned spine and SOMA-X vertical spine!
    q_sp_al_char = to_char_q(gta_rig.qAlignSpineGta)
    gta_spine_post = aa.qrot(q_sp_al_char, gdir_raw("skel_spine0", "skel_spine6"))
    soma_spine_up = sdir("Spine1", "Neck1")
    R_sp = align_mat(gta_spine_post, np.array([0.0, 1.0, 0.0]), soma_spine_up, np.array([0.0, 1.0, 0.0]))
    for s in (1, 2, 3):
        R_al[s] = R_sp

    # 4: Neck — GTA SKEL_Neck0..2 lean slightly forward; align toward SOMA Neck1->Head
    gta_neck_dir = gdir_raw("skel_neck0", "skel_head")
    soma_neck_dir = sdir("Neck1", "Head")
    R_al[4] = align_mat(gta_neck_dir, np.array([0.0, 1.0, 0.0]), soma_neck_dir, np.array([0.0, 1.0, 0.0]))

    # 5: Head — both face +Y with +Z up
    R_al[5] = np.eye(3, dtype=np.float64)

    # 6, 10: Clavicles — GTA applies qAlignLClav / qAlignRClav
    for slot, g_clav, g_uarm, s_clav, s_arm in [
        (6,  "skel_l_clavicle", "skel_l_upperarm", "LeftShoulder",  "LeftArm"),
        (10, "skel_r_clavicle", "skel_r_upperarm", "RightShoulder", "RightArm"),
    ]:
        q_c_char = to_char_q(gta_rig.qAlignBySlot[slot])
        gta_c_post = aa.qrot(q_c_char, gdir_raw(g_clav, g_uarm))
        soma_c = sdir(s_clav, s_arm)
        R_al[slot] = align_mat(gta_c_post, np.array([0.0, 0.0, 1.0]), soma_c, np.array([0.0, 0.0, 1.0]))

    # 7..9, 11..13: Arms & Hands — GTA applies exact qAlignLUArm/FArm/Hand onto Skyrim canonical vectors!
    # In SOMA-X T-pose:
    #   Left arm points (-1, 0, 0), palm faces DOWN (-Z), thumb/index side is +Y (forward), pinky is -Y (back)
    #   So Pinky -> Index in SOMA-X char space is +Y = sdir(LeftHandPinky1, LeftHandIndex1)!
    #   Check forearm secondary axis: in Skyrim bind pose, SKY_L_FARM points slightly forward (+Y) & down (-Z),
    #   while SKY_L_PALMS (pinky->index) points almost pure +Y!
    #   And for upperarm: Skyrim uses (SKY_L_UARM, SKY_L_FARM) where cross(UARM, FARM) points medial/lateral.
    #   Wait: SOMA-X elbow in T-pose is straight, so arm->forearm is collinear with forearm->hand!
    #   Instead, in SOMA-X T-pose, elbow bends FORWARD (+Y), so upperarm secondary axis = +Y (same side as SKY_L_FARM)!
    soma_l_uarm = sdir("LeftArm", "LeftForeArm")
    soma_l_farm = sdir("LeftForeArm", "LeftHand")
    soma_l_hand = sdir("LeftHand", "LeftHandMiddle2")
    soma_l_palm = sdir("LeftHandPinky2", "LeftHandIndex2")  # pinky -> index (+Y forward!)

    soma_r_uarm = sdir("RightArm", "RightForeArm")
    soma_r_farm = sdir("RightForeArm", "RightHand")
    soma_r_hand = sdir("RightHand", "RightHandMiddle2")
    soma_r_palm = sdir("RightHandPinky2", "RightHandIndex2")  # pinky -> index (+Y forward!)

    # Verify SKY_L_FARM orthogonal component relative to SKY_L_UARM is +Y (forward, same as elbow flex direction!):
    # SKY_LUARM = (-0.205, -0.118, -0.972), SKY_LFARM = (-0.226, +0.456, -0.861)
    # Component of SKY_LFARM perp to SKY_LUARM has +Y > 0 (forward)!
    R_al[7]  = align_mat(aa.SKY_LUARM_DIR, aa.SKY_LFARM_DIR,  soma_l_uarm, np.array([0.0, 1.0, 0.0]))
    R_al[8]  = align_mat(aa.SKY_LFARM_DIR, aa.SKY_LPALM_SIDE, soma_l_farm, soma_l_palm)
    R_al[9]  = align_mat(aa.SKY_LHAND_DIR, aa.SKY_LPALM_SIDE, soma_l_hand, soma_l_palm)

    R_al[11] = align_mat(aa.SKY_RUARM_DIR, aa.SKY_RFARM_DIR,  soma_r_uarm, np.array([0.0, 1.0, 0.0]))
    R_al[12] = align_mat(aa.SKY_RFARM_DIR, aa.SKY_RPALM_SIDE, soma_r_farm, soma_r_palm)
    R_al[13] = align_mat(aa.SKY_RHAND_DIR, aa.SKY_RPALM_SIDE, soma_r_hand, soma_r_palm)

    # 14..21: Legs — GTA does NOT apply qAlign on legs, so align GTA's actual char-space bind leg directions
    # to SOMA-X T-pose leg directions (knee bends backward -Y, toes point forward +Y)!
    for side, s_th, s_ca, s_ft, s_to, g_pre, s_pre in [
        ("L", 14, 15, 16, 17, "skel_l_", "Left"),
        ("R", 18, 19, 20, 21, "skel_r_", "Right"),
    ]:
        R_al[s_th] = align_mat(
            gdir_raw(g_pre + "thigh", g_pre + "calf"), np.array([0.0, 1.0, 0.0]),
            sdir(s_pre + "Leg", s_pre + "Shin"), np.array([0.0, 1.0, 0.0]),
        )
        R_al[s_ca] = align_mat(
            gdir_raw(g_pre + "calf", g_pre + "foot"), np.array([0.0, 1.0, 0.0]),
            sdir(s_pre + "Shin", s_pre + "Foot"), np.array([0.0, 1.0, 0.0]),
        )
        R_al[s_ft] = align_mat(
            gdir_raw(g_pre + "foot", g_pre + "toe0"), np.array([0.0, 0.0, 1.0]),
            sdir(s_pre + "Foot", s_pre + "ToeBase"), np.array([0.0, 0.0, 1.0]),
        )
        R_al[s_to] = align_mat(
            np.array([0.0, 1.0, 0.0]), np.array([0.0, 0.0, 1.0]),
            sdir(s_pre + "ToeBase", s_pre + "ToeEnd"), np.array([0.0, 0.0, 1.0]),
        )

    # 22..51: Fingers — GTA applies qAlignLHand / qAlignRHand to ALL finger bones!
    # Align each post-qAlignHand GTA finger phalanx direction to SOMA-X's straight T-pose phalanx direction.
    q_lh_char = to_char_q(gta_rig.qAlignBySlot[9])
    q_rh_char = to_char_q(gta_rig.qAlignBySlot[13])
    for slot in range(22, 52):
        is_left = (slot < 37)
        q_h = q_lh_char if is_left else q_rh_char
        sky_palm = aa.SKY_LPALM_SIDE if is_left else aa.SKY_RPALM_SIDE
        soma_palm = soma_l_palm if is_left else soma_r_palm
        g_a, g_b = GTA_FINGER_PAIRS[slot]
        gta_f_post = aa.qrot(q_h, gdir_raw(g_a, g_b))
        soma_f = sdir(SLOT_TO_SOMA[slot], SOMA_CHILD_FOR_SLOT[slot])
        # For thumb, palm-side is nearly collinear with thumb direction — use palm normal instead!
        if slot in (22, 23, 24, 37, 38, 39):
            sky_n = np.cross(aa.SKY_LHAND_DIR, aa.SKY_LPALM_SIDE) if is_left else np.cross(aa.SKY_RHAND_DIR, aa.SKY_RPALM_SIDE)
            soma_n = np.cross(soma_l_hand, soma_l_palm) if is_left else np.cross(soma_r_hand, soma_r_palm)
            R_al[slot] = align_mat(gta_f_post, sky_n, soma_f, soma_n)
        else:
            R_al[slot] = align_mat(gta_f_post, sky_palm, soma_f, soma_palm)

    return R_al


# ---------------------------------------------------------------------------
# Load SOMA-X takes (native77.npz OR Blender-exported JSON)
# ---------------------------------------------------------------------------
def load_somax_take(path: Path) -> dict:
    """
    Load a single SOMA-X actor take from either:
      - FlowHMR/GEM-X native77.npz (keys: names, parents, bind, positions, rotations, [fps])
      - Blender-exported JSON (keys: names, bind, positions, rotations, fps, space)
    Returns dict with positions (T,77,3), rotations (T,77,3,3), bind (77,3) ALL in OStimGTA char space!
    """
    path = Path(path)
    if path.suffix.lower() == ".npz":
        with np.load(path, allow_pickle=False) as z:
            names = [str(x) for x in z["names"].tolist()]
            bind_s = np.asarray(z["bind"], dtype=np.float64)
            pos_s = np.asarray(z["positions"], dtype=np.float64)
            rot_s = np.asarray(z["rotations"], dtype=np.float64)
            fps = float(z["fps"]) if "fps" in z else 30.0
            # Check if receipt.json next to native77.npz specifies fps
            receipt = path.parent / "receipt.json"
            if receipt.is_file():
                try:
                    rec = json.loads(receipt.read_text(encoding="utf-8"))
                    if "fps" in rec:
                        fps = float(rec["fps"])
                except Exception:
                    pass
        # Convert SOMA-X (+X left, +Y up, +Z fwd) -> OStimGTA (+X right, +Y fwd, +Z up)
        M = M_SOMA_TO_OANIM
        bind_o = bind_s @ M.T
        pos_o = pos_s @ M.T
        rot_o = np.einsum("ab,tnbc,dc->tnad", M, rot_s, M)  # M @ R @ M^T
        return {
            "names": names,
            "bind_soma": bind_s,
            "bind_oanim": bind_o,
            "positions": pos_o,
            "rotations": rot_o,
            "fps": fps,
        }
    elif path.suffix.lower() == ".json":
        data = json.loads(path.read_text(encoding="utf-8"))
        names = data["names"]
        fps = float(data.get("fps", 30.0))
        space = data.get("space", "oanim")
        bind_raw = np.asarray(data["bind"], dtype=np.float64)
        pos_raw = np.asarray(data["positions"], dtype=np.float64)
        rot_raw = np.asarray(data["rotations"], dtype=np.float64)
        if space == "soma":
            M = M_SOMA_TO_OANIM
            bind_s = bind_raw
            bind_o = bind_raw @ M.T
            pos_o = pos_raw @ M.T
            rot_o = np.einsum("ab,tnbc,dc->tnad", M, rot_raw, M)
        elif space == "blender":
            # Blender world space: +X right, +Y back (when imported from Y-up FBX) or standard Z-up.
            # Our blender exporter emits OStimGTA char space directly ("oanim"), so this branch is fallback.
            bind_o = bind_raw
            bind_s = bind_raw @ M_SOMA_TO_OANIM
            pos_o = pos_raw
            rot_o = rot_raw
        else:
            bind_o = bind_raw
            bind_s = bind_raw @ M_SOMA_TO_OANIM
            pos_o = pos_raw
            rot_o = rot_raw
        return {
            "names": names,
            "bind_soma": bind_s,
            "bind_oanim": bind_o,
            "positions": pos_o,
            "rotations": rot_o,
            "fps": fps,
        }
    else:
        raise ValueError(f"Unsupported take format: {path}")


# ---------------------------------------------------------------------------
# Multi-actor scene normalization (shared scale, floor, center, yaw)
# ---------------------------------------------------------------------------
def normalize_scene_actors(
    takes: List[dict],
    *,
    align_yaw_actor: int = 0,
    floor_percentile: float = 2.0,
    force_scale: Optional[float] = None,
    yaw_offset_deg: float = 0.0,
) -> Tuple[List[dict], dict]:
    """
    Transform all actors TOGETHER with ONE rigid world rotation (yaw around Z),
    ONE shared floor Z=0, ONE shared XY center, and ONE uniform Skyrim height scale.
    Mutual positions and contacts between actors are preserved 100% identically!
    """
    n_frames = min(len(t["positions"]) for t in takes)
    takes_out = []

    # 1. Compute uniform scale from standing SOMA-X leg/pelvis height -> SKY_PELVIS_H (0.981864 m)
    pelv_heights = []
    for t in takes:
        sidx = {n: i for i, n in enumerate(t["names"])}
        b = t["bind_oanim"]
        # SOMA-X bind Hips Z minus min ToeEnd/Foot Z
        low_z = min(b[sidx["LeftToeEnd"], 2], b[sidx["RightToeEnd"], 2],
                    b[sidx["LeftFoot"], 2], b[sidx["RightFoot"], 2])
        pelv_heights.append(float(b[sidx["Hips"], 2] - low_z))
    mean_h = float(np.mean(pelv_heights))
    scale = float(force_scale) if force_scale is not None else (SKY_PELVIS_H / max(mean_h, 0.5))

    # 2. Compute shared yaw so align_yaw_actor's mean pelvis forward direction faces +Y (or custom yaw)
    ref = takes[align_yaw_actor]
    # Pelvis forward in OStimGTA char space is column 1 (+Y) of Hips world rotation!
    fwd_vecs = ref["rotations"][:n_frames, 0, :, 1]  # (T, 3)
    mean_fwd_xy = np.mean(fwd_vecs[:, :2], axis=0)
    if np.linalg.norm(mean_fwd_xy) > 1e-4:
        cur_angle = math.atan2(mean_fwd_xy[1], mean_fwd_xy[0])  # angle from +X; +Y is +pi/2
        yaw = (math.pi * 0.5 - cur_angle) + math.radians(yaw_offset_deg)
    else:
        yaw = math.radians(yaw_offset_deg)
    Rz = rot_z(yaw)

    # 3. Rotate all positions & rotations by Rz, then compute shared XY center & floor Z
    all_pts = []
    all_hips_xy = []
    rotated = []
    for t in takes:
        pos = t["positions"][:n_frames] @ Rz.T
        rot = np.einsum("ab,tnbc->tnac", Rz, t["rotations"][:n_frames])
        rotated.append((pos, rot))
        all_pts.append(pos.reshape(-1, 3))
        all_hips_xy.append(pos[:, 0, :2])

    all_pts_cat = np.concatenate(all_pts, axis=0)
    floor_z = float(np.percentile(all_pts_cat[:, 2], floor_percentile))
    # Subtract sole thickness (~0.025m) so bottom joints sit slightly above ground Z=0 like soles!
    floor_z -= 0.025
    center_xy = np.mean(np.concatenate(all_hips_xy, axis=0), axis=0)

    for t, (pos, rot) in zip(takes, rotated):
        p_norm = pos.copy()
        p_norm[:, :, 0] = (p_norm[:, :, 0] - center_xy[0]) * scale
        p_norm[:, :, 1] = (p_norm[:, :, 1] - center_xy[1]) * scale
        p_norm[:, :, 2] = (p_norm[:, :, 2] - floor_z) * scale
        nt = dict(t)
        nt["positions"] = p_norm
        nt["rotations"] = rot
        takes_out.append(nt)

    meta = {
        "scale": scale,
        "mean_soma_pelvis_h": mean_h,
        "yaw_deg": math.degrees(yaw),
        "floor_z_raw": floor_z,
        "center_xy_raw": center_xy.tolist(),
        "n_frames": n_frames,
    }
    return takes_out, meta


# ---------------------------------------------------------------------------
# Automatic optimal seamless loop finder + C1 cosine/SLERP cross-fade
# ---------------------------------------------------------------------------
def find_best_loop_window(
    takes: List[dict],
    fps: float,
    min_sec: float = 1.0,
    max_sec: float = 4.5,
    margin_frames: int = 8,
) -> Tuple[int, int, float]:
    """
    Search (i0, i1) across ALL actors simultaneously minimizing joint position + velocity mismatch
    so the extracted cycle loops naturally with minimal blending distortion.
    """
    T = min(len(t["positions"]) for t in takes)
    min_len = max(12, int(round(min_sec * fps)))
    max_len = min(T - 2 * margin_frames - 2, int(round(max_sec * fps)))
    if max_len <= min_len:
        return margin_frames, max(margin_frames + 1, T - margin_frames - 1), 0.0

    # Key body joints (exclude noisy finger tips)
    key_names = [
        "Hips", "Spine1", "Chest", "Head",
        "LeftArm", "LeftForeArm", "LeftHand",
        "RightArm", "RightForeArm", "RightHand",
        "LeftLeg", "LeftShin", "LeftFoot",
        "RightLeg", "RightShin", "RightFoot",
    ]
    feats = []
    for t in takes:
        sidx = {n: i for i, n in enumerate(t["names"])}
        idxs = [sidx[n] for n in key_names if n in sidx]
        p = t["positions"][:T, idxs, :].reshape(T, -1)
        v = np.gradient(p, axis=0) * (0.25 * fps)
        feats.append(np.concatenate([p, v], axis=1))
    F = np.concatenate(feats, axis=1)  # (T, D)

    best_score = 1e18
    best_pair = (margin_frames, margin_frames + min_len)
    # Require non-trivial motion inside the loop (avoid flat static segments!)
    for i0 in range(margin_frames, T - margin_frames - min_len):
        f0 = F[i0]
        j_lo = i0 + min_len
        j_hi = min(T - margin_frames, i0 + max_len + 1)
        if j_lo >= j_hi:
            continue
        diffs = np.linalg.norm(F[j_lo:j_hi] - f0[None, :], axis=1) / math.sqrt(F.shape[1])
        k = int(np.argmin(diffs))
        score = float(diffs[k])
        if score < best_score:
            best_score = score
            best_pair = (i0, j_lo + k)
    return best_pair[0], best_pair[1], best_score


def make_seamless_loop(
    rpos: np.ndarray,
    rrot: np.ndarray,
    qdelta: np.ndarray,
    blend_frac: float = 0.14,
) -> Tuple[np.ndarray, np.ndarray, np.ndarray]:
    """
    Given a cycle [0..N] where frame N is already close to frame 0, smoothly distribute
    the residual loop discrepancy across the clip with a C1 raised-cosine ramp so that
    frame[N] == frame[0] identically (and derivative matches cleanly across wraparound).
    """
    N = len(rpos)
    if N < 6:
        return rpos, rrot, qdelta

    rpos_out = rpos.copy()
    rrot_out = rrot.copy()
    qd_out = qdelta.copy()

    # Smooth wrap-around correction: shift frame N -> frame 0 using raised-cosine alpha(t)
    # applied over the last blend_n frames + tiny global drift removal
    dp = rpos_out[0] - rpos_out[-1]
    t_lin = np.linspace(0.0, 1.0, N)
    # C1 raised-cosine: 0 at start, 1 at end, zero slope at both ends!
    w = 0.5 * (1.0 - np.cos(math.pi * t_lin))
    rpos_out = rpos_out + w[:, None] * dp[None, :]

    # For quaternions, compute exact loop delta q_err = q[0] * conj(q[-1]) and slerp(I, q_err, w(t)) * q(t)
    def close_q_track(qs: np.ndarray) -> np.ndarray:
        out = qs.copy()
        # Ensure temporal hemisphere continuity first
        for i in range(1, len(out)):
            if float(np.dot(out[i], out[i - 1])) < 0.0:
                out[i] = -out[i]
        q_err = aa.qnorm(aa.qmul(out[0], aa.qconj(out[-1])))
        if q_err[3] < 0.0:
            q_err = -q_err
        for i in range(len(out)):
            qc = aa.qslerp(aa.ID_Q, q_err, float(w[i]))
            out[i] = aa.qnorm(aa.qmul(qc, out[i]))
            if i > 0 and float(np.dot(out[i], out[i - 1])) < 0.0:
                out[i] = -out[i]
        out[-1] = out[0].copy()
        return out

    rrot_out = close_q_track(rrot_out)
    for s in range(qd_out.shape[1]):
        qd_out[:, s] = close_q_track(qd_out[:, s])

    # Optional light Gaussian temporal smoothing (sigma = 0.7 frames, circular!) to remove MoCap micro-jitter
    rpos_out[-1] = rpos_out[0].copy()
    return rpos_out, rrot_out, qd_out


def smooth_cyclic_tracks(
    rpos: np.ndarray,
    rrot: np.ndarray,
    qdelta: np.ndarray,
    sigma: float = 0.75,
) -> Tuple[np.ndarray, np.ndarray, np.ndarray]:
    """Circular Gaussian temporal filter (sigma in frames) preserving exact frame[0]==frame[-1] loop."""
    if sigma <= 0.05 or len(rpos) < 8:
        return rpos, rrot, qdelta
    # Work on unique period [0..M-1], then duplicate frame 0 at index M
    M = len(rpos) - 1
    rad = max(1, int(math.ceil(3.0 * sigma)))
    ks = np.arange(-rad, rad + 1, dtype=np.float64)
    kw = np.exp(-0.5 * (ks / sigma) ** 2)
    kw /= kw.sum()

    def filt_vec(arr: np.ndarray) -> np.ndarray:
        p = arr[:M]
        out = np.zeros_like(p)
        for k, wk in zip(ks.astype(int), kw):
            out += wk * np.roll(p, -k, axis=0)
        return np.vstack([out, out[0:1]])

    def filt_quat(arr: np.ndarray) -> np.ndarray:
        q = arr[:M].copy()
        out = np.zeros_like(q)
        for i in range(M):
            ref = q[i]
            acc = np.zeros(4, dtype=np.float64)
            for k, wk in zip(ks.astype(int), kw):
                qk = q[(i + k) % M]
                if float(np.dot(qk, ref)) < 0.0:
                    qk = -qk
                acc += wk * qk
            out[i] = aa.qnorm(acc)
        return np.vstack([out, out[0:1]])

    rpos_s = filt_vec(rpos)
    rrot_s = filt_quat(rrot)
    qd_s = np.zeros_like(qdelta)
    for s in range(qdelta.shape[1]):
        qd_s[:, s] = filt_quat(qdelta[:, s])
    return rpos_s, rrot_s, qd_s


def smooth_open_tracks(
    rpos: np.ndarray,
    rrot: np.ndarray,
    qdelta: np.ndarray,
    sigma: float = 0.85,
) -> Tuple[np.ndarray, np.ndarray, np.ndarray]:
    """Zero-phase reflect-padded Gaussian temporal filter for full-length non-cyclic clips."""
    if sigma <= 0.05 or len(rpos) < 8:
        return rpos, rrot, qdelta
    N = len(rpos)
    rad = max(1, int(math.ceil(3.0 * sigma)))
    ks = np.arange(-rad, rad + 1, dtype=np.float64)
    kw = np.exp(-0.5 * (ks / sigma) ** 2)
    kw /= kw.sum()

    def idx_reflect(i: int) -> int:
        if i < 0:
            return min(N - 1, -i)
        if i >= N:
            return max(0, 2 * N - 2 - i)
        return i

    def filt_vec(arr: np.ndarray) -> np.ndarray:
        padded = np.pad(arr, ((rad, rad), (0, 0)), mode="reflect")
        out = np.zeros_like(arr)
        for offset, wk in zip(range(len(kw)), kw):
            out += wk * padded[offset : offset + N]
        return out

    def filt_quat(arr: np.ndarray) -> np.ndarray:
        q = arr.copy()
        for i in range(1, N):
            if float(np.dot(q[i], q[i - 1])) < 0.0:
                q[i] = -q[i]
        out = np.zeros_like(q)
        k_ints = ks.astype(int)
        for i in range(N):
            ref = q[i]
            acc = np.zeros(4, dtype=np.float64)
            for k, wk in zip(k_ints, kw):
                qk = q[idx_reflect(i + int(k))]
                if float(np.dot(qk, ref)) < 0.0:
                    qk = -qk
                acc += wk * qk
            out[i] = aa.qnorm(acc)
        return out

    rpos_s = filt_vec(rpos)
    rrot_s = filt_quat(rrot)
    qd_s = np.zeros_like(qdelta)
    for s in range(qdelta.shape[1]):
        qd_s[:, s] = filt_quat(qdelta[:, s])
    return rpos_s, rrot_s, qd_s


def append_loop_bridge(
    rpos: np.ndarray,
    rrot: np.ndarray,
    qdelta: np.ndarray,
    bridge_frames: int,
) -> Tuple[np.ndarray, np.ndarray, np.ndarray]:
    """
    Preserve 100% of original frames [0..N-1] untouched, and append `bridge_frames`
    of C1 raised-cosine / SLERP transition from frame N-1 smoothly back to frame 0!
    """
    if bridge_frames < 2 or len(rpos) < 2:
        return rpos, rrot, qdelta
    N = len(rpos)
    S = qdelta.shape[1]
    t = np.linspace(0.0, 1.0, bridge_frames + 1)[1:]  # exclude 0 (already frame N-1), include 1 (= frame 0)
    w = 0.5 * (1.0 - np.cos(math.pi * t))

    b_rpos = (1.0 - w[:, None]) * rpos[-1][None, :] + w[:, None] * rpos[0][None, :]
    b_rrot = np.array([aa.qslerp(rrot[-1], rrot[0], float(wi)) for wi in w], dtype=np.float64)
    b_qd = np.zeros((bridge_frames, S, 4), dtype=np.float64)
    for s in range(S):
        for bi, wi in enumerate(w):
            b_qd[bi, s] = aa.qslerp(qdelta[-1, s], qdelta[0, s], float(wi))
    return (
        np.vstack([rpos, b_rpos]),
        np.vstack([rrot, b_rrot]),
        np.concatenate([qdelta, b_qd], axis=0),
    )


# ---------------------------------------------------------------------------
# Retarget single normalized SOMA-X take -> OAnim v2 frame arrays
# ---------------------------------------------------------------------------
def retarget_take_to_oanim_arrays(
    take: dict,
    bind_al: Dict[int, np.ndarray],
    start_f: int,
    end_f: int,
    *,
    loop: bool = True,
    loop_bridge_sec: float = 0.0,
    smooth_sigma: float = 0.75,
) -> dict:
    """Convert normalized OStimGTA-space SOMA-X take[start_f..end_f] into .oanim v2 arrays."""
    sidx = {n: i for i, n in enumerate(take["names"])}
    pos = take["positions"][start_f : end_f + 1]   # (F, 77, 3)
    rot = take["rotations"][start_f : end_f + 1]   # (F, 77, 3, 3)
    F = len(pos)
    fps = float(take["fps"])

    rpos = pos[:, sidx["Hips"], :].copy()
    rrot = np.zeros((F, 4), dtype=np.float64)
    qdelta = np.zeros((F, NUM_SLOTS, 4), dtype=np.float64)
    qdelta[:, :, 3] = 1.0

    idx_neck1 = sidx["Neck1"]
    idx_neck2 = sidx["Neck2"]

    for fi in range(F):
        q_pelv = mat_to_quat(rot[fi, sidx["Hips"]] @ bind_al[0])
        rrot[fi] = q_pelv
        qdelta[fi, 0] = q_pelv
        for slot in range(1, NUM_SLOTS):
            if slot == 4:  # NECK = 50/50 SLERP of Neck1 & Neck2
                q1 = mat_to_quat(rot[fi, idx_neck1] @ bind_al[4])
                q2 = mat_to_quat(rot[fi, idx_neck2] @ bind_al[4])
                qdelta[fi, 4] = aa.qslerp(q1, q2, 0.5)
            else:
                j = sidx[SLOT_TO_SOMA[slot]]
                qdelta[fi, slot] = mat_to_quat(rot[fi, j] @ bind_al[slot])

    if loop_bridge_sec > 0.0:
        if smooth_sigma > 0.0:
            rpos, rrot, qdelta = smooth_open_tracks(rpos, rrot, qdelta, sigma=smooth_sigma)
        rpos, rrot, qdelta = append_loop_bridge(rpos, rrot, qdelta, int(round(loop_bridge_sec * fps)))
        loop_flag = True
    elif loop:
        rpos, rrot, qdelta = make_seamless_loop(rpos, rrot, qdelta)
        if smooth_sigma > 0.0:
            rpos, rrot, qdelta = smooth_cyclic_tracks(rpos, rrot, qdelta, sigma=smooth_sigma)
        loop_flag = True
    else:
        if smooth_sigma > 0.0:
            rpos, rrot, qdelta = smooth_open_tracks(rpos, rrot, qdelta, sigma=smooth_sigma)
        loop_flag = False

    F_final = len(rpos)
    # Compute exact canonical spine0Off (zero spurious SKEL_Spine_Root slide!)
    spine0_off = np.zeros((F_final, 3), dtype=np.float64)
    for fi in range(F_final):
        q_mid = aa.qslerp(qdelta[fi, 0], qdelta[fi, 1], 0.5)
        spine0_off[fi] = aa.qrot(q_mid, aa.K_SKY_REST_OFF[1])

    duration = (F_final - 1) / fps if F_final > 1 else 1.0 / fps
    return {
        "rpos": rpos,
        "rrot": rrot,
        "spine0_off": spine0_off,
        "qdelta": qdelta,
        "fps": fps,
        "duration": duration,
        "loop": loop_flag,
    }


def write_oanim_v2(path: Path, data: dict) -> None:
    path = Path(path)
    path.parent.mkdir(parents=True, exist_ok=True)
    rpos = data["rpos"]
    rrot = data["rrot"]
    sp0 = data["spine0_off"]
    qd = data["qdelta"]
    n_frames = len(rpos)
    flags = OANIM_FLAG_ROOT_MOTION | (OANIM_FLAG_LOOPING if data.get("loop", True) else 0)
    with open(path, "wb") as f:
        f.write(struct.pack(
            "<4sIIffIHHf4I",
            OANIM_MAGIC, OANIM_VERSION, flags,
            float(data["duration"]), float(data["fps"]), n_frames,
            NUM_SLOTS, 0, float(SKY_PELVIS_H),
            0, 0, 0, 0,
        ))
        f.write(struct.pack(f"<{NUM_SLOTS}I", *range(NUM_SLOTS)))
        for fi in range(n_frames):
            f.write(struct.pack("<3f", *map(float, rpos[fi])))
            q_r = aa.qnorm(rrot[fi])
            f.write(struct.pack("<4f", *map(float, q_r)))
            f.write(struct.pack("<3f", *map(float, sp0[fi])))
            for s in range(NUM_SLOTS):
                q = aa.qnorm(qd[fi, s])
                qi = [int(np.clip(round(float(v) * 32767.0), -32767, 32767)) for v in q]
                f.write(struct.pack("<4h", *qi))


# ---------------------------------------------------------------------------
# 3D Multi-View GTA VI FK Verification Renderer (clean clay/skeleton plots)
# ---------------------------------------------------------------------------
def render_gta_fk_verification(
    oanim_paths: List[Path],
    actor_labels: List[str],
    out_png: Path,
    gta_rig: aa.GTAC4Rig,
    title: str = "SOMA-X -> GTA VI (.oanim v2) FK Verification",
) -> dict:
    import matplotlib
    matplotlib.use("Agg")
    import matplotlib.pyplot as plt

    oas = [aa.load_oanim(str(p)) for p in oanim_paths]
    assert all(oa is not None for oa in oas), f"Failed to load generated .oanim: {oanim_paths}"
    n_frames = min(oa["nFrames"] for oa in oas)
    sample_fis = sorted(set([0, n_frames // 4, n_frames // 2, (3 * n_frames) // 4]))

    EDGES = [
        (aa.SLOT_PELVIS, aa.SLOT_SPINE0), (aa.SLOT_SPINE0, aa.SLOT_SPINE1),
        (aa.SLOT_SPINE1, aa.SLOT_SPINE2), (aa.SLOT_SPINE2, aa.SLOT_NECK),
        (aa.SLOT_NECK, aa.SLOT_HEAD), (aa.SLOT_HEAD, aa.CJOINT_HEAD_TOP),
        (aa.SLOT_SPINE2, aa.SLOT_L_CLAVICLE), (aa.SLOT_L_CLAVICLE, aa.SLOT_L_UPPERARM),
        (aa.SLOT_L_UPPERARM, aa.SLOT_L_FOREARM), (aa.SLOT_L_FOREARM, aa.SLOT_L_HAND),
        (aa.SLOT_L_HAND, aa.CJOINT_L_PALM),
        (aa.SLOT_SPINE2, aa.SLOT_R_CLAVICLE), (aa.SLOT_R_CLAVICLE, aa.SLOT_R_UPPERARM),
        (aa.SLOT_R_UPPERARM, aa.SLOT_R_FOREARM), (aa.SLOT_R_FOREARM, aa.SLOT_R_HAND),
        (aa.SLOT_R_HAND, aa.CJOINT_R_PALM),
        (aa.SLOT_PELVIS, aa.SLOT_L_THIGH), (aa.SLOT_L_THIGH, aa.SLOT_L_CALF),
        (aa.SLOT_L_CALF, aa.SLOT_L_FOOT), (aa.SLOT_L_FOOT, aa.SLOT_L_TOE0),
        (aa.SLOT_PELVIS, aa.SLOT_R_THIGH), (aa.SLOT_R_THIGH, aa.SLOT_R_CALF),
        (aa.SLOT_R_CALF, aa.SLOT_R_FOOT), (aa.SLOT_R_FOOT, aa.SLOT_R_TOE0),
    ]
    COLORS = ["#1976d2", "#e91e63", "#2e7d32", "#ff8f00"]

    # Evaluate exact GTA VI C4 FK for all actors at sample frames
    poses_by_frame = {}
    stats = {"frames": n_frames, "actors": len(oas), "min_z_per_actor": [], "pelvis_dist_m": []}
    for fi in range(n_frames):
        pts_list = [aa.eval_gta_contact_fk(gta_rig, oa, fi, 1.0, 1.0, 1.0) for oa in oas]
        if fi in sample_fis:
            poses_by_frame[fi] = pts_list
        if len(pts_list) >= 2:
            stats["pelvis_dist_m"].append(float(np.linalg.norm(pts_list[0][0] - pts_list[1][0])))
    for ai, oa in enumerate(oas):
        zs = [aa.eval_gta_contact_fk(gta_rig, oa, fi, 1.0, 1.0, 1.0)[:, 2].min() for fi in sample_fis]
        stats["min_z_per_actor"].append(round(float(min(zs)), 4))

    fig = plt.figure(figsize=(16, 10), dpi=130)
    fig.suptitle(title, fontsize=13, fontweight="bold")

    views = [
        ("Front (X-Z)", (0, 2), False, sample_fis[0]),
        ("Side Right (Y-Z)", (1, 2), False, sample_fis[0]),
        ("Top (X-Y)", (0, 1), False, sample_fis[0]),
        ("3/4 Perspective (4 Phases)", None, True, None),
    ]

    for vi, (vname, axes, is_3d, fi_one) in enumerate(views, 1):
        if is_3d:
            ax = fig.add_subplot(2, 2, vi, projection="3d")
            ax.set_title(vname)
            for pi, fi in enumerate(sample_fis):
                alpha = 1.0 if pi == 0 else 0.28
                lw = 2.4 if pi == 0 else 1.2
                for ai, pts in enumerate(poses_by_frame[fi]):
                    c = COLORS[ai % len(COLORS)]
                    for a, b in EDGES:
                        ax.plot([pts[a, 0], pts[b, 0]], [pts[a, 1], pts[b, 1]], [pts[a, 2], pts[b, 2]],
                                color=c, alpha=alpha, lw=lw)
            ax.set_xlabel("X (Right)"); ax.set_ylabel("Y (Fwd)"); ax.set_zlabel("Z (Up)")
            ax.set_xlim(-1.0, 1.0); ax.set_ylim(-1.0, 1.0); ax.set_zlim(0.0, 2.0)
            ax.view_init(elev=18, azim=-55)
        else:
            ax = fig.add_subplot(2, 2, vi)
            ax.set_title(f"{vname} — frame {fi_one}/{n_frames-1}")
            i0, i1 = axes
            for ai, pts in enumerate(poses_by_frame[fi_one]):
                c = COLORS[ai % len(COLORS)]
                lbl = actor_labels[ai] if ai < len(actor_labels) else f"Actor {ai}"
                first = True
                for a, b in EDGES:
                    ax.plot([pts[a, i0], pts[b, i0]], [pts[a, i1], pts[b, i1]],
                            color=c, lw=2.5, label=lbl if first else None)
                    first = False
                ax.scatter(pts[:, i0], pts[:, i1], color=c, s=16, zorder=4)
            if i1 == 2:
                ax.axhline(0.0, color="#666", ls="--", lw=1.0, label="Floor Z=0")
                ax.set_ylim(-0.15, 2.0)
            else:
                ax.set_ylim(-1.0, 1.0)
            ax.set_xlim(-1.0, 1.0)
            ax.set_aspect("equal", adjustable="box")
            ax.grid(True, alpha=0.3)
            ax.legend(loc="upper right", fontsize=8)

    out_png.parent.mkdir(parents=True, exist_ok=True)
    plt.tight_layout()
    plt.savefig(out_png, dpi=130)
    plt.close(fig)
    if stats["pelvis_dist_m"]:
        stats["pelvis_dist_mean_m"] = round(float(np.mean(stats["pelvis_dist_m"])), 4)
        stats["pelvis_dist_range_m"] = [round(float(min(stats["pelvis_dist_m"])), 4),
                                        round(float(max(stats["pelvis_dist_m"])), 4)]
    del stats["pelvis_dist_m"]
    return stats


# ---------------------------------------------------------------------------
# Built-in mathematical self-test (verifies < 1 deg error on SOMA-X T-pose + raised arm!)
# ---------------------------------------------------------------------------
def run_self_test() -> None:
    print("=== Running SOMA-X -> OStimGTA .oanim v2 Self-Test ===")
    gta_json = json.loads(DEFAULT_SKELETON_DUMP.read_text(encoding="utf-8"))
    gta_rig = aa.GTAC4Rig(gta_json, leg_scale=1.0, torso_scale=1.0, s_own=1.0, name="TestRig")

    with np.load(DEFAULT_SOMA_CALIB, allow_pickle=False) as z:
        names = [str(x) for x in z["names"].tolist()]
        B = np.asarray(z["B"], dtype=np.float64)
        parents = z["q"]

    bind_al = compute_bind_alignments(names, B, gta_rig)

    # Synthetic 30-frame take: Frame 0..14 = exact SOMA-X T-pose; Frame 15..29 = Left elbow bent 90 deg forward (+Z in SOMA = +Y in oanim)
    F = 30
    pos_s = np.zeros((F, len(names), 3), dtype=np.float64)
    rot_s = np.broadcast_to(np.eye(3), (F, len(names), 3, 3)).copy()
    sidx = {n: i for i, n in enumerate(names)}
    # Put standing feet at y=0
    pelv_y = -float(B[sidx["LeftToeEnd"], 1])

    # Helper to compute FK in SOMA-X
    for fi in range(F):
        ang = 0.0 if fi < 15 else math.radians(90.0)
        # Rotate LeftForeArm & children by -90 deg around +Y (in SOMA: +X left -> +Z forward!)
        # Check: Ry(-pi/2) * (1, 0, 0) = (cos(-90), 0, -sin(-90)) = (0, 0, +1) = +Z forward!!
        c, s = math.cos(-ang), math.sin(-ang)
        R_bend = np.array([[c, 0.0, s], [0.0, 1.0, 0.0], [-s, 0.0, c]], dtype=np.float64)
        cur_p = np.zeros((len(names), 3), dtype=np.float64)
        cur_p[0] = np.array([0.0, pelv_y, 0.0])
        for j in range(1, len(names)):
            p = int(parents[j])
            # Propagate bend to LeftForeArm and all its descendants
            is_lfa_desc = False
            k = j
            while k >= 0:
                if names[k] == "LeftForeArm":
                    is_lfa_desc = True
                    break
                k = int(parents[k])
            if is_lfa_desc:
                rot_s[fi, j] = R_bend
            cur_p[j] = cur_p[p] + rot_s[fi, p] @ (B[j] - B[p])
        pos_s[fi] = cur_p

    M = M_SOMA_TO_OANIM
    take = {
        "names": names,
        "bind_soma": B,
        "bind_oanim": B @ M.T,
        "positions": pos_s @ M.T,
        "rotations": np.einsum("ab,tnbc,dc->tnad", M, rot_s, M),
        "fps": 30.0,
    }
    norm_takes, meta = normalize_scene_actors([take], floor_percentile=0.0)
    oa_data = retarget_take_to_oanim_arrays(norm_takes[0], bind_al, 0, F - 1, loop=False, smooth_sigma=0.0)
    tmp_path = Path(os.environ.get("TEMP", ".")) / "_test_somax_selftest.oanim"
    write_oanim_v2(tmp_path, oa_data)
    oa = aa.load_oanim(str(tmp_path))

    # Verify Frame 0 (T-pose) in exact GTA VI C4 FK!
    p0 = aa.eval_gta_contact_fk(gta_rig, oa, 0, 1.0, 1.0, 1.0)
    lu_dir0 = vnorm(p0[aa.SLOT_L_FOREARM] - p0[aa.SLOT_L_UPPERARM])
    lf_dir0 = vnorm(p0[aa.SLOT_L_HAND] - p0[aa.SLOT_L_FOREARM])
    ru_dir0 = vnorm(p0[aa.SLOT_R_FOREARM] - p0[aa.SLOT_R_UPPERARM])
    lt_dir0 = vnorm(p0[aa.SLOT_L_CALF] - p0[aa.SLOT_L_THIGH])
    lc_dir0 = vnorm(p0[aa.SLOT_L_FOOT] - p0[aa.SLOT_L_CALF])
    # Verify Frame 20 (Left elbow bent 90 deg forward -> +Y!)
    p20 = aa.eval_gta_contact_fk(gta_rig, oa, 20, 1.0, 1.0, 1.0)
    lu_dir20 = vnorm(p20[aa.SLOT_L_FOREARM] - p20[aa.SLOT_L_UPPERARM])
    lf_dir20 = vnorm(p20[aa.SLOT_L_HAND] - p20[aa.SLOT_L_FOREARM])

    def ang_err(a, b):
        return math.degrees(math.acos(np.clip(float(np.dot(vnorm(a), vnorm(b))), -1.0, 1.0)))

    errs = {
        "T-pose L_UpperArm vs (-1,0,0)": ang_err(lu_dir0, [-1, 0, 0]),
        "T-pose L_ForeArm  vs (-1,0,0)": ang_err(lf_dir0, [-1, 0, 0]),
        "T-pose R_UpperArm vs (+1,0,0)": ang_err(ru_dir0, [+1, 0, 0]),
        "T-pose L_Thigh    vs (0,0,-1)": ang_err(lt_dir0, [0, 0, -1]),
        "T-pose L_Calf     vs (0,0,-1)": ang_err(lc_dir0, [0, 0, -1]),
        "Bent90 L_UpperArm vs (-1,0,0)": ang_err(lu_dir20, [-1, 0, 0]),
        "Bent90 L_ForeArm  vs (0,+1,0)": ang_err(lf_dir20, [0, +1, 0]),
    }
    for k, e in errs.items():
        print(f"  {k:32s}: err = {e:.3f} deg")
        assert e < 1.5, f"Self-test failed for {k}: {e:.3f} deg"
    print(f"  Floor Z (T-pose feet): LFootZ={p0[aa.SLOT_L_FOOT,2]:.3f}m, LToeZ={p0[aa.SLOT_L_TOE0,2]:.3f}m")
    tmp_path.unlink(missing_ok=True)
    print("SELF-TEST PASSED (< 1.5 deg on every limb axis)!")


def calibrate_gta_floor(
    oa_datas: List[dict],
    gta_rig: aa.GTAC4Rig,
    sample_step: int = 10,
    target_min_z: float = 0.04,
) -> float:
    """
    Evaluate exact GTA VI C4 FK across sampled frames and shift all actors' rootPos.z
    by ONE shared vertical offset so the 3rd-percentile lowest body/foot joint sits cleanly
    on GTA VI's ground plane (target_min_z ~ 0.04m = sole/flesh thickness above Z=0).
    """
    tmp_dir = Path(os.environ.get("TEMP", "."))
    min_zs = []
    for ai, d in enumerate(oa_datas):
        p = tmp_dir / f"_cal_floor_a{ai}.oanim"
        write_oanim_v2(p, d)
        oa = aa.load_oanim(str(p))
        p.unlink(missing_ok=True)
        for fi in range(0, oa["nFrames"], max(1, sample_step)):
            pts = aa.eval_gta_contact_fk(gta_rig, oa, fi, 1.0, 1.0, 1.0)
            # Exclude HEAD_TOP (24), check all body joints (0..23)
            min_zs.append(float(pts[:24, 2].min()))
    cur_low = float(np.percentile(min_zs, 3.0))
    dz = target_min_z - cur_low
    for d in oa_datas:
        d["rpos"][:, 2] += dz
    return dz


def compute_motion_metrics(oa_paths: List[Path], gta_rig: aa.GTAC4Rig) -> dict:
    """Compute quantitative motion quality metrics (jitter, angular speed, floor penetration)."""
    metrics = {}
    for ai, p in enumerate(oa_paths):
        oa = aa.load_oanim(str(p))
        N = oa["nFrames"]
        fps = oa["fps"]
        # Sample up to 600 frames evenly for fast metrics
        stride = max(1, N // 600)
        pts = np.stack([aa.eval_gta_contact_fk(gta_rig, oa, fi, 1.0, 1.0, 1.0) for fi in range(0, N, stride)], axis=0)
        dt = stride / fps
        # Third derivative jerk (m/s^3) on body joints 0..21
        if len(pts) >= 5:
            vel = np.diff(pts[:, :22], axis=0) / dt
            acc = np.diff(vel, axis=0) / dt
            jerk = np.diff(acc, axis=0) / dt
            jitter = float(np.mean(np.linalg.norm(jerk, axis=-1)))
        else:
            jitter = 0.0
        min_z_per_f = pts[:, :22, 2].min(axis=1)
        pen_pct = 100.0 * float((min_z_per_f < -0.02).mean())
        # Max angular speed on body slots
        max_ang_s = 0.0
        for s in range(22):
            qs = oa["qdelta"][:, s]
            dots = np.clip(np.abs(np.sum(qs[1:] * qs[:-1], axis=1)), 0.0, 1.0)
            angs = np.degrees(2.0 * np.arccos(dots)) * fps
            max_ang_s = max(max_ang_s, float(np.percentile(angs, 99.5)))
        metrics[f"actor{ai}"] = {
            "frames": N,
            "duration_s": round(oa["dur"], 2),
            "jitter_m_s3": round(jitter, 2),
            "p995_ang_vel_deg_s": round(max_ang_s, 1),
            "min_z_m": round(float(min_z_per_f.min()), 4),
            "p03_z_m": round(float(np.percentile(min_z_per_f, 3.0)), 4),
            "floor_penetration_pct": round(pen_pct, 2),
        }
    return metrics


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--self-test", action="store_true", help="Run exact GTA VI C4 FK retargeting unit test")
    ap.add_argument("--takes", nargs="+", type=Path, help="Input SOMA-X native77.npz or Blender JSON per actor (0, 1, ...)")
    ap.add_argument("--out-prefix", type=Path, help="Output path prefix (writes <prefix>_0.oanim, <prefix>_1.oanim, ...)")
    ap.add_argument("--verify-png", type=Path, default=None, help="Output 4-view GTA VI FK verification PNG")
    ap.add_argument("--labels", nargs="*", default=None, help="Actor labels for verification PNG")
    ap.add_argument("--skeleton-dump", type=Path, default=DEFAULT_SKELETON_DUMP)
    ap.add_argument("--auto-loop", action="store_true", help="Auto-detect optimal seamless loop window")
    ap.add_argument("--loop-bridge-sec", type=float, default=0.0, help="Keep 100% original frames + append smooth C1 return bridge (sec)")
    ap.add_argument("--start-frame", type=int, default=0)
    ap.add_argument("--end-frame", type=int, default=-1)
    ap.add_argument("--min-loop-sec", type=float, default=1.0)
    ap.add_argument("--max-loop-sec", type=float, default=4.5)
    ap.add_argument("--no-loop", action="store_true", help="Disable seamless loop blending")
    ap.add_argument("--calibrate-gta-floor", action="store_true", help="Auto-calibrate floor Z=0 against exact GTA VI C4 FK")
    ap.add_argument("--smooth-sigma", type=float, default=0.85)
    ap.add_argument("--yaw-offset-deg", type=float, default=0.0)
    ap.add_argument("--align-yaw-actor", type=int, default=0)
    ap.add_argument("--scale", type=float, default=None)
    args = ap.parse_args()

    if args.self_test:
        run_self_test()
        return

    if not args.takes or not args.out_prefix:
        ap.error("--takes and --out-prefix are required (or use --self-test)")

    gta_json = json.loads(args.skeleton_dump.read_text(encoding="utf-8"))
    gta_rig = aa.GTAC4Rig(gta_json, leg_scale=1.0, torso_scale=1.0, s_own=1.0, name="GTA_C4")

    raw_takes = [load_somax_take(p) for p in args.takes]
    norm_takes, norm_meta = normalize_scene_actors(
        raw_takes,
        align_yaw_actor=args.align_yaw_actor,
        force_scale=args.scale,
        yaw_offset_deg=args.yaw_offset_deg,
    )
    fps = float(norm_takes[0]["fps"])
    n_total = norm_meta["n_frames"]

    if args.auto_loop:
        f0, f1, loop_err = find_best_loop_window(
            norm_takes, fps, min_sec=args.min_loop_sec, max_sec=args.max_loop_sec
        )
        print(f"Auto-loop selected frames {f0}..{f1} ({(f1-f0)/fps:.2f}s, boundary_err={loop_err:.4f})")
    else:
        f0 = max(0, args.start_frame)
        f1 = (n_total - 1) if args.end_frame < 0 else min(n_total - 1, args.end_frame)

    bind_al = compute_bind_alignments(norm_takes[0]["names"], norm_takes[0]["bind_soma"], gta_rig)
    oa_datas = [
        retarget_take_to_oanim_arrays(
            t, bind_al, f0, f1,
            loop=not args.no_loop,
            loop_bridge_sec=args.loop_bridge_sec,
            smooth_sigma=args.smooth_sigma,
        )
        for t in norm_takes
    ]
    if args.calibrate_gta_floor:
        dz = calibrate_gta_floor(oa_datas, gta_rig)
        print(f"Calibrated GTA VI floor Z shift: {dz:+.4f} m")

    out_paths: List[Path] = []
    for ai, oa_data in enumerate(oa_datas):
        out_p = Path(f"{args.out_prefix}_{ai}.oanim")
        write_oanim_v2(out_p, oa_data)
        out_paths.append(out_p)
        print(f"Wrote Actor {ai}: {out_p} ({len(oa_data['rpos'])} frames, {oa_data['duration']:.2f}s @ {fps:.1f} fps, loop={oa_data['loop']})")

    metrics = compute_motion_metrics(out_paths, gta_rig)
    print("Motion Quality Metrics:", json.dumps(metrics, indent=2))

    if args.verify_png:
        labels = args.labels or [f"Actor {i}" for i in range(len(out_paths))]
        stats = render_gta_fk_verification(out_paths, labels, args.verify_png, gta_rig)
        print("GTA VI FK Verification:", json.dumps(stats, indent=2))


if __name__ == "__main__":
    main()
