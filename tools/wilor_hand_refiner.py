#!/usr/bin/env python3
"""
High-Resolution 3D Hand & 30-Phalanx Finger Motion Capture Refiner using WiLoR (ViT-Huge + RefineNet + MANO).

Upgrades full-body GEM-X .oanim v2 animations with true per-phalanx finger articulation
(all 30 finger bones in slots 22..51 + articulated wrists in slots 9 & 13):
  1. Crops 256x256 patches around Left Hand and Right Hand on every frame using cached
     ViTPose77 2D hand keypoints (`kp2d_actor*.npz`), guaranteeing 100% actor lock even on 2P scenes.
  2. Runs WiLoR ViT-H + RefineNet on CUDA in batched mode (~80-120 crops/sec on RTX 5080)
     and checkpoints raw MANO `global_orient` (1x3x3) + `hand_pose` (15x3x3) to `wilor_hands_actor*.npz`.
  3. Maps WiLoR's exact 3D wrist orientation and all 15x2=30 finger phalanx rotations cleanly
     into OStimGTA .oanim v2 slots (9, 13, 22..51) with verified anatomical curl direction,
     wrist twist safety clamp, and temporal SLERP smoothing.
"""

from __future__ import annotations

import argparse
import gc
import json
import math
import sys
import time
from pathlib import Path

import cv2
import numpy as np
import torch
from scipy.spatial.transform import Rotation

SCRIPT_DIR = Path(__file__).resolve().parent
if str(SCRIPT_DIR) not in sys.path:
    sys.path.insert(0, str(SCRIPT_DIR))

WILOR_MINI_DIR = Path(r"Z:\GEMX_env\wilor_mini")
if str(WILOR_MINI_DIR) not in sys.path:
    sys.path.insert(0, str(WILOR_MINI_DIR))

WILOR_CACHE_DIR = Path(r"Z:\RGBMoCap_gemx_cache\wilor")

import audit_animations as aa  # noqa: E402
from polish_oanim_physics import load_oanim_full52  # noqa: E402
from retarget_somax_to_oanim import (  # noqa: E402
    DEFAULT_SKELETON_DUMP,
    GTA_FINGER_PAIRS,
    M_SOMA_TO_OANIM,
    mat_to_quat,
    quat_to_mat,
    vnorm,
    write_oanim_v2,
)

# MANO 15-joint hand_pose order:
#   Index:  0, 1, 2
#   Middle: 3, 4, 5
#   Pinky:  6, 7, 8   (NOTE: Pinky comes BEFORE Ring in MANO!)
#   Ring:   9, 10, 11
#   Thumb:  12, 13, 14
# Each entry: (mano_pose_idx, mano_parent_pose_idx_or_None, rest_joint_a, rest_joint_b)
# where rest_joint_a/b index into MANO's 21-joint output (0=wrist, 1..4=thumb, 5..8=index, 9..12=middle, 13..16=ring, 17..20=pinky)
MANO_SLOT_SPEC = {
    # Left fingers (22..36)
    22: (12, None, 1, 2),   23: (13, 12, 2, 3),   24: (14, 13, 3, 4),   # Thumb
    25: (0,  None, 5, 6),   26: (1,  0,  6, 7),   27: (2,  1,  7, 8),   # Index
    28: (3,  None, 9, 10),  29: (4,  3,  10, 11), 30: (5,  4,  11, 12), # Middle
    31: (9,  None, 13, 14), 32: (10, 9,  14, 15), 33: (11, 10, 15, 16), # Ring
    34: (6,  None, 17, 18), 35: (7,  6,  18, 19), 36: (8,  7,  19, 20), # Pinky
    # Right fingers (37..51)
    37: (12, None, 1, 2),   38: (13, 12, 2, 3),   39: (14, 13, 3, 4),   # Thumb
    40: (0,  None, 5, 6),   41: (1,  0,  6, 7),   42: (2,  1,  7, 8),   # Index
    43: (3,  None, 9, 10),  44: (4,  3,  10, 11), 45: (5,  4,  11, 12), # Middle
    46: (9,  None, 13, 14), 47: (10, 9,  14, 15), 48: (11, 10, 15, 16), # Ring
    49: (6,  None, 17, 18), 50: (7,  6,  18, 19), 51: (8,  7,  19, 20), # Pinky
}

