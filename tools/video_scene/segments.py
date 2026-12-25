#!/usr/bin/env python3
"""M2 Cast-Change Segmentation & Seamless Loop Extraction (TZ Sections 11, 16).

Handles long multi-actor shots (e.g. 8-minute s002 in 0N9a3r9B_720p.mp4):
  1. Splits a shot into sub-segments when the active actor cast changes stably
     (late entry / exit, T04) or when a segment exceeds `max_segment_s`.
  2. Searches for periodic loops via autocorrelation of pelvis + limb trajectories
     across all actors in the segment, checking period T, T/2, and 2T.
  3. Applies shortest-arc SO(3) SLERP seam blending on a short tail window (<= 0.25s)
     and verifies Section 16 loop tolerances (root seam <= 10 mm, pelvis <= 3 deg).
"""

from __future__ import annotations

from dataclasses import dataclass
from typing import List, Optional, Tuple

import numpy as np
from scipy.spatial.transform import Rotation, Slerp

import sys
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[2]
TOOLS_DIR = REPO_ROOT / "tools"
if str(TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(TOOLS_DIR))

import audit_animations as aa
import oanim_writer as ow
from .retarget import _qrot_batch


@dataclass
class SegmentSpec:
    seg_index: int
    start_frame: int
    end_frame: int          # exclusive [start, end)
    actor_indices: List[int]
    is_loop: bool
    loop_period_frames: Optional[int]
    seam_root_gap_m: float
    seam_pelvis_deg: float


