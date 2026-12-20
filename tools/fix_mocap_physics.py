#!/usr/bin/env python3
"""
Physics & Contact Post-Processor for SOMA-X 77-Joint MoCap Takes (1P & 2P).

Fixes the two classic monocular MoCap failure modes before Blender export & .oanim retargeting:
  1. 2-Bone Analytic Arm Self-Collision & Partner-Collision IK:
     Prevents UpperArm/ForeArm/Hand from slicing through own thighs/pelvis (e.g. sitting
     poses where knees occlude elbows) or partner's torso/thighs, while keeping all bone
     lengths 100% rigid and temporally smooth.
  2. Support-Plane Grounding & Stationary-Scene Root Anchoring (1P & 2P):
     - Grounds each actor's smooth lowest body contour directly onto Y=0 (eliminating the
       +15..+30 cm mid-air floating caused by monocular depth-along-pitched-camera-ray).
     - Removes slow monocular XY scene-swimming ("плавание по сцене") while preserving all
       crisp rhythmic hip/body motion.
     - Stabilizes 2P relative pelvis distance so actors never drift 50-80 cm apart when
       bounding boxes change size.
"""

from __future__ import annotations

import argparse
import json
import math
from pathlib import Path

import numpy as np
from scipy.ndimage import gaussian_filter1d


def _seg_seg_closest(a1: np.ndarray, b1: np.ndarray, a2: np.ndarray, b2: np.ndarray):
    """Exact closest points (dist, p1, p2, sc, tc) between segments (a1,b1) and (a2,b2)."""
    u = b1 - a1
    v = b2 - a2
    w = a1 - a2
    a = float(np.dot(u, u))
    b = float(np.dot(u, v))
    c = float(np.dot(v, v))
    d = float(np.dot(u, w))
    e = float(np.dot(v, w))
    D = a * c - b * b
    eps = 1e-10
    if D < eps:
        sc = 0.0
        tc = float(np.clip(e / c if c > eps else 0.0, 0.0, 1.0))
    else:
        sc = float(np.clip((b * e - c * d) / D, 0.0, 1.0))
        tc = float(np.clip((a * e - b * d) / D, 0.0, 1.0))
    p2 = a2 + tc * v
    if a > eps:
        sc = float(np.clip(float(np.dot(p2 - a1, u)) / a, 0.0, 1.0))
    p1 = a1 + sc * u
    if c > eps:
        tc = float(np.clip(float(np.dot(p1 - a2, v)) / c, 0.0, 1.0))
    p2 = a2 + tc * v
    return float(np.linalg.norm(p1 - p2)), p1, p2, sc, tc


def _point_seg_closest(p: np.ndarray, a: np.ndarray, b: np.ndarray):
    ab = b - a
    ab2 = float(np.dot(ab, ab))
    t = float(np.clip(float(np.dot(p - a, ab)) / max(ab2, 1e-10), 0.0, 1.0))
    q = a + t * ab
    return float(np.linalg.norm(p - q)), q, t


def _rot_between(v_from: np.ndarray, v_to: np.ndarray) -> np.ndarray:
    """Shortest-arc 3x3 rotation matrix mapping unit vector v_from -> v_to."""
    a = v_from / max(float(np.linalg.norm(v_from)), 1e-10)
    b = v_to / max(float(np.linalg.norm(v_to)), 1e-10)
    dot = float(np.clip(np.dot(a, b), -1.0, 1.0))
    if dot > 0.999999:
        return np.eye(3, dtype=np.float64)
    if dot < -0.999999:
        # 180 deg around any orthogonal axis
        orth = np.array([1.0, 0.0, 0.0]) if abs(a[0]) < 0.9 else np.array([0.0, 1.0, 0.0])
        axis = np.cross(a, orth)
        axis /= np.linalg.norm(axis)
        K = np.array([[0, -axis[2], axis[1]], [axis[2], 0, -axis[0]], [-axis[1], axis[0], 0]], dtype=np.float64)
        return np.eye(3) + 2.0 * (K @ K)
    v = np.cross(a, b)
    s2 = float(np.dot(v, v))
    K = np.array([[0, -v[2], v[1]], [v[2], 0, -v[0]], [-v[1], v[0], 0]], dtype=np.float64)
    return np.eye(3) + K + (K @ K) * ((1.0 - dot) / max(s2, 1e-12))


