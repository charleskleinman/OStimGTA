#!/usr/bin/env python3
r"""
Full-length, checkpointed, multi-actor NVIDIA GEM-X + SOMA-X 3D MoCap pipeline
running natively on Windows CUDA (Z:\GEMX_env).

Stages (each checkpointed to out_dir so interrupted runs resume cleanly):
  1. Multi-worker YOLOX-HumanArt person detection across the entire video + actor count audit
  2. ViTPose Native77 (77-joint body + fingers) 2D keypoint extraction on GPU
  3. Frozen DINOv3 Body Pose feature token extraction on GPU
  4. GEM-X Temporal Motion Predictor (global + camera-space SOMA-X params + 6-ch contacts)
  5. SOMA-X MotionGeometry world 77-joint transforms + exact R_delta invariant verification
"""

from __future__ import annotations

import argparse
import concurrent.futures
import gc
import json
import math
import os
import shutil
import sys
import time
from pathlib import Path
from tempfile import TemporaryDirectory

import cv2
import numpy as np
import torch

ENGINE_DIR = Path(r"Z:\GEMX_env\engine")
if str(ENGINE_DIR) not in sys.path:
    sys.path.insert(0, str(ENGINE_DIR))

MODEL_DIR = Path(r"Z:\RGBMoCap_gemx_cache")
CONFIG_YAML = ENGINE_DIR / "docs/configs/body_video_native77.yaml"


def free_gpu() -> None:
    gc.collect()
    if torch.cuda.is_available():
        torch.cuda.empty_cache()


# ---------------------------------------------------------------------------
# Stage 1: Fast GPU or Thread-Pinned CPU YOLOX-HumanArt + Swap-Proof Multi-Actor Tracker
# ---------------------------------------------------------------------------
def _box_hsv_hist(bgr: np.ndarray, box: np.ndarray) -> np.ndarray:
    H, W = bgr.shape[:2]
    x1, y1, x2, y2 = [int(round(v)) for v in box[:4]]
    x1, y1 = max(0, min(W - 2, x1)), max(0, min(H - 2, y1))
    x2, y2 = max(x1 + 2, min(W, x2)), max(y1 + 2, min(H, y2))
    # Use inner 70% crop to emphasize person appearance over background border
    dx, dy = int(0.15 * (x2 - x1)), int(0.15 * (y2 - y1))
    crop = bgr[y1 + dy : max(y1 + dy + 2, y2 - dy), x1 + dx : max(x1 + dx + 2, x2 - dx)]
    hsv = cv2.cvtColor(crop, cv2.COLOR_BGR2HSV)
    hist = cv2.calcHist([hsv], [0, 1], None, [16, 16], [0, 180, 0, 256]).flatten()
    n = float(np.linalg.norm(hist))
    return (hist / n).astype(np.float32) if n > 1e-6 else np.zeros(256, dtype=np.float32)


def _yolox_worker(args):
    video_path, onnx_path, frame_indices, score_thr, nms_thr, cpu_threads = args
    sys.path.insert(0, str(ENGINE_DIR))
    import onnxruntime as ort
    from gem.common.detectors import YOLOXONNX

    det = YOLOXONNX(str(onnx_path), score_thr=score_thr, nms_thr=nms_thr, device="cpu")
    # Re-create session with pinned thread count so parallel workers never thrash CPU cache
    opts = ort.SessionOptions()
    opts.graph_optimization_level = ort.GraphOptimizationLevel.ORT_ENABLE_ALL
    opts.intra_op_num_threads = cpu_threads
    opts.inter_op_num_threads = 1
    det.sess = ort.InferenceSession(str(onnx_path), sess_options=opts, providers=["CPUExecutionProvider"])

    cap = cv2.VideoCapture(str(video_path))
    out = []
    cur = -1
    for fi in frame_indices:
        if fi != cur + 1:
            cap.set(cv2.CAP_PROP_POS_FRAMES, fi)
        ok, bgr = cap.read()
        cur = fi
        if not ok:
            out.append((fi, np.zeros((0, 4), dtype=np.float32), np.zeros((0,), dtype=np.float32), np.zeros((0, 256), dtype=np.float32)))
            continue
        boxes, scores = det.detect(bgr)
        boxes = np.asarray(boxes, dtype=np.float32).reshape(-1, 4)
        scores = np.asarray(scores, dtype=np.float32).reshape(-1)
        valid = (boxes[:, 2:] >= boxes[:, :2]).all(-1) if len(boxes) else np.zeros((0,), dtype=bool)
        boxes, scores = boxes[valid], scores[valid]
        hists = np.stack([_box_hsv_hist(bgr, b) for b in boxes], axis=0) if len(boxes) else np.zeros((0, 256), dtype=np.float32)
        out.append((fi, boxes, scores, hists))
    cap.release()
    return out


