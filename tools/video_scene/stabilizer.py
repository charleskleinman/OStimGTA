#!/usr/bin/env python3
"""Physical Scene Stabilization: Camera-Tilt Leveling, Group Drift Removal & Clean Filtering.

Preserves exact 1-to-1 pose and inter-actor spatial fidelity with the source video
while eliminating monocular jitter, camera pitch/roll tilt (which causes lying actors
to appear elevated above kneeling actors), and slow global camera drift:
  1. Light impulse-spike rejection on root positions (5-frame median).
  2. Camera-orbit yaw cancellation ONLY when real large camera orbiting (> 35 deg) occurs;
     static/mild cameras keep exact video orientation.
  3. Automatic floor/bed plane leveling (camera pitch & roll compensation): aligns the
     lowest support points across all actors onto a single horizontal plane Z = 0 so
     lying and kneeling actors rest cleanly on the same surface without levitating.
  4. Slow group-center XY drift removal (preserves exact per-frame relative vectors
     between actors and allows natural pose transitions across long shots!).
  5. Crisp SO(3) quaternion smoothing (no over-blurring of legs or arms).
"""

from __future__ import annotations

from typing import Any, Dict, Tuple

import numpy as np
from scipy.ndimage import gaussian_filter1d, median_filter
from scipy.spatial.transform import Rotation

from .contacts import reconstruct_group_joints

TORSO_AND_ARM_SLOTS = list(range(0, 14))
LOWER_BODY_SLOTS = list(range(14, 22))
FINGER_SLOTS = list(range(22, 52))


def _smooth_quats_gaussian(q: np.ndarray, sigma: float) -> np.ndarray:
    """Hemisphere-consistent Gaussian smoothing on unit quaternions `(T, ..., 4)`."""
    if sigma <= 0.1 or q.shape[0] < 5:
        return q.copy()
    q_cont = q.copy().astype(np.float64)
    for t in range(1, q_cont.shape[0]):
        dots = np.sum(q_cont[t] * q_cont[t - 1], axis=-1, keepdims=True)
        q_cont[t] = np.where(dots < 0.0, -q_cont[t], q_cont[t])
    q_sm = gaussian_filter1d(q_cont, sigma=sigma, axis=0, mode="nearest")
    norms = np.linalg.norm(q_sm, axis=-1, keepdims=True)
    return np.where(norms > 1e-8, q_sm / np.maximum(norms, 1e-8), np.array([0.0, 0.0, 0.0, 1.0]))


def _smooth_quats_median_gaussian(q: np.ndarray, med_win: int, sigma: float) -> np.ndarray:
    """Reject impulse joint spikes via temporal median, then Gaussian smooth on SO(3)."""
    if q.shape[0] < 5:
        return q.copy()
    q_cont = q.copy().astype(np.float64)
    for t in range(1, q_cont.shape[0]):
        dots = np.sum(q_cont[t] * q_cont[t - 1], axis=-1, keepdims=True)
        q_cont[t] = np.where(dots < 0.0, -q_cont[t], q_cont[t])
    if med_win >= 3:
        mw = med_win if med_win % 2 == 1 else med_win + 1
        q_cont = median_filter(q_cont, size=(mw,) + (1,) * (q_cont.ndim - 1), mode="nearest")
    if sigma > 0.1:
        q_cont = gaussian_filter1d(q_cont, sigma=sigma, axis=0, mode="nearest")
    norms = np.linalg.norm(q_cont, axis=-1, keepdims=True)
    return np.where(norms > 1e-8, q_cont / np.maximum(norms, 1e-8), np.array([0.0, 0.0, 0.0, 1.0]))


def _cancel_group_orbit_yaw(
    rp: np.ndarray,
    qd: np.ndarray,
    fps: float,
    min_orbit_deg: float = 35.0,
) -> Tuple[np.ndarray, np.ndarray]:
    """Remove large smooth camera orbit (> min_orbit_deg) around the actor group."""
    T, A = rp.shape[:2]
    if T < 10 or A == 0:
        return rp, qd

    if A >= 2:
        vec = rp[:, 1, :2] - rp[:, 0, :2]
        norms = np.linalg.norm(vec, axis=-1)
        if np.mean(norms > 0.12) < 0.6:
            return rp, qd
        raw_yaw = np.arctan2(vec[:, 1], vec[:, 0])
    else:
        R0 = Rotation.from_quat(qd[:, 0, 0, :]).as_matrix()
        fwd = R0[:, :2, 1]
        raw_yaw = np.arctan2(fwd[:, 1], fwd[:, 0])

    unwrapped = np.unwrap(raw_yaw)
    orbit_yaw = gaussian_filter1d(unwrapped, sigma=max(8.0, 1.2 * fps), axis=0, mode="nearest")
    yaw_span_deg = float(np.rad2deg(np.ptp(orbit_yaw)))
    if yaw_span_deg < min_orbit_deg:
        return rp, qd

    ref_yaw = float(np.median(orbit_yaw))
    delta_yaw = ref_yaw - orbit_yaw

    rp_out = rp.copy()
    qd_out = qd.copy()
    center = np.mean(rp, axis=1, keepdims=True)
    cos_a = np.cos(delta_yaw)
    sin_a = np.sin(delta_yaw)
    for t in range(T):
        ang = float(delta_yaw[t])
        if abs(ang) < 1e-5:
            continue
        c, s = float(cos_a[t]), float(sin_a[t])
        Rz = np.array([[c, -s, 0.0], [s, c, 0.0], [0.0, 0.0, 1.0]], dtype=np.float64)
        rp_out[t] = center[t] + ((rp[t] - center[t]) @ Rz.T)
        r_z = Rotation.from_rotvec(np.array([0.0, 0.0, ang]))
        for a in range(A):
            qd_out[t, a] = (r_z * Rotation.from_quat(qd[t, a])).as_quat()
    return rp_out, qd_out