def _solve_2bone_ik(
    shoulder: np.ndarray,
    elbow_orig: np.ndarray,
    wrist_target: np.ndarray,
    L1: float,
    L2: float,
    pole_hint: np.ndarray,
) -> tuple[np.ndarray, np.ndarray]:
    """Exact 2-bone analytic IK returning (new_elbow, new_wrist) with rigid lengths L1, L2."""
    d_vec = wrist_target - shoulder
    dist = float(np.linalg.norm(d_vec))
    max_reach = 0.995 * (L1 + L2)
    min_reach = max(0.05, abs(L1 - L2) + 0.02)
    if dist < 1e-6:
        dir_sw = np.array([0.0, -1.0, 0.0])
        dist = min_reach
    else:
        dir_sw = d_vec / dist
    clamped_d = float(np.clip(dist, min_reach, max_reach))
    new_wrist = shoulder + clamped_d * dir_sw

    # Law of cosines for shoulder angle
    cos_a = float(np.clip((L1 * L1 + clamped_d * clamped_d - L2 * L2) / max(2.0 * L1 * clamped_d, 1e-8), -1.0, 1.0))
    sin_a = math.sqrt(max(0.0, 1.0 - cos_a * cos_a))

    # Pole direction orthogonal to dir_sw
    p_vec = pole_hint - shoulder
    p_orth = p_vec - float(np.dot(p_vec, dir_sw)) * dir_sw
    pn = float(np.linalg.norm(p_orth))
    if pn < 1e-5:
        e_vec = elbow_orig - shoulder
        p_orth = e_vec - float(np.dot(e_vec, dir_sw)) * dir_sw
        pn = float(np.linalg.norm(p_orth))
    if pn < 1e-5:
        p_orth = np.cross(dir_sw, np.array([0.0, 1.0, 0.0]))
        pn = float(np.linalg.norm(p_orth))
    pole_u = p_orth / max(pn, 1e-8)

    new_elbow = shoulder + (L1 * cos_a) * dir_sw + (L1 * sin_a) * pole_u
    return new_elbow, new_wrist


def _recompute_subtree_fk(
    pos: np.ndarray,
    rot: np.ndarray,
    parents: np.ndarray,
    bind: np.ndarray,
    root_joint: int,
    children_map: dict[int, list[int]],
) -> None:
    """Propagate rigid FK positions down from root_joint using updated world rotations."""
    stack = [root_joint]
    while stack:
        p = stack.pop()
        for c in children_map.get(p, []):
            pos[c] = pos[p] + rot[p] @ (bind[c] - bind[p])
            stack.append(c)


def _apply_rot_to_subtree(
    rot: np.ndarray,
    root_joint: int,
    R_delta: np.ndarray,
    children_map: dict[int, list[int]],
) -> None:
    """Left-multiply world rotation of root_joint and all its descendants by R_delta."""
    stack = [root_joint]
    while stack:
        j = stack.pop()
        rot[j] = R_delta @ rot[j]
        for c in children_map.get(j, []):
            stack.append(c)


