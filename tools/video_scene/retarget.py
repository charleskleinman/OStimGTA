#!/usr/bin/env python3
"""Anny (163 bones, Multi-HMR 2) -> OStimGTA 52 canonical bone slots retargeter.

Implements TZ Section 13:
  - Right-handed OStimGTA world basis: +X right, +Y forward, +Z up, meters.
  - Orthogonal basis conversion:
      C_cam_to_world: OpenCV camera (+X right, +Y down, +Z forward) -> OStimGTA world (+X right, +Y forward, +Z up)
      C_anny_to_ostim: Anny rest (+X left, -Y forward, +Z up) -> OStimGTA rest (+X right, +Y forward, +Z up)
  - World-space bone delta quaternion per slot:
      R_delta = C_cam_to_world @ (R_pose_cam @ R_rest^T) @ C_anny_to_ostim^T
  - Group-level alignment applied ONCE to all actors in a shot (preserves relative
    pelvis vectors and actor height differences; no per-actor height normalization).
  - Temporal gap interpolation (SO(3) SLERP for rotations, linear for root) and
    lightweight smoothing without crossing shot boundaries.
"""

from __future__ import annotations

import sys
from pathlib import Path
from typing import Dict, List, Optional, Sequence, Tuple

import numpy as np
from scipy.spatial.transform import Rotation, Slerp

REPO_ROOT = Path(__file__).resolve().parents[2]
TOOLS_DIR = REPO_ROOT / "tools"
if str(TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(TOOLS_DIR))

import audit_animations as aa
import oanim_writer as ow

# Orthogonal basis transforms (both det = +1, pure SO(3))
# OpenCV cam (+X right, +Y down, +Z forward) -> OStimGTA world (+X right, +Y forward, +Z up)
C_CAM_TO_WORLD = np.array(
    [
        [1.0,  0.0, 0.0],
        [0.0,  0.0, 1.0],
        [0.0, -1.0, 0.0],
    ],
    dtype=np.float64,
)

# Anny rest (+X left, -Y forward, +Z up) -> OStimGTA rest (+X right, +Y forward, +Z up)
C_ANNY_TO_OSTIM = np.array(
    [
        [-1.0,  0.0, 0.0],
        [ 0.0, -1.0, 0.0],
        [ 0.0,  0.0, 1.0],
    ],
    dtype=np.float64,
)

# Versioned mapping: OStimGTA canonical slot ID (0..51) -> Anny bone label
# Note: Anny numbers spine top-down (spine05 lowest -> spine01 highest).
ANNY_TO_OSTIM_52_VERSION = "anny0.6_to_ostim52_v1"
ANNY_TO_OSTIM_52: List[Tuple[int, str]] = [
    (0,  "root"),          # PELVIS
    (1,  "spine05"),       # SPINE0 (lowest)
    (2,  "spine03"),       # SPINE1 (mid)
    (3,  "spine01"),       # SPINE2 (upper chest)
    (4,  "neck01"),        # NECK
    (5,  "head"),          # HEAD
    (6,  "clavicle.L"),    # L_CLAVICLE
    (7,  "upperarm01.L"),  # L_UPPERARM
    (8,  "lowerarm01.L"),  # L_FOREARM
    (9,  "wrist.L"),       # L_HAND
    (10, "clavicle.R"),    # R_CLAVICLE
    (11, "upperarm01.R"),  # R_UPPERARM
    (12, "lowerarm01.R"),  # R_FOREARM
    (13, "wrist.R"),       # R_HAND
    (14, "upperleg01.L"),  # L_THIGH
    (15, "lowerleg01.L"),  # L_CALF
    (16, "foot.L"),        # L_FOOT
    (17, "toe2-1.L"),      # L_TOE0
    (18, "upperleg01.R"),  # R_THIGH
    (19, "lowerleg01.R"),  # R_CALF
    (20, "foot.R"),        # R_FOOT
    (21, "toe2-1.R"),      # R_TOE0
    # Left fingers (22..36): Thumb(1), Index(2), Middle(3), Ring(4), Pinky(5) x 3 phalanges
    (22, "finger1-1.L"), (23, "finger1-2.L"), (24, "finger1-3.L"),
    (25, "finger2-1.L"), (26, "finger2-2.L"), (27, "finger2-3.L"),
    (28, "finger3-1.L"), (29, "finger3-2.L"), (30, "finger3-3.L"),
    (31, "finger4-1.L"), (32, "finger4-2.L"), (33, "finger4-3.L"),
    (34, "finger5-1.L"), (35, "finger5-2.L"), (36, "finger5-3.L"),
    # Right fingers (37..51)
    (37, "finger1-1.R"), (38, "finger1-2.R"), (39, "finger1-3.R"),
    (40, "finger2-1.R"), (41, "finger2-2.R"), (42, "finger2-3.R"),
    (43, "finger3-1.R"), (44, "finger3-2.R"), (45, "finger3-3.R"),
    (46, "finger4-1.R"), (47, "finger4-2.R"), (48, "finger4-3.R"),
    (49, "finger5-1.R"), (50, "finger5-2.R"), (51, "finger5-3.R"),
]