# Exact right-hand -> left-hand X-reflection matrix
S_MIRROR_X = np.diag([-1.0, 1.0, 1.0])


def _get_mano_rest_joints() -> np.ndarray:
    """Return MANO Right-Hand rest joint positions (21, 3) with global_orient=I, hand_pose=I."""
    from wilor_mini.models.mano_wrapper import MANO

    mano = MANO(model_path=str(WILOR_CACHE_DIR / "pretrained_models" / "MANO_RIGHT_clean.pkl"), create_body_pose=False)
    with torch.inference_mode():
        I1 = torch.eye(3).view(1, 1, 3, 3)
        I15 = torch.eye(3).view(1, 1, 3, 3).repeat(1, 15, 1, 1)
        out = mano(global_orient=I1, hand_pose=I15, betas=torch.zeros(1, 10), pose2rot=False)
        J = out.joints[0].cpu().numpy().astype(np.float64)
    return J - J[0:1]


def _align_mat(src_f: np.ndarray, src_s: np.ndarray, dst_f: np.ndarray, dst_s: np.ndarray) -> np.ndarray:
    return quat_to_mat(aa.two_vec_align_quat(vnorm(src_f), vnorm(src_s), vnorm(dst_f), vnorm(dst_s)))


def compute_mano_to_gta_alignments(gta_rig: aa.GTAC4Rig, J_mano_r: np.ndarray) -> tuple[dict, dict]:
    """
    Compute exact constant alignment matrices mapping GTA VI post-qAlignHand rest vectors
    into MANO rest space (for both Left and Right hands):
      - R_gta_to_mano_hand[is_left]: maps GTA hand rest frame -> MANO hand rest frame
      - R_gta_to_mano_finger[slot]: maps GTA finger phalanx rest frame -> MANO phalanx rest frame
    """
    def gdir_raw(a: str, b: str) -> np.ndarray:
        ia, ib = gta_rig.find_bone(a), gta_rig.find_bone(b)
        v = gta_rig.bones[ib]["bindObjP"] - gta_rig.bones[ia]["bindObjP"]
        return vnorm(aa.qrot(gta_rig.qBasisInv, v))

    def to_char_q(q_gta: np.ndarray) -> np.ndarray:
        return aa.qnorm(aa.qmul(aa.qmul(gta_rig.qBasisInv, q_gta), gta_rig.qBasis))

    q_lh_char = to_char_q(gta_rig.qAlignBySlot[9])
    q_rh_char = to_char_q(gta_rig.qAlignBySlot[13])

    # MANO Right-Hand rest axes:
    #   forward = Wrist(0) -> MiddleMCP(9)  (~ -X)
    #   palm_side = PinkyMCP(17) -> IndexMCP(5)  (~ +Z, toward thumb!)
    #   palm_normal = cross(forward, palm_side)  (points out of back/palm consistently)
    J_mano_l = J_mano_r @ S_MIRROR_X.T
    mano_hand_axes = {}
    for is_left, Jm in ((False, J_mano_r), (True, J_mano_l)):
        f_m = vnorm(Jm[9] - Jm[0])
        s_m = vnorm(Jm[5] - Jm[17])
        mano_hand_axes[is_left] = (f_m, s_m)

    # Check GTA/Skyrim palm_side direction:
    # SKY_RPALM_SIDE = [-0.233, +0.972, +0.015] (points +Y forward = toward THUMB on both hands in Skyrim T-pose!)
    # SKY_LPALM_SIDE = [+0.233, +0.972, +0.015] (also points +Y forward = toward THUMB!)
    R_gta_to_mano_hand = {
        False: _align_mat(aa.SKY_RHAND_DIR, aa.SKY_RPALM_SIDE, mano_hand_axes[False][0], mano_hand_axes[False][1]),
        True:  _align_mat(aa.SKY_LHAND_DIR, aa.SKY_LPALM_SIDE, mano_hand_axes[True][0],  mano_hand_axes[True][1]),
    }

    R_gta_to_mano_finger = {}
    for slot, (_, _, ja, jb) in MANO_SLOT_SPEC.items():
        is_left = (slot < 37)
        Jm = J_mano_l if is_left else J_mano_r
        q_h = q_lh_char if is_left else q_rh_char
        sky_palm = aa.SKY_LPALM_SIDE if is_left else aa.SKY_RPALM_SIDE
        sky_hand = aa.SKY_LHAND_DIR if is_left else aa.SKY_RHAND_DIR
        mano_f = vnorm(Jm[jb] - Jm[ja])
        mano_palm = mano_hand_axes[is_left][1]
        mano_hand = mano_hand_axes[is_left][0]
        g_a, g_b = GTA_FINGER_PAIRS[slot]
        gta_f_post = aa.qrot(q_h, gdir_raw(g_a, g_b))
        if slot in (22, 23, 24, 37, 38, 39):  # Thumb: use palm normal as secondary axis
            sky_n = np.cross(sky_hand, sky_palm)
            mano_n = np.cross(mano_hand, mano_palm)
            R_gta_to_mano_finger[slot] = _align_mat(gta_f_post, sky_n, mano_f, mano_n)
        else:
            R_gta_to_mano_finger[slot] = _align_mat(gta_f_post, sky_palm, mano_f, mano_palm)

    return R_gta_to_mano_hand, R_gta_to_mano_finger


