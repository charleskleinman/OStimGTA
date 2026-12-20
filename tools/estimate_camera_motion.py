#!/usr/bin/env python3
"""
Estimate per-frame 3D camera rotation R_w2c(t) and angular velocity gyro(t) from a video
using background-masked optical flow + RANSAC pure-rotation homography / essential matrix.

Static-camera frames (median background flow below threshold) stay exact identity (zero drift),
while moving-camera segments (e.g., handheld pan/tilt/roll) are tracked smoothly in SO(3).
Saves camera_motion.npz (R_w2c, gyro_rad_s, static_mask, flow_px, inliers, K) + diagnostic plot.
"""

from __future__ import annotations

import argparse
import json
import math
from pathlib import Path
from typing import Optional

import cv2
import numpy as np


def project_so3(M: np.ndarray) -> np.ndarray:
    U, _, Vt = np.linalg.svd(M)
    R = U @ Vt
    if np.linalg.det(R) < 0:
        U[:, -1] *= -1.0
        R = U @ Vt
    return R


def rotmat_to_rotvec(R: np.ndarray) -> np.ndarray:
    rv, _ = cv2.Rodrigues(R.astype(np.float64))
    return rv.reshape(3)


def rotmat_to_euler_deg(R: np.ndarray) -> np.ndarray:
    # Pitch (X), Yaw (Y), Roll (Z) in camera coordinates (+X right, +Y down, +Z forward)
    sy = math.sqrt(R[0, 0] ** 2 + R[1, 0] ** 2)
    if sy > 1e-6:
        x = math.atan2(R[2, 1], R[2, 2])
        y = math.atan2(-R[2, 0], sy)
        z = math.atan2(R[1, 0], R[0, 0])
    else:
        x = math.atan2(-R[1, 2], R[1, 1])
        y = math.atan2(-R[2, 0], sy)
        z = 0.0
    return np.degrees([x, y, z])


