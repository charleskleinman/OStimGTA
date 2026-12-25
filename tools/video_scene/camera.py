#!/usr/bin/env python3
"""M2 Static vs Moving Camera Estimator (TZ Section 08 & T10).

Estimates camera rotation `Tcw(t)` from background optical flow / ORB correspondences
while masking out detected people:
  - Compares static-camera hypothesis vs moving-camera hypothesis on background pixels.
  - On tripod / static shots, locks `Tcw(t) = I` to prevent spurious world drift.
  - On panning/tilting shots, integrates relative camera rotation `R_cw(t)` so stationary
    actors remain fixed in world space (T10).
  - If background features disappear (e.g. tight close-up), emits `CAMERA_UNCERTAIN`.
"""

from __future__ import annotations

from dataclasses import dataclass
from typing import Any, Dict, List, Optional, Tuple

import cv2
import numpy as np

from .project import DIAG_CAMERA_UNCERTAIN


@dataclass
class CameraTrackResult:
    mode: str                         # "static", "moving", "uncertain"
    Tcw: np.ndarray                   # (T, 4, 4) float32 world->camera transforms
    median_bg_flow_px: float
    valid_frame_ratio: float
    diagnostic: Optional[Dict[str, Any]] = None


class BackgroundCameraEstimator:
    """Online per-shot camera motion estimator using background LK optical flow."""

    def __init__(self, max_long_side: int = 320):
        self.max_long_side = max_long_side
        self.prev_gray: Optional[np.ndarray] = None
        self.prev_pts: Optional[np.ndarray] = None
        self.R_cw_list: List[np.ndarray] = []
        self.bg_flow_mags: List[float] = []
        self.bg_inlier_counts: List[int] = []
        self.R_cur = np.eye(3, dtype=np.float64)

    def _downscale_gray(self, rgb: np.ndarray) -> Tuple[np.ndarray, float]:
        h, w = rgb.shape[:2]
        long_side = max(h, w)
        scale = min(1.0, self.max_long_side / float(long_side))
        if scale < 1.0:
            small = cv2.resize(
                rgb,
                (max(2, int(round(w * scale))), max(2, int(round(h * scale)))),
                interpolation=cv2.INTER_AREA,
            )
        else:
            small = rgb
        return cv2.cvtColor(small, cv2.COLOR_RGB2GRAY), scale

    def _make_bg_mask(
        self,
        gray_shape: Tuple[int, int],
        scale: float,
        person_bboxes_xyxy: Optional[List[Tuple[float, float, float, float]]] = None,
    ) -> np.ndarray:
        mask = np.full(gray_shape, 255, dtype=np.uint8)
        if person_bboxes_xyxy:
            h, w = gray_shape
            for x0, y0, x1, y1 in person_bboxes_xyxy:
                ix0 = max(0, int(round(x0 * scale)) - 6)
                iy0 = max(0, int(round(y0 * scale)) - 6)
                ix1 = min(w, int(round(x1 * scale)) + 6)
                iy1 = min(h, int(round(y1 * scale)) + 6)
                if ix1 > ix0 and iy1 > iy0:
                    mask[iy0:iy1, ix0:ix1] = 0
        return mask

    def update(
        self,
        rgb: np.ndarray,
        K_orig: np.ndarray,
        person_bboxes_xyxy: Optional[List[Tuple[float, float, float, float]]] = None,
    ) -> None:
        gray, scale = self._downscale_gray(rgb)
        bg_mask = self._make_bg_mask(gray.shape, scale, person_bboxes_xyxy)

        if self.prev_gray is None:
            self.prev_gray = gray
            self.prev_pts = cv2.goodFeaturesToTrack(
                gray, maxCorners=200, qualityLevel=0.01, minDistance=8, mask=bg_mask
            )
            self.R_cw_list.append(self.R_cur.copy())
            self.bg_flow_mags.append(0.0)
            self.bg_inlier_counts.append(0 if self.prev_pts is None else len(self.prev_pts))
            return

        inliers = 0
        med_flow = 0.0
        if self.prev_pts is not None and len(self.prev_pts) >= 12:
            nxt_pts, status, _err = cv2.calcOpticalFlowPyrLK(
                self.prev_gray, gray, self.prev_pts, None,
                winSize=(15, 15), maxLevel=2,
            )
            if nxt_pts is not None and status is not None:
                ok = status.reshape(-1) == 1
                p0 = self.prev_pts.reshape(-1, 2)[ok]
                p1 = nxt_pts.reshape(-1, 2)[ok]
                # Keep only points inside current background mask
                if len(p1) > 0:
                    h, w = gray.shape
                    xi = np.clip(np.round(p1[:, 0]).astype(int), 0, w - 1)
                    yi = np.clip(np.round(p1[:, 1]).astype(int), 0, h - 1)
                    bg_ok = bg_mask[yi, xi] > 0
                    p0 = p0[bg_ok]
                    p1 = p1[bg_ok]

                if len(p0) >= 8:
                    disp = p1 - p0
                    mags = np.linalg.norm(disp, axis=1)
                    med_flow = float(np.median(mags))
                    # Approximate small pan/tilt rotation from median background shift & focal length
                    fx = float(K_orig[0, 0]) * scale
                    fy = float(K_orig[1, 1]) * scale
                    if fx > 10.0 and fy > 10.0:
                        dx = float(np.median(disp[:, 0]))
                        dy = float(np.median(disp[:, 1]))
                        # Background moves by (-dx, -dy) when camera pans (+dyaw, +dpitch)
                        dyaw = -dx / fx
                        dpitch = dy / fy
                        # Small-angle SO(3) increment in OpenCV camera coordinates
                        dR, _ = cv2.Rodrigues(np.array([dpitch, dyaw, 0.0], dtype=np.float64))
                        self.R_cur = dR @ self.R_cur
                    inliers = len(p0)

        self.R_cw_list.append(self.R_cur.copy())
        self.bg_flow_mags.append(med_flow)
        self.bg_inlier_counts.append(inliers)

        # Refresh background features for next frame
        self.prev_gray = gray
        self.prev_pts = cv2.goodFeaturesToTrack(
            gray, maxCorners=200, qualityLevel=0.01, minDistance=8, mask=bg_mask
        )

    def finalize(
        self,
        shot_id: str,
        span_s: List[float],
        static_flow_thresh_px: float = 1.25,
    ) -> CameraTrackResult:
        T = len(self.R_cw_list)
        if T == 0:
            return CameraTrackResult("static", np.zeros((0, 4, 4), dtype=np.float32), 0.0, 1.0)

        valid_ratio = float(np.mean(np.array(self.bg_inlier_counts[1:]) >= 10)) if T > 1 else 1.0
        med_flow = float(np.median(self.bg_flow_mags[1:])) if T > 1 else 0.0
        p90_flow = float(np.percentile(self.bg_flow_mags[1:], 90)) if T > 1 else 0.0

        Tcw = np.broadcast_to(np.eye(4, dtype=np.float32), (T, 4, 4)).copy()
        diag: Optional[Dict[str, Any]] = None

        if valid_ratio < 0.35:
            mode = "uncertain"
            diag = {
                "code": DIAG_CAMERA_UNCERTAIN,
                "severity": "warning",
                "shot_id": shot_id,
                "span_s": span_s,
                "message": (
                    f"Insufficient static background features ({valid_ratio * 100:.1f}% valid frames); "
                    "keeping camera-relative motion."
                ),
                "details": {
                    "valid_frame_ratio": round(valid_ratio, 4),
                    "median_bg_flow_px": round(med_flow, 3),
                },
            }
        elif p90_flow <= static_flow_thresh_px:
            mode = "static"
            # Tripod lock: identity Tcw(t)
        else:
            mode = "moving"
            for t in range(T):
                Tcw[t, :3, :3] = self.R_cw_list[t].astype(np.float32)

        return CameraTrackResult(
            mode=mode,
            Tcw=Tcw,
            median_bg_flow_px=round(med_flow, 4),
            valid_frame_ratio=round(valid_ratio, 4),
            diagnostic=diag,
        )