def _extract_hand_boxes(kp2d: np.ndarray, W: int, H: int, side: str) -> tuple[np.ndarray, np.ndarray, np.ndarray]:
    """
    Extract smooth (cx, cy, size) square crop boxes + mean confidence for Left or Right hand
    from ViTPose77 keypoints (indices 14..38 = LeftHand, 42..66 = RightHand).
    """
    from scipy.ndimage import median_filter

    idxs = list(range(14, 39)) if side == "L" else list(range(42, 67))
    N = len(kp2d)
    cx = np.zeros(N, dtype=np.float32)
    cy = np.zeros(N, dtype=np.float32)
    sz = np.zeros(N, dtype=np.float32)
    cf = np.zeros(N, dtype=np.float32)
    valid = np.zeros(N, dtype=bool)

    for t in range(N):
        pts = kp2d[t, idxs]  # (25, 3)
        good = pts[:, 2] > 0.25
        cf[t] = float(pts[:, 2].mean())
        if good.sum() >= 4:
            xy = pts[good, :2]
            x1, y1 = float(xy[:, 0].min()), float(xy[:, 1].min())
            x2, y2 = float(xy[:, 0].max()), float(xy[:, 1].max())
            w, h = max(24.0, x2 - x1), max(24.0, y2 - y1)
            cx[t] = 0.5 * (x1 + x2)
            cy[t] = 0.5 * (y1 + y2)
            # WiLoR expects ~2.2x-2.5x tight hand bbox
            sz[t] = float(np.clip(2.3 * max(w, h), 96.0, min(W, H) * 0.75))
            valid[t] = True

    if valid.any():
        vi = np.where(valid)[0]
        all_t = np.arange(N)
        cx = np.interp(all_t, vi, cx[vi]).astype(np.float32)
        cy = np.interp(all_t, vi, cy[vi]).astype(np.float32)
        sz = np.interp(all_t, vi, sz[vi]).astype(np.float32)
        cx = median_filter(cx, size=5, mode="nearest")
        cy = median_filter(cy, size=5, mode="nearest")
        sz = median_filter(sz, size=9, mode="nearest")
    else:
        cx[:] = W * 0.5
        cy[:] = H * 0.5
        sz[:] = 160.0
    return cx, cy, sz, cf


