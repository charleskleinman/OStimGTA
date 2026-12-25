#!/usr/bin/env python3
"""GPU-Accelerated Multi-Person 3D Pose & Depth-Ordering Refiner.

Combines three complementary SOTA vision signals on CUDA:
  1. Multi-HMR 2 initial 3D pose & camera intrinsics K.
  2. ViTPose-Plus-Huge (2D keypoints at 2-3 px accuracy even under heavy limb crossing).
  3. Depth-Anything-V2-Large (dense relative disparity map resolving front/behind limb
     ordering and closing monocular inter-person depth gaps at contact points).

Runs vectorized differentiable 22-bone FK + PyTorch Adam optimization directly on GPU.
"""

from __future__ import annotations

import os
from typing import Any, Dict, List, Optional, Sequence, Tuple

import cv2
import numpy as np
import torch
import torch.nn.functional as F
from PIL import Image
from scipy.spatial.transform import Rotation

from .retarget import C_CAM_TO_WORLD

PARENTS_22 = [-1, 0, 1, 2, 3, 4, 3, 6, 7, 8, 3, 10, 11, 12, 0, 14, 15, 16, 0, 18, 19, 20]

# Mapping: (extended keypoint index 0..18, OStimGTA 22-bone slot index, loss weight)
# 0..16: COCO-17 from ViTPose-Plus-Huge; 17..18: L/R big_toe from Meta Sapiens-1B (Goliath-308)
# Note: head/neck are intentionally kept from Multi-HMR 2 (nose tip != head joint)
COCO_TO_OSTIM22: Tuple[Tuple[int, int, float], ...] = (
    (5,  7,  1.4),   # L_shoulder -> L_upperarm
    (6,  11, 1.4),   # R_shoulder -> R_upperarm
    (7,  8,  1.6),   # L_elbow -> L_forearm
    (8,  12, 1.6),   # R_elbow -> R_forearm
    (9,  9,  2.0),   # L_wrist -> L_hand
    (10, 13, 2.0),   # R_wrist -> R_hand
    (11, 14, 1.5),   # L_hip -> L_thigh
    (12, 18, 1.5),   # R_hip -> R_thigh
    (13, 15, 2.8),   # L_knee -> L_calf
    (14, 19, 2.8),   # R_knee -> R_calf
    (15, 16, 3.5),   # L_ankle -> L_foot
    (16, 20, 3.5),   # R_ankle -> R_foot
    (17, 17, 2.6),   # L_big_toe -> L_toe (Sapiens-1B)
    (18, 21, 2.6),   # R_big_toe -> R_toe (Sapiens-1B)
)


# Limb bone segments for explicit 2D angle/direction matching:
# (kpt_parent, kpt_child, slot_parent, slot_child, weight)
LIMB_SEGMENTS_2D: Tuple[Tuple[int, int, int, int, float], ...] = (
    (11, 13, 14, 15, 2.2),  # L_thigh
    (13, 15, 15, 16, 3.2),  # L_shin
    (15, 17, 16, 17, 3.2),  # L_foot (ankle -> big_toe)
    (12, 14, 18, 19, 2.2),  # R_thigh
    (14, 16, 19, 20, 3.2),  # R_shin
    (16, 18, 20, 21, 3.2),  # R_foot (ankle -> big_toe)
    (5,  7,  7,  8,  1.8),  # L_upperarm
    (7,  9,  8,  9,  2.5),  # L_forearm
    (6,  8,  11, 12, 1.8),  # R_upperarm
    (8,  10, 12, 13, 2.5),  # R_forearm
)


def _rodrigues_torch(rotvec: torch.Tensor) -> torch.Tensor:
    """Convert `(..., 3)` axis-angle vectors to `(..., 3, 3)` SO(3) rotation matrices.

    Analytically smooth at rotvec == 0 (exact non-zero gradient, zero NaNs):
      R = I + (sin(t)/t) * [v]_x + ((1 - cos(t))/t^2) * [v]_x^2
    """
    vx, vy, vz = rotvec[..., 0], rotvec[..., 1], rotvec[..., 2]
    zero = torch.zeros_like(vx)
    K = torch.stack(
        [
            torch.stack([zero, -vz, vy], dim=-1),
            torch.stack([vz, zero, -vx], dim=-1),
            torch.stack([-vy, vx, zero], dim=-1),
        ],
        dim=-2,
    )
    theta2 = (rotvec * rotvec).sum(dim=-1, keepdim=True)  # (..., 1)
    theta = torch.sqrt(theta2 + 1e-12)
    # Taylor expansion near 0 avoids 0/0 in both forward and backward passes
    c1 = torch.where(theta2 < 1e-6, 1.0 - theta2 / 6.0, torch.sin(theta) / theta)[..., None]
    c2 = torch.where(theta2 < 1e-6, 0.5 - theta2 / 24.0, (1.0 - torch.cos(theta)) / (theta2 + 1e-12))[..., None]
    I = torch.eye(3, device=rotvec.device, dtype=rotvec.dtype).expand_as(K)
    return I + c1 * K + c2 * (K @ K)


def _fk_22_torch(
    root_pos: torch.Tensor,    # (T, A, 3)
    R_world: torch.Tensor,     # (T, A, 22, 3, 3)
    rest_offs: torch.Tensor,   # (A, 22, 3) parent->child offset in rest pose
) -> torch.Tensor:
    """Differentiable 22-bone forward kinematics -> `(T, A, 22, 3)` joint positions."""
    joints: List[torch.Tensor] = [root_pos]
    for b in range(1, 22):
        par = PARENTS_22[b]
        off = rest_offs[:, b, :]  # (A, 3)
        # (T, A, 3, 3) @ (1, A, 3, 1) -> (T, A, 3)
        rot_off = torch.einsum("taij,aj->tai", R_world[:, :, par], off)
        joints.append(joints[par] + rot_off)
    return torch.stack(joints, dim=2)