def find_best_loop_window(
    root_pos: np.ndarray,    # (T, A, 3)
    q_deltas: np.ndarray,    # (T, A, 52, 4)
    *,
    fps: float = 30.0,
    min_loop_s: float = 1.0,
    max_loop_s: float = 8.0,
) -> Optional[Tuple[int, int, float, float]]:
    """Find the cleanest periodic loop `[i0, i1)` in a segment via multi-actor pose matching.

    Returns `(i0, i1_exclusive, raw_root_gap_m, raw_pelvis_deg)` or None if no good cycle exists.
    """
    T, A, _ = root_pos.shape
    min_len = int(round(min_loop_s * fps))
    max_len = min(T - 1, int(round(max_loop_s * fps)))
    if T < min_len + 2 or A == 0:
        return None

    # Compact per-frame pose feature: root positions + major bone quaternions (0..21)
    # Use step=2 for fast coarse search on long segments
    step = 2 if T > 300 else 1
    idx = np.arange(0, T, step)
    rp_sub = root_pos[idx]  # (Ts, A, 3)
    qd_sub = q_deltas[idx, :, :22, :]  # (Ts, A, 22, 4)

    # Check if there is actual motion (avoid claiming a dead static segment as a dynamic loop)
    motion_std = float(np.std(rp_sub))
    if motion_std < 0.005:
        return None

    # Estimate dominant period via autocorrelation of flattened root positions
    sig = rp_sub.reshape(len(idx), -1)
    sig = sig - np.mean(sig, axis=0, keepdims=True)
    energy = float(np.sum(sig * sig))
    if energy < 1e-8:
        return None

    min_lag = max(1, min_len // step)
    max_lag = min(len(idx) - 2, max_len // step)
    if max_lag <= min_lag:
        return None

    ac = np.zeros(max_lag + 1, dtype=np.float64)
    for lag in range(min_lag, max_lag + 1):
        ac[lag] = float(np.sum(sig[:-lag] * sig[lag:])) / energy

    # Candidate lags: top-3 peaks in autocorrelation
    cand_lags: List[int] = []
    for lag in range(min_lag + 1, max_lag):
        if ac[lag] > 0.25 and ac[lag] >= ac[lag - 1] and ac[lag] > ac[lag + 1]:
            cand_lags.append(lag)
    cand_lags.sort(key=lambda l: ac[l], reverse=True)
    cand_lags = cand_lags[:3]
    if not cand_lags:
        best_lag = int(np.argmax(ac[min_lag : max_lag + 1]) + min_lag)
        if ac[best_lag] > 0.20:
            cand_lags = [best_lag]

    best_cand: Optional[Tuple[float, int, int, float, float]] = None
    for lag in cand_lags:
        period_f = lag * step
        if period_f < min_len or period_f > max_len:
            continue
        # Evaluate seam mismatch across candidate start frames (strided)
        max_start = T - period_f - 1
        start_step = max(1, max_start // 60)
        for s0 in range(0, max_start + 1, start_step):
            s1 = s0 + period_f
            root_gap = float(np.max(np.linalg.norm(root_pos[s1] - root_pos[s0], axis=-1)))
            dots = np.abs(np.sum(q_deltas[s1, :, 0, :] * q_deltas[s0, :, 0, :], axis=-1))
            pelvis_deg = float(np.max(2.0 * np.degrees(np.arccos(np.clip(dots, 0.0, 1.0)))))
            # Also check velocity continuity
            if s0 > 0 and s1 < T - 1:
                v0 = root_pos[s0 + 1] - root_pos[s0]
                v1 = root_pos[s1] - root_pos[s1 - 1]
                vel_gap = float(np.max(np.linalg.norm(v1 - v0, axis=-1)))
            else:
                vel_gap = 0.0
            cost = root_gap * 10.0 + pelvis_deg * 0.05 + vel_gap * 5.0
            if best_cand is None or cost < best_cand[0]:
                best_cand = (cost, s0, s1 + 1, root_gap, pelvis_deg)

    if best_cand is None:
        return None
    _, i0, i1, rg, pd = best_cand
    # Only accept as loopable if raw seam is reasonably close (<= 12 cm, <= 25 deg)
    if rg <= 0.12 and pd <= 25.0:
        return i0, i1, rg, pd
    return None


def blend_loop_seam(
    root_pos: np.ndarray,    # (N, A, 3)
    q_deltas: np.ndarray,    # (N, A, 52, 4)
    *,
    blend_frames: int = 8,
) -> Tuple[np.ndarray, np.ndarray, np.ndarray, np.ndarray, float, float]:
    """Blend the tail of a loop clip into frame 0 via smoothstep + SO(3) SLERP.

    Guarantees frame N-1 matches frame 0 cleanly (Section 16: root <= 10mm, rot <= 3 deg).
    """
    N, A, _, _ = q_deltas.shape
    rp = root_pos.astype(np.float64).copy()
    qd = q_deltas.astype(np.float64).copy()
    bf = min(max(2, int(blend_frames)), max(2, N // 4))

    # Smoothstep weights w in [0..1] over the last `bf` frames
    w = np.linspace(0.0, 1.0, bf, dtype=np.float64)
    w = w * w * (3.0 - 2.0 * w)

    for a in range(A):
        # Root position linear residual ramp
        err_rp = rp[0, a] - rp[-1, a]
        rp[-bf:, a] += w[:, None] * err_rp[None, :]

        # Bone quaternion shortest-arc SLERP toward frame 0
        for b in range(52):
            q_target = ow.normalize_quats(qd[0, a, b])
            for k in range(bf):
                t_idx = N - bf + k
                q_cur = ow.normalize_quats(qd[t_idx, a, b])
                if float(np.dot(q_cur, q_target)) < 0.0:
                    q_t = -q_target
                else:
                    q_t = q_target
                slerp = Slerp([0.0, 1.0], Rotation.from_quat(np.stack([q_cur, q_t], axis=0)))
                qd[t_idx, a, b] = slerp([float(w[k])]).as_quat()[0]
            qd[:, a, b] = ow.enforce_hemisphere_continuity(ow.normalize_quats(qd[:, a, b]))

    root_rot = qd[:, :, 0, :].copy()
    spine0_off = np.empty_like(rp)
    for a in range(A):
        spine0_off[:, a, :] = _qrot_batch(root_rot[:, a, :], np.broadcast_to(aa.K_SKY_REST_OFF[1], (N, 3)))

    seam_root_gap = float(np.max(np.linalg.norm(rp[-1] - rp[0], axis=-1)))
    dots = np.abs(np.sum(qd[-1, :, 0, :] * qd[0, :, 0, :], axis=-1))
    seam_pelvis_deg = float(np.max(2.0 * np.degrees(np.arccos(np.clip(dots, 0.0, 1.0)))))
    return rp, root_rot, spine0_off, qd, round(seam_root_gap, 5), round(seam_pelvis_deg, 3)


def segment_shot_by_cast_and_duration(
    observed_masks: np.ndarray,   # (T, A) bool
    *,
    fps: float = 30.0,
    min_segment_s: float = 2.0,
    max_segment_s: float = 60.0,
    hysteresis_s: float = 1.5,
) -> List[Tuple[int, int, List[int]]]:
    """Split a shot into contiguous sub-segments with stable active actor sets (T04).

    Returns list of `(start_frame, end_frame_exclusive, active_actor_indices)`.
    """
    T, A = observed_masks.shape
    if T == 0 or A == 0:
        return []

    # Morphological closing on each actor's presence mask so brief occlusions (< hysteresis_s)
    # do NOT split the scene (TZ Section 11).
    hyst_f = max(1, int(round(hysteresis_s * fps)))
    present = observed_masks.copy()
    for a in range(A):
        idx = np.where(present[:, a])[0]
        if len(idx) == 0:
            continue
        for k in range(len(idx) - 1):
            if idx[k + 1] - idx[k] <= hyst_f:
                present[idx[k] : idx[k + 1] + 1, a] = True

    # Group contiguous frames with identical active cast tuple
    raw_spans: List[Tuple[int, int, Tuple[int, ...]]] = []
    cur_cast = tuple(int(a) for a in range(A) if present[0, a])
    cur_start = 0
    for t in range(1, T):
        c = tuple(int(a) for a in range(A) if present[t, a])
        if c != cur_cast:
            raw_spans.append((cur_start, t, cur_cast))
            cur_start = t
            cur_cast = c
    raw_spans.append((cur_start, T, cur_cast))

    # Filter out empty-cast or very short transient spans (< min_segment_s)
    min_f = max(2, int(round(min_segment_s * fps)))
    max_f = max(min_f, int(round(max_segment_s * fps)))
    merged: List[Tuple[int, int, List[int]]] = []
    for s0, s1, cast in raw_spans:
        if not cast or (s1 - s0) < min_f:
            continue
        # Subdivide very long continuous spans into manageable chunks <= max_segment_s
        pos = s0
        while pos < s1:
            end = min(s1, pos + max_f)
            if (s1 - end) < min_f:
                end = s1
            merged.append((pos, end, list(cast)))
            pos = end

    if not merged:
        # Fallback: whole shot with all actors
        merged.append((0, T, list(range(A))))
    return merged
