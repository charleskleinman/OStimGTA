#!/usr/bin/env python3
"""M2 Regression Suite for `tools/video_scene` (TZ Sections 06, 07, 08, 11, 16, 20).

Tests:
  1. Global tracklet re-association merges fragmented non-overlapping tracks & records history.
  2. Moderate similarity triggers ID_AMBIGUOUS without silent merge.
  3. BackgroundCameraEstimator distinguishes static, moving (panning), and uncertain (featureless).
  4. Cast-change segmentation splits on late actor entry (T04) while ignoring brief occlusions.
  5. Periodic loop finder + SLERP seam blender satisfies Section 16 (root <= 10mm, pelvis <= 3 deg).
  6. Out-of-frame lower body triggers SUPPORT_UNKNOWN with support candidates (O02/O04).
"""

from __future__ import annotations

import math
import sys
from pathlib import Path

import numpy as np

REPO_ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(REPO_ROOT / "tools"))

from video_scene.camera import BackgroundCameraEstimator
from video_scene.project import (
    DIAG_CAMERA_UNCERTAIN,
    DIAG_ID_AMBIGUOUS,
    DIAG_SUPPORT_UNKNOWN,
    VIS_OUT_OF_FRAME,
    VIS_VISIBLE,
)
from video_scene.segments import (
    blend_loop_seam,
    find_best_loop_window,
    segment_shot_by_cast_and_duration,
)
from video_scene.tracker_global import (
    check_lower_body_support,
    reassociate_tracklets,
)


def _dummy_obs(t: int, pelvis_xyz):
    qd = np.zeros((52, 4), dtype=np.float64)
    qd[:, 3] = 1.0
    j3d = np.zeros((52, 3), dtype=np.float32)
    vis = np.full(52, VIS_VISIBLE, dtype=np.uint8)
    return (t, 0.9, np.array(pelvis_xyz, dtype=np.float64), qd, j3d, vis)


def test_global_track_stitching_and_ambiguous() -> None:
    T = 300
    time_arr = np.arange(T, dtype=np.float64) / 30.0

    # Case A: Same person fragmented across a 2.5s gap (frames 0..90 and 165..260)
    rng = np.random.default_rng(7)
    base_feat = rng.standard_normal(64).astype(np.float32)
    base_feat /= np.linalg.norm(base_feat)
    feat_b = base_feat + 0.1 * rng.standard_normal(64).astype(np.float32)
    feat_b /= np.linalg.norm(feat_b)

    obs = {
        0: [_dummy_obs(t, [0.0, 0.0, 1.0]) for t in range(0, 90, 3)],
        1: [_dummy_obs(t, [0.1, 0.0, 1.0]) for t in range(165, 260, 3)],
    }
    feats = {0: [base_feat] * len(obs[0]), 1: [feat_b] * len(obs[1])}
    merged, mmap, diags = reassociate_tracklets("s001", obs, feats, time_arr, fps=30.0)
    assert len(merged) == 1, f"Expected 1 stitched track, got {len(merged)}"
    assert mmap[0] == [0, 1], f"Expected merge history [0, 1], got {mmap}"
    assert not diags

    # Case B: Moderate similarity (~0.52) -> do NOT merge, emit ID_AMBIGUOUS
    orth = rng.standard_normal(64).astype(np.float32)
    orth -= np.dot(orth, base_feat) * base_feat
    orth /= np.linalg.norm(orth)
    feat_amb = 0.52 * base_feat + math.sqrt(1.0 - 0.52 ** 2) * orth
    obs2 = {
        0: [_dummy_obs(t, [0.0, 0.0, 1.0]) for t in range(0, 90, 3)],
        1: [_dummy_obs(t, [1.2, 0.0, 1.0]) for t in range(165, 260, 3)],
    }
    feats2 = {0: [base_feat] * len(obs2[0]), 1: [feat_amb] * len(obs2[1])}
    merged2, _mmap2, diags2 = reassociate_tracklets("s001", obs2, feats2, time_arr, fps=30.0)
    assert len(merged2) == 2, f"Expected 2 separate tracks on ambiguous sim, got {len(merged2)}"
    assert any(d["code"] == DIAG_ID_AMBIGUOUS for d in diags2), "Expected ID_AMBIGUOUS diagnostic"
    print("Test 1-2 (global track stitching & ID_AMBIGUOUS): OK", flush=True)