def _fit_metric_depth_targets(
    joints_cam_init: np.ndarray,  # (A, 22, 3)
    kpts_2d: np.ndarray,          # (A, 17, 2)
    kpts_conf: np.ndarray,        # (A, 17)
    depth_map: np.ndarray,        # (H, W) disparity (higher = closer)
    conf_thresh: float = 0.40,
) -> Tuple[np.ndarray, np.ndarray]:
    """Fit affine mapping `D ≈ a * (1 / Z_cam) + b` on one frame to get metric `Z_target (A, 17)`.

    Returns:
      z_target: (A, 17) metric depth in meters (OpenCV +Z)
      z_valid:  (A, 17) bool mask
    """
    H, W = depth_map.shape[:2]
    A = joints_cam_init.shape[0]
    K_pts = kpts_2d.shape[1]
    z_target = np.zeros((A, K_pts), dtype=np.float32)
    z_valid = np.zeros((A, K_pts), dtype=bool)

    inv_z_samples = []
    d_samples = []
    w_samples = []

    d_at_kpt = np.zeros((A, K_pts), dtype=np.float64)
    for a in range(A):
        for coco_i, slot_i, _w in COCO_TO_OSTIM22:
            if kpts_conf[a, coco_i] < conf_thresh:
                continue
            u = int(np.clip(round(float(kpts_2d[a, coco_i, 0])), 0, W - 1))
            v = int(np.clip(round(float(kpts_2d[a, coco_i, 1])), 0, H - 1))
            # Sample median in a small 5x5 patch for robustness at limb edges
            y0, y1 = max(0, v - 2), min(H, v + 3)
            x0, x1 = max(0, u - 2), min(W, u + 3)
            d_val = float(np.median(depth_map[y0:y1, x0:x1]))
            d_at_kpt[a, coco_i] = d_val
            z0 = float(joints_cam_init[a, slot_i, 2])
            if 0.4 < z0 < 12.0:
                inv_z_samples.append(1.0 / z0)
                d_samples.append(d_val)
                w_samples.append(float(kpts_conf[a, coco_i]))

    if len(inv_z_samples) < 6:
        return z_target, z_valid

    iz = np.array(inv_z_samples, dtype=np.float64)
    dv = np.array(d_samples, dtype=np.float64)
    wv = np.array(w_samples, dtype=np.float64)

    # Robust scale/shift fit: map disparity -> inverse depth
    # Use IQR ratio so depth contrast is preserved without collapsing to flat plane
    d_med = float(np.median(dv))
    iz_med = float(np.median(iz))
    d_std = float(np.percentile(dv, 85) - np.percentile(dv, 15))
    # Typical human depth span in close interaction is ~0.55 - 0.85 m around z_med
    z_med = 1.0 / max(iz_med, 0.05)
    # Estimate slope via weighted lstsq, clamped to physically plausible depth contrast
    X = np.column_stack([dv - d_med, np.ones_like(dv)])
    Xw = X * wv[:, None]
    yw = (iz - iz_med) * wv
    coef, *_ = np.linalg.lstsq(Xw, yw, rcond=None)
    slope = float(coef[0])
    # Ensure positive disparity->inv_z slope (closer = larger disparity = larger 1/z)
    # Min/max slope corresponds to ~0.35m..1.20m depth span across the 15-85% disparity range
    min_slope = (0.35 / max(z_med * z_med, 0.5)) / max(d_std, 1e-4)
    max_slope = (1.35 / max(z_med * z_med, 0.5)) / max(d_std, 1e-4)
    slope = float(np.clip(slope, min_slope, max_slope))

    for a in range(A):
        for coco_i, _slot_i, _w in COCO_TO_OSTIM22:
            if kpts_conf[a, coco_i] < conf_thresh:
                continue
            pred_iz = iz_med + slope * (d_at_kpt[a, coco_i] - d_med)
            if pred_iz > 0.08:
                z_target[a, coco_i] = float(np.clip(1.0 / pred_iz, 0.4, 10.0))
                z_valid[a, coco_i] = True

    return z_target, z_valid


# Goliath-308 -> Extended-19 (COCO-17 + 17=L_big_toe, 18=R_big_toe) index mapping
GOLIATH_TO_EXT19: Tuple[Tuple[int, int], ...] = (
    (5,  5),   # L_shoulder
    (6,  6),   # R_shoulder
    (7,  7),   # L_elbow
    (8,  8),   # R_elbow
    (62, 9),   # L_wrist
    (41, 10),  # R_wrist
    (9,  11),  # L_hip
    (10, 12),  # R_hip
    (11, 13),  # L_knee
    (12, 14),  # R_knee
    (13, 15),  # L_ankle
    (14, 16),  # R_ankle
    (15, 17),  # L_big_toe
    (18, 18),  # R_big_toe
)