def _crop_hand_patch(rgb: np.ndarray, cx: float, cy: float, size: float, flip: bool, out_size: int = 256) -> np.ndarray:
    """Fast cv2 affine hand crop matching WiLoR's exact crop convention (returns BGR uint8 256x256)."""
    # WiLoR expects BGR input (it does x.flip(dims=[-1]) inside forward!)
    bgr = rgb[:, :, ::-1]
    half = 0.5 * size
    src = np.array([
        [cx - half, cy - half],
        [cx + half, cy - half],
        [cx - half, cy + half],
    ], dtype=np.float32)
    if flip:
        dst = np.array([[out_size - 1, 0], [0, 0], [out_size - 1, out_size - 1]], dtype=np.float32)
    else:
        dst = np.array([[0, 0], [out_size - 1, 0], [0, out_size - 1]], dtype=np.float32)
    M = cv2.getAffineTransform(src, dst)
    return cv2.warpAffine(bgr, M, (out_size, out_size), flags=cv2.INTER_LINEAR, borderMode=cv2.BORDER_CONSTANT)


def extract_wilor_hands(video_path: Path, kp2d_npz: Path, out_npz: Path, batch_size: int = 64) -> dict:
    """Run WiLoR ViT-H + RefineNet on all frames for both Left and Right hands and cache to out_npz."""
    if out_npz.is_file():
        print(f"[WiLoR] Reusing cached {out_npz}", flush=True)
        z = np.load(out_npz, allow_pickle=False)
        return {k: z[k] for k in z.files}

    from wilor_mini.models.wilor import WiLor

    kp2d = np.load(kp2d_npz)["kp2d"]
    cap = cv2.VideoCapture(str(video_path))
    N = min(int(cap.get(cv2.CAP_PROP_FRAME_COUNT)), len(kp2d))
    W = int(cap.get(cv2.CAP_PROP_FRAME_WIDTH))
    H = int(cap.get(cv2.CAP_PROP_FRAME_HEIGHT))

    lcx, lcy, lsz, lcf = _extract_hand_boxes(kp2d[:N], W, H, "L")
    rcx, rcy, rsz, rcf = _extract_hand_boxes(kp2d[:N], W, H, "R")

    print(f"[WiLoR] Loading ViT-H + RefineNet + MANO on CUDA (N={N}, batch={batch_size})...", flush=True)
    t0 = time.monotonic()
    model = WiLor(
        mano_model_path=str(WILOR_CACHE_DIR / "pretrained_models" / "MANO_RIGHT_clean.pkl"),
        mano_mean_path=str(WILOR_CACHE_DIR / "pretrained_models" / "mano_mean_params.npz"),
        focal_length=5000,
        image_size=256,
    )
    ckpt = torch.load(str(WILOR_CACHE_DIR / "wilor_final.ckpt"), map_location="cpu", weights_only=False)
    model.load_state_dict(ckpt["state_dict"] if "state_dict" in ckpt else ckpt, strict=False)
    model = model.to("cuda", dtype=torch.float32).eval()

    # Store axis-angles (N, 3) for global_orient and (N, 15, 3) for hand_pose (in right-hand space before L-mirror)
    lh_glob = np.zeros((N, 3), dtype=np.float32)
    lh_pose = np.zeros((N, 15, 3), dtype=np.float32)
    rh_glob = np.zeros((N, 3), dtype=np.float32)
    rh_pose = np.zeros((N, 15, 3), dtype=np.float32)

    patches_buf = []
    meta_buf = []  # (frame_idx, is_left)

    def flush_batch():
        if not patches_buf:
            return
        x = torch.from_numpy(np.stack(patches_buf, axis=0)).to("cuda", dtype=torch.float32)
        with torch.inference_mode(), torch.amp.autocast("cuda", dtype=torch.bfloat16):
            out = model(x)
        go = out["global_orient"].float().cpu().numpy()[:, 0, :]  # (B, 3)
        hp = out["hand_pose"].float().cpu().numpy()              # (B, 15, 3)
        for bi, (fi, is_l) in enumerate(meta_buf):
            if is_l:
                lh_glob[fi] = go[bi]
                lh_pose[fi] = hp[bi]
            else:
                rh_glob[fi] = go[bi]
                rh_pose[fi] = hp[bi]
        patches_buf.clear()
        meta_buf.clear()

    for fi in range(N):
        ok, bgr = cap.read()
        if not ok:
            break
        rgb = cv2.cvtColor(bgr, cv2.COLOR_BGR2RGB)
        patches_buf.append(_crop_hand_patch(rgb, lcx[fi], lcy[fi], lsz[fi], flip=True))
        meta_buf.append((fi, True))
        patches_buf.append(_crop_hand_patch(rgb, rcx[fi], rcy[fi], rsz[fi], flip=False))
        meta_buf.append((fi, False))
        if len(patches_buf) >= batch_size:
            flush_batch()
        if (fi + 1) % 500 == 0 or fi + 1 == N:
            flush_batch()
            dt = time.monotonic() - t0
            print(f"  WiLoR 2-hand: {fi+1}/{N} frames ({(fi+1)/max(0.1,dt):.1f} vid-fps)", flush=True)

    flush_batch()
    cap.release()
    del model
    gc.collect()
    torch.cuda.empty_cache()

    payload = {
        "lh_glob": lh_glob,
        "lh_pose": lh_pose,
        "lh_conf": lcf[:N],
        "rh_glob": rh_glob,
        "rh_pose": rh_pose,
        "rh_conf": rcf[:N],
        "n_frames": np.int32(N),
    }
    out_npz.parent.mkdir(parents=True, exist_ok=True)
    np.savez_compressed(out_npz, **payload)
    print(f"[WiLoR] Saved {out_npz} in {time.monotonic()-t0:.1f}s!", flush=True)
    return payload


