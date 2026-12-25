#!/usr/bin/env python3
"""M3 Interactions & Local-Frame Contact Detection (TZ Section 09).

Detects body-to-body, self-contact, and environment-support contact intervals in
OStimGTA Skyrim space using exact forward kinematics (`K_SKY_REST_OFF`, `SEGS`):
  - Local target-segment coordinates: `v(t) = R(t)^T (p(t) - o(t))`
  - Signed surface gap: `gap(t) = ||p(t) - c(t)|| - r_seg - r_eff`
  - Windowed drift: `drift(t) = ||v(t) - median_window(v)||`
  - Distinct states: `none`, `occluded`, `touch`, `hold`, `slide`, `support`
  - Viterbi sequence decoder per `(actor, effector)` with switch penalty
  - Non-OCTK contacts (furniture/floor, knees) stored in project, excluded from OCTK
  - Partner-change boundary detection (C06)
  - Two-level verification against compiled OCTK v1 (`CONTACT_MISMATCH`)
"""

from __future__ import annotations

import struct
import sys
from pathlib import Path
from typing import Any, Dict, List, Optional, Sequence, Tuple

import numpy as np
from scipy.ndimage import median_filter
from scipy.spatial.transform import Rotation

REPO_ROOT = Path(__file__).resolve().parents[2]
TOOLS_DIR = REPO_ROOT / "tools"
if str(TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(TOOLS_DIR))

from audit_animations import (  # noqa: E402
    CJOINT_HEAD_TOP,
    CJOINT_L_PALM,
    CJOINT_R_PALM,
    K_CONTACT_JOINTS,
    K_SKY_PARENT,
    K_SKY_REST_OFF,
    SLOT_HEAD,
    SLOT_L_CALF,
    SLOT_L_FOOT,
    SLOT_L_FOREARM,
    SLOT_L_HAND,
    SLOT_L_THIGH,
    SLOT_L_TOE0,
    SLOT_L_UPPERARM,
    SLOT_NECK,
    SLOT_PELVIS,
    SLOT_R_CALF,
    SLOT_R_FOOT,
    SLOT_R_FOREARM,
    SLOT_R_HAND,
    SLOT_R_THIGH,
    SLOT_R_TOE0,
    SLOT_R_UPPERARM,
    SLOT_SPINE0,
    SLOT_SPINE1,
    SLOT_SPINE2,
)
import bake_contacts as bc  # noqa: E402

from .project import (
    DIAG_CONTACT_MISMATCH,
    VIS_OCCLUDED,
    VIS_OUT_OF_FRAME,
    VIS_VISIBLE,
)

# Human-readable region names for the 18 segments in bake_contacts.SEGS
SEGMENT_NAMES: Tuple[str, ...] = (
    "head",        # 0: HEAD -> HEAD_TOP
    "neck",        # 1: NECK -> HEAD
    "upper_chest", # 2: SPINE2 -> NECK
    "upper_torso", # 3: SPINE1 -> SPINE2
    "lower_torso", # 4: SPINE0 -> SPINE1
    "pelvis",      # 5: PELVIS -> SPINE0
    "upperarm_L",  # 6
    "upperarm_R",  # 7
    "forearm_L",   # 8
    "forearm_R",   # 9
    "hand_L",      # 10
    "hand_R",      # 11
    "thigh_L",     # 12
    "thigh_R",     # 13
    "calf_L",      # 14
    "calf_R",      # 15
    "foot_L",      # 16
    "foot_R",      # 17
)