class DepthPoseRefiner:
    """Lazy-loaded Meta Sapiens-1B (or ViTPose-Plus-Huge) + Depth-Anything-V2-Large + GPU PyTorch 3D optimizer."""

    def __init__(self, device: str = "cuda", pose_backend: str = "hybrid") -> None:
        self.device = device if torch.cuda.is_available() else "cpu"
        self.pose_backend = pose_backend  # "sapiens" | "hybrid" | "vitpose"
        self._depth_proc = None
        self._depth_model = None
        self._pose_proc = None
        self._pose_model = None
        self._sapiens_model = None
        self._sapiens_checked = False

    def _ensure_sapiens_loaded(self) -> None:
        if self._sapiens_checked:
            return
        self._sapiens_checked = True
        from pathlib import Path

        ckpt = (
            Path(__file__).resolve().parents[2]
            / "local"
            / "checkpoints"
            / "sapiens_1b_goliath_best_goliath_AP_639_torchscript.pt2"
        )
        if ckpt.is_file() and self.device == "cuda":
            try:
                self._sapiens_model = torch.jit.load(str(ckpt), map_location=self.device).eval()
            except Exception:
                self._sapiens_model = None

    def _ensure_loaded(self) -> None:
        from transformers import (
            AutoImageProcessor,
            AutoModelForDepthEstimation,
            AutoProcessor,
            VitPoseForPoseEstimation,
        )

        dtype = torch.float16 if self.device == "cuda" else torch.float32
        if self._depth_model is None:
            self._depth_proc = AutoImageProcessor.from_pretrained("depth-anything/Depth-Anything-V2-Large-hf")
            self._depth_model = AutoModelForDepthEstimation.from_pretrained(
                "depth-anything/Depth-Anything-V2-Large-hf", dtype=dtype
            ).to(self.device).eval()

        if self.pose_backend in ("sapiens", "hybrid"):
            self._ensure_sapiens_loaded()

        need_vitpose = (self.pose_backend in ("vitpose", "hybrid")) or (self._sapiens_model is None)
        if need_vitpose and self._pose_model is None:
            self._pose_proc = AutoProcessor.from_pretrained("usyd-community/vitpose-plus-huge")
            self._pose_model = VitPoseForPoseEstimation.from_pretrained(
                "usyd-community/vitpose-plus-huge", dtype=dtype
            ).to(self.device).eval()

    def extract_2d_and_depth(
        self,
        rgb_frames: Sequence[np.ndarray],          # list of T (H, W, 3) uint8 RGB
        init_joints_cam: np.ndarray,               # (T, A, 22, 3) OpenCV cam coords
        K_frames: np.ndarray,                      # (T, 3, 3) in original image pixel coords
        batch_size: int = 8,
    ) -> Tuple[np.ndarray, np.ndarray, np.ndarray, np.ndarray]:
        """Run batched Depth-Anything-V2-Large + ViTPose-Plus-Huge on GPU.

        Returns:
          kpts_2d:   (T, A, 17, 2)
          kpts_conf: (T, A, 17)
          z_targets: (T, A, 17) metric target depth in meters
          z_valid:   (T, A, 17) bool
        """
        self._ensure_loaded()
        T, A = init_joints_cam.shape[:2]
        K_pts = 19  # 0..16 COCO-17 + 17 L_big_toe + 18 R_big_toe
        kpts_2d = np.zeros((T, A, K_pts, 2), dtype=np.float32)
        kpts_conf = np.zeros((T, A, K_pts), dtype=np.float32)
        z_targets = np.zeros((T, A, K_pts), dtype=np.float32)
        z_valid = np.zeros((T, A, K_pts), dtype=bool)

        sap_mean = np.array([123.5, 116.5, 103.5], dtype=np.float32)
        sap_std = np.array([58.5, 57.0, 57.5], dtype=np.float32)
        pure_sapiens = (self.pose_backend == "sapiens") and (self._sapiens_model is not None)
        sap_stride = 1 if pure_sapiens else (4 if T > 80 else (2 if T > 12 else 1))
        g_idx_t = torch.tensor([g for g, _ in GOLIATH_TO_EXT19], dtype=torch.long, device=self.device)

        for start in range(0, T, batch_size):
            end = min(T, start + batch_size)
            chunk_rgb = rgb_frames[start:end]
            pils = [Image.fromarray(im) for im in chunk_rgb]
            H, W = chunk_rgb[0].shape[:2]

            # 1. Batched Depth-Anything-V2-Large
            d_in = self._depth_proc(images=pils, return_tensors="pt").to(self.device)
            with torch.inference_mode(), torch.amp.autocast("cuda", enabled=(self.device == "cuda")):
                d_out = self._depth_model(**d_in)
            d_maps = F.interpolate(
                d_out.predicted_depth.unsqueeze(1),
                size=(H, W),
                mode="bicubic",
                align_corners=False,
            ).squeeze(1).float().cpu().numpy()  # (B, H, W)

            # 2. Compute generous per-actor bounding boxes from initial 3D projection
            # Expand generously (especially upward/horizontally) so raised legs/arms are inside!
            boxes_batch: List[List[List[float]]] = []
            for bi in range(end - start):
                t = start + bi
                K = K_frames[t]
                frame_boxes: List[List[float]] = []
                for a in range(A):
                    jc = init_joints_cam[t, a]  # (22, 3)
                    z = np.maximum(jc[:, 2], 0.15)
                    u = K[0, 0] * jc[:, 0] / z + K[0, 2]
                    v = K[1, 1] * jc[:, 1] / z + K[1, 2]
                    x0, x1 = float(np.min(u)), float(np.max(u))
                    y0, y1 = float(np.min(v)), float(np.max(v))
                    bw = max(40.0, x1 - x0)
                    bh = max(40.0, y1 - y0)
                    # Keep vertical top padding generous (+55% for raised legs/arms) while keeping
                    # horizontal padding moderate (+22%) so adjacent partners don't contaminate crops
                    bx0 = max(0.0, x0 - 0.22 * bw)
                    by0 = max(0.0, y0 - 0.55 * bh)
                    bx1 = min(float(W - 1), x1 + 0.22 * bw)
                    by1 = min(float(H - 1), y1 + 0.20 * bh)
                    frame_boxes.append([bx0, by0, max(10.0, bx1 - bx0), max(10.0, by1 - by0)])
                boxes_batch.append(frame_boxes)

            # 3. Batched ViTPose-Plus-Huge (skipped in pure Sapiens-1B mode)
            pose_res_list = None
            if not pure_sapiens and self._pose_model is not None:
                p_in = self._pose_proc(pils, boxes=boxes_batch, return_tensors="pt").to(self.device)
                n_crops = p_in["pixel_values"].shape[0]
                with torch.inference_mode(), torch.amp.autocast("cuda", enabled=(self.device == "cuda")):
                    p_out = self._pose_model(
                        **p_in, dataset_index=torch.zeros(n_crops, dtype=torch.long, device=self.device)
                    )
                p_out.heatmaps = p_out.heatmaps.float()
                pose_res_list = self._pose_proc.post_process_pose_estimation(p_out, boxes=boxes_batch)

            for bi in range(end - start):
                t = start + bi
                K = K_frames[t]
                if pose_res_list is not None:
                    for a, res in enumerate(pose_res_list[bi]):
                        if a >= A:
                            break
                        kpts_2d[t, a, :17] = res["keypoints"].cpu().numpy()
                        kpts_conf[t, a, :17] = res["scores"].cpu().numpy()

                # 3s. Meta Sapiens-1B-Pose (Goliath-308): either pure 14-point mode (all body +
                #     wrists + toes!) or hybrid mode (feet/toes + occluded knee rescue).
                if self._sapiens_model is not None and (t % sap_stride == 0 or t == T - 1):
                    bgr_im = cv2.cvtColor(chunk_rgb[bi], cv2.COLOR_RGB2BGR)
                    sap_tensors = []
                    sap_meta = []
                    for a in range(A):
                        bx0, by0, bw_b, bh_b = boxes_batch[bi][a]
                        ix0, iy0 = int(max(0, round(bx0))), int(max(0, round(by0)))
                        ix1, iy1 = int(min(W, round(bx0 + bw_b))), int(min(H, round(by0 + bh_b)))
                        if ix1 - ix0 < 16 or iy1 - iy0 < 16:
                            continue
                        crop_bgr = bgr_im[iy0:iy1, ix0:ix1]
                        img_r = cv2.resize(crop_bgr, (768, 1024), interpolation=cv2.INTER_LINEAR).astype(np.float32)
                        img_n = (img_r - sap_mean) / sap_std
                        sap_tensors.append(torch.from_numpy(img_n.transpose(2, 0, 1)))
                        sap_meta.append((a, ix0, iy0, ix1 - ix0, iy1 - iy0))
                    if sap_tensors:
                        sap_in = torch.stack(sap_tensors, dim=0).to(self.device, dtype=torch.bfloat16)
                        with torch.inference_mode(), torch.amp.autocast("cuda", dtype=torch.bfloat16):
                            sap_hm = self._sapiens_model(sap_in).index_select(1, g_idx_t)  # (N, 14, 256, 192)
                        sap_hm = sap_hm.float()
                        _, n_g, hh_s, hw_s = sap_hm.shape
                        vals_s, idxs_s = sap_hm.view(len(sap_meta), n_g, -1).max(dim=-1)
                        vals_np = vals_s.cpu().numpy()
                        idxs_np = idxs_s.cpu().numpy()
                        for si, (a, ix0, iy0, cw_s, ch_s) in enumerate(sap_meta):
                            ky_s = (idxs_np[si] // hw_s).astype(np.float32) * (ch_s / hh_s) + iy0
                            kx_s = (idxs_np[si] % hw_s).astype(np.float32) * (cw_s / hw_s) + ix0
                            sc_s = vals_np[si]
                            if pure_sapiens:
                                for gi, (_g_orig, ext_i) in enumerate(GOLIATH_TO_EXT19):
                                    kpts_2d[t, a, ext_i, 0] = kx_s[gi]
                                    kpts_2d[t, a, ext_i, 1] = ky_s[gi]
                                    kpts_conf[t, a, ext_i] = min(1.0, float(sc_s[gi]) * 1.45)
                            else:
                                # Hybrid: toes (gi=12 -> ext 17, gi=13 -> ext 18) + occluded knee rescue (gi=8,9)
                                for gi, ext_i, ank_i in ((12, 17, 15), (13, 18, 16)):
                                    if sc_s[gi] > 0.30 and kpts_conf[t, a, ank_i] > 0.35:
                                        d_ank = float(np.hypot(
                                            kx_s[gi] - kpts_2d[t, a, ank_i, 0],
                                            ky_s[gi] - kpts_2d[t, a, ank_i, 1],
                                        ))
                                        if 10.0 < d_ank < 130.0:
                                            kpts_2d[t, a, ext_i, 0] = kx_s[gi]
                                            kpts_2d[t, a, ext_i, 1] = ky_s[gi]
                                            kpts_conf[t, a, ext_i] = min(1.0, float(sc_s[gi]) * 1.35)
                                for gi, coco_kn in ((8, 13), (9, 14)):
                                    if kpts_conf[t, a, coco_kn] < 0.62 and sc_s[gi] > 0.30:
                                        kpts_2d[t, a, coco_kn, 0] = kx_s[gi]
                                        kpts_2d[t, a, coco_kn, 1] = ky_s[gi]
                                        kpts_conf[t, a, coco_kn] = max(kpts_conf[t, a, coco_kn], min(0.85, float(sc_s[gi]) * 1.6))

                # Cross-actor ViTPose duplicate / partner-stealing guard:
                # When two actors overlap (e.g. one's head is cropped off), ViTPose on the
                # padded crop can lock onto the MORE salient partner instead of the target actor,
                # which would otherwise pull both 3D bodies into a single merged mesh!
                if A >= 2:
                    init_2d = np.zeros((A, K_pts, 2), dtype=np.float32)
                    for a in range(A):
                        jc = init_joints_cam[t, a]
                        z = np.maximum(jc[:, 2], 0.15)
                        u = K[0, 0] * jc[:, 0] / z + K[0, 2]
                        v = K[1, 1] * jc[:, 1] / z + K[1, 2]
                        for coco_i, slot_i, _w in COCO_TO_OSTIM22:
                            init_2d[a, coco_i, 0] = u[slot_i]
                            init_2d[a, coco_i, 1] = v[slot_i]

                    coco_ids = [c[0] for c in COCO_TO_OSTIM22]
                    # 3a. Whole-body duplicate check: if actor a and actor b predicted nearly
                    # identical 2D skeletons, keep the one whose Multi-HMR 2 init is closer
                    # and reject the contaminated actor's ViTPose on this frame.
                    for a in range(A):
                        for b in range(a + 1, A):
                            both_vis = (kpts_conf[t, a, coco_ids] > 0.35) & (kpts_conf[t, b, coco_ids] > 0.35)
                            if int(np.sum(both_vis)) < 5:
                                continue
                            sel_c = [coco_ids[i] for i in range(len(coco_ids)) if both_vis[i]]
                            inter_d = np.hypot(
                                kpts_2d[t, a, sel_c, 0] - kpts_2d[t, b, sel_c, 0],
                                kpts_2d[t, a, sel_c, 1] - kpts_2d[t, b, sel_c, 1],
                            )
                            if float(np.median(inter_d)) < 38.0:
                                err_a = float(np.median(np.hypot(
                                    kpts_2d[t, a, sel_c, 0] - init_2d[a, sel_c, 0],
                                    kpts_2d[t, a, sel_c, 1] - init_2d[a, sel_c, 1],
                                )))
                                err_b = float(np.median(np.hypot(
                                    kpts_2d[t, b, sel_c, 0] - init_2d[b, sel_c, 0],
                                    kpts_2d[t, b, sel_c, 1] - init_2d[b, sel_c, 1],
                                )))
                                bad = a if err_a > err_b else b
                                kpts_conf[t, bad, :] = 0.0

                    # 3b. Per-joint partner-stealing check for arms & shoulders/hips:
                    # Reject an arm/shoulder/hip keypoint if it landed directly on the partner's
                    # own keypoint while being far from this actor's Multi-HMR 2 projection.
                    arm_torso_coco = (5, 6, 7, 8, 9, 10, 11, 12)
                    for a in range(A):
                        for ci in arm_torso_coco:
                            if kpts_conf[t, a, ci] < 0.35:
                                continue
                            d_self = float(np.hypot(
                                kpts_2d[t, a, ci, 0] - init_2d[a, ci, 0],
                                kpts_2d[t, a, ci, 1] - init_2d[a, ci, 1],
                            ))
                            if d_self < 85.0:
                                continue
                            for b in range(A):
                                if b == a:
                                    continue
                                d_other_init = float(np.hypot(
                                    kpts_2d[t, a, ci, 0] - init_2d[b, ci, 0],
                                    kpts_2d[t, a, ci, 1] - init_2d[b, ci, 1],
                                ))
                                if d_other_init < 26.0 and d_self > 2.5 * d_other_init:
                                    kpts_conf[t, a, ci] = 0.0
                                    break

                zt, zv = _fit_metric_depth_targets(
                    init_joints_cam[t], kpts_2d[t], kpts_conf[t], d_maps[bi]
                )
                z_targets[t] = zt
                z_valid[t] = zv

        # Fill Sapiens toe keypoints on skipped intermediate frames via linear interpolation
        if self._sapiens_model is not None and sap_stride > 1 and T > 2:
            for a in range(A):
                for ext_i in (17, 18):
                    valid_t = np.where(kpts_conf[:, a, ext_i] > 0.30)[0]
                    if len(valid_t) >= 2:
                        all_t = np.arange(T)
                        kpts_2d[:, a, ext_i, 0] = np.interp(all_t, valid_t, kpts_2d[valid_t, a, ext_i, 0])
                        kpts_2d[:, a, ext_i, 1] = np.interp(all_t, valid_t, kpts_2d[valid_t, a, ext_i, 1])
                        kpts_conf[:, a, ext_i] = np.interp(all_t, valid_t, kpts_conf[valid_t, a, ext_i])

        return kpts_2d, kpts_conf, z_targets, z_valid

    def optimize_poses_gpu(
        self,
        root_pos_w_init: np.ndarray,   # (T, A, 3) OStimGTA world (camera-aligned, pre-stage-shift)
        q_deltas_init: np.ndarray,     # (T, A, 52, 4) xyzw
        rest_bones_22: np.ndarray,     # (A, 22, 3) Anny rest bone positions in OStimGTA space
        K_frames: np.ndarray,          # (T, 3, 3) in original image pixel coords
        kpts_2d: np.ndarray,           # (T, A, 17, 2)
        kpts_conf: np.ndarray,         # (T, A, 17)
        z_targets: np.ndarray,         # (T, A, 17)
        z_valid: np.ndarray,           # (T, A, 17) bool
        img_hw: Tuple[int, int],
        *,
        iters: int = 160,
        lr: float = 0.035,
    ) -> Tuple[np.ndarray, np.ndarray, Dict[str, float]]:
        """Differentiable GPU PyTorch optimization of 3D roots & 22-bone rotations."""
        dev = torch.device(self.device)
        T, A = root_pos_w_init.shape[:2]
        H, W = img_hw
        img_diag = float(np.hypot(W, H))

        # Rest bone parent->child offsets (A, 22, 3)
        rest_offs_np = np.zeros((A, 22, 3), dtype=np.float32)
        for b in range(1, 22):
            par = PARENTS_22[b]
            rest_offs_np[:, b, :] = rest_bones_22[:, b, :] - rest_bones_22[:, par, :]

        R_init_np = Rotation.from_quat(q_deltas_init[:, :, :22, :].reshape(-1, 4)).as_matrix().reshape(T, A, 22, 3, 3)

        # Convert world rotations to hierarchical parent-local rotations so rotating a
        # parent (e.g. thigh or shoulder) naturally swings the entire limb chain!
        R_local_init_np = np.empty_like(R_init_np)
        R_local_init_np[:, :, 0] = R_init_np[:, :, 0]
        for b in range(1, 22):
            par = PARENTS_22[b]
            R_local_init_np[:, :, b] = np.einsum("taji,tajk->taik", R_init_np[:, :, par], R_init_np[:, :, b])

        rp_init_t = torch.tensor(root_pos_w_init, dtype=torch.float32, device=dev)
        R_local_init_t = torch.tensor(R_local_init_np, dtype=torch.float32, device=dev)
        rest_offs_t = torch.tensor(rest_offs_np, dtype=torch.float32, device=dev)
        K_t = torch.tensor(K_frames, dtype=torch.float32, device=dev)  # (T, 3, 3)
        C_w2c = torch.tensor(C_CAM_TO_WORLD.T, dtype=torch.float32, device=dev)  # world -> OpenCV cam

        kpts_t = torch.tensor(kpts_2d, dtype=torch.float32, device=dev)
        conf_t = torch.tensor(kpts_conf, dtype=torch.float32, device=dev)
        zt_t = torch.tensor(z_targets, dtype=torch.float32, device=dev)
        zv_t = torch.tensor(z_valid, dtype=torch.float32, device=dev)

        coco_idx = [c[0] for c in COCO_TO_OSTIM22]
        slot_idx = [c[1] for c in COCO_TO_OSTIM22]
        slot_w = torch.tensor([c[2] for c in COCO_TO_OSTIM22], dtype=torch.float32, device=dev)

        # Learnable deltas: root translation + hierarchical local bone rotation deltas
        d_root = torch.zeros((T, A, 3), dtype=torch.float32, device=dev, requires_grad=True)
        d_aa = torch.zeros((T, A, 22, 3), dtype=torch.float32, device=dev, requires_grad=True)

        # Strong prior on spine/neck/head so torsos & necks stay 100% anatomical,
        # while pelvis root, legs & arms cleanly match ViTPose-Huge + Depth-Anything-V2!
        prior_w = torch.full((22,), 1.0, dtype=torch.float32, device=dev)
        prior_w[0] = 0.45                         # pelvis orientation adjusts without flipping
        prior_w[[1, 2, 3]] = 6.0                  # spine0/1/2 stay anatomically straight
        prior_w[[4, 5]] = 12.0                    # neck & head keep exact Multi-HMR 2 pose
        prior_w[[6, 10]] = 5.0                    # clavicles
        prior_w[[14, 15, 16, 18, 19, 20]] = 0.03  # thighs, calves, feet
        prior_w[[7, 8, 9, 11, 12, 13]] = 0.07     # arms (free to match ViTPose hands/elbows; smoothness keeps them steady)

        # Confidence gates (elbows/wrists at 0.45/0.46; toes from Sapiens-1B at 0.35)
        conf_gate = torch.tensor(
            [0.44, 0.44, 0.45, 0.45, 0.46, 0.46, 0.44, 0.44, 0.42, 0.42, 0.42, 0.42, 0.35, 0.35],
            dtype=torch.float32,
            device=dev,
        )

        # Precompute limb segment indices for explicit 2D angle/direction loss
        seg_cp = [s[0] for s in LIMB_SEGMENTS_2D]
        seg_cc = [s[1] for s in LIMB_SEGMENTS_2D]
        seg_sp = [s[2] for s in LIMB_SEGMENTS_2D]
        seg_sc = [s[3] for s in LIMB_SEGMENTS_2D]
        seg_w = torch.tensor([s[4] for s in LIMB_SEGMENTS_2D], dtype=torch.float32, device=dev)

        # Initial inter-actor pelvis distance for anti-collapse guard
        if A >= 2:
            init_pelvis_dist = torch.linalg.norm(
                rp_init_t[:, :, None, :] - rp_init_t[:, None, :, :], dim=-1
            )  # (T, A, A)
            min_allowed_dist = torch.clamp(init_pelvis_dist * 0.60, min=0.18, max=0.28)
        else:
            min_allowed_dist = None

        init_2d_px = 0.0
        final_2d_px = 0.0

        def _forward_fk() -> Tuple[torch.Tensor, torch.Tensor, torch.Tensor]:
            rp = rp_init_t + d_root
            dR = _rodrigues_torch(d_aa)
            R_loc = dR @ R_local_init_t  # (T, A, 22, 3, 3)
            R_w_list: List[torch.Tensor] = [R_loc[:, :, 0]]
            for b in range(1, 22):
                par = PARENTS_22[b]
                R_w_list.append(R_w_list[par] @ R_loc[:, :, b])
            R_w = torch.stack(R_w_list, dim=2)
            j_w = _fk_22_torch(rp, R_w, rest_offs_t)
            return rp, R_w, j_w

        # Two-stage coarse-to-fine optimization (SMPLify-X style):
        opt = torch.optim.Adam([d_root, d_aa], lr=max(lr, 0.06))
        scheduler = torch.optim.lr_scheduler.CosineAnnealingLR(opt, T_max=iters, eta_min=0.006)

        for it in range(iters):
            opt.zero_grad()
            rp, R_cur, j_w = _forward_fk()

            # Convert OStimGTA world -> OpenCV cam: p_cam = C_CAM_TO_WORLD^T @ p_w
            j_cam = torch.einsum("tabj,kj->tabk", j_w, C_w2c)

            j_sel = j_cam[:, :, slot_idx, :]  # (T, A, 12, 3)
            z_sel = torch.clamp(j_sel[..., 2], min=0.20)
            u_proj = K_t[:, None, None, 0, 0] * j_sel[..., 0] / z_sel + K_t[:, None, None, 0, 2]
            v_proj = K_t[:, None, None, 1, 1] * j_sel[..., 1] / z_sel + K_t[:, None, None, 1, 2]

            u_gt = kpts_t[:, :, coco_idx, 0]
            v_gt = kpts_t[:, :, coco_idx, 1]
            c_gt = conf_t[:, :, coco_idx]
            vis_mask = (c_gt > conf_gate[None, None, :]).float() * torch.clamp(c_gt, 0.0, 1.0) * slot_w[None, None, :]

            # 1. Strong 2D Reprojection Loss (tighter 35px scale so 20-40px limb errors pull crisply)
            sq_err = ((u_proj - u_gt) ** 2 + (v_proj - v_gt) ** 2) / (35.0 ** 2)
            gm_2d = sq_err / (1.0 + sq_err / 24.0)
            loss_2d = (gm_2d * vis_mask).sum() / torch.clamp(vis_mask.sum(), min=1.0)

            # 1b. Explicit 2D Limb-Direction (Angle) Loss: forces projected 2D shin/thigh/arm angles
            #     to match ViTPose's exact visual angle even when bone length or root differs slightly!
            j_sp = j_cam[:, :, seg_sp, :]
            j_sc = j_cam[:, :, seg_sc, :]
            z_sp = torch.clamp(j_sp[..., 2], min=0.20)
            z_sc = torch.clamp(j_sc[..., 2], min=0.20)
            up_p = K_t[:, None, None, 0, 0] * j_sp[..., 0] / z_sp + K_t[:, None, None, 0, 2]
            vp_p = K_t[:, None, None, 1, 1] * j_sp[..., 1] / z_sp + K_t[:, None, None, 1, 2]
            up_c = K_t[:, None, None, 0, 0] * j_sc[..., 0] / z_sc + K_t[:, None, None, 0, 2]
            vp_c = K_t[:, None, None, 1, 1] * j_sc[..., 1] / z_sc + K_t[:, None, None, 1, 2]
            d_pr = torch.stack([up_c - up_p, vp_c - vp_p], dim=-1)  # (T, A, 8, 2)
            d_gt = kpts_t[:, :, seg_cc, :] - kpts_t[:, :, seg_cp, :]  # (T, A, 8, 2)
            len_gt = torch.linalg.norm(d_gt, dim=-1)
            len_pr = torch.sqrt((d_pr * d_pr).sum(dim=-1) + 1e-4)
            cos_sim = (d_pr * d_gt).sum(dim=-1) / (len_pr * torch.clamp(len_gt, min=1.0))
            seg_vis = (
                (conf_t[:, :, seg_cp] > 0.35)
                & (conf_t[:, :, seg_cc] > 0.35)
                & (len_gt > 10.0)
            ).float() * seg_w[None, None, :]
            loss_dir_2d = ((1.0 - cos_sim) * seg_vis).sum() / torch.clamp(seg_vis.sum(), min=1.0)

            if it == 0:
                with torch.no_grad():
                    px_err = torch.hypot(u_proj - u_gt, v_proj - v_gt)
                    m = (c_gt > conf_gate[None, None, :]).float()
                    init_2d_px = float((px_err * m).sum() / torch.clamp(m.sum(), min=1.0))

            # 2. Metric Depth-Ordering Loss (from Depth-Anything-V2-Large)
            z_gt = zt_t[:, :, coco_idx]
            z_m = ((zv_t[:, :, coco_idx] > 0.5) & (c_gt > conf_gate[None, None, :])).float() * slot_w[None, None, :]
            err_z = (j_sel[..., 2] - z_gt) ** 2 / (0.14 ** 2)
            gm_z = err_z / (1.0 + err_z / 12.0)
            loss_depth = (gm_z * z_m).sum() / torch.clamp(z_m.sum(), min=1.0)

            # 2b. Pairwise Cross-Actor Front-vs-Behind Depth-Ordering Loss:
            #     When two actors' limbs overlap/cross within 95px in 2D and Depth-Anything-V2
            #     shows one is clearly closer (z_gt[a,i] + 0.08 < z_gt[b,j]), enforce that exact
            #     front/behind ordering in 3D so an arm in front of a leg NEVER passes behind it!
            loss_order = torch.tensor(0.0, device=dev)
            if A >= 2:
                # Flatten (A, 12) -> (N=A*12) per frame
                N_k = A * len(coco_idx)
                uv_gt_f = torch.stack([u_gt, v_gt], dim=-1).reshape(T, N_k, 2)
                z_gt_f = z_gt.reshape(T, N_k)
                z_pr_f = j_sel[..., 2].reshape(T, N_k)
                zv_f = ((zv_t[:, :, coco_idx] > 0.5) & (c_gt > conf_gate[None, None, :])).reshape(T, N_k)
                actor_id = torch.arange(A, device=dev).repeat_interleave(len(coco_idx))  # (N_k,)
                diff_actor = actor_id[:, None] != actor_id[None, :]  # (N_k, N_k)
                d2d = torch.linalg.norm(uv_gt_f[:, :, None, :] - uv_gt_f[:, None, :, :], dim=-1)  # (T, N_k, N_k)
                # Pair (i, j) where i is clearly in front of j in Depth-Anything-V2
                pair_valid = (
                    diff_actor[None, :, :]
                    & zv_f[:, :, None]
                    & zv_f[:, None, :]
                    & (d2d < 95.0)
                    & ((z_gt_f[:, None, :] - z_gt_f[:, :, None]) > 0.08)
                )
                if pair_valid.any():
                    # Require z_pr[i] + 0.10 <= z_pr[j]
                    viol_ord = F.relu(z_pr_f[:, :, None] - z_pr_f[:, None, :] + 0.10)
                    loss_order = ((viol_ord / 0.08).pow(2) * pair_valid.float()).sum() / torch.clamp(pair_valid.float().sum(), min=1.0)

            # 3. Anisotropic root prior (free along depth Y_world, tight laterally X/Z_world
            #    so an actor can close depth gaps without ever sliding sideways onto a partner)
            d_root_cam = torch.einsum("taj,kj->tak", d_root, C_w2c)
            loss_root_prior = (
                (d_root_cam[..., 0] / 0.14).pow(2).mean() * 1.2
                + (d_root_cam[..., 1] / 0.14).pow(2).mean() * 1.2
                + (d_root_cam[..., 2] / 0.45).pow(2).mean() * 0.15
            )
            loss_prior = (
                (d_aa.pow(2).sum(dim=-1) * prior_w[None, None, :]).mean() * 0.08
                + loss_root_prior
            )

            # 4. Anti-collapse repulsion: prevent two actors' pelvises from merging into one body
            loss_repulse = torch.tensor(0.0, device=dev)
            if A >= 2 and min_allowed_dist is not None:
                cur_dist = torch.sqrt(
                    ((rp[:, :, None, :] - rp[:, None, :, :]) ** 2).sum(dim=-1) + 1e-6
                )
                eye_m = torch.eye(A, device=dev, dtype=torch.bool)[None, :, :]
                viol = F.relu(min_allowed_dist - cur_dist).masked_fill(eye_m, 0.0)
                loss_repulse = (viol / 0.05).pow(2).mean() * 4.0

            # 5. Physically scaled temporal smoothness (kills chaotic jitter & limb whipping!)
            # Normalized by realistic per-step deltas at 10Hz (stride=3):
            # root ~2.5cm/step, joints ~4.5cm/step, bone angle ~8 deg/step.
            loss_smooth = torch.tensor(0.0, device=dev)
            if T > 1:
                loss_smooth = (
                    ((rp[1:] - rp[:-1]) / 0.030).pow(2).mean() * 2.2
                    + ((j_w[1:] - j_w[:-1]) / 0.050).pow(2).mean() * 2.8
                    + ((d_aa[1:] - d_aa[:-1]) / 0.15).pow(2).mean() * 2.4
                )
            if T > 2:
                loss_smooth = (
                    loss_smooth
                    + ((rp[2:] - 2 * rp[1:-1] + rp[:-2]) / 0.018).pow(2).mean() * 3.0
                    + ((j_w[2:] - 2 * j_w[1:-1] + j_w[:-2]) / 0.030).pow(2).mean() * 3.8
                    + ((d_aa[2:] - 2 * d_aa[1:-1] + d_aa[:-2]) / 0.10).pow(2).mean() * 3.2
                )

            loss = (
                12.0 * loss_2d
                + 10.0 * loss_dir_2d
                + 5.0 * loss_depth
                + 8.0 * loss_order
                + loss_prior
                + loss_repulse
                + loss_smooth
            )
            loss.backward()
            opt.step()
            scheduler.step()

            if it == iters - 1:
                with torch.no_grad():
                    px_err = torch.hypot(u_proj - u_gt, v_proj - v_gt)
                    m = (c_gt > conf_gate[None, None, :]).float()
                    final_2d_px = float((px_err * m).sum() / torch.clamp(m.sum(), min=1.0))

        with torch.no_grad():
            rp_final, R_final, _ = _forward_fk()
            rp_out = rp_final.cpu().numpy().astype(np.float64)
            R_out = R_final.cpu().numpy().astype(np.float64)
            qd_out = q_deltas_init.copy().astype(np.float64)
            qd_out[:, :, :22, :] = Rotation.from_matrix(R_out.reshape(-1, 3, 3)).as_quat().reshape(T, A, 22, 4)

        metrics = {
            "init_2d_err_px": round(init_2d_px, 2),
            "final_2d_err_px": round(final_2d_px, 2),
        }
        return rp_out, qd_out, metrics

    def refine_shot_sequence(
        self,
        video_path: str,
        time_arr: np.ndarray,           # (T,) seconds
        K_raw_arr: np.ndarray,          # (T, 3, 3) from Multi-HMR 2
        root_pos_all: np.ndarray,       # (T, A, 3) OStimGTA world (camera-aligned)
        q_deltas_all: np.ndarray,       # (T, A, 52, 4) xyzw
        actor_profiles: Sequence[Dict[str, Any]],
        *,
        stride: int = 3,
        batch_size: int = 12,
        window_size: int = 180,
        iters: int = 160,
    ) -> Tuple[np.ndarray, np.ndarray, Dict[str, Any]]:
        """Refine an entire shot sequence using ViTPose-Huge + Depth-Anything-V2-Large on GPU."""
        from .body_shape import AnnyBodyMeshBuilder, DEFAULT_PHENOTYPE
        from .retarget import interpolate_and_smooth_track

        T, A = root_pos_all.shape[:2]
        if T == 0 or A == 0:
            return root_pos_all, q_deltas_all, {"refined": False}

        # Build exact Anny rest bones matching each actor's body_profile
        builder = AnnyBodyMeshBuilder()
        rest_bones_list = []
        for a in range(A):
            bp = actor_profiles[a] if a < len(actor_profiles) else {}
            pheno = bp.get("phenotype") or DEFAULT_PHENOTYPE
            sc = float(bp.get("scale", 1.0))
            # Match Anny rest height to estimated height_m (Anny default adult ~1.84m)
            verts_r, _, rb = builder.build_rest_mesh(pheno, scale=sc * 0.94)
            rest_bones_list.append(rb.astype(np.float64))
        rest_bones_22 = np.stack(rest_bones_list, axis=0)  # (A, 22, 3)

        step = max(1, int(stride))
        sel_idx = list(range(0, T, step))
        if sel_idx[-1] != T - 1:
            sel_idx.append(T - 1)
        M = len(sel_idx)

        # Decode sampled RGB frames sequentially
        cap = cv2.VideoCapture(str(video_path))
        rgb_list: List[np.ndarray] = []
        K_orig_list: List[np.ndarray] = []
        H, W = 0, 0
        for fi in sel_idx:
            cap.set(cv2.CAP_PROP_POS_MSEC, float(time_arr[fi]) * 1000.0)
            ok, bgr = cap.read()
            if not ok or bgr is None:
                if rgb_list:
                    rgb = rgb_list[-1].copy()
                else:
                    cap.release()
                    return root_pos_all, q_deltas_all, {"refined": False}
            else:
                rgb = cv2.cvtColor(bgr, cv2.COLOR_BGR2RGB)
            H, W = rgb.shape[:2]
            rgb_list.append(rgb)

            Kr = np.asarray(K_raw_arr[fi], dtype=np.float64).copy()
            if Kr.ndim == 3:
                Kr = Kr[0]
            sx = W / max(Kr[0, 2] * 2.0, 1.0)
            sy = H / max(Kr[1, 2] * 2.0, 1.0)
            Kr[0, 0] *= sx; Kr[0, 2] *= sx
            Kr[1, 1] *= sy; Kr[1, 2] *= sy
            K_orig_list.append(Kr)
        cap.release()
        K_sel = np.stack(K_orig_list, axis=0)

        # Compute initial camera-space 22 joints at sampled frames
        rp_sel = root_pos_all[sel_idx].copy()
        qd_sel = q_deltas_all[sel_idx].copy()
        jcam_sel = np.zeros((M, A, 22, 3), dtype=np.float64)
        for mi in range(M):
            for a in range(A):
                rots = Rotation.from_quat(qd_sel[mi, a, :22]).as_matrix()
                jw = np.zeros((22, 3), dtype=np.float64)
                jw[0] = rp_sel[mi, a]
                for b in range(1, 22):
                    par = PARENTS_22[b]
                    jw[b] = jw[par] + rots[par] @ (rest_bones_22[a, b] - rest_bones_22[a, par])
                jcam_sel[mi, a] = jw @ C_CAM_TO_WORLD

        kpts_2d, kpts_conf, z_targets, z_valid = self.extract_2d_and_depth(
            rgb_list, jcam_sel, K_sel, batch_size=batch_size
        )

        # Temporal outlier rejection on 2D keypoints & depth targets before 3D fitting
        # (5-frame median kills 1-2 frame ViTPose limb jumps/swaps using neighboring frames!)
        if M >= 7:
            from scipy.ndimage import median_filter

            kpts_2d = median_filter(kpts_2d, size=(5, 1, 1, 1), mode="nearest")
            z_targets = median_filter(z_targets, size=(5, 1, 1), mode="nearest")
            # Also zero-out isolated 1-frame spikes where confidence popped up briefly
            kpts_conf = median_filter(kpts_conf, size=(3, 1, 1), mode="nearest")
        elif M >= 5:
            from scipy.ndimage import median_filter

            kpts_2d = median_filter(kpts_2d, size=(3, 1, 1, 1), mode="nearest")
            z_targets = median_filter(z_targets, size=(3, 1, 1), mode="nearest")

        # Optimize in overlapping temporal windows (30-frame overlap with smooth quaternion blend)
        rp_opt_sel = np.zeros_like(rp_sel)
        qd_opt_sel = np.zeros_like(qd_sel)
        weight_acc = np.zeros(M, dtype=np.float64)
        init_errs: List[float] = []
        final_errs: List[float] = []

        w_len = max(24, int(window_size))
        overlap = min(30, w_len // 4)
        w_step = max(12, w_len - overlap)
        starts = list(range(0, max(1, M - overlap), w_step))
        if not starts:
            starts = [0]

        for wi, w0 in enumerate(starts):
            w1 = min(M, w0 + w_len)
            rp_init_w = rp_sel[w0:w1].copy()
            qd_init_w = qd_sel[w0:w1].copy()
            # Warm-start overlap region from previous window's refined trajectory!
            if wi > 0:
                ov = min(overlap, w1 - w0)
                mask_prev = weight_acc[w0 : w0 + ov] > 0
                if np.any(mask_prev):
                    rp_init_w[:ov][mask_prev] = rp_opt_sel[w0 : w0 + ov][mask_prev] / weight_acc[w0 : w0 + ov][mask_prev, None, None]
                    q_prev = qd_opt_sel[w0 : w0 + ov][mask_prev]
                    q_norm = np.linalg.norm(q_prev, axis=-1, keepdims=True)
                    qd_init_w[:ov][mask_prev] = q_prev / np.maximum(q_norm, 1e-8)

            rp_w, qd_w, met = self.optimize_poses_gpu(
                rp_init_w,
                qd_init_w,
                rest_bones_22,
                K_sel[w0:w1],
                kpts_2d[w0:w1],
                kpts_conf[w0:w1],
                z_targets[w0:w1],
                z_valid[w0:w1],
                (H, W),
                iters=iters,
                lr=0.06,
            )
            win_w = np.ones(w1 - w0, dtype=np.float64)
            if wi > 0:
                ov = min(overlap, w1 - w0)
                win_w[:ov] = np.linspace(0.05, 1.0, ov)
            if w1 < M:
                ov = min(overlap, w1 - w0)
                win_w[-ov:] = np.linspace(1.0, 0.05, ov)

            for loc in range(w1 - w0):
                g_idx = w0 + loc
                ww = win_w[loc]
                rp_opt_sel[g_idx] += ww * rp_w[loc]
                if weight_acc[g_idx] == 0.0:
                    qd_opt_sel[g_idx] = ww * qd_w[loc]
                else:
                    # Sign-aligned quaternion weighted sum (smooth NLERP, zero seam jumps!)
                    q_cur = qd_w[loc].copy()
                    dots = np.sum(qd_opt_sel[g_idx] * q_cur, axis=-1, keepdims=True)
                    q_cur = np.where(dots < 0.0, -q_cur, q_cur)
                    qd_opt_sel[g_idx] += ww * q_cur
                weight_acc[g_idx] += ww

            init_errs.append(met["init_2d_err_px"])
            final_errs.append(met["final_2d_err_px"])

        rp_opt_sel /= np.maximum(weight_acc[:, None, None], 1e-6)
        qd_norm = np.linalg.norm(qd_opt_sel, axis=-1, keepdims=True)
        qd_opt_sel = qd_opt_sel / np.maximum(qd_norm, 1e-8)

        # Interpolate back to full 30Hz timeline
        rp_full = np.zeros_like(root_pos_all, dtype=np.float64)
        qd_full = np.zeros_like(q_deltas_all, dtype=np.float64)
        valid_mask = np.zeros(T, dtype=bool)
        valid_mask[sel_idx] = True

        for a in range(A):
            raw_rp = np.zeros((T, 3), dtype=np.float64)
            raw_qd = np.zeros((T, 52, 4), dtype=np.float64)
            raw_qd[:, :, 3] = 1.0
            raw_rp[sel_idx] = rp_opt_sel[:, a]
            raw_qd[sel_idx] = qd_opt_sel[:, a]
            rp_a, _rr_a, _s0_a, qd_a = interpolate_and_smooth_track(
                valid_mask, raw_rp, raw_qd, smooth_sigma_frames=1.8
            )
            rp_full[:, a] = rp_a
            qd_full[:, a] = qd_a

        return rp_full, qd_full, {
            "refined": True,
            "sampled_frames": M,
            "init_2d_err_px": round(float(np.mean(init_errs)), 2) if init_errs else 0.0,
            "final_2d_err_px": round(float(np.mean(final_errs)), 2) if final_errs else 0.0,
        }