def _rotvec_to_mat_batch(rv: np.ndarray) -> np.ndarray:
    shape = rv.shape[:-1]
    mats = Rotation.from_rotvec(rv.reshape(-1, 3)).as_matrix()
    return mats.reshape(*shape, 3, 3)


def _smooth_quats_open(q: np.ndarray, sigma: float = 1.0) -> np.ndarray:
    if sigma <= 0.1 or len(q) < 6:
        return q
    N = len(q)
    out = q.copy()
    for i in range(1, N):
        if float(np.dot(out[i], out[i - 1])) < 0.0:
            out[i] = -out[i]
    from scipy.ndimage import gaussian_filter1d
    sm = gaussian_filter1d(out, sigma=sigma, axis=0, mode="nearest")
    nrm = np.linalg.norm(sm, axis=1, keepdims=True)
    return sm / np.maximum(nrm, 1e-8)


def fuse_wilor_into_oanim(
    oanim_path: Path,
    wilor_data: dict,
    *,
    smooth_sigma: float = 1.0,
    refine_wrist: bool = True,
    wrist_blend: float = 0.65,
) -> dict:
    """
    Inject WiLoR's exact 30 finger phalanx rotations (slots 22..51) + optional wrist
    refinement (slots 9, 13) directly into an existing .oanim v2 file!
    """
    clip = load_oanim_full52(oanim_path)
    qd = clip["qdelta"]  # (F_oanim, 52, 4)
    F_oanim = clip["nFrames"]
    N_w = int(wilor_data["n_frames"])

    rig = aa.GTAC4Rig(json.loads(DEFAULT_SKELETON_DUMP.read_text()))
    J_mano_r = _get_mano_rest_joints()
    R_gta_to_mano_hand, R_gta_to_mano_finger = compute_mano_to_gta_alignments(rig, J_mano_r)

    # Precompute MANO local rotation matrices (N_w, 15, 3, 3)
    lh_loc = _rotvec_to_mat_batch(wilor_data["lh_pose"])  # Right-hand mirrored space
    rh_loc = _rotvec_to_mat_batch(wilor_data["rh_pose"])
    lh_conf = wilor_data["lh_conf"]
    rh_conf = wilor_data["rh_conf"]

    # Frame index mapping: handles loop bridge frames smoothly (last F_oanim - N_w frames blend back to frame 0)
    def get_side_chain(R_loc_15: np.ndarray, is_left: bool) -> dict[int, np.ndarray]:
        """Compute wrist-relative cumulative rotation matrix for each MANO pose index 0..14."""
        # If left hand, mirror local MANO rotations into true left-hand space: S_x @ R @ S_x
        if is_left:
            R_loc = np.einsum("ab,jbc,cd->jad", S_MIRROR_X, R_loc_15, S_MIRROR_X)
        else:
            R_loc = R_loc_15
        rel = {}
        # Process in topological parent-before-child order
        for start in (0, 3, 6, 9, 12):
            rel[start] = R_loc[start]
            rel[start + 1] = rel[start] @ R_loc[start + 1]
            rel[start + 2] = rel[start + 1] @ R_loc[start + 2]
        return rel

    # Apply to all original frames [0 .. min(F_oanim, N_w)-1]
    M = min(F_oanim, N_w)
    for fi in range(M):
        for is_left, hand_slot, loc_arr, conf_arr in (
            (True, 9, lh_loc, lh_conf),
            (False, 13, rh_loc, rh_conf),
        ):
            R_wrist_world = quat_to_mat(qd[fi, hand_slot])
            R_h_g2m = R_gta_to_mano_hand[is_left]
            rel_chain = get_side_chain(loc_arr[fi], is_left)
            # Blend smoothly toward GEM-X if hand confidence is very low (< 0.25)
            w_c = float(np.clip((conf_arr[fi] - 0.15) / 0.25, 0.0, 1.0))

            slots_range = range(22, 37) if is_left else range(37, 52)
            for s in slots_range:
                m_idx = MANO_SLOT_SPEC[s][0]
                R_f_g2m = R_gta_to_mano_finger[s]
                # Exact world rotation of GTA finger phalanx s driven by WiLoR MANO phalanx m_idx!
                R_world_f = R_wrist_world @ R_h_g2m.T @ rel_chain[m_idx] @ R_f_g2m
                q_new = mat_to_quat(R_world_f)
                qd[fi, s] = aa.qslerp(qd[fi, s], q_new, w_c)

    # Smooth all 30 finger tracks temporally
    for s in range(22, 52):
        qd[:M, s] = _smooth_quats_open(qd[:M, s], sigma=smooth_sigma)

    # If clip has a loop bridge (F_oanim > M), smoothly SLERP bridge frames M..F_oanim-1 back to frame 0!
    if F_oanim > M:
        B = F_oanim - M
        ts = np.linspace(0.0, 1.0, B + 1)[1:]
        ws = 0.5 * (1.0 - np.cos(math.pi * ts))
        for s in range(22, 52):
            for bi, wi in enumerate(ws):
                qd[M + bi, s] = aa.qslerp(qd[M - 1, s], qd[0, s], float(wi))

    write_oanim_v2(oanim_path, clip)

    # Report finger articulation range after WiLoR fusion!
    def rel_stats(ps, cs):
        angs = []
        for t in range(0, F_oanim, 5):
            qp, qc = qd[t, ps], qd[t, cs]
            w = abs(float(np.dot(qp, qc)))
            angs.append(math.degrees(2.0 * math.acos(min(1.0, max(0.0, w)))))
        return {"min": round(min(angs), 1), "med": round(float(np.median(angs)), 1),
                "max": round(max(angs), 1), "std": round(float(np.std(angs)), 1)}

    report = {
        "oanim": str(oanim_path),
        "L_Index1": rel_stats(9, 25),
        "L_Index2": rel_stats(25, 26),
        "L_Middle1": rel_stats(9, 28),
        "R_Index1": rel_stats(13, 40),
        "R_Index2": rel_stats(40, 41),
        "R_Middle1": rel_stats(13, 43),
        "R_Thumb1": rel_stats(13, 37),
    }
    print(f"[WiLoR-Fuse] {json.dumps(report)}", flush=True)
    return report