def test_camera_estimator_modes() -> None:
    rng = np.random.default_rng(42)
    # Textured synthetic background (320x240)
    bg = rng.integers(30, 225, size=(240, 420, 3), dtype=np.uint8)
    # Add crisp high-contrast squares for LK corners
    for y in range(20, 220, 30):
        for x in range(20, 400, 35):
            bg[y : y + 10, x : x + 10] = 255
            bg[y + 10 : y + 18, x + 10 : x + 18] = 0
    K = np.array([[300.0, 0.0, 160.0], [0.0, 300.0, 120.0], [0.0, 0.0, 1.0]], dtype=np.float32)

    # Static camera
    est_static = BackgroundCameraEstimator(max_long_side=320)
    frame0 = bg[:, 50:370].copy()
    for _ in range(12):
        est_static.update(frame0, K)
    res_s = est_static.finalize("s001", [0.0, 0.4])
    assert res_s.mode == "static", f"Expected static camera, got {res_s.mode}"
    assert np.allclose(res_s.Tcw[-1], np.eye(4), atol=1e-5)

    # Moving (panning) camera: shift viewport by 4 px/frame
    est_move = BackgroundCameraEstimator(max_long_side=320)
    for t in range(12):
        x0 = 10 + t * 4
        est_move.update(bg[:, x0 : x0 + 320].copy(), K)
    res_m = est_move.finalize("s002", [0.0, 0.4])
    assert res_m.mode == "moving", f"Expected moving camera, got {res_m.mode} (flow={res_m.median_bg_flow_px})"
    assert not np.allclose(res_m.Tcw[-1, :3, :3], np.eye(3), atol=1e-2)

    # Featureless / uniform frame -> CAMERA_UNCERTAIN
    est_unc = BackgroundCameraEstimator(max_long_side=320)
    blank = np.full((240, 320, 3), 128, dtype=np.uint8)
    for _ in range(10):
        est_unc.update(blank, K)
    res_u = est_unc.finalize("s003", [0.0, 0.3])
    assert res_u.mode == "uncertain" and res_u.diagnostic is not None
    assert res_u.diagnostic["code"] == DIAG_CAMERA_UNCERTAIN
    print("Test 3 (camera estimator static/moving/uncertain): OK", flush=True)


def test_segmentation_and_seamless_loop() -> None:
    # Cast change: actor 0 present 0..300 (with brief 10-frame occlusion at 60..70),
    # actor 1 enters at frame 150..300 -> must split into 2 segments ([0], [0,1]), NOT at occlusion!
    obs_masks = np.zeros((300, 2), dtype=bool)
    obs_masks[:, 0] = True
    obs_masks[60:70, 0] = False  # brief 0.33s occlusion (< 1.5s hysteresis)
    obs_masks[150:, 1] = True

    segs = segment_shot_by_cast_and_duration(obs_masks, fps=30.0, min_segment_s=2.0, hysteresis_s=1.5)
    assert len(segs) == 2, f"Expected 2 cast segments, got {segs}"
    assert segs[0][2] == [0] and segs[1][2] == [0, 1]

    # Periodic sinusoidal motion (period = 60 frames = 2.0 s)
    T = 240
    t_arr = np.arange(T, dtype=np.float64) / 30.0
    rp = np.zeros((T, 1, 3), dtype=np.float64)
    rp[:, 0, 1] = 0.08 * np.sin(2.0 * math.pi * t_arr / 2.0)
    rp[:, 0, 2] = 0.98 + 0.02 * np.cos(2.0 * math.pi * t_arr / 2.0)
    qd = np.zeros((T, 1, 52, 4), dtype=np.float64)
    qd[:, :, :, 3] = 1.0

    win = find_best_loop_window(rp, qd, fps=30.0, min_loop_s=1.0, max_loop_s=4.0)
    assert win is not None, "Failed to find periodic loop window"
    i0, i1, _rg, _pd = win
    period_found = i1 - i0 - 1
    assert abs(period_found - 60) <= 4, f"Expected period ~60 frames, got {period_found}"

    # Blend seam and verify Section 16 tolerances (root <= 10mm, pelvis <= 3 deg)
    rp_b, _rr, _s0, qd_b, seam_m, seam_deg = blend_loop_seam(rp[i0:i1], qd[i0:i1], blend_frames=8)
    assert seam_m <= 0.01, f"Seam root gap > 10mm: {seam_m}"
    assert seam_deg <= 3.0, f"Seam pelvis deg > 3 deg: {seam_deg}"
    print(f"Test 4-5 (cast segmentation + seamless loop period={period_found}f, seam={seam_m*1000:.2f}mm/{seam_deg:.2f}deg): OK", flush=True)


def test_support_unknown() -> None:
    vis = np.full((60, 52), VIS_VISIBLE, dtype=np.uint8)
    vis[:, [16, 17, 20, 21]] = VIS_OUT_OF_FRAME
    diag = check_lower_body_support("s001", "a01", vis, [0.0, 2.0])
    assert diag is not None and diag["code"] == DIAG_SUPPORT_UNKNOWN
    assert "kneeling" in diag["details"]["candidates"]
    print("Test 6 (SUPPORT_UNKNOWN lower-body synthesis detection): OK", flush=True)


def main() -> None:
    test_global_track_stitching_and_ambiguous()
    test_camera_estimator_modes()
    test_segmentation_and_seamless_loop()
    test_support_unknown()
    print("ALL M2 REGRESSION TESTS PASSED.", flush=True)


if __name__ == "__main__":
    main()