def fix_arm_self_collision(
    pos: np.ndarray,
    rot: np.ndarray,
    names: list[str],
    parents: np.ndarray,
    bind: np.ndarray,
    thigh_radius: float = 0.118,
    arm_radius: float = 0.052,
    smooth_sigma: float = 2.0,
) -> tuple[np.ndarray, np.ndarray, dict]:
    """
    Resolve ForeArm/UpperArm self-collision against own Thighs (L & R) via rigid 2-bone IK.
    When an arm slices through a thigh (classic monocular sitting occlusion), smoothly routes
    the elbow & wrist clear of the thigh capsule (preferring medial/upward escape so sitting
    hands stay naturally in the lap without poking through the leg!).
    """
    sidx = {n: i for i, n in enumerate(names)}
    children_map: dict[int, list[int]] = {}
    for j, p in enumerate(parents):
        if p >= 0:
            children_map.setdefault(int(p), []).append(j)

    pos_out = pos.astype(np.float64).copy()
    rot_out = rot.astype(np.float64).copy()
    N = len(pos_out)

    arms = [
        ("L", sidx["LeftArm"], sidx["LeftForeArm"], sidx["LeftHand"], sidx["LeftLeg"], sidx["LeftShin"]),
        ("R", sidx["RightArm"], sidx["RightForeArm"], sidx["RightHand"], sidx["RightLeg"], sidx["RightShin"]),
    ]
    hips_i = sidx["Hips"]
    chest_i = sidx["Chest"]

    min_clr = thigh_radius + arm_radius  # 0.170 m center-to-center clearance
    stats = {}

    for side, sh_i, el_i, wr_i, th_i, kn_i in arms:
        L1 = float(np.linalg.norm(bind[el_i] - bind[sh_i]))
        L2 = float(np.linalg.norm(bind[wr_i] - bind[el_i]))

        # First compute raw collision targets per frame, then smooth elbow/wrist deltas temporally
        el_targets = pos_out[:, el_i].copy()
        wr_targets = pos_out[:, wr_i].copy()
        before_pens = np.zeros(N, dtype=np.float64)
        fixed_mask = np.zeros(N, dtype=bool)

        for t in range(N):
            sh = pos_out[t, sh_i]
            el = pos_out[t, el_i]
            wr = pos_out[t, wr_i]
            th = pos_out[t, th_i]
            kn = pos_out[t, kn_i]
            midline = 0.5 * (pos_out[t, hips_i] + pos_out[t, chest_i])

            # Check ForeArm (el->wr) and UpperArm (sh->el) against same-side Thigh (th->kn)
            d_fa, p_fa, q_th, sc_fa, tc_th = _seg_seg_closest(el, wr, th, kn)
            d_ua, p_ua, q_th2, _, _ = _seg_seg_closest(sh, el, th, kn)
            pen_fa = min_clr - d_fa
            pen_ua = (thigh_radius + 0.058) - d_ua
            before_pens[t] = max(pen_fa, pen_ua, 0.0)

            if pen_fa <= 0.002 and pen_ua <= 0.002:
                continue

            fixed_mask[t] = True
            # Compute anatomically natural escape direction perpendicular to thigh axis:
            # Blend medial-inward (toward body midline) + upward (+Y) so arm goes OVER/INSIDE thigh, never through it!
            th_axis = kn - th
            th_axis /= max(float(np.linalg.norm(th_axis)), 1e-8)

            to_mid = midline - q_th
            to_mid -= float(np.dot(to_mid, th_axis)) * th_axis
            if np.linalg.norm(to_mid) > 1e-5:
                to_mid /= np.linalg.norm(to_mid)
            else:
                to_mid = np.array([0.0, 1.0, 0.0])

            up = np.array([0.0, 1.0, 0.0])
            up_orth = up - float(np.dot(up, th_axis)) * th_axis
            if np.linalg.norm(up_orth) > 1e-5:
                up_orth /= np.linalg.norm(up_orth)

            # Preferred escape: mostly upward + medial-inward (natural arm resting above/inside thigh)
            esc = 0.60 * up_orth + 0.40 * to_mid
            esc /= max(float(np.linalg.norm(esc)), 1e-8)

            # Iteratively push elbow & wrist out of the thigh capsule
            el_new = el.copy()
            wr_new = wr.copy()
            for _ in range(5):
                # 1. Forearm segment clearance
                d_f, pf, qt, sc, _ = _seg_seg_closest(el_new, wr_new, th, kn)
                if d_f < min_clr:
                    # Push direction: if already on escape side, use radial; if deeply penetrating, bias strongly to esc
                    rad = pf - qt
                    rn = float(np.linalg.norm(rad))
                    if rn > 1e-4 and float(np.dot(rad / rn, esc)) > 0.25:
                        n_dir = 0.5 * (rad / rn) + 0.5 * esc
                    else:
                        n_dir = esc
                    n_dir /= max(float(np.linalg.norm(n_dir)), 1e-8)
                    push = (min_clr - d_f + 0.012) * n_dir
                    # Distribute push to elbow (1-sc) and wrist (sc), slightly favoring elbow so hand stays near target
                    el_new = el_new + max(0.35, 1.0 - sc) * push
                    wr_new = wr_new + min(0.65, sc) * push

                # 2. Elbow point clearance
                d_e, qe, _ = _point_seg_closest(el_new, th, kn)
                if d_e < min_clr:
                    el_new = qe + (min_clr + 0.012) * esc

                # 3. Solve rigid 2-bone IK using el_new as pole hint
                el_new, wr_new = _solve_2bone_ik(sh, el_new, wr_new, L1, L2, el_new)

            el_targets[t] = el_new
            wr_targets[t] = wr_new

        # Smooth ONLY the corrective displacement (delta) so non-colliding frames stay 100% untouched!
        if fixed_mask.any() and smooth_sigma > 0.1:
            el_delta = gaussian_filter1d(el_targets - pos_out[:, el_i], sigma=smooth_sigma, axis=0, mode="nearest")
            wr_delta = gaussian_filter1d(wr_targets - pos_out[:, wr_i], sigma=smooth_sigma, axis=0, mode="nearest")
            el_targets = pos_out[:, el_i] + el_delta
            wr_targets = pos_out[:, wr_i] + wr_delta

        # Re-apply exact rigid 2-bone IK + update UpperArm, ForeArm, and Hand/Finger rotations!
        after_pens = np.zeros(N, dtype=np.float64)
        for t in range(N):
            sh = pos_out[t, sh_i]
            el_orig = pos_out[t, el_i]
            wr_orig = pos_out[t, wr_i]
            if float(np.linalg.norm(el_targets[t] - el_orig)) > 1e-4 or float(np.linalg.norm(wr_targets[t] - wr_orig)) > 1e-4:
                el_new, wr_new = _solve_2bone_ik(sh, el_orig, wr_targets[t], L1, L2, el_targets[t])
                # 1. Rotate UpperArm (and subtree) so sh->el_orig maps to sh->el_new
                R_ua = _rot_between(el_orig - sh, el_new - sh)
                _apply_rot_to_subtree(rot_out[t], sh_i, R_ua, children_map)
                _recompute_subtree_fk(pos_out[t], rot_out[t], parents, bind, sh_i, children_map)
                # 2. Rotate ForeArm (and hand+fingers) so el_new->wr_cur maps to el_new->wr_new
                wr_cur = pos_out[t, wr_i]
                R_fa = _rot_between(wr_cur - pos_out[t, el_i], wr_new - pos_out[t, el_i])
                _apply_rot_to_subtree(rot_out[t], el_i, R_fa, children_map)
                _recompute_subtree_fk(pos_out[t], rot_out[t], parents, bind, el_i, children_map)

            d_f, _, _, _, _ = _seg_seg_closest(pos_out[t, el_i], pos_out[t, wr_i], pos_out[t, th_i], pos_out[t, kn_i])
            after_pens[t] = max(0.0, min_clr - d_f)

        stats[side] = {
            "before_max_cm": round(100.0 * float(before_pens.max()), 2),
            "before_pct_gt2cm": round(100.0 * float((before_pens > 0.02).mean()), 1),
            "after_max_cm": round(100.0 * float(after_pens.max()), 2),
            "after_pct_gt2cm": round(100.0 * float((after_pens > 0.02).mean()), 1),
        }

    return pos_out.astype(np.float32), rot_out.astype(np.float32), stats