# Effector definitions: (name, joint_idx, octk_eff_code_or_None, radius_m, reach_m, allowed_self_segs, allow_env)
CJOINT_MOUTH = K_CONTACT_JOINTS  # 25
EFFECTOR_SPECS: List[Dict[str, Any]] = [
    {
        "name": "hand_L",
        "joint": CJOINT_L_PALM,
        "vis_slot": SLOT_L_HAND,
        "octk_code": bc.EFF_LH,
        "radius": 0.032,
        "reach": 0.055,
        "allowed_target_segs": tuple(range(16)),
        "self_segs": tuple(bc.SELF_HAND_SEGS),
        "allow_env": True,
    },
    {
        "name": "hand_R",
        "joint": CJOINT_R_PALM,
        "vis_slot": SLOT_R_HAND,
        "octk_code": bc.EFF_RH,
        "radius": 0.032,
        "reach": 0.055,
        "allowed_target_segs": tuple(range(16)),
        "self_segs": tuple(bc.SELF_HAND_SEGS),
        "allow_env": True,
    },
    {
        "name": "mouth",
        "joint": CJOINT_MOUTH,
        "vis_slot": SLOT_HEAD,
        "octk_code": bc.EFF_MOUTH,
        "radius": 0.030,
        "reach": 0.055,
        "allowed_target_segs": tuple(range(18)),
        "self_segs": (),
        "allow_env": False,
    },
    {
        "name": "foot_L",
        "joint": SLOT_L_FOOT,
        "vis_slot": SLOT_L_FOOT,
        "octk_code": bc.EFF_LF,
        "radius": 0.038,
        "reach": 0.045,
        "allowed_target_segs": tuple(range(18)),
        "self_segs": (),
        "allow_env": True,
    },
    {
        "name": "foot_R",
        "joint": SLOT_R_FOOT,
        "vis_slot": SLOT_R_FOOT,
        "octk_code": bc.EFF_RF,
        "radius": 0.038,
        "reach": 0.045,
        "allowed_target_segs": tuple(range(18)),
        "self_segs": (),
        "allow_env": True,
    },
    # Project-only effectors (C05: knees/support, never emitted as fake OCTK codes)
    {
        "name": "knee_L",
        "joint": SLOT_L_CALF,
        "vis_slot": SLOT_L_CALF,
        "octk_code": None,
        "radius": 0.055,
        "reach": 0.050,
        "allowed_target_segs": (),
        "self_segs": (),
        "allow_env": True,
    },
    {
        "name": "knee_R",
        "joint": SLOT_R_CALF,
        "vis_slot": SLOT_R_CALF,
        "octk_code": None,
        "radius": 0.055,
        "reach": 0.050,
        "allowed_target_segs": (),
        "self_segs": (),
        "allow_env": True,
    },
]

EFFECTOR_BY_NAME = {e["name"]: e for e in EFFECTOR_SPECS}
OCTK_CODE_TO_NAME = {
    bc.EFF_LH: "hand_L",
    bc.EFF_RH: "hand_R",
    bc.EFF_MOUTH: "mouth",
    bc.EFF_LF: "foot_L",
    bc.EFF_RF: "foot_R",
}


def reconstruct_actor_joints(
    root_pos: np.ndarray,
    spine0_off: np.ndarray,
    q_deltas: np.ndarray,
) -> Tuple[np.ndarray, np.ndarray]:
    """Reconstruct exact 26 Skyrim contact joints + 22 bone rotation matrices.

    Args:
        root_pos: (T, 3) pelvis world position in metres
        spine0_off: (T, 3) pelvis -> spine0 offset in metres
        q_deltas: (T, 52, 4) xyzw world rotation deltas per canonical bone slot

    Returns:
        joints: (T, 26, 3) world positions (0..24 = K_CONTACT_JOINTS, 25 = mouth)
        bone_R: (T, 22, 3, 3) world rotation matrices for slots 0..21
    """
    T = root_pos.shape[0]
    joints = np.zeros((T, K_CONTACT_JOINTS + 1, 3), dtype=np.float64)
    bone_R = np.zeros((T, 22, 3, 3), dtype=np.float64)

    for b in range(22):
        q = np.asarray(q_deltas[:, b, :], dtype=np.float64)
        norms = np.linalg.norm(q, axis=-1, keepdims=True)
        q = np.where(norms > 1e-8, q / np.maximum(norms, 1e-8), np.array([0.0, 0.0, 0.0, 1.0]))
        bone_R[:, b] = Rotation.from_quat(q).as_matrix()

    joints[:, SLOT_PELVIS] = root_pos
    joints[:, SLOT_SPINE0] = root_pos + spine0_off

    for j in range(2, K_CONTACT_JOINTS):
        p = K_SKY_PARENT[j]
        off = K_SKY_REST_OFF[j]
        # bone_R[:, p] @ off
        joints[:, j] = joints[:, p] + np.einsum("tij,j->ti", bone_R[:, p], off)

    # Mouth = head + R_head @ HEAD_TO_MOUTH
    joints[:, CJOINT_MOUTH] = joints[:, SLOT_HEAD] + np.einsum(
        "tij,j->ti", bone_R[:, SLOT_HEAD], bc.HEAD_TO_MOUTH
    )
    return joints, bone_R


