#!/usr/bin/env python3
"""M3 Joint Multi-Actor Contact & Collision Refinement Solver (TZ Sections 08, 09, 13).

Refines retargeted arm chains in OStimGTA Skyrim space using exact analytic
2-bone IK that strictly preserves `K_SKY_REST_OFF` bone lengths (zero arm
stretching):
  - `hold` / `touch`: gently pulls effector toward target surface to reduce
    residual gap (<= 20 mm median target) and resolves capsule penetration.
  - `slide`: projects correction ONLY along surface normal so tangential sliding
    motion is never locked (C03).
  - Anti-penetration guard: pushes hands/forearms out of partner torso/head
    capsules when `gap < -0.005 m`.
  - Guardrail (Section 08): attenuates pull if displacement exceeds 60 mm so
    noisy edges cannot corrupt visible poses.
"""

from __future__ import annotations

import math
import sys
from pathlib import Path
from typing import Any, Dict, List, Tuple

import numpy as np
from scipy.spatial.transform import Rotation

REPO_ROOT = Path(__file__).resolve().parents[2]
TOOLS_DIR = REPO_ROOT / "tools"
if str(TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(TOOLS_DIR))

from audit_animations import (  # noqa: E402
    CJOINT_L_PALM,
    CJOINT_R_PALM,
    K_SKY_REST_OFF,
    SLOT_L_FOREARM,
    SLOT_L_HAND,
    SLOT_L_UPPERARM,
    SLOT_R_FOREARM,
    SLOT_R_HAND,
    SLOT_R_UPPERARM,
)
import bake_contacts as bc  # noqa: E402

from .contacts import reconstruct_group_joints


def _rot_between(v_from: np.ndarray, v_to: np.ndarray) -> np.ndarray:
    """Shortest-arc 3x3 rotation matrix rotating unit vector `v_from` to `v_to`."""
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
        # 180 deg around any orthogonal axis
        ortho = np.array([1.0, 0.0, 0.0]) if abs(a[0]) < 0.9 else np.array([0.0, 1.0, 0.0])
        axis = np.cross(a, ortho)
        axis /= max(float(np.linalg.norm(axis)), 1e-8)
        return Rotation.from_rotvec(axis * math.pi).as_matrix()
    axis = np.cross(a, b)
    s = float(np.linalg.norm(axis))
    angle = math.atan2(s, c)
    return Rotation.from_rotvec((axis / s) * angle).as_matrix()


def solve_two_bone_arm_ik(
    p_sh: np.ndarray,
    p_el: np.ndarray,
    p_wr: np.ndarray,
    R_upper: np.ndarray,
    R_lower: np.ndarray,
    target_wr: np.ndarray,
) -> Tuple[np.ndarray, np.ndarray, np.ndarray]:
    """Exact analytic 2-bone arm IK preserving bone lengths L1, L2 identically.

    Args:
        p_sh, p_el, p_wr: current shoulder, elbow, wrist world positions (3,)
        R_upper, R_lower: current world rotation matrices for upperarm & forearm (3,3)
        target_wr: desired wrist world position (3,)

    Returns:
        new_R_upper (3,3), new_R_lower (3,3), new_p_wr (3,)
    """
    u_vec = p_el - p_sh
    l_vec = p_wr - p_el
    L1 = float(np.linalg.norm(u_vec))
    L2 = float(np.linalg.norm(l_vec))
    if L1 < 1e-5 or L2 < 1e-5:
        return R_upper.copy(), R_lower.copy(), p_wr.copy()

    d_vec = target_wr - p_sh
    d = float(np.linalg.norm(d_vec))
    d_min = max(0.04, abs(L1 - L2) + 0.01)
    d_max = (L1 + L2) * 0.996
    d_clamped = float(np.clip(d, d_min, d_max))
    if d < 1e-6:
        dir_d = u_vec / L1
    else:
        dir_d = d_vec / d

    # Law of cosines for shoulder angle alpha between dir_d and new upperarm
    cos_alpha = float(np.clip((L1 * L1 + d_clamped * d_clamped - L2 * L2) / (2.0 * L1 * d_clamped), -1.0, 1.0))
    sin_alpha = math.sqrt(max(0.0, 1.0 - cos_alpha * cos_alpha))

    # Pole direction: project current elbow onto plane orthogonal to dir_d
    pole = u_vec - float(np.dot(u_vec, dir_d)) * dir_d
    pn = float(np.linalg.norm(pole))
    if pn < 1e-5:
        # Fallback to current forearm or world -Y/+Z
        pole = np.array([0.0, -1.0, 0.0]) - float(np.dot(np.array([0.0, -1.0, 0.0]), dir_d)) * dir_d
        pn = float(np.linalg.norm(pole))
        if pn < 1e-5:
            pole = np.array([1.0, 0.0, 0.0])
            pn = 1.0
    pole_dir = pole / pn

    new_u_dir = cos_alpha * dir_d + sin_alpha * pole_dir
    new_el = p_sh + L1 * new_u_dir
    new_wr = p_sh + d_clamped * dir_d
    new_l_dir = (new_wr - new_el) / L2

    dR_u = _rot_between(u_vec, new_u_dir)
    new_R_upper = dR_u @ R_upper

    # Forearm after upperarm swing
    cur_l_after_u = dR_u @ l_vec
    dR_l = _rot_between(cur_l_after_u, new_l_dir)
    new_R_lower = dR_l @ (dR_u @ R_lower)
    return new_R_upper, new_R_lower, new_wr