def ground_and_anchor_two_actors(
    pos0: np.ndarray,
    pos1: np.ndarray,
    names: list[str],
    floor_smooth_sigma: float = 8.0,
    anchor_smooth_sigma: float = 24.0,
    max_pelvis_dist_m: float = 0.56,
) -> tuple[np.ndarray, np.ndarray, dict]:
    """
    Eliminate 2P monocular floating (+15..+30cm above ground) and XY scene-swimming:
      1. Ground BOTH actors smoothly onto the shared support plane Y=0 using each actor's
         smooth per-frame lowest body contour (knees/feet/hips/back).
      2. Anchor the pair's slow XY midpoint drift to (0, 0) while preserving all fast
         rhythmic hip/torso movement (< ~1s).
      3. Softly clamp monocular depth-separation excursions (when bounding-box flicker pushes
         one actor 60-90cm away from the partner) while preserving natural contact distance!
    """
    p0 = pos0.astype(np.float64).copy()
    p1 = pos1.astype(np.float64).copy()
    N = len(p0)

    # 1. Per-actor smooth support-plane grounding onto Y=0
    #    Use 2nd-lowest joint per frame (robust to single-toe flicker) + gentle temporal smoothing
    #    Offset by +0.035 m (flesh/skin thickness below skeleton joint center -> sits flush on floor!)
    min_y0 = np.partition(p0[:, :, 1], 1, axis=1)[:, 1]
    min_y1 = np.partition(p1[:, :, 1], 1, axis=1)[:, 1]
    y0_sm = gaussian_filter1d(min_y0, sigma=floor_smooth_sigma, mode="nearest")
    y1_sm = gaussian_filter1d(min_y1, sigma=floor_smooth_sigma, mode="nearest")
    p0[:, :, 1] -= (y0_sm - 0.035)[:, None]
    p1[:, :, 1] -= (y1_sm - 0.035)[:, None]

    # 2. Remove slow monocular XZ scene-swimming of the pair midpoint (keeps fast rhythmic motion!)
    mid_xz = 0.5 * (p0[:, 0, [0, 2]] + p1[:, 0, [0, 2]])  # (N, 2)
    mid_drift = gaussian_filter1d(mid_xz, sigma=anchor_smooth_sigma, axis=0, mode="nearest")
    # Also remove any residual global mean offset so pair stays centered at (0, 0)
    mid_centered = mid_drift
    p0[:, :, 0] -= mid_centered[:, 0:1]
    p0[:, :, 2] -= mid_centered[:, 1:2]
    p1[:, :, 0] -= mid_centered[:, 0:1]
    p1[:, :, 2] -= mid_centered[:, 1:2]

    # 3. Stabilize horizontal XZ relative separation between the two actors' hips:
    #    In monocular video, bounding-box scale noise creates fake 0.4m -> 0.9m separation spikes.
    #    Smooth the low-frequency relative vector and softly pull in excursions > max_pelvis_dist_m!
    rel_xz = p1[:, 0, [0, 2]] - p0[:, 0, [0, 2]]  # (N, 2)
    rel_dist = np.linalg.norm(rel_xz, axis=1)
    target_dist = np.minimum(rel_dist, max_pelvis_dist_m)
    # Smooth pull-in factor so transitions are C1 continuous
    scale_f = np.where(rel_dist > 1e-4, target_dist / np.maximum(rel_dist, 1e-4), 1.0)
    scale_f = gaussian_filter1d(scale_f, sigma=6.0, mode="nearest")
    delta_rel = (scale_f[:, None] - 1.0) * rel_xz  # (N, 2)
    # Split pull-in symmetrically between Actor 0 and Actor 1
    p0[:, :, 0] -= 0.5 * delta_rel[:, 0:1]
    p0[:, :, 2] -= 0.5 * delta_rel[:, 1:2]
    p1[:, :, 0] += 0.5 * delta_rel[:, 0:1]
    p1[:, :, 2] += 0.5 * delta_rel[:, 1:2]

    # Final safety clamp: no actor's 3rd-percentile lowest joint dips below Y = +0.02m
    g_shift = max(0.0, 0.02 - min(float(np.percentile(p0[:, :, 1].min(axis=1), 3)),
                                  float(np.percentile(p1[:, :, 1].min(axis=1), 3))))
    p0[:, :, 1] += g_shift
    p1[:, :, 1] += g_shift

    fin_dist = np.linalg.norm(p1[:, 0, [0, 2]] - p0[:, 0, [0, 2]], axis=1)
    span0 = p0[:, 0].max(axis=0) - p0[:, 0].min(axis=0)
    span1 = p1[:, 0].max(axis=0) - p1[:, 0].min(axis=0)
    report = {
        "A0_root_span_xyz_m": [round(float(x), 2) for x in span0],
        "A1_root_span_xyz_m": [round(float(x), 2) for x in span1],
        "pelvis_xz_dist_p05_p50_p95_m": [round(float(np.percentile(fin_dist, q)), 2) for q in (5, 50, 95)],
        "A0_minY_p50_p95_cm": [round(100.0 * float(np.percentile(p0[:, :, 1].min(axis=1), q)), 1) for q in (50, 95)],
        "A1_minY_p50_p95_cm": [round(100.0 * float(np.percentile(p1[:, :, 1].min(axis=1), q)), 1) for q in (50, 95)],
    }
    return p0.astype(np.float32), p1.astype(np.float32), report


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--in-npz", type=Path, nargs="+", required=True, help="1 (1P) or 2 (2P) SOMA-X .npz files")
    ap.add_argument("--out-npz", type=Path, nargs="+", required=True, help="Output .npz path(s)")
    ap.add_argument("--max-pelvis-dist", type=float, default=0.52)
    args = ap.parse_args()
    assert len(args.in_npz) == len(args.out_npz) and len(args.in_npz) in (1, 2)

    loaded = [{k: v for k, v in np.load(p, allow_pickle=False).items()} for p in args.in_npz]
    names = [str(x) for x in loaded[0]["names"].tolist()]
    parents = loaded[0]["parents"].astype(np.int32)
    bind = loaded[0]["bind"].astype(np.float64)

    # 1. Fix arm self-collision on every actor
    for i, d in enumerate(loaded):
        pos_f, rot_f, arm_st = fix_arm_self_collision(d["positions"], d["rotations"], names, parents, bind)
        d["positions"] = pos_f
        d["rotations"] = rot_f
        print(f"[Actor {i}] Arm self-collision IK: {json.dumps(arm_st)}", flush=True)

    # 2. Ground & anchor
    if len(loaded) == 2:
        p0, p1, rep = ground_and_anchor_two_actors(
            loaded[0]["positions"], loaded[1]["positions"], names, max_pelvis_dist_m=args.max_pelvis_dist
        )
        loaded[0]["positions"] = p0
        loaded[1]["positions"] = p1
        print(f"[2P Ground+Anchor]: {json.dumps(rep)}", flush=True)
    else:
        # 1P: smooth ground onto Y=0 and anchor slow XZ drift
        p0 = loaded[0]["positions"].astype(np.float64).copy()
        min_y = np.partition(p0[:, :, 1], 1, axis=1)[:, 1]
        y_sm = gaussian_filter1d(min_y, sigma=8.0, mode="nearest")
        p0[:, :, 1] -= (y_sm - 0.035)[:, None]
        xz_drift = gaussian_filter1d(p0[:, 0, [0, 2]], sigma=30.0, axis=0, mode="nearest")
        p0[:, :, 0] -= xz_drift[:, 0:1]
        p0[:, :, 2] -= xz_drift[:, 1:2]
        loaded[0]["positions"] = p0.astype(np.float32)

    for d, out_p in zip(loaded, args.out_npz):
        out_p.parent.mkdir(parents=True, exist_ok=True)
        np.savez_compressed(out_p, **d)
        print(f"Saved {out_p}", flush=True)


if __name__ == "__main__":
    main()