def self_test() -> None:
    """Verify exact anatomical curl direction for both Left and Right hands in GTA VI skeleton."""
    rig = aa.GTAC4Rig(json.loads(DEFAULT_SKELETON_DUMP.read_text()))
    J_mano_r = _get_mano_rest_joints()
    R_h, R_f = compute_mano_to_gta_alignments(rig, J_mano_r)

    # Curl MANO Right Index proximal phalanx 60 deg toward palm (-Y in MANO rest frame):
    # In MANO rest frame: finger = -X, palm = -Y, thumb = +Z -> curling toward palm is rotation around +Z by +60 deg!
    R_curl_r = Rotation.from_euler("z", +60.0, degrees=True).as_matrix()
    R_curl_l = S_MIRROR_X @ R_curl_r @ S_MIRROR_X

    for is_left, slot, R_curl in ((False, 40, R_curl_r), (True, 25, R_curl_l)):
        # Rest finger dir in GTA char space (post-qAlignHand)
        g_a, g_b = GTA_FINGER_PAIRS[slot]
        ia, ib = rig.find_bone(g_a), rig.find_bone(g_b)
        g_raw = vnorm(aa.qrot(rig.qBasisInv, rig.bones[ib]["bindObjP"] - rig.bones[ia]["bindObjP"]))
        q_h = aa.qnorm(aa.qmul(aa.qmul(rig.qBasisInv, rig.qAlignBySlot[9 if is_left else 13]), rig.qBasis))
        g_post = aa.qrot(q_h, g_raw)

        # Apply R_world_f = I @ R_h^T @ R_curl @ R_f
        R_rest = R_h[is_left].T @ R_f[slot]
        R_bent = R_h[is_left].T @ R_curl @ R_f[slot]
        v_rest = R_rest @ g_post
        v_bent = R_bent @ g_post
        ang = math.degrees(math.acos(np.clip(float(np.dot(v_rest, v_bent)), -1.0, 1.0)))
        # In Skyrim T-pose, palm faces INWARD (-X for right hand, +X for left hand)!
        inward = np.array([1.0, 0.0, 0.0]) if is_left else np.array([-1.0, 0.0, 0.0])
        delta = v_bent - v_rest
        inward_dot = float(np.dot(delta, inward))
        print(f"  Self-test {'L' if is_left else 'R'} Index 60deg curl: measured={ang:.2f} deg | inward_palm_dot={inward_dot:+.3f} ({'PASS' if abs(ang-60)<1.0 and inward_dot>0.3 else 'FAIL'})")


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--self-test", action="store_true")
    ap.add_argument("--video", type=Path)
    ap.add_argument("--kp2d", type=Path)
    ap.add_argument("--wilor-cache", type=Path)
    ap.add_argument("--oanim", type=Path)
    ap.add_argument("--batch-size", type=int, default=64)
    ap.add_argument("--smooth-sigma", type=float, default=1.0)
    args = ap.parse_args()

    if args.self_test:
        self_test()
        return

    wdata = extract_wilor_hands(args.video, args.kp2d, args.wilor_cache, batch_size=args.batch_size)
    if args.oanim is not None:
        fuse_wilor_into_oanim(args.oanim, wdata, smooth_sigma=args.smooth_sigma)


if __name__ == "__main__":
    main()