def estimate_camera_motion(
    video_path: Path,
    out_npz: Path,
    plot_png: Optional[Path] = None,
    boxes_npz: Optional[Path] = None,
    static_flow_thresh: float = 0.45,
) -> dict:
    cap = cv2.VideoCapture(str(video_path))
    if not cap.isOpened():
        raise RuntimeError(f"Cannot open video: {video_path}")
    fps = float(cap.get(cv2.CAP_PROP_FPS) or 30.0)
    W = int(cap.get(cv2.CAP_PROP_FRAME_WIDTH))
    H = int(cap.get(cv2.CAP_PROP_FRAME_HEIGHT))
    N = int(cap.get(cv2.CAP_PROP_FRAME_COUNT))

    # Standard GEM-X / pinhole intrinsics matching K_fullimg
    f = math.sqrt(W * W + H * H)
    K = np.array([[f, 0.0, W * 0.5], [0.0, f, H * 0.5], [0.0, 0.0, 1.0]], dtype=np.float64)
    K_inv = np.linalg.inv(K)

    # Optional per-frame foreground person boxes to mask out during feature tracking
    fg_boxes = None
    if boxes_npz is not None and boxes_npz.is_file():
        z = np.load(boxes_npz, allow_pickle=True)
        if "fg_boxes" in z:
            fg_boxes = z["fg_boxes"]

    # Downscale 2x for fast, accurate LK optical flow
    scale = 0.5
    Ws, Hs = int(round(W * scale)), int(round(H * scale))
    Ks = np.array([[f * scale, 0.0, Ws * 0.5], [0.0, f * scale, Hs * 0.5], [0.0, 0.0, 1.0]], dtype=np.float64)
    Ks_inv = np.linalg.inv(Ks)

    R_w2c = np.zeros((N, 3, 3), dtype=np.float64)
    R_w2c[0] = np.eye(3)
    gyro = np.zeros((N, 3), dtype=np.float64)  # rad/s in camera frame
    flow_med = np.zeros(N, dtype=np.float32)
    inliers_arr = np.zeros(N, dtype=np.int32)
    static_mask = np.ones(N, dtype=bool)

    ok, prev_bgr = cap.read()
    if not ok:
        raise RuntimeError("Empty video")
    prev_gray = cv2.cvtColor(cv2.resize(prev_bgr, (Ws, Hs)), cv2.COLOR_BGR2GRAY)

    # Default background weight mask: prioritize outer 25% border ring where static background lives,
    # while still allowing full-frame RANSAC features if border has low texture.
    border_mask = np.zeros((Hs, Ws), dtype=np.uint8)
    bw, bh = int(Ws * 0.24), int(Hs * 0.22)
    border_mask[:bh, :] = 255
    border_mask[-bh:, :] = 255
    border_mask[:, :bw] = 255
    border_mask[:, -bw:] = 255

    lk_params = dict(winSize=(21, 21), maxLevel=3,
                     criteria=(cv2.TERM_CRITERIA_EPS | cv2.TERM_CRITERIA_COUNT, 25, 0.02))

    fi = 1
    while True:
        ok, bgr = cap.read()
        if not ok or fi >= N:
            break
        gray = cv2.cvtColor(cv2.resize(bgr, (Ws, Hs)), cv2.COLOR_BGR2GRAY)

        mask = np.full((Hs, Ws), 255, dtype=np.uint8)
        if fg_boxes is not None and fi < len(fg_boxes):
            for box in fg_boxes[fi]:
                x1, y1, x2, y2 = [int(round(v * scale)) for v in box[:4]]
                pad = 12
                mask[max(0, y1 - pad):min(Hs, y2 + pad), max(0, x1 - pad):min(Ws, x2 + pad)] = 0
        else:
            # Without explicit person boxes, heavily sample outer ring first, plus sparse full frame
            mask = border_mask.copy()

        pts0 = cv2.goodFeaturesToTrack(prev_gray, maxCorners=280, qualityLevel=0.01, minDistance=12, mask=mask)
        if pts0 is None or len(pts0) < 25:
            pts0 = cv2.goodFeaturesToTrack(prev_gray, maxCorners=280, qualityLevel=0.01, minDistance=12)

        dR = np.eye(3, dtype=np.float64)
        n_inl = 0
        med_f = 0.0
        if pts0 is not None and len(pts0) >= 12:
            pts1, st, _ = cv2.calcOpticalFlowPyrLK(prev_gray, gray, pts0, None, **lk_params)
            # Forward-backward consistency check
            pts0_back, st2, _ = cv2.calcOpticalFlowPyrLK(gray, prev_gray, pts1, None, **lk_params)
            fb_err = np.linalg.norm((pts0 - pts0_back).reshape(-1, 2), axis=1)
            good = (st.reshape(-1) == 1) & (st2.reshape(-1) == 1) & (fb_err < 1.2)
            p0 = pts0.reshape(-1, 2)[good]
            p1 = pts1.reshape(-1, 2)[good]
            if len(p0) >= 12:
                disp = np.linalg.norm(p1 - p0, axis=1)
                med_f = float(np.median(disp))
                flow_med[fi] = med_f
                if med_f >= static_flow_thresh:
                    # Estimate pure camera rotation from normalized rays via RANSAC homography H = K dR K^-1
                    H_mat, inl = cv2.findHomography(p0, p1, cv2.RANSAC, 1.5, maxIters=1000)
                    if H_mat is not None and inl is not None:
                        n_inl = int(inl.sum())
                        if n_inl >= 10:
                            # Camera-space point transform p1 ~ H p0 => x1_cam ~ (K^-1 H K) x0_cam = dR x0_cam
                            M_rot = Ks_inv @ H_mat @ Ks
                            # Normalize determinant scale before SO(3) projection
                            det_m = float(np.linalg.det(M_rot))
                            if det_m > 1e-6:
                                M_rot = M_rot / (det_m ** (1.0 / 3.0))
                                cand = project_so3(M_rot)
                                ang = float(np.linalg.norm(rotmat_to_rotvec(cand)))
                                # Reject wild RANSAC glitches (> 12 deg per 33ms frame!)
                                if ang < math.radians(12.0):
                                    dR = cand
                                    static_mask[fi] = False

        inliers_arr[fi] = n_inl
        R_w2c[fi] = dR @ R_w2c[fi - 1]
        gyro[fi] = rotmat_to_rotvec(dR) * fps
        prev_gray = gray
        fi += 1
        if fi % 1000 == 0:
            print(f"  camera_est: {fi}/{N} frames...", flush=True)

    cap.release()
    actual_n = fi
    R_w2c = R_w2c[:actual_n]
    gyro = gyro[:actual_n]
    flow_med = flow_med[:actual_n]
    inliers_arr = inliers_arr[:actual_n]
    static_mask = static_mask[:actual_n]

    # Compute Euler angles for diagnostics
    eulers = np.array([rotmat_to_euler_deg(R) for R in R_w2c], dtype=np.float64)
    out_npz.parent.mkdir(parents=True, exist_ok=True)
    np.savez_compressed(
        out_npz,
        R_w2c=R_w2c.astype(np.float32),
        gyro_rad_s=gyro.astype(np.float32),
        static_mask=static_mask,
        flow_med_px=flow_med,
        inliers=inliers_arr,
        K=K.astype(np.float32),
        fps=np.float32(fps),
        width=np.int32(W),
        height=np.int32(H),
    )

    if plot_png is not None:
        import matplotlib
        matplotlib.use("Agg")
        import matplotlib.pyplot as plt

        t = np.arange(actual_n) / fps
        fig, axes = plt.subplots(3, 1, figsize=(14, 8), sharex=True, dpi=120)
        axes[0].plot(t, eulers[:, 0], label="Pitch X (deg)")
        axes[0].plot(t, eulers[:, 1], label="Yaw Y (deg)")
        axes[0].plot(t, eulers[:, 2], label="Roll Z (deg)")
        axes[0].set_ylabel("Cumulative Rot (deg)")
        axes[0].set_title(f"Camera Motion Estimate ({actual_n} frames @ {fps:.1f} fps)")
        axes[0].legend(loc="upper left")
        axes[0].grid(True, alpha=0.3)

        axes[1].plot(t, flow_med, color="#d32f2f", lw=1.0, label="Median background flow (px/frame @ 0.5x)")
        axes[1].axhline(static_flow_thresh, color="#388e3c", ls="--", lw=1.0, label="Static threshold")
        axes[1].set_ylabel("BG Flow (px)")
        axes[1].legend(loc="upper left")
        axes[1].grid(True, alpha=0.3)

        axes[2].plot(t, np.degrees(np.linalg.norm(gyro, axis=1)), color="#1976d2", lw=1.0, label="Angular speed (deg/s)")
        axes[2].set_ylabel("Ang Speed (deg/s)")
        axes[2].set_xlabel("Time (s)")
        axes[2].legend(loc="upper left")
        axes[2].grid(True, alpha=0.3)

        plot_png.parent.mkdir(parents=True, exist_ok=True)
        plt.tight_layout()
        plt.savefig(plot_png, dpi=120)
        plt.close(fig)

    moving_pct = 100.0 * float((~static_mask).mean())
    first_move_s = float(np.argmax(~static_mask) / fps) if (~static_mask).any() else -1.0
    summary = {
        "frames": actual_n,
        "fps": round(fps, 3),
        "moving_frames_pct": round(moving_pct, 2),
        "first_moving_sec": round(first_move_s, 2),
        "max_pitch_yaw_roll_deg": [round(float(np.max(np.abs(eulers[:, k]))), 2) for k in range(3)],
        "max_gyro_deg_s": round(float(np.degrees(np.max(np.linalg.norm(gyro, axis=1)))), 2),
    }
    print("Camera motion summary:", json.dumps(summary, indent=2), flush=True)
    return summary


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("video", type=Path)
    ap.add_argument("--out", type=Path, required=True)
    ap.add_argument("--plot", type=Path, default=None)
    ap.add_argument("--boxes", type=Path, default=None)
    ap.add_argument("--static-thresh", type=float, default=0.45)
    args = ap.parse_args()
    estimate_camera_motion(args.video, args.out, args.plot, args.boxes, args.static_thresh)


if __name__ == "__main__":
    main()