def reconstruct_group_joints(
    root_pos_all: np.ndarray,
    spine0_off_all: np.ndarray,
    q_deltas_all: np.ndarray,
) -> Tuple[np.ndarray, np.ndarray]:
    """Reconstruct (T, A, 26, 3) joints and (T, A, 22, 3, 3) rotations for all actors."""
    T, A = root_pos_all.shape[:2]
    joints_all = np.zeros((T, A, K_CONTACT_JOINTS + 1, 3), dtype=np.float64)
    bone_R_all = np.zeros((T, A, 22, 3, 3), dtype=np.float64)
    for a in range(A):
        j, r = reconstruct_actor_joints(
            root_pos_all[:, a], spine0_off_all[:, a], q_deltas_all[:, a]
        )
        joints_all[:, a] = j
        bone_R_all[:, a] = r
    return joints_all, bone_R_all


def _build_segment_frames(
    seg_a_pos: np.ndarray,
    seg_b_pos: np.ndarray,
    parent_R: np.ndarray,
) -> np.ndarray:
    """Build orthonormal local frame R(t) [T, 3, 3] for a capsule segment A->B.

    Column 2 (local Z) aligns with segment axis (B - A); columns 0,1 are
    orthogonalized against parent_R's X axis so twist stays smooth.
    """
    axis = seg_b_pos - seg_a_pos
    seg_len = np.linalg.norm(axis, axis=-1, keepdims=True)
    z = np.where(seg_len > 1e-6, axis / np.maximum(seg_len, 1e-6), np.array([0.0, 0.0, 1.0]))

    ref = parent_R[:, :, 0]  # (T, 3)
    # If ref is nearly parallel to z, fallback to parent_R[:, :, 1]
    dot = np.sum(ref * z, axis=-1, keepdims=True)
    alt = parent_R[:, :, 1]
    ref = np.where(np.abs(dot) > 0.92, alt, ref)

    x = ref - np.sum(ref * z, axis=-1, keepdims=True) * z
    xn = np.linalg.norm(x, axis=-1, keepdims=True)
    x = np.where(xn > 1e-6, x / np.maximum(xn, 1e-6), np.array([1.0, 0.0, 0.0]))
    y = np.cross(z, x)
    return np.stack([x, y, z], axis=-1)  # (T, 3, 3)


def compute_local_segment_metrics(
    p: np.ndarray,
    seg_a: np.ndarray,
    seg_b: np.ndarray,
    seg_R: np.ndarray,
    seg_radius: float,
    eff_radius: float,
    window_frames: int = 9,
) -> Dict[str, np.ndarray]:
    """Compute TZ Section 09 local-frame contact features for one effector-segment pair.

    Args:
        p: (T, 3) effector world position
        seg_a: (T, 3) target segment start o(t)
        seg_b: (T, 3) target segment end
        seg_R: (T, 3, 3) target segment local rotation R(t)
        seg_radius: target capsule radius (m)
        eff_radius: effector radius (m)
        window_frames: rolling window size for median drift

    Returns:
        dict with `v` (T,3), `gap` (T,), `t_param` (T,), `drift` (T,), `closest` (T,3)
    """
    ab = seg_b - seg_a
    ab_len2 = np.sum(ab * ab, axis=-1)
    ap = p - seg_a
    t_param = np.where(ab_len2 > 1e-9, np.sum(ap * ab, axis=-1) / np.maximum(ab_len2, 1e-9), 0.0)
    t_param = np.clip(t_param, 0.0, 1.0)
    closest = seg_a + t_param[:, None] * ab
    dist = np.linalg.norm(p - closest, axis=-1)
    gap = dist - float(seg_radius) - float(eff_radius)

    # Local coordinates: v(t) = R(t)^T (p(t) - o(t))
    v = np.einsum("tji,tj->ti", seg_R, ap)

    mw = max(3, window_frames | 1)
    v_med = median_filter(v, size=(mw, 1), mode="nearest")
    drift = np.linalg.norm(v - v_med, axis=-1)

    return {
        "v": v,
        "gap": gap,
        "t_param": t_param,
        "drift": drift,
        "closest": closest,
    }