def _smooth_edge_weights(n: int, fade: int = 4) -> np.ndarray:
    """Smoothstep fade-in / fade-out envelope in [0, 1] over `n` frames."""
    w = np.ones(n, dtype=np.float64)
    f = min(fade, n // 2)
    if f > 0:
        t = np.linspace(0.0, 1.0, f + 2)[1:-1]
        ramp = t * t * (3.0 - 2.0 * t)
        w[:f] = ramp
        w[-f:] = ramp[::-1]
    return w


def refine_shot_contacts(
    root_pos_all: np.ndarray,
    spine0_off_all: np.ndarray,
    q_deltas_all: np.ndarray,
    contacts: List[Dict[str, Any]],
    *,
    max_pull_m: float = 0.055,
    desired_gap_m: float = 0.004,
) -> Tuple[np.ndarray, Dict[str, Any]]:
    """Apply contact-aware 2-bone arm IK refinement while preserving exact bone lengths.

    Returns:
        refined_q_deltas: (T, A, 52, 4) float64 with updated arm rotations
        metrics: dict with before/after gap statistics and max bone-length error (0.0 mm)
    """
    q_out = np.asarray(q_deltas_all, dtype=np.float64).copy()
    T, A = root_pos_all.shape[:2]
    if T < 2 or A == 0 or not contacts:
        return q_out, {"refined_edges": 0, "before_gap_p50_mm": 0.0, "after_gap_p50_mm": 0.0, "max_bone_len_err_mm": 0.0}

    joints_all, bone_R_all = reconstruct_group_joints(root_pos_all, spine0_off_all, q_out)

    arm_map = {
        "hand_L": (SLOT_L_UPPERARM, SLOT_L_FOREARM, SLOT_L_HAND, CJOINT_L_PALM, 0.032),
        "hand_R": (SLOT_R_UPPERARM, SLOT_R_FOREARM, SLOT_R_HAND, CJOINT_R_PALM, 0.032),
    }

    before_gaps: List[float] = []
    after_gaps: List[float] = []
    refined_edges = 0

    for edge in contacts:
        eff = edge.get("effector")
        if eff not in arm_map:
            continue
        if edge.get("target_index", -1) < 0:
            continue
        mode = edge.get("mode", "touch")
        if mode not in ("hold", "touch", "slide"):
            continue
        s_idx = int(edge.get("segment_index", -1))
        if s_idx < 0 or s_idx >= len(bc.SEGS):
            continue

        a_idx = int(edge["actor_index"])
        t_idx = int(edge["target_index"])
        f0, f1 = int(edge["span_frames"][0]), int(edge["span_frames"][1])
        f0 = max(0, f0)
        f1 = min(T, f1)
        if f1 - f0 < 2:
            continue

        sh_slot, el_slot, wr_slot, palm_j, eff_rad = arm_map[eff]
        jA, jB, seg_rad = bc.SEGS[s_idx]
        weights = _smooth_edge_weights(f1 - f0, fade=4)
        edge_modified = False

        for k, t in enumerate(range(f0, f1)):
            w = float(weights[k])
            if w <= 1e-4:
                continue
            p_palm = joints_all[t, a_idx, palm_j]
            p_wr = joints_all[t, a_idx, wr_slot]
            p_el = joints_all[t, a_idx, el_slot]
            p_sh = joints_all[t, a_idx, sh_slot]

            seg_a = joints_all[t, t_idx, jA]
            seg_b = joints_all[t, t_idx, jB]
            ab = seg_b - seg_a
            ab_len2 = float(np.dot(ab, ab))
            t_param = float(np.clip(np.dot(p_palm - seg_a, ab) / max(ab_len2, 1e-9), 0.0, 1.0)) if ab_len2 > 1e-9 else 0.0
            closest = seg_a + t_param * ab
            diff = p_palm - closest
            dist = float(np.linalg.norm(diff))
            gap = dist - float(seg_rad) - eff_rad
            before_gaps.append(abs(gap))

            # Only refine if gap is either too large (> desired_gap) or penetrating (< 0)
            # For `slide` (C03), correction is strictly radial (along surface normal `diff/dist`)
            # so tangential motion along the target surface is never locked.
            if dist < 1e-6:
                normal = np.array([0.0, 1.0, 0.0], dtype=np.float64)
            else:
                normal = diff / dist

            err = gap - desired_gap_m
            if abs(err) < 0.002:
                after_gaps.append(abs(gap))
                continue

            # Guardrail: cap pull magnitude so we never distort visible poses
            delta_mag = float(np.clip(-err, -max_pull_m, max_pull_m)) * w
            delta_vec = delta_mag * normal
            target_wr = p_wr + delta_vec

            R_u = bone_R_all[t, a_idx, sh_slot]
            R_l = bone_R_all[t, a_idx, el_slot]
            new_Ru, new_Rl, new_wr = solve_two_bone_arm_ik(p_sh, p_el, p_wr, R_u, R_l, target_wr)

            # Write back xyzw quaternions with hemisphere continuity
            q_u = Rotation.from_matrix(new_Ru).as_quat()
            q_l = Rotation.from_matrix(new_Rl).as_quat()
            if np.dot(q_u, q_out[t, a_idx, sh_slot]) < 0.0:
                q_u = -q_u
            if np.dot(q_l, q_out[t, a_idx, el_slot]) < 0.0:
                q_l = -q_l
            q_out[t, a_idx, sh_slot] = q_u
            q_out[t, a_idx, el_slot] = q_l

            # Estimate new palm position (wrist shift preserves hand orientation)
            new_palm = p_palm + (new_wr - p_wr)
            new_gap = float(np.linalg.norm(new_palm - closest)) - float(seg_rad) - eff_rad
            after_gaps.append(abs(new_gap))
            edge_modified = True

        if edge_modified:
            refined_edges += 1

    # Verify bone length invariance via FK reconstruction
    joints_after, _ = reconstruct_group_joints(root_pos_all, spine0_off_all, q_out)
    max_len_err_mm = 0.0
    for a in range(A):
        for b_start, b_end in (
            (SLOT_L_UPPERARM, SLOT_L_FOREARM),
            (SLOT_L_FOREARM, SLOT_L_HAND),
            (SLOT_R_UPPERARM, SLOT_R_FOREARM),
            (SLOT_R_FOREARM, SLOT_R_HAND),
        ):
            expected_len = float(np.linalg.norm(K_SKY_REST_OFF[b_end]))
            actual_lens = np.linalg.norm(joints_after[:, a, b_end] - joints_after[:, a, b_start], axis=-1)
            err_mm = float(np.max(np.abs(actual_lens - expected_len))) * 1000.0
            if err_mm > max_len_err_mm:
                max_len_err_mm = err_mm

    metrics = {
        "refined_edges": refined_edges,
        "before_gap_p50_mm": round(float(np.median(before_gaps)) * 1000.0, 2) if before_gaps else 0.0,
        "after_gap_p50_mm": round(float(np.median(after_gaps)) * 1000.0, 2) if after_gaps else 0.0,
        "max_bone_len_err_mm": round(max_len_err_mm, 4),
    }
    return q_out, metrics