def resolve_anny_slot_indices(anny_bone_labels: Sequence[str]) -> Tuple[np.ndarray, np.ndarray]:
    """Map canonical slot IDs 0..51 to Anny bone indices."""
    label_to_idx = {lbl: i for i, lbl in enumerate(anny_bone_labels)}
    slot_ids: List[int] = []
    anny_indices: List[int] = []
    for sid, lbl in ANNY_TO_OSTIM_52:
        if lbl not in label_to_idx:
            raise KeyError(f"Expected Anny bone '{lbl}' for OStim slot {sid} not found")
        slot_ids.append(sid)
        anny_indices.append(label_to_idx[lbl])
    return np.array(slot_ids, dtype=np.int32), np.array(anny_indices, dtype=np.int32)


def _rotmats_to_quats_xyzw(mats: np.ndarray) -> np.ndarray:
    """Convert (..., 3, 3) rotation matrices to normalized xyzw quaternions (..., 4)."""
    orig_shape = mats.shape[:-2]
    flat = mats.reshape(-1, 3, 3)
    # Project onto SO(3) via SVD only if needed (fast path for already-orthonormal mats)
    q = Rotation.from_matrix(flat).as_quat()  # scipy returns xyzw!
    return q.reshape(*orig_shape, 4)


def _qrot_batch(q_xyzw: np.ndarray, v: np.ndarray) -> np.ndarray:
    """Rotate vector(s) v (..., 3) by unit quaternions q_xyzw (..., 4)."""
    qv = q_xyzw[..., :3]
    qw = q_xyzw[..., 3:4]
    t = 2.0 * np.cross(qv, v)
    return v + qw * t + np.cross(qv, t)


def _minimal_swing_rotmat(v_from: np.ndarray, v_to: np.ndarray) -> np.ndarray:
    """Return the minimal-angle SO(3) rotation matrix mapping unit vector v_from -> v_to."""
    n1 = float(np.linalg.norm(v_from))
    n2 = float(np.linalg.norm(v_to))
    if n1 < 1e-8 or n2 < 1e-8:
        return np.eye(3, dtype=np.float64)
    a = v_from / n1
    b = v_to / n2
    c = float(np.clip(np.dot(a, b), -1.0, 1.0))
    if c > 0.999999:
        return np.eye(3, dtype=np.float64)
    if c < -0.999999:
        # 180-deg rotation around any orthogonal axis
        ortho = np.array([1.0, 0.0, 0.0], dtype=np.float64)
        if abs(a[0]) > 0.9:
            ortho = np.array([0.0, 1.0, 0.0], dtype=np.float64)
        axis = np.cross(a, ortho)
        axis /= max(float(np.linalg.norm(axis)), 1e-9)
        return Rotation.from_rotvec(axis * np.pi).as_matrix()
    v = np.cross(a, b)
    s = float(np.linalg.norm(v))
    K = np.array(
        [
            [0.0, -v[2], v[1]],
            [v[2], 0.0, -v[0]],
            [-v[1], v[0], 0.0],
        ],
        dtype=np.float64,
    )
    return np.eye(3, dtype=np.float64) + K + (K @ K) * ((1.0 - c) / max(s * s, 1e-12))