def _level_floor_plane(
    rp: np.ndarray,
    s0: np.ndarray,
    qd: np.ndarray,
    max_tilt_deg: float = 22.0,
) -> Tuple[np.ndarray, np.ndarray, float, float]:
    """Estimate camera pitch/roll from lowest support joints across actors and level the floor.

    When a camera shoots slightly downward (~8-18 deg pitch), an actor lying further
    from the camera appears elevated above a closer kneeling actor in camera-aligned world
    coords. Fitting a single horizontal support plane to the lowest contact points of all
    actors removes this tilt cleanly.
    """
    T, A = rp.shape[:2]
    if T < 5 or A == 0:
        return rp, qd, 0.0, 0.0

    # Sample up to 240 evenly spaced frames for fast plane estimation
    step = max(1, T // 240)
    idx = np.arange(0, T, step)
    joints_sub, _ = reconstruct_group_joints(rp[idx], s0[idx], qd[idx])
    # Take the lowest 2 joints per actor per sampled frame (feet/knees/pelvis/back)
    pts_list = []
    for ti in range(joints_sub.shape[0]):
        for a in range(A):
            ja = joints_sub[ti, a, :22, :]  # (22, 3)
            low_k = np.argsort(ja[:, 2])[:2]
            pts_list.append(ja[low_k])
    pts = np.concatenate(pts_list, axis=0)  # (N, 3)

    # Check spatial spread in X and Y so we don't fit a degenerate plane
    if pts.shape[0] < 12 or (np.ptp(pts[:, 0]) < 0.35 and np.ptp(pts[:, 1]) < 0.35):
        return rp, qd, 0.0, 0.0

    # Robust IRLS plane fit: z = a*x + b*y + c (Huber weights)
    X = np.column_stack([pts[:, 0], pts[:, 1], np.ones(pts.shape[0], dtype=np.float64)])
    y = pts[:, 2]
    w = np.ones(pts.shape[0], dtype=np.float64)
    coef = np.zeros(3, dtype=np.float64)
    for _ in range(6):
        Xw = X * w[:, None]
        yw = y * w
        coef, *_ = np.linalg.lstsq(Xw, yw, rcond=None)
        resid = y - X @ coef
        # Favor lower envelope (support surface), downweight floating outliers
        scale = max(0.03, float(np.median(np.abs(resid))) * 1.4826)
        w = np.where(resid > 0.0, 1.0 / np.maximum(1.0, resid / scale), 1.0 / np.maximum(1.0, -resid / (scale * 1.5)))

    a_slope, b_slope = float(coef[0]), float(coef[1])
    # Plane normal n = (-a, -b, 1) normalized
    n = np.array([-a_slope, -b_slope, 1.0], dtype=np.float64)
    n /= np.linalg.norm(n)
    z_axis = np.array([0.0, 0.0, 1.0], dtype=np.float64)
    tilt_rad = float(np.arccos(np.clip(np.dot(n, z_axis), -1.0, 1.0)))
    tilt_deg = float(np.rad2deg(tilt_rad))

    if tilt_deg < 1.5 or tilt_deg > max_tilt_deg:
        return rp, qd, 0.0, 0.0

    axis = np.cross(n, z_axis)
    axis_norm = float(np.linalg.norm(axis))
    if axis_norm < 1e-8:
        return rp, qd, 0.0, 0.0
    axis /= axis_norm
    r_level = Rotation.from_rotvec(axis * tilt_rad)
    R_mat = r_level.as_matrix()

    center = np.median(rp.reshape(-1, 3), axis=0)
    rp_out = ((rp - center[None, None, :]) @ R_mat.T) + center[None, None, :]
    qd_out = qd.copy()
    for a in range(A):
        flat = qd[:, a, :, :].reshape(-1, 4)
        qd_out[:, a, :, :] = (r_level * Rotation.from_quat(flat)).as_quat().reshape(T, 52, 4)

    pitch_deg = float(np.rad2deg(np.arctan(b_slope)))
    roll_deg = float(np.rad2deg(np.arctan(a_slope)))
    return rp_out, qd_out, pitch_deg, roll_deg


def stabilize_shot_motion(
    root_pos_all: np.ndarray,     # (T, A, 3)
    spine0_off_all: np.ndarray,   # (T, A, 3)
    q_deltas_all: np.ndarray,     # (T, A, 52, 4)
    *,
    fps: float = 30.0,
    anchor_stage_xy: bool = True,
    cancel_orbit_yaw: bool = False,
    max_actor_wander_xy_m: float = 0.09,  # kept for API compatibility
    max_actor_wander_z_m: float = 0.12,   # kept for API compatibility
    leg_damping_sigma_s: float = 0.14,
    upper_smooth_sigma_s: float = 0.08,
) -> Tuple[np.ndarray, np.ndarray, np.ndarray, Dict[str, Any]]:
    """Stabilize group trajectories while preserving exact 1-to-1 video pose & spacing.

    Returns:
        rp_out (T, A, 3), rr_out (T, A, 4), qd_out (T, A, 52, 4), metrics dict
    """
    rp = np.asarray(root_pos_all, dtype=np.float64).copy()
    s0 = np.asarray(spine0_off_all, dtype=np.float64).copy()
    qd = np.asarray(q_deltas_all, dtype=np.float64).copy()
    T, A = rp.shape[:2]
    if T < 5 or A == 0:
        return rp, qd[:, :, 0, :].copy(), qd, {"stabilized": False}

    before_range_y = float(np.max(np.ptp(rp[:, :, 1], axis=0)))
    before_vel_p95 = float(np.percentile(np.linalg.norm(np.diff(rp, axis=0), axis=-1) * fps, 95))

    # 1. Light impulse-spike removal on root positions (5 frames ~ 0.17s)
    med_k = max(3, int(round(0.17 * fps)) | 1)
    for a in range(A):
        for c in range(3):
            rp[:, a, c] = median_filter(rp[:, a, c], size=med_k, mode="nearest")

    # 2. Cancel camera orbit yaw ONLY when explicitly requested (e.g. moving orbiting camera).
    # Never apply on static cameras, otherwise partner role swaps get rotated 180 deg!
    if cancel_orbit_yaw:
        rp, qd = _cancel_group_orbit_yaw(rp, qd, fps=fps, min_orbit_deg=35.0)

    # 3. Level camera pitch/roll so floor/bed plane is strictly horizontal Z = 0
    rp, qd, pitch_deg, roll_deg = _level_floor_plane(rp, s0, qd)

    # 4. Stage centering: pin group XY center to (0, 0) while preserving exact
    # per-frame relative vectors (rp[a1] - rp[a0]) and real pose transitions!
    if anchor_stage_xy:
        gc_xy = np.mean(rp[:, :, :2], axis=1, keepdims=True)  # (T, 1, 2)
        rp[:, :, :2] -= gc_xy

    # Smooth root trajectories cleanly without distorting real motion
    rp = gaussian_filter1d(rp, sigma=max(1.2, 0.08 * fps), axis=0, mode="nearest")

    # 5. Crisp SO(3) temporal filtering: removes monocular jitter without blurring real poses
    upper_sigma = max(1.2, upper_smooth_sigma_s * fps)
    leg_sigma = max(2.0, leg_damping_sigma_s * fps)

    for a in range(A):
        qd[:, a, TORSO_AND_ARM_SLOTS, :] = _smooth_quats_median_gaussian(
            qd[:, a, TORSO_AND_ARM_SLOTS, :], med_win=3, sigma=upper_sigma
        )
        qd[:, a, LOWER_BODY_SLOTS, :] = _smooth_quats_median_gaussian(
            qd[:, a, LOWER_BODY_SLOTS, :], med_win=5, sigma=leg_sigma
        )
        qd[:, a, FINGER_SLOTS, :] = _smooth_quats_gaussian(
            qd[:, a, FINGER_SLOTS, :], sigma=max(1.2, 0.08 * fps)
        )

    # 6. Floor support grounding (lowest support rests cleanly at Z = 0)
    joints_all, _ = reconstruct_group_joints(rp, s0, qd)
    min_z_per_frame = np.min(joints_all[:, :, :22, 2], axis=(1, 2))
    floor_base = float(np.percentile(min_z_per_frame, 10))
    rp[:, :, 2] -= floor_base
    dip = np.maximum(0.0, -(min_z_per_frame - floor_base))
    if np.max(dip) > 0.005:
        dip_smooth = gaussian_filter1d(dip, sigma=max(2.0, 0.15 * fps), axis=0, mode="nearest")
        rp[:, :, 2] += dip_smooth[:, None]

    rr = qd[:, :, 0, :].copy()

    after_range_y = float(np.max(np.ptp(rp[:, :, 1], axis=0)))
    after_vel_p95 = float(np.percentile(np.linalg.norm(np.diff(rp, axis=0), axis=-1) * fps, 95))

    metrics = {
        "stabilized": True,
        "floor_pitch_deg": round(pitch_deg, 2),
        "floor_roll_deg": round(roll_deg, 2),
        "before_range_y_m": round(before_range_y, 3),
        "after_range_y_m": round(after_range_y, 3),
        "before_vel_p95_ms": round(before_vel_p95, 3),
        "after_vel_p95_ms": round(after_vel_p95, 3),
    }
    return rp, rr, qd, metrics