def _viterbi_decode(
    state_scores: np.ndarray,
    switch_penalty: float,
) -> np.ndarray:
    """Maximize total score across time with fixed penalty for state transitions.

    Args:
        state_scores: (T, S) per-frame utility of each state (state 0 = none)
        switch_penalty: penalty subtracted whenever s[t] != s[t-1]

    Returns:
        path: (T,) int32 optimal state indices
    """
    T, S = state_scores.shape
    if T == 0:
        return np.zeros((0,), dtype=np.int32)

    dp = np.zeros((T, S), dtype=np.float64)
    ptr = np.zeros((T, S), dtype=np.int32)
    dp[0] = state_scores[0]

    for t in range(1, T):
        prev = dp[t - 1]
        best_prev_idx = int(np.argmax(prev))
        best_prev_val = float(prev[best_prev_idx])

        # For each state s: either stay in s (prev[s]) or switch from best_prev_idx (best_prev_val - switch_penalty)
        stay_val = prev
        switch_val = best_prev_val - switch_penalty
        use_stay = stay_val >= switch_val
        dp[t] = state_scores[t] + np.where(use_stay, stay_val, switch_val)
        ptr[t] = np.where(use_stay, np.arange(S, dtype=np.int32), best_prev_idx)

    path = np.zeros(T, dtype=np.int32)
    path[T - 1] = int(np.argmax(dp[T - 1]))
    for t in range(T - 2, -1, -1):
        path[t] = ptr[t + 1, path[t + 1]]
    return path