# Primary child bone for each canonical slot (absorbs Anny intermediate bones like
# spine02/04, upperleg02, lowerleg02, upperarm02, lowerarm02, shoulder01).
_PRIMARY_CHILD_PAIRS: Tuple[Tuple[int, int], ...] = (
    (1, 2),   # spine0 -> spine1
    (2, 3),   # spine1 -> spine2
    (3, 4),   # spine2 -> neck
    (4, 5),   # neck -> head
    (6, 7),   # L_clavicle -> L_upperarm
    (7, 8),   # L_upperarm -> L_forearm
    (8, 9),   # L_forearm -> L_hand
    (10, 11), # R_clavicle -> R_upperarm
    (11, 12), # R_upperarm -> R_forearm
    (12, 13), # R_forearm -> R_hand
    (14, 15), # L_thigh -> L_calf
    (15, 16), # L_calf -> L_foot
    (16, 17), # L_foot -> L_toe
    (18, 19), # R_thigh -> R_calf
    (19, 20), # R_calf -> R_foot
    (20, 21), # R_foot -> R_toe
)


def convert_anny_frame_to_ostim(
    bone_poses_cam: np.ndarray,      # (B_anny, 4, 4)
    rest_bone_poses: np.ndarray,     # (B_anny, 4, 4)
    transl_pelvis_cam: np.ndarray,   # (3,)
    anny_indices: np.ndarray,        # (52,)
) -> Tuple[np.ndarray, np.ndarray, np.ndarray, np.ndarray]:
    """Convert one person's Anny camera-space pose to OStimGTA world-space slot deltas.

    Returns:
      root_pos_w:  (3,) pelvis position in OStimGTA world meters
      root_rot_q:  (4,) pelvis delta quaternion xyzw
      spine0_off:  (3,) pelvis -> spine0 vector in world meters
      q_deltas:    (52, 4) world-space bone delta quaternions xyzw
    """
    R_pose = bone_poses_cam[anny_indices, :3, :3].astype(np.float64)    # (52, 3, 3)
    R_rest = rest_bone_poses[anny_indices, :3, :3].astype(np.float64)   # (52, 3, 3)

    # R_delta_ostim = C_cam_to_world @ (R_pose @ R_rest^T) @ C_anny_to_ostim^T
    R_pose_rel = np.einsum("bij,bkj->bik", R_pose, R_rest)
    R_delta = np.einsum("ij,bjk,lk->bil", C_CAM_TO_WORLD, R_pose_rel, C_ANNY_TO_OSTIM)

    # Absorb Anny intermediate bones (spine02/04, upperleg02, lowerleg02, upperarm02, etc.)
    # via minimal swing alignment so every limb & spine segment matches the exact 3D bone
    # vector predicted by Multi-HMR 2 while preserving the original axial twist.
    p_pose_cam = bone_poses_cam[anny_indices[:22], :3, 3].astype(np.float64)
    p_rest_anny = rest_bone_poses[anny_indices[:22], :3, 3].astype(np.float64)
    p_pose_w = p_pose_cam @ C_CAM_TO_WORLD.T
    p_rest_w = p_rest_anny @ C_ANNY_TO_OSTIM.T

    for par, ch in _PRIMARY_CHILD_PAIRS:
        rest_vec = p_rest_w[ch] - p_rest_w[par]
        targ_vec = p_pose_w[ch] - p_pose_w[par]
        if float(np.linalg.norm(rest_vec)) > 1e-4 and float(np.linalg.norm(targ_vec)) > 1e-4:
            cur_vec = R_delta[par] @ rest_vec
            R_swing = _minimal_swing_rotmat(cur_vec, targ_vec)
            R_delta[par] = R_swing @ R_delta[par]

    q_deltas = ow.normalize_quats(_rotmats_to_quats_xyzw(R_delta))
    root_rot_q = q_deltas[0].copy()

    # Pelvis position in OStimGTA world (+X right, +Y forward, +Z up)
    root_pos_w = C_CAM_TO_WORLD @ transl_pelvis_cam.astype(np.float64)

    # Spine0 offset rotated by pelvis delta (matches Skyrim/OStimGTA rest offset magnitude)
    spine0_off = _qrot_batch(root_rot_q, aa.K_SKY_REST_OFF[1])
    return root_pos_w, root_rot_q, spine0_off, q_deltas