def _assign_persistent_tracks(
    sample_ids: list[int],
    results: dict,
    N: int,
    W: int,
    H: int,
    max_actors: int = 2,
) -> tuple[list[np.ndarray], list[np.ndarray], int]:
    """
    Swap-proof Hungarian (spatial + box-size + HSV appearance) association for 1 or 2 actors.
    Returns (list of full (N,4) xyxy arrays, list of full (N,) score arrays, multi_frames).
    """
    from scipy.optimize import linear_sum_assignment

    counts = [len(results[fi][0]) for fi in sample_ids]
    multi_frames = sum(1 for c in counts if c >= 2)
    want_two = (max_actors >= 2) and (multi_frames >= max(5, int(0.08 * len(sample_ids))))
    K = 2 if want_two else 1

    # Initialize K anchor slots from the clearest frame that has >= K high-confidence boxes
    diag = math.hypot(W, H)
    init_boxes, init_hists = None, None
    best_init_score = -1.0
    for fi in sample_ids[: min(len(sample_ids), 400)]:
        b, s, h = results[fi]
        if len(b) >= K:
            # Prefer well-separated, high-confidence detections
            top_idx = np.argsort(-s)[:K]
            sc = float(np.sum(s[top_idx]))
            if K == 2:
                c0 = 0.5 * (b[top_idx[0], :2] + b[top_idx[0], 2:])
                c1 = 0.5 * (b[top_idx[1], :2] + b[top_idx[1], 2:])
                sc += 0.4 * float(np.linalg.norm(c0 - c1)) / diag
            if sc > best_init_score:
                best_init_score = sc
                # Canonical ordering: Actor 0 = larger / leftmost-lower anchor, Actor 1 = second
                sel = sorted(top_idx.tolist(), key=lambda i: (b[i, 0] + b[i, 2]) * 0.5)
                init_boxes = [b[i].copy() for i in sel]
                init_hists = [h[i].copy() for i in sel]
    if init_boxes is None:
        # Fallback to single actor
        K = 1
        for fi in sample_ids:
            b, s, h = results[fi]
            if len(b) >= 1:
                i = int(np.argmax(s))
                init_boxes = [b[i].copy()]
                init_hists = [h[i].copy()]
                break
    assert init_boxes is not None, "No person detected anywhere in video!"

    # Run Hungarian tracking forward across all sampled frames
    last_box = [b.copy() for b in init_boxes]
    ema_hist = [h.copy() for h in init_hists]
    obs_ts = [[] for _ in range(K)]
    obs_bx = [[] for _ in range(K)]
    obs_sc = [[] for _ in range(K)]

    for fi in sample_ids:
        b, s, h = results[fi]
        if len(b) == 0:
            continue
        # Keep top 4 candidates per frame to avoid tiny noise detections
        keep = np.argsort(-s)[:4]
        b, s, h = b[keep], s[keep], h[keep]
        M = len(b)
        cost = np.zeros((K, M), dtype=np.float64)
        for k in range(K):
            lb = last_box[k]
            lc = 0.5 * (lb[:2] + lb[2:])
            lw, lh_ = max(1.0, lb[2] - lb[0]), max(1.0, lb[3] - lb[1])
            for m in range(M):
                cb = b[m]
                cc = 0.5 * (cb[:2] + cb[2:])
                cw, ch_ = max(1.0, cb[2] - cb[0]), max(1.0, cb[3] - cb[1])
                # IoU + center distance + size consistency + HSV appearance cosine distance
                ix1, iy1 = max(lb[0], cb[0]), max(lb[1], cb[1])
                ix2, iy2 = min(lb[2], cb[2]), min(lb[3], cb[3])
                inter = max(0.0, ix2 - ix1) * max(0.0, iy2 - iy1)
                union = lw * lh_ + cw * ch_ - inter + 1e-6
                iou = inter / union
                cdist = float(np.linalg.norm(cc - lc)) / diag
                size_pen = abs(math.log(max(0.2, (cw * ch_) / (lw * lh_))))
                app_dist = 1.0 - float(np.dot(ema_hist[k], h[m]))
                cost[k, m] = 1.6 * cdist + 0.8 * (1.0 - iou) + 0.45 * size_pen + 0.75 * app_dist - 0.15 * float(s[m])

        r_ind, c_ind = linear_sum_assignment(cost)
        for k, m in zip(r_ind, c_ind):
            # Gate wild jumps when only 1 box is detected (don't steal the other actor's box!)
            if cost[k, m] > 1.45 and len(obs_ts[k]) > 0:
                continue
            obs_ts[k].append(fi)
            obs_bx[k].append(b[m].copy())
            obs_sc[k].append(float(s[m]))
            last_box[k] = 0.75 * b[m] + 0.25 * last_box[k]
            nh = 0.92 * ema_hist[k] + 0.08 * h[m]
            nrm = float(np.linalg.norm(nh))
            if nrm > 1e-6:
                ema_hist[k] = (nh / nrm).astype(np.float32)

    all_t = np.arange(N, dtype=np.int32)
    actor_xyxys, actor_scores = [], []
    for k in range(K):
        if len(obs_ts[k]) < max(3, int(0.05 * len(sample_ids))):
            continue
        ts_arr = np.asarray(obs_ts[k], dtype=np.int32)
        bx_arr = np.stack(obs_bx[k], axis=0).astype(np.float32)
        sc_arr = np.asarray(obs_sc[k], dtype=np.float32)
        full_xyxy = np.stack([np.interp(all_t, ts_arr, bx_arr[:, c]) for c in range(4)], axis=1).astype(np.float32)
        full_xyxy[:, [0, 2]] = np.clip(full_xyxy[:, [0, 2]], 0, W - 1)
        full_xyxy[:, [1, 3]] = np.clip(full_xyxy[:, [1, 3]], 0, H - 1)
        full_sc = np.interp(all_t, ts_arr, sc_arr).astype(np.float32)
        actor_xyxys.append(full_xyxy)
        actor_scores.append(full_sc)
        print(f"  Actor {len(actor_xyxys)-1}: observed {len(obs_ts[k])}/{len(sample_ids)} sampled frames ({100*len(obs_ts[k])/len(sample_ids):.1f}%), mean_conf={sc_arr.mean():.2f}", flush=True)

    return actor_xyxys, actor_scores, multi_frames