def detect_shot_contacts(
    shot_id: str,
    time_s: np.ndarray,
    root_pos_all: np.ndarray,
    spine0_off_all: np.ndarray,
    q_deltas_all: np.ndarray,
    actor_ids: Sequence[str],
    visibility_all: Optional[np.ndarray] = None,
    *,
    fps: float = 30.0,
    min_contact_s: float = 0.20,
    switch_cost_s: float = 0.15,
    floor_z: float = 0.0,
    support_planes: Optional[List[Dict[str, Any]]] = None,
) -> Tuple[List[Dict[str, Any]], List[Dict[str, Any]]]:
    """Detect all body-to-body, self, and support contacts in a shot.

    Returns:
        contacts: list of contact edge dicts (matching `contact.example.json` schema)
        partner_change_boundaries: list of `{frame, time_s, actor_id, effector, from_target, to_target}`
    """
    T, A = root_pos_all.shape[:2]
    if T < 2 or A == 0:
        return [], []

    joints_all, bone_R_all = reconstruct_group_joints(
        root_pos_all, spine0_off_all, q_deltas_all
    )

    # Precompute segment frames for every (actor, seg_idx)
    seg_frames: Dict[Tuple[int, int], np.ndarray] = {}
    for a in range(A):
        for s_idx, (jA, jB, _rad) in enumerate(bc.SEGS):
            p_slot = jA if jA < 22 else SLOT_PELVIS
            seg_frames[(a, s_idx)] = _build_segment_frames(
                joints_all[:, a, jA], joints_all[:, a, jB], bone_R_all[:, a, p_slot]
            )

    planes = list(support_planes or [])
    if not any(pl.get("id") == "env:floor" for pl in planes):
        planes.insert(0, {"id": "env:floor", "region": "floor", "z": float(floor_z)})

    min_frames = max(2, int(round(min_contact_s * fps)))
    switch_penalty = float(switch_cost_s * fps)
    win_frames = max(5, int(round(0.30 * fps)))

    contacts: List[Dict[str, Any]] = []
    partner_boundaries: List[Dict[str, Any]] = []

    for a_idx in range(A):
        actor_id = actor_ids[a_idx]
        for spec in EFFECTOR_SPECS:
            eff_name = spec["name"]
            eff_j = spec["joint"]
            vis_slot = spec["vis_slot"]
            eff_rad = float(spec["radius"])
            reach = float(spec["reach"])
            p = joints_all[:, a_idx, eff_j]  # (T, 3)

            # Build candidate states: state 0 is "none"
            states: List[Dict[str, Any]] = [{"kind": "none"}]
            scores_list: List[np.ndarray] = [np.zeros(T, dtype=np.float64)]
            metrics_by_state: Dict[int, Dict[str, Any]] = {}

            # 1. Body-to-body & self-contact candidates
            for t_idx in range(A):
                is_self = (t_idx == a_idx)
                allowed = spec["self_segs"] if is_self else spec["allowed_target_segs"]
                for s_idx in allowed:
                    jA, jB, s_rad = bc.SEGS[s_idx]
                    m = compute_local_segment_metrics(
                        p,
                        joints_all[:, t_idx, jA],
                        joints_all[:, t_idx, jB],
                        seg_frames[(t_idx, s_idx)],
                        seg_radius=float(s_rad),
                        eff_radius=eff_rad,
                        window_frames=win_frames,
                    )
                    gap = m["gap"]
                    # Score > 0 only when gap < reach (prevents false sticking when gap is visible, C02)
                    # Margin = (reach - gap) / reach in [-inf, +1.5]
                    s_val = np.where(
                        gap <= reach,
                        np.clip((reach - gap) / max(reach, 1e-4), 0.0, 1.4),
                        -np.clip((gap - reach) / max(reach, 1e-4), 0.0, 2.0),
                    )
                    # Slight preference against self-contact when an equally close partner exists
                    if is_self:
                        s_val = s_val - 0.05

                    # If effector is occluded on a frame, reduce penalty to 0 so Viterbi can bridge from visible ends
                    if visibility_all is not None:
                        eff_vis = visibility_all[:, a_idx, vis_slot]
                        occ_mask = (eff_vis == VIS_OCCLUDED) | (eff_vis == VIS_OUT_OF_FRAME)
                        s_val = np.where(occ_mask & (s_val < 0.0), -0.05, s_val)

                    st_idx = len(states)
                    states.append({
                        "kind": "body",
                        "target_idx": t_idx,
                        "target_id": actor_ids[t_idx],
                        "seg_idx": s_idx,
                        "region": SEGMENT_NAMES[s_idx],
                        "is_self": is_self,
                    })
                    scores_list.append(s_val)
                    metrics_by_state[st_idx] = m

            # 2. Environment / furniture support candidates (C05)
            if spec["allow_env"]:
                for pl in planes:
                    z_plane = float(pl["z"])
                    gap_z = (p[:, 2] - z_plane) - eff_rad
                    # Support requires being close to plane (within reach) and not deeply underground
                    s_val = np.where(
                        (gap_z <= reach) & (gap_z >= -0.08),
                        np.clip((reach - np.abs(gap_z)) / max(reach, 1e-4), 0.0, 1.1) - 0.08,
                        -1.5,
                    )
                    st_idx = len(states)
                    states.append({
                        "kind": "env",
                        "target_idx": -1,
                        "target_id": pl["id"],
                        "seg_idx": -1,
                        "region": pl.get("region", "floor"),
                        "is_self": False,
                        "plane_z": z_plane,
                    })
                    scores_list.append(s_val)
                    # Compute planar drift for support
                    dp_xy = np.diff(p[:, :2], axis=0, prepend=p[:1, :2])
                    speed_xy = np.linalg.norm(dp_xy, axis=-1) * fps
                    metrics_by_state[st_idx] = {
                        "gap": gap_z,
                        "drift": speed_xy / max(fps, 1.0),
                        "v": p.copy(),
                    }

            score_mat = np.stack(scores_list, axis=1)  # (T, S)
            path = _viterbi_decode(score_mat, switch_penalty=switch_penalty)

            # Extract contiguous non-zero runs
            runs: List[Tuple[int, int, int]] = []
            cur_s = int(path[0])
            run_start = 0
            for t in range(1, T):
                if int(path[t]) != cur_s:
                    if cur_s != 0 and (t - run_start) >= min_frames:
                        runs.append((run_start, t, cur_s))
                    cur_s = int(path[t])
                    run_start = t
            if cur_s != 0 and (T - run_start) >= min_frames:
                runs.append((run_start, T, cur_s))

            # Track body-target transitions for C06 partner-change boundary detection
            prev_body_run: Optional[Tuple[int, int, str]] = None

            for r0, r1, st_idx in runs:
                st = states[st_idx]
                m = metrics_by_state[st_idx]
                gap_seg = m["gap"][r0:r1]
                drift_seg = m["drift"][r0:r1]
                mean_gap = float(np.mean(gap_seg))
                med_drift = float(np.median(drift_seg))
                gap_std = float(np.std(gap_seg))

                # Determine visibility & provenance
                vis_str = "visible"
                prov_str = "inferred"
                evidence = ["surface_gap"]
                if visibility_all is not None:
                    v_arr = visibility_all[r0:r1, a_idx, vis_slot]
                    occ_frac = float(np.mean((v_arr == VIS_OCCLUDED) | (v_arr == VIS_OUT_OF_FRAME)))
                    if occ_frac >= 0.5:
                        vis_str = "occluded"
                        evidence.append("visible_boundaries")

                # Classify contact mode (Section 09: support / hold / slide / touch)
                if st["kind"] == "env":
                    mode_str = "support"
                    evidence.append("plane_support")
                else:
                    # Compute tangential motion in target local frame
                    v_seg = m["v"][r0:r1]
                    v_range = float(np.linalg.norm(np.max(v_seg, axis=0) - np.min(v_seg, axis=0)))
                    if med_drift <= 0.022 and v_range <= 0.065:
                        mode_str = "hold"
                        evidence.append("relative_motion")
                    elif gap_std <= 0.022 and v_range > 0.065:
                        mode_str = "slide"
                        evidence.append("constant_normal_tangential_motion")
                    else:
                        mode_str = "touch"

                # Confidence in [0.35, 0.99]
                gap_conf = float(np.clip(1.0 - max(0.0, mean_gap) / max(reach, 1e-4), 0.1, 1.0))
                conf = round(float(np.clip(0.45 + 0.50 * gap_conf - (0.12 if vis_str == "occluded" else 0.0), 0.35, 0.99)), 3)

                # Runner-up alternative at midpoint
                mid = (r0 + r1) // 2
                row_scores = score_mat[mid].copy()
                row_scores[st_idx] = -1e9
                alt_idx = int(np.argmax(row_scores))
                alt_st = states[alt_idx]
                alternatives = [{
                    "target_id": None if alt_st["kind"] == "none" else alt_st["target_id"],
                    "mode": "none" if alt_st["kind"] == "none" else "touch",
                }]

                edge: Dict[str, Any] = {
                    "shot_id": shot_id,
                    "span_s": [round(float(time_s[r0]), 4), round(float(time_s[r1 - 1]), 4)],
                    "span_frames": [int(r0), int(r1)],
                    "actor_id": actor_id,
                    "actor_index": int(a_idx),
                    "effector": eff_name,
                    "octk_effector": spec["octk_code"],
                    "target_id": st["target_id"],
                    "target_index": int(st["target_idx"]),
                    "region": st["region"],
                    "segment_index": int(st["seg_idx"]),
                    "is_self": bool(st["is_self"]),
                    "mode": mode_str,
                    "visibility": vis_str,
                    "provenance": prov_str,
                    "confidence": conf,
                    "mean_gap_m": round(mean_gap, 4),
                    "drift_m": round(med_drift, 4),
                    "alternatives": alternatives,
                    "evidence": evidence,
                }
                contacts.append(edge)

                # Check C06 partner-change boundary (human target A -> different human target B)
                if st["kind"] == "body" and not st["is_self"]:
                    if prev_body_run is not None:
                        _p0, p1, prev_tid = prev_body_run
                        if prev_tid != st["target_id"]:
                            b_frame = int((p1 + r0) // 2)
                            partner_boundaries.append({
                                "frame": b_frame,
                                "time_s": round(float(time_s[min(b_frame, T - 1)]), 4),
                                "actor_id": actor_id,
                                "effector": eff_name,
                                "from_target": prev_tid,
                                "to_target": st["target_id"],
                            })
                    prev_body_run = (r0, r1, st["target_id"])

    return contacts, partner_boundaries


def _fnv1a64(s: str) -> int:
    h = 14695981039346656037
    for b in s.encode("utf-8"):
        h ^= b
        h = (h * 1099511628211) & 0xFFFFFFFFFFFFFFFF
    return h


def parse_octk_contacts(octk_path: str | Path) -> Dict[int, List[List[Dict[str, Any]]]]:
    """Parse `data/contact_tracks.bin` (OCTK v1) into `{speed_key: [[contact_dict, ...], ...]}`."""
    data = Path(octk_path).read_bytes()
    if len(data) < 32 or data[:4] != b"OCTK":
        raise ValueError(f"Invalid OCTK file: {octk_path}")
    _magic, version, n_speeds, n_actors, n_contacts, name_bytes, _chk, _res = struct.unpack_from(
        "<4sIIIIIII", data, 0
    )
    if version != 1:
        raise ValueError(f"Unsupported OCTK version: {version}")

    off_speeds = 32
    off_actors = off_speeds + 16 * n_speeds
    off_contacts = off_actors + 12 * n_actors

    out: Dict[int, List[List[Dict[str, Any]]]] = {}
    for s in range(n_speeds):
        key, first_actor, actor_count = struct.unpack_from("<QIB", data, off_speeds + 16 * s)
        actors_list: List[List[Dict[str, Any]]] = []
        for a in range(actor_count):
            a_off = off_actors + 12 * (first_actor + a)
            first_c, c_count, _pad, dur = struct.unpack_from("<IHHI", data, a_off)
            dur_f = struct.unpack_from("<f", data, a_off + 8)[0]
            c_list: List[Dict[str, Any]] = []
            for c in range(c_count):
                c_off = off_contacts + 16 * (first_c + c)
                eff_tgt, seg, flags, conf, start_u, end_u, fi, fo, t_u, ox, oy, oz, spread, act = struct.unpack_from(
                    "<BBBBHHBBBbbbBB", data, c_off
                )
                eff_code = (eff_tgt >> 4) & 0xF
                tgt_slot = eff_tgt & 0xF
                c_list.append({
                    "effector": OCTK_CODE_TO_NAME.get(eff_code, f"eff_{eff_code}"),
                    "eff_code": eff_code,
                    "target_slot": tgt_slot,
                    "segment": seg,
                    "flags": flags,
                    "confidence": conf / 255.0,
                    "start_s": (start_u / 65535.0) * dur_f,
                    "end_s": (end_u / 65535.0) * dur_f,
                    "duration_s": dur_f,
                })
            actors_list.append(c_list)
        out[key] = actors_list
    return out


def verify_contacts_against_octk(
    node_id: str,
    speed_index: int,
    node_contacts: List[Dict[str, Any]],
    octk_parsed: Dict[int, List[List[Dict[str, Any]]]],
    actor_index_to_slot: Dict[int, int],
    node_start_s: float,
    node_duration_s: float,
) -> List[Dict[str, Any]]:
    """Two-level contact verification (TZ Section 09).

    Compares video-detected body contacts against OCTK v1 baked intervals.
    Emits `CONTACT_MISMATCH` diagnostics when a strong OCTK-expressible video
    contact disagrees with the baked OCTK database.
    """
    diags: List[Dict[str, Any]] = []
    key = _fnv1a64(f"{node_id.lower()}#{speed_index}")
    octk_actors = octk_parsed.get(key)
    if octk_actors is None:
        return diags

    for edge in node_contacts:
        if edge.get("octk_effector") is None:
            # Non-OCTK effector (e.g. knee/furniture support C05) — intentionally excluded
            continue
        if edge.get("target_index", -1) < 0:
            continue
        if edge.get("confidence", 0.0) < 0.72:
            continue
        a_slot = actor_index_to_slot.get(edge["actor_index"])
        t_slot = actor_index_to_slot.get(edge["target_index"])
        if a_slot is None or t_slot is None or a_slot >= len(octk_actors):
            continue

        s0 = max(0.0, float(edge["span_s"][0]) - node_start_s)
        s1 = min(node_duration_s, float(edge["span_s"][1]) - node_start_s)
        if (s1 - s0) < 0.25:
            continue

        # Check if any OCTK record for this (a_slot, effector) matches target_slot with time overlap
        matched = False
        for rec in octk_actors[a_slot]:
            if rec["effector"] != edge["effector"]:
                continue
            if rec["target_slot"] != t_slot:
                continue
            # Full-clip flag or interval overlap
            if (rec["flags"] & bc.F_FULL) != 0:
                matched = True
                break
            o0, o1 = rec["start_s"], rec["end_s"]
            if o0 <= o1:
                overlap = max(0.0, min(s1, o1) - max(s0, o0))
            else:
                # Wraps across loop seam (C04)
                overlap = max(0.0, min(s1, node_duration_s) - max(s0, o0)) + max(0.0, min(s1, o1) - max(s0, 0.0))
            if overlap >= 0.15:
                matched = True
                break

        if not matched:
            diags.append({
                "code": DIAG_CONTACT_MISMATCH,
                "severity": "warning",
                "node_id": node_id,
                "actor_id": edge["actor_id"],
                "effector": edge["effector"],
                "target_id": edge["target_id"],
                "region": edge["region"],
                "span_s": [round(s0, 3), round(s1, 3)],
                "message": (
                    f"Video contact {edge['actor_id']}.{edge['effector']} -> "
                    f"{edge['target_id']}.{edge['region']} ({edge['mode']}) not confirmed in OCTK v1."
                ),
            })

    return diags