def interpolate_and_smooth_track(
    valid_mask: np.ndarray,        # (T,) bool
    root_pos: np.ndarray,          # (T, 3)
    q_deltas: np.ndarray,          # (T, 52, 4)
    smooth_sigma_frames: float = 1.0,
) -> Tuple[np.ndarray, np.ndarray, np.ndarray, np.ndarray]:
    """Fill missing frames via linear root interp + SO(3) SLERP and apply light smoothing.

    Returns:
      root_pos_filled: (T, 3)
      root_rot_filled: (T, 4)
      spine0_off:      (T, 3)
      q_deltas_filled: (T, 52, 4)
    """
    T = len(valid_mask)
    valid_idx = np.where(valid_mask)[0]
    if len(valid_idx) == 0:
        rp = np.zeros((T, 3), dtype=np.float64)
        rp[:, 2] = ow.DEFAULT_SKY_PELVIS_HEIGHT_M
        qd = np.zeros((T, 52, 4), dtype=np.float64)
        qd[:, :, 3] = 1.0
        s0 = np.tile(aa.K_SKY_REST_OFF[1], (T, 1))
        return rp, qd[:, 0, :].copy(), s0, qd

    all_t = np.arange(T, dtype=np.float64)
    rp_out = np.empty((T, 3), dtype=np.float64)
    for c in range(3):
        rp_out[:, c] = np.interp(all_t, valid_idx.astype(np.float64), root_pos[valid_idx, c])

    qd_out = np.empty((T, 52, 4), dtype=np.float64)
    if len(valid_idx) == 1:
        qd_out[:] = q_deltas[valid_idx[0]][None, :, :]
    else:
        clamped_t = np.clip(all_t, float(valid_idx[0]), float(valid_idx[-1]))
        for b in range(52):
            qb = ow.enforce_hemisphere_continuity(ow.normalize_quats(q_deltas[valid_idx, b, :]))
            slerp = Slerp(valid_idx.astype(np.float64), Rotation.from_quat(qb))
            qd_out[:, b, :] = slerp(clamped_t).as_quat()

    # Light Gaussian temporal smoothing (only when T >= 5 and sigma > 0)
    if smooth_sigma_frames > 0.0 and T >= 5:
        rad = max(1, int(round(smooth_sigma_frames * 2.0)))
        kx = np.arange(-rad, rad + 1, dtype=np.float64)
        ker = np.exp(-0.5 * (kx / smooth_sigma_frames) ** 2)
        ker /= ker.sum()

        # Smooth root position
        for c in range(3):
            padded = np.pad(rp_out[:, c], (rad, rad), mode="edge")
            rp_out[:, c] = np.convolve(padded, ker, mode="valid")

        # Smooth bone quaternions via hemisphere-aligned weighted average + renormalize
        for b in range(52):
            qb = ow.enforce_hemisphere_continuity(ow.normalize_quats(qd_out[:, b, :]))
            sm = np.empty_like(qb)
            for c in range(4):
                padded = np.pad(qb[:, c], (rad, rad), mode="edge")
                sm[:, c] = np.convolve(padded, ker, mode="valid")
            qd_out[:, b, :] = ow.enforce_hemisphere_continuity(ow.normalize_quats(sm))

    root_rot = qd_out[:, 0, :].copy()
    spine0_off = _qrot_batch(root_rot, np.broadcast_to(aa.K_SKY_REST_OFF[1], (T, 3)))
    return rp_out, root_rot, spine0_off, qd_out


def align_group_to_stage(
    root_pos_all: np.ndarray,   # (T, A, 3)
    joints_w_all: np.ndarray,   # (T, A, J, 3) optional or root_pos_all
) -> Tuple[np.ndarray, np.ndarray]:
    """Apply ONE shared translation to the whole group (Section 13: no per-actor scaling).

    Centers the group's median pelvis XY at (0, 0) and places the lowest observed
    group support (foot/pelvis floor estimate) at Z = 0.0.
    """
    if root_pos_all.size == 0:
        return root_pos_all, np.zeros(3, dtype=np.float64)

    xy_center = np.nanmedian(root_pos_all[:, :, :2].reshape(-1, 2), axis=0)
    if joints_w_all is not None and joints_w_all.size > 0 and np.any(np.isfinite(joints_w_all)):
        z_vals = joints_w_all[..., 2]
        z_floor = float(np.nanpercentile(z_vals[np.isfinite(z_vals)], 2.0))
    else:
        z_floor = float(np.nanmedian(root_pos_all[:, :, 2]) - ow.DEFAULT_SKY_PELVIS_HEIGHT_M)

    shift = np.array([-xy_center[0], -xy_center[1], -z_floor], dtype=np.float64)
    return root_pos_all + shift[None, None, :], shift