def stage1_detect_tracks(video_path: Path, out_dir: Path, stride: int = 3, workers: int = 6, max_actors: int = 2) -> dict:
    tracks_npz = out_dir / "tracks.npz"
    if tracks_npz.is_file():
        print(f"[Stage 1] Reusing cached {tracks_npz}", flush=True)
        z = np.load(tracks_npz, allow_pickle=True)
        return {k: z[k] for k in z.files}

    import onnxruntime as ort
    from gem.common.detectors import YOLOXONNX
    from gem.common.detectors.tracks import smooth_boxes, square_crops

    cap = cv2.VideoCapture(str(video_path))
    N = int(cap.get(cv2.CAP_PROP_FRAME_COUNT))
    W = int(cap.get(cv2.CAP_PROP_FRAME_WIDTH))
    H = int(cap.get(cv2.CAP_PROP_FRAME_HEIGHT))
    fps = float(cap.get(cv2.CAP_PROP_FPS) or 30.0)
    cap.release()

    sample_ids = list(range(0, N, stride))
    if sample_ids[-1] != N - 1:
        sample_ids.append(N - 1)

    onnx_path = MODEL_DIR / "yolox_humanart.onnx"
    use_gpu = "CUDAExecutionProvider" in ort.get_available_providers()
    results = {}
    t0 = time.monotonic()

    if use_gpu:
        print(f"[Stage 1] Running YOLOX-HumanArt on CUDA for {len(sample_ids)}/{N} frames...", flush=True)
        det = YOLOXONNX(str(onnx_path), score_thr=0.20, nms_thr=0.65, device="cuda")
        cap = cv2.VideoCapture(str(video_path))
        cur = -1
        for idx_s, fi in enumerate(sample_ids):
            if fi != cur + 1:
                cap.set(cv2.CAP_PROP_POS_FRAMES, fi)
            ok, bgr = cap.read()
            cur = fi
            if not ok:
                results[fi] = (np.zeros((0, 4), np.float32), np.zeros((0,), np.float32), np.zeros((0, 256), np.float32))
                continue
            boxes, scores = det.detect(bgr)
            boxes = np.asarray(boxes, dtype=np.float32).reshape(-1, 4)
            scores = np.asarray(scores, dtype=np.float32).reshape(-1)
            valid = (boxes[:, 2:] >= boxes[:, :2]).all(-1) if len(boxes) else np.zeros((0,), dtype=bool)
            boxes, scores = boxes[valid], scores[valid]
            hists = np.stack([_box_hsv_hist(bgr, b) for b in boxes], axis=0) if len(boxes) else np.zeros((0, 256), np.float32)
            results[fi] = (boxes, scores, hists)
            if (idx_s + 1) % 500 == 0 or idx_s + 1 == len(sample_ids):
                print(f"  YOLOX CUDA: {idx_s+1}/{len(sample_ids)} ({(idx_s+1)/max(0.1,time.monotonic()-t0):.1f} fps)", flush=True)
        cap.release()
        del det
        free_gpu()
    else:
        cpu_threads = max(1, (os.cpu_count() or 8) // max(1, workers))
        chunks = [sample_ids[i::workers] for i in range(workers)]
        chunks = [sorted(c) for c in chunks if c]
        print(f"[Stage 1] Running YOLOX-HumanArt on {len(sample_ids)}/{N} frames ({len(chunks)} CPU workers x {cpu_threads} threads)...", flush=True)
        with concurrent.futures.ProcessPoolExecutor(max_workers=len(chunks)) as ex:
            futs = [ex.submit(_yolox_worker, (str(video_path), str(onnx_path), ch, 0.20, 0.65, cpu_threads)) for ch in chunks]
            done = 0
            for fut in concurrent.futures.as_completed(futs):
                for fi, b, s, h in fut.result():
                    results[fi] = (b, s, h)
                done += 1
                print(f"  worker {done}/{len(chunks)} finished ({time.monotonic()-t0:.1f}s)", flush=True)

    counts = [len(results[fi][0]) for fi in sample_ids]
    print(
        f"[Stage 1] Done in {time.monotonic()-t0:.1f}s | count dist: "
        f"0:{counts.count(0)}, 1:{counts.count(1)}, 2+:{sum(1 for c in counts if c>=2)} (max={max(counts)})",
        flush=True,
    )

    actor_xyxys, actor_scores, multi_frames = _assign_persistent_tracks(sample_ids, results, N, W, H, max_actors=max_actors)
    payload = {
        "n_frames": np.int32(N),
        "width": np.int32(W),
        "height": np.int32(H),
        "fps": np.float32(fps),
        "num_actors": np.int32(len(actor_xyxys)),
        "has_second": np.bool_(len(actor_xyxys) >= 2),
        "multi_count_frames": np.int32(multi_frames),
    }
    for ai, (xyxy, sc) in enumerate(zip(actor_xyxys, actor_scores)):
        payload[f"actor{ai}_xyxy"] = xyxy
        payload[f"actor{ai}_xys"] = square_crops(smooth_boxes(xyxy, window=5), enlarge=1.2).astype(np.float32)
        payload[f"actor{ai}_scores"] = sc

    np.savez_compressed(tracks_npz, **payload)

    # Diagnostic tracking timeline plot (pure matplotlib lines — zero video frames)
    import matplotlib
    matplotlib.use("Agg")
    import matplotlib.pyplot as plt

    t_sec = np.arange(N) / fps
    fig, axes = plt.subplots(len(actor_xyxys) + 1, 1, figsize=(14, 3.5 * (len(actor_xyxys) + 1)), sharex=True, dpi=120)
    for ai, (xyxy, sc) in enumerate(zip(actor_xyxys, actor_scores)):
        axes[ai].plot(t_sec, 0.5 * (xyxy[:, 0] + xyxy[:, 2]), label=f"A{ai} cx")
        axes[ai].plot(t_sec, 0.5 * (xyxy[:, 1] + xyxy[:, 3]), label=f"A{ai} cy")
        axes[ai].plot(t_sec, xyxy[:, 2] - xyxy[:, 0], ls="--", alpha=0.6, label=f"A{ai} w")
        axes[ai].plot(t_sec, xyxy[:, 3] - xyxy[:, 1], ls="--", alpha=0.6, label=f"A{ai} h")
        axes[ai].set_ylabel("Pixels")
        axes[ai].set_title(f"Actor {ai} Box Trajectory ({N} frames @ {fps:.1f} fps)")
        axes[ai].legend(loc="upper right", ncol=4)
        axes[ai].grid(True, alpha=0.3)
        axes[-1].plot(t_sec, sc, lw=1.0, label=f"Actor {ai} conf")
    axes[-1].set_ylabel("Confidence")
    axes[-1].set_xlabel("Time (s)")
    axes[-1].set_ylim(0.0, 1.05)
    axes[-1].legend(loc="lower left")
    axes[-1].grid(True, alpha=0.3)
    plt.tight_layout()
    plt.savefig(out_dir / "tracking_audit.png", dpi=120)
    plt.close(fig)
    return payload


# ---------------------------------------------------------------------------
# Streaming RGB video batch reader (keeps RAM tiny!) + optional SAM 2.1 partner masking
# ---------------------------------------------------------------------------
def _load_packed_masks(out_dir: Path) -> tuple[np.ndarray, int, int] | None:
    masks_npz = out_dir / "masks.npz"
    if not masks_npz.is_file():
        return None
    z = np.load(masks_npz, allow_pickle=False)
    return z["packed"], int(z["mask_h"]), int(z["mask_w"])


def _mask_partner_rgb(
    rgb: np.ndarray,
    self_packed: np.ndarray,
    partner_packed: np.ndarray,
    mh: int,
    mw: int,
) -> np.ndarray:
    """
    Softly blur out ONLY pixels belonging exclusively to the partner actor
    (`partner & ~dilate(self)`), leaving 100% of the target actor AND background untouched.
    Prevents ViTPose77 and BodyPose DINOv3 from ever locking onto the partner on heavy overlap.
    """
    H, W = rgb.shape[:2]
    m_self = np.unpackbits(self_packed)[: mh * mw].reshape(mh, mw)
    m_part = np.unpackbits(partner_packed)[: mh * mw].reshape(mh, mw)
    if m_part.sum() < 20:
        return rgb
    # Protect target actor boundary by 4px at mask resolution so limbs in contact stay razor-sharp
    k_dil = cv2.getStructuringElement(cv2.MORPH_ELLIPSE, (9, 9))
    self_dil = cv2.dilate(m_self, k_dil, iterations=1)
    part_only = (m_part & (1 - self_dil)).astype(np.float32)
    if part_only.sum() < 15:
        return rgb
    alpha_lr = cv2.GaussianBlur(part_only, (9, 9), 0)
    alpha = cv2.resize(alpha_lr, (W, H), interpolation=cv2.INTER_LINEAR)[:, :, None]
    # Fast quarter-res Gaussian blur (identical wide blur kernel, 16x faster on CPU!)
    rgb_q = cv2.resize(rgb, (max(16, W // 4), max(16, H // 4)), interpolation=cv2.INTER_AREA)
    bg_q = cv2.GaussianBlur(rgb_q, (11, 11), 0)
    bg = cv2.resize(bg_q, (W, H), interpolation=cv2.INTER_LINEAR).astype(np.float32) * 0.85
    out = rgb.astype(np.float32) * (1.0 - 0.92 * alpha) + bg * (0.92 * alpha)
    return np.clip(out, 0, 255).astype(np.uint8)


def iter_video_chunks(
    video_path: Path,
    chunk_size: int = 256,
    mask_bundle: tuple[np.ndarray, int, int] | None = None,
    actor_idx: int = 0,
):
    cap = cv2.VideoCapture(str(video_path))
    idx = 0
    buf = []
    packed, mh, mw = mask_bundle if mask_bundle is not None else (None, 0, 0)
    use_partner_mask = (packed is not None) and (packed.shape[0] >= 2)
    other_idx = 1 - actor_idx
    while True:
        ok, bgr = cap.read()
        if not ok:
            break
        rgb = cv2.cvtColor(bgr, cv2.COLOR_BGR2RGB)
        fi = idx + len(buf)
        if use_partner_mask and fi < packed.shape[1]:
            rgb = _mask_partner_rgb(rgb, packed[actor_idx, fi], packed[other_idx, fi], mh, mw)
        buf.append(rgb)
        if len(buf) == chunk_size:
            yield idx, buf
            idx += len(buf)
            buf = []
    if buf:
        yield idx, buf
    cap.release()


# ---------------------------------------------------------------------------
# Stage 2: ViTPose Native77 (2D body + finger keypoints) on RTX 5080
# ---------------------------------------------------------------------------
def stage2_vitpose77(video_path: Path, out_dir: Path, boxes_xys: np.ndarray, actor_idx: int = 0, batch_size: int = 32) -> np.ndarray:
    kp_npz = out_dir / f"kp2d_actor{actor_idx}.npz"
    if kp_npz.is_file():
        print(f"[Stage 2] Reusing cached {kp_npz}", flush=True)
        return np.load(kp_npz)["kp2d"]

    from gem.common.pose2d import load_native77_detector

    mask_bundle = _load_packed_masks(out_dir)
    pm_str = " + SAM2 partner-masking" if (mask_bundle is not None and mask_bundle[0].shape[0] >= 2) else ""
    N = len(boxes_xys)
    print(f"[Stage 2] Loading ViTPose Native77 on CUDA (batch={batch_size}{pm_str}) for Actor {actor_idx} ({N} frames)...", flush=True)
    t0 = time.monotonic()
    detector = load_native77_detector(
        str(MODEL_DIR / "vitpose.pth"),
        release_id="vitpose77-dinov3-huge-metrosim-256x192-v1",
        device="cuda",
        batch_size=batch_size,
    )
    out = np.zeros((N, 77, 3), dtype=np.float32)
    for start, rgb_chunk in iter_video_chunks(video_path, chunk_size=256, mask_bundle=mask_bundle, actor_idx=actor_idx):
        stop = min(N, start + len(rgb_chunk))
        if stop <= start:
            break
        kps = detector.predict(rgb_chunk[: stop - start], boxes_xys[start:stop]).cpu().numpy()
        out[start:stop] = kps
        if stop % 1024 < 256 or stop == N:
            dt = time.monotonic() - t0
            print(f"  ViTPose77: {stop}/{N} ({stop/max(0.1,dt):.1f} fps, mean_conf={out[:stop,:,2].mean():.3f})", flush=True)

    del detector
    free_gpu()
    np.savez_compressed(kp_npz, kp2d=out)
    print(f"[Stage 2] Saved {kp_npz} in {time.monotonic()-t0:.1f}s (overall conf={out[:,:,2].mean():.3f})", flush=True)
    return out


# ---------------------------------------------------------------------------
# Stage 3: Frozen DINOv3 Body Pose Feature Tokens on RTX 5080
# ---------------------------------------------------------------------------
def stage3_pose_features(
    video_path: Path, out_dir: Path, boxes_xys: np.ndarray, width: int, height: int,
    actor_idx: int = 0, batch_size: int = 32,
) -> tuple[np.ndarray, str]:
    feat_npz = out_dir / f"pose_tokens_actor{actor_idx}.npz"
    if feat_npz.is_file():
        print(f"[Stage 3] Reusing cached {feat_npz}", flush=True)
        z = np.load(feat_npz, allow_pickle=False)
        return z["features"], str(z["feature_version"].item())

    from gem.inference.body_video import body_release, load_body_video_config, motion_intrinsics
    from gem.pose.api import load_pose_checkpoint
    from gem.pose.data.crop import prepare_pose_batch

    config = load_body_video_config(CONFIG_YAML)
    release = body_release(config)
    intrinsics = motion_intrinsics(width, height)
    mask_bundle = _load_packed_masks(out_dir)
    pm_str = " + SAM2 partner-masking" if (mask_bundle is not None and mask_bundle[0].shape[0] >= 2) else ""
    N = len(boxes_xys)

    print(f"[Stage 3] Loading Body Pose DINOv3 on CUDA (batch={batch_size}{pm_str}) for Actor {actor_idx} ({N} frames)...", flush=True)
    t0 = time.monotonic()
    pose_model = load_pose_checkpoint(str(MODEL_DIR / "body_s240000.ckpt"), release, device="cuda")
    tokens = np.zeros((N, 1024), dtype=np.float32)
    feature_version = ""

    with torch.inference_mode(), torch.autocast(device_type="cuda", enabled=False):
        for start, rgb_chunk in iter_video_chunks(video_path, chunk_size=256, mask_bundle=mask_bundle, actor_idx=actor_idx):
            stop = min(N, start + len(rgb_chunk))
            if stop <= start:
                break
            rgb_chunk = rgb_chunk[: stop - start]
            for local_s in range(0, len(rgb_chunk), batch_size):
                local_e = min(len(rgb_chunk), local_s + batch_size)
                batch = prepare_pose_batch(
                    rgb_chunk[local_s:local_e],
                    boxes_xys[start + local_s : start + local_e],
                    intrinsics,
                    device="cuda",
                    crop_convention="motion_training",
                )
                cond = pose_model.encode(batch)
                feature_version = cond.feature_version
                tokens[start + local_s : start + local_e] = cond.pose_tokens.float().cpu().numpy()
            if stop % 1024 < 256 or stop == N:
                dt = time.monotonic() - t0
                print(f"  BodyPose: {stop}/{N} ({stop/max(0.1,dt):.1f} fps)", flush=True)

    del pose_model
    free_gpu()
    np.savez_compressed(feat_npz, features=tokens, feature_version=np.array(feature_version))
    print(f"[Stage 3] Saved {feat_npz} in {time.monotonic()-t0:.1f}s (version={feature_version})", flush=True)
    return tokens, feature_version


# ---------------------------------------------------------------------------
# Stage 4: GEM-X Temporal Motion Predictor (Full Sequence or Overlapping Chunks)
# ---------------------------------------------------------------------------
def stage4_motion_predict(
    out_dir: Path,
    features: np.ndarray,
    kp2d: np.ndarray,
    boxes_xys: np.ndarray,
    width: int,
    height: int,
    feature_version: str,
    actor_idx: int = 0,
    chunk_len: int = 2400,
    overlap: int = 240,
) -> dict:
    mot_npz = out_dir / f"gemx_motion_actor{actor_idx}.npz"
    if mot_npz.is_file():
        print(f"[Stage 4] Reusing cached {mot_npz}", flush=True)
        z = np.load(mot_npz, allow_pickle=False)
        return {k: z[k] for k in z.files}

    from dataclasses import asdict
    from gem.inference.body_video import load_body_video_config, motion_intrinsics
    from gem.inference.motion import load_predictor, run_motion
    from gem.motion.api import MotionConditionSpec

    config = load_body_video_config(CONFIG_YAML)
    config["motion"]["checkpoint"] = str(MODEL_DIR / "motion_native77_e774_s292175.ckpt")
    config["motion"]["stats"] = str(MODEL_DIR / "motion_stats_raw.npz")
    intrinsics = motion_intrinsics(width, height)
    N = len(features)

    # Static camera 6D rotation delta = identity [1, 0, 0, 0, 1, 0]
    cam_angvel = torch.tensor([1.0, 0.0, 0.0, 0.0, 1.0, 0.0], dtype=torch.float32).expand(N, 6).clone()

    spec = MotionConditionSpec(
        feature_version,
        config["observations"]["release_id"],
        config["motion"]["condition_spec"]["observation_joint_set"],
    )

    print(f"[Stage 4] Loading GEM-X Motion Predictor on CUDA for Actor {actor_idx} ({N} frames)...", flush=True)
    t0 = time.monotonic()
    predictor = load_predictor(
        config["motion"]["checkpoint"],
        config["motion"],
        stats_path=config["motion"]["stats"],
        device="cuda",
    )

    def make_seq(s: int, e: int) -> dict:
        L = e - s
        return {
            "condition_spec": asdict(spec),
            "length": torch.tensor([L]),
            "f_imgseq": torch.from_numpy(features[s:e]).unsqueeze(0),
            "kp2d_native77": torch.from_numpy(kp2d[s:e]).unsqueeze(0),
            "bbx_xys": torch.from_numpy(boxes_xys[s:e]).unsqueeze(0),
            "K_fullimg": intrinsics.expand(L, 3, 3).unsqueeze(0).clone(),
            "cam_angvel": cam_angvel[s:e].unsqueeze(0),
            "frame_times": (torch.arange(L, dtype=torch.float64) / 30.0).unsqueeze(0),
            "sampling_fps": 30.0,
        }

    # Try full single-shot sequence first (zero chunking seams, avgbeta across entire video!)
    try:
        print(f"  Attempting full single-shot inference ({N} frames)...", flush=True)
        with torch.inference_mode():
            res = run_motion(predictor, make_seq(0, N), device="cuda")
        incam = {k: v[0].detach().cpu().numpy() for k, v in res["pred_soma_params_incam"].items()}
        glob = {k: v[0].detach().cpu().numpy() for k, v in res["pred_soma_params_global"].items()}
        contacts = res["static_conf_logits"][0].detach().cpu().numpy()
        print(f"  Single-shot {N}-frame inference SUCCEEDED in {time.monotonic()-t0:.1f}s!", flush=True)
    except torch.cuda.OutOfMemoryError:
        print("  Single-shot OOM, falling back to overlapping chunked stitching...", flush=True)
        free_gpu()
        # Stitch overlapping chunks with raised-cosine blend in rotation-vector/translation space
        step = chunk_len - overlap
        starts = list(range(0, max(1, N - overlap), step))
        if starts[-1] + chunk_len < N:
            starts.append(max(0, N - chunk_len))

        def stitch_dict(chunks_list, key_prefix):
            keys = list(chunks_list[0][2].keys())
            out_d = {}
            for k in keys:
                first_v = chunks_list[0][2][k]
                if first_v.ndim == 1:
                    # Static identity/scale: average across chunks
                    out_d[k] = np.mean([c[2][k] for c in chunks_list], axis=0).astype(np.float32)
                    continue
                acc = np.zeros((N, first_v.shape[-1]), dtype=np.float64)
                wsum = np.zeros((N, 1), dtype=np.float64)
                for ci, (s, e, d) in enumerate(chunks_list):
                    L = e - s
                    w = np.ones((L, 1), dtype=np.float64)
                    if ci > 0:
                        ov = min(overlap, L)
                        t = np.linspace(0.0, 1.0, ov)[:, None]
                        w[:ov] = 0.5 * (1.0 - np.cos(math.pi * t))
                    if ci < len(chunks_list) - 1:
                        ov = min(overlap, L)
                        t = np.linspace(1.0, 0.0, ov)[:, None]
                        w[-ov:] = np.minimum(w[-ov:], 0.5 * (1.0 - np.cos(math.pi * t)))
                    acc[s:e] += w * d[k]
                    wsum[s:e] += w
                out_d[k] = (acc / np.maximum(wsum, 1e-8)).astype(np.float32)
            return out_d

        inc_chunks, glb_chunks, cnt_chunks = [], [], []
        for s in starts:
            e = min(N, s + chunk_len)
            print(f"    Chunk [{s}..{e}]...", flush=True)
            with torch.inference_mode():
                r = run_motion(predictor, make_seq(s, e), device="cuda")
            inc_chunks.append((s, e, {k: v[0].detach().cpu().numpy() for k, v in r["pred_soma_params_incam"].items()}))
            glb_chunks.append((s, e, {k: v[0].detach().cpu().numpy() for k, v in r["pred_soma_params_global"].items()}))
            cnt_chunks.append((s, e, {"c": r["static_conf_logits"][0].detach().cpu().numpy()}))
            free_gpu()
        incam = stitch_dict(inc_chunks, "incam")
        glob = stitch_dict(glb_chunks, "global")
        contacts = stitch_dict(cnt_chunks, "contacts")["c"]
        print(f"  Chunked {N}-frame inference finished in {time.monotonic()-t0:.1f}s!", flush=True)

    del predictor
    free_gpu()

    # Normalize identity_coeffs/scale_params to (N, D)
    saved = {"static_conf_logits": contacts.astype(np.float32)}
    for prefix, dct in (("incam", incam), ("global", glob)):
        for k, v in dct.items():
            arr = np.asarray(v, dtype=np.float32)
            if arr.ndim == 1:
                arr = np.broadcast_to(arr[None, :], (N, arr.shape[0])).copy()
            saved[f"{prefix}_{k}"] = arr

    np.savez_compressed(mot_npz, **saved)
    print(f"[Stage 4] Saved {mot_npz}", flush=True)
    return saved


# ---------------------------------------------------------------------------
# Stage 5: Evaluate SOMA-X Native77 World Transforms & Exact R_delta
# ---------------------------------------------------------------------------
def stage5_eval_somax(out_dir: Path, motion_data: dict, actor_idx: int = 0, space: str = "global") -> Path:
    native_npz = out_dir / f"soma_native77_{space}_actor{actor_idx}.npz"
    if native_npz.is_file():
        print(f"[Stage 5] Reusing cached {native_npz}", flush=True)
        return native_npz

    from gem.motion.geometry import MotionGeometry

    N = len(motion_data[f"{space}_global_orient"])
    params = {
        k: torch.from_numpy(motion_data[f"{space}_{k}"])
        for k in ("global_orient", "body_pose", "transl", "identity_coeffs", "scale_params")
    }

    cache_warp = Path(r"Z:\RGBMoCap_gemx_cache\warp_cache")
    cache_warp.mkdir(parents=True, exist_ok=True)
    os.environ["WARP_CACHE_PATH"] = str(cache_warp)

    print(f"[Stage 5] Evaluating SOMA-X 77-joint transforms ({space}, {N} frames) on CUDA...", flush=True)
    t0 = time.monotonic()
    with TemporaryDirectory(prefix="soma-assets-") as tmp:
        assets = Path(tmp)
        for fname in ("SOMA_neutral.npz", "SOMA_template_rig.usda", "SOMA_procedural_transforms.json", "correctives_model.pt"):
            src = MODEL_DIR / fname
            dst = assets / fname
            try:
                os.link(src, dst)
            except OSError:
                shutil.copy2(src, dst)

        engine = MotionGeometry(str(assets), device="cuda", chunk_size=32)

        def eval_batch(s: int, e: int, neutral: bool = False):
            args = {}
            for k, v in params.items():
                sl = v[s:e]
                if neutral and k in ("global_orient", "body_pose", "transl"):
                    sl = torch.zeros_like(sl)
                args[k] = sl.to(device="cuda", dtype=torch.float32)
            with torch.inference_mode():
                out = engine.body_model(**args, pose2rot=True, apply_correctives=True, repose_to_bind_pose=True)
            return out["transforms"][:, 1:].cpu().numpy(), out["vertices"].cpu().numpy()

        rest_mat, neutral_verts = eval_batch(0, 1, neutral=True)
        rest_mat = rest_mat[0].astype(np.float64)  # (77, 4, 4)
        layer = engine.body_model.runtime
        names = list(layer.public_joint_names[1:])
        parents = (layer.output_joint_parent_ids[1:].cpu().numpy().astype(np.int32) - 1)
        assert len(names) == 77 and names[0] == "Hips", f"Unexpected SOMA names: {names[:3]}"

        bind_pos = rest_mat[:, :3, 3].copy()
        bind_pos -= bind_pos[0:1]  # Hips at origin in bind
        T_rest = rest_mat[:, :3, :3].copy()  # (77, 3, 3)
        T_rest_T = np.swapaxes(T_rest, -1, -2)

        positions = np.zeros((N, 77, 3), dtype=np.float32)
        rotations = np.zeros((N, 77, 3, 3), dtype=np.float32)  # exact world delta R = W @ T_rest^T
        lowest_y = np.zeros((N,), dtype=np.float32)

        for s in range(0, N, 32):
            e = min(N, s + 32)
            W, verts = eval_batch(s, e, neutral=False)  # (C, 77, 4, 4), (C, V, 3)
            positions[s:e] = W[:, :, :3, 3]
            R_delta = np.einsum("tnij,njk->tnik", W[:, :, :3, :3].astype(np.float64), T_rest_T)
            rotations[s:e] = R_delta.astype(np.float32)
            lowest_y[s:e] = verts[:, :, 1].min(axis=1)
            if e % 1024 < 32 or e == N:
                print(f"  SOMA-X eval ({space}): {e}/{N} ({time.monotonic()-t0:.1f}s)", flush=True)

        # Verify rigid FK invariant on frame 0 and mid frame!
        for check_fi in (0, N // 2):
            max_err = 0.0
            for j in range(1, 77):
                p = int(parents[j])
                pred_off = rotations[check_fi, p].astype(np.float64) @ (bind_pos[j] - bind_pos[p])
                actual_off = positions[check_fi, j].astype(np.float64) - positions[check_fi, p].astype(np.float64)
                err = float(np.linalg.norm(pred_off - actual_off))
                if err > max_err:
                    max_err = err
            print(f"  FK rigid invariant check frame {check_fi}: max_joint_off_err = {max_err*1000:.3f} mm", flush=True)

        # Shift ONLY global space vertically so lowest skinned surface touches Y=0.
        # NEVER shift incam space independently per actor — incam MUST remain in the exact shared camera frame!
        if space == "global":
            v_off = -float(np.percentile(lowest_y, 5.0))
            positions[:, :, 1] += v_off
            lowest_y += v_off
        else:
            v_off = 0.0
        del engine
        free_gpu()

    np.savez_compressed(
        native_npz,
        names=np.asarray(names),
        parents=parents,
        bind=bind_pos.astype(np.float32),
        basis=T_rest.astype(np.float32),
        positions=positions,
        rotations=rotations,
        lowest_y=lowest_y,
        static_conf_logits=motion_data["static_conf_logits"],
        fps=np.float32(30.0),
        vertical_offset=np.float32(v_off),
    )
    print(f"[Stage 5] Saved {native_npz} in {time.monotonic()-t0:.1f}s (v_off={v_off:+.4f}m)", flush=True)
    return native_npz


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("video", type=Path)
    ap.add_argument("--out-dir", type=Path, required=True)
    ap.add_argument("--yolox-stride", type=int, default=6)
    ap.add_argument("--workers", type=int, default=8)
    ap.add_argument("--batch-size", type=int, default=32)
    ap.add_argument("--max-actors", type=int, default=2)
    args = ap.parse_args()

    args.out_dir.mkdir(parents=True, exist_ok=True)
    t_all = time.monotonic()

    tracks = stage1_detect_tracks(
        args.video, args.out_dir, stride=args.yolox_stride, workers=args.workers, max_actors=args.max_actors
    )
    W, H = int(tracks["width"]), int(tracks["height"])
    n_actors = int(tracks.get("num_actors", 2 if bool(tracks["has_second"]) else 1))
    actors = [(ai, tracks[f"actor{ai}_xys"]) for ai in range(n_actors)]

    for ai, boxes_xys in actors:
        kp2d = stage2_vitpose77(args.video, args.out_dir, boxes_xys, actor_idx=ai, batch_size=args.batch_size)
        feats, fver = stage3_pose_features(args.video, args.out_dir, boxes_xys, W, H, actor_idx=ai, batch_size=args.batch_size)
        mot = stage4_motion_predict(args.out_dir, feats, kp2d, boxes_xys, W, H, fver, actor_idx=ai)
        stage5_eval_somax(args.out_dir, mot, actor_idx=ai, space="global")
        stage5_eval_somax(args.out_dir, mot, actor_idx=ai, space="incam")

    print(f"\n=== ALL GEM-X + SOMA-X STAGES COMPLETE in {time.monotonic()-t_all:.1f}s! ===", flush=True)


if __name__ == "__main__":
    main()
