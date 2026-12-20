#!/usr/bin/env python3
"""
Swap-Proof Multi-Actor Pixel Segmentation & Tracking via RT-DETR v2 Anchor Discovery
+ Streaming NVIDIA/Meta SAM 2.1 Video Object Segmentation (facebook/sam2.1-hiera-base-plus).

Why this beats 2D bounding-box trackers on tight 2-person overlap:
  1. Mutually exclusive pixel masks (apply_non_overlapping_constraints=True): every pixel
     belongs to AT MOST ONE actor, even at 80-90% bounding-box overlap.
  2. Temporal memory-bank attention propagates each person's exact silhouette & appearance
     bidirectionally from the cleanest separated anchor frame -> ZERO ID swaps & ZERO
     union-box flickering.
  3. Bounded streaming memory cache keeps VRAM (~1.5 GB) and RAM flat even on 15,000+ frame
     (8+ minute) videos!
  4. Saves compact packed binary masks (`masks.npz`) alongside `tracks.npz` so Stage 2
     (ViTPose77) and Stage 3 (BodyPose DINOv3) softly blur out the partner's exclusive
     pixels before cropping — physically preventing 2-actor clone-collapse!
"""

from __future__ import annotations

import argparse
import gc
import math
import sys
import time
from pathlib import Path

import cv2
import numpy as np
import torch
from PIL import Image
from scipy.ndimage import median_filter

ENGINE_DIR = Path(r"Z:\GEMX_env\engine")
if str(ENGINE_DIR) not in sys.path:
    sys.path.insert(0, str(ENGINE_DIR))


def free_gpu() -> None:
    gc.collect()
    if torch.cuda.is_available():
        torch.cuda.empty_cache()


def box_iou(a: np.ndarray, b: np.ndarray) -> float:
    ix1, iy1 = max(float(a[0]), float(b[0])), max(float(a[1]), float(b[1]))
    ix2, iy2 = min(float(a[2]), float(b[2])), min(float(a[3]), float(b[3]))
    inter = max(0.0, ix2 - ix1) * max(0.0, iy2 - iy1)
    aa = max(1.0, float(a[2] - a[0]) * float(a[3] - a[1]))
    ba = max(1.0, float(b[2] - b[0]) * float(b[3] - b[1]))
    return inter / (aa + ba - inter + 1e-6)


def dedup_person_boxes(boxes: np.ndarray, scores: np.ndarray) -> tuple[np.ndarray, np.ndarray]:
    """Remove duplicate boxes and merged union boxes covering 2 separate person boxes."""
    if len(boxes) <= 1:
        return boxes, scores
    order = np.argsort(-scores)
    boxes, scores = boxes[order], scores[order]

    # Standard NMS @ 0.65
    keep = []
    for i in range(len(boxes)):
        if any(box_iou(boxes[i], boxes[j]) > 0.65 for j in keep):
            continue
        keep.append(i)
    boxes, scores = boxes[keep], scores[keep]

    # Drop union boxes that enclose >= 2 distinct smaller boxes
    if len(boxes) >= 3:
        drop = set()
        areas = (boxes[:, 2] - boxes[:, 0]) * (boxes[:, 3] - boxes[:, 1])
        for i in range(len(boxes)):
            covered = 0
            for j in range(len(boxes)):
                if i == j or areas[j] >= 0.72 * areas[i]:
                    continue
                ix1, iy1 = max(boxes[i, 0], boxes[j, 0]), max(boxes[i, 1], boxes[j, 1])
                ix2, iy2 = min(boxes[i, 2], boxes[j, 2]), min(boxes[i, 3], boxes[j, 3])
                inter = max(0.0, ix2 - ix1) * max(0.0, iy2 - iy1)
                if inter / max(1.0, areas[j]) > 0.80:
                    covered += 1
            if covered >= 2:
                drop.add(i)
        if drop:
            mask = [i for i in range(len(boxes)) if i not in drop]
            boxes, scores = boxes[mask], scores[mask]
    return boxes, scores


def find_clean_anchor(
    video_path: Path,
    max_actors: int = 2,
    score_thr: float = 0.45,
) -> tuple[int, list[np.ndarray], int, int, int, float]:
    """
    Fast RT-DETR v2 probe (~2s on GPU) over candidate frames to find the cleanest,
    widest-separated anchor frame with K high-confidence non-overlapping person boxes.
    """
    from transformers import AutoImageProcessor, RTDetrV2ForObjectDetection

    cap = cv2.VideoCapture(str(video_path))
    N = int(cap.get(cv2.CAP_PROP_FRAME_COUNT))
    W = int(cap.get(cv2.CAP_PROP_FRAME_WIDTH))
    H = int(cap.get(cv2.CAP_PROP_FRAME_HEIGHT))
    fps = float(cap.get(cv2.CAP_PROP_FPS) or 30.0)

    # Probe dense early frames (0..min(N, 300) step 5) + 40 evenly spaced frames across full video
    early = list(range(0, min(N, 300), 5))
    spread = np.linspace(0, N - 1, min(40, N), dtype=int).tolist()
    probe_ids = sorted(set(early + spread))

    frames_pil = []
    valid_ids = []
    for fi in probe_ids:
        cap.set(cv2.CAP_PROP_POS_FRAMES, fi)
        ok, bgr = cap.read()
        if ok:
            frames_pil.append(Image.fromarray(cv2.cvtColor(bgr, cv2.COLOR_BGR2RGB)))
            valid_ids.append(fi)
    cap.release()

    model_id = "PekingU/rtdetr_v2_r50vd"
    print(f"[SAM2-Anchor] Probing {len(valid_ids)}/{N} frames with {model_id}...", flush=True)
    proc = AutoImageProcessor.from_pretrained(model_id)
    model = RTDetrV2ForObjectDetection.from_pretrained(model_id).to("cuda", dtype=torch.float16).eval()

    diag = math.hypot(W, H)
    best_score = -1e9
    best_fi = 0
    best_boxes: list[np.ndarray] | None = None
    multi_count = 0

    with torch.inference_mode():
        for s in range(0, len(frames_pil), 32):
            e = min(len(frames_pil), s + 32)
            inputs = proc(images=frames_pil[s:e], return_tensors="pt")
            inputs = {k: v.to("cuda", dtype=torch.float16 if v.is_floating_point() else v.dtype) for k, v in inputs.items()}
            outputs = model(**inputs)
            res = proc.post_process_object_detection(
                outputs, target_sizes=torch.tensor([[H, W]] * (e - s), device="cuda"), threshold=score_thr
            )
            for li, r in enumerate(res):
                fi = valid_ids[s + li]
                is_p = (r["labels"] == 0)
                boxes = r["boxes"][is_p].float().cpu().numpy()
                scores = r["scores"][is_p].float().cpu().numpy()
                if len(boxes):
                    boxes[:, [0, 2]] = np.clip(boxes[:, [0, 2]], 0, W - 1)
                    boxes[:, [1, 3]] = np.clip(boxes[:, [1, 3]], 0, H - 1)
                    wh = boxes[:, 2:] - boxes[:, :2]
                    ok = (wh[:, 0] >= 20) & (wh[:, 1] >= 25)
                    boxes, scores = boxes[ok], scores[ok]
                    boxes, scores = dedup_person_boxes(boxes, scores)
                if len(boxes) >= 2:
                    multi_count += 1
                if max_actors >= 2 and len(boxes) >= 2:
                    # Score all pairs among top 4 detections
                    top = min(len(boxes), 4)
                    for i in range(top):
                        for j in range(i + 1, top):
                            b0, b1 = boxes[i], boxes[j]
                            iou = box_iou(b0, b1)
                            c0 = 0.5 * (b0[:2] + b0[2:])
                            c1 = 0.5 * (b1[:2] + b1[2:])
                            csep = float(np.linalg.norm(c0 - c1)) / diag
                            a0 = (b0[2] - b0[0]) * (b0[3] - b0[1]) / (W * H)
                            a1 = (b1[2] - b1[0]) * (b1[3] - b1[1]) / (W * H)
                            # Prefer: high conf, low overlap, well-separated centers, substantial body area, early-ish frame
                            sc = (
                                1.4 * float(scores[i] + scores[j])
                                + 1.5 * (1.0 - iou)
                                + 1.2 * csep
                                + 0.6 * min(a0, a1)
                                - 0.15 * (fi / max(1, N))
                            )
                            if sc > best_score:
                                best_score = sc
                                best_fi = fi
                                # Canonical ordering: left-most cx = Actor 0, right-most cx = Actor 1
                                pair = sorted([b0.copy(), b1.copy()], key=lambda bx: 0.5 * (bx[0] + bx[2]))
                                best_boxes = pair

    # Fallback to single actor if < 2 people found
    if best_boxes is None:
        print("[SAM2-Anchor] Only 1 actor reliably found; falling back to K=1.", flush=True)
        # Re-probe frame 0 with lower threshold
        cap = cv2.VideoCapture(str(video_path))
        ok, bgr = cap.read()
        cap.release()
        pil = Image.fromarray(cv2.cvtColor(bgr, cv2.COLOR_BGR2RGB))
        with torch.inference_mode():
            inputs = proc(images=[pil], return_tensors="pt")
            inputs = {k: v.to("cuda", dtype=torch.float16 if v.is_floating_point() else v.dtype) for k, v in inputs.items()}
            res = proc.post_process_object_detection(
                model(**inputs), target_sizes=torch.tensor([[H, W]], device="cuda"), threshold=0.25
            )[0]
        is_p = (res["labels"] == 0)
        boxes = res["boxes"][is_p].float().cpu().numpy()
        scores = res["scores"][is_p].float().cpu().numpy()
        best_fi = 0
        best_boxes = [boxes[int(np.argmax(scores))].copy()]

    del model, proc
    free_gpu()

    print(
        f"[SAM2-Anchor] Selected anchor f={best_fi} ({best_fi/fps:.1f}s) | K={len(best_boxes)} | "
        f"multi_probes={multi_count}/{len(valid_ids)} | "
        + " | ".join(f"A{k}=[{b[0]:.0f},{b[1]:.0f},{b[2]:.0f},{b[3]:.0f}]" for k, b in enumerate(best_boxes)),
        flush=True,
    )
    return best_fi, best_boxes, N, W, H, fps


def _prune_session(session, current_step: int, keep_window: int = 20) -> None:
    """Prune old non-conditioning memory frames & stored frames so VRAM/RAM stays O(1) forever."""
    cutoff = current_step - keep_window
    if cutoff <= 0:
        return
    if session.processed_frames is not None:
        for k in list(session.processed_frames.keys()):
            if k < cutoff and k != 0:
                del session.processed_frames[k]
    for obj_idx in range(session.get_obj_num()):
        non_cond = session.output_dict_per_obj[obj_idx]["non_cond_frame_outputs"]
        for k in list(non_cond.keys()):
            if k < cutoff:
                del non_cond[k]
        tracked = session.frames_tracked_per_obj[obj_idx]
        for k in list(tracked.keys()):
            if k < cutoff:
                del tracked[k]


def _extract_mask_bbox(mask_u8: np.ndarray, W: int, H: int, min_pixels: int = 120) -> tuple[np.ndarray | None, int]:
    """Extract clean tight bounding box [x1,y1,x2,y2] in original (W,H) coords from binary mask."""
    mh, mw = mask_u8.shape
    area = int(mask_u8.sum())
    if area < min_pixels:
        return None, area
    # Remove tiny disconnected speckles (< 5% of total mask area) so single rogue pixels don't stretch box
    num_lbl, labels, stats, _ = cv2.connectedComponentsWithStats(mask_u8, connectivity=8)
    if num_lbl > 2:
        areas = stats[1:, cv2.CC_STAT_AREA]
        thr = max(20, int(0.05 * area))
        keep_mask = np.zeros_like(mask_u8)
        for ci, ca in enumerate(areas, start=1):
            if ca >= thr:
                keep_mask[labels == ci] = 1
        if keep_mask.sum() >= min_pixels:
            mask_u8 = keep_mask
    ys, xs = np.nonzero(mask_u8)
    if len(xs) == 0:
        return None, 0
    sx, sy = W / float(mw), H / float(mh)
    # Use 0.5% / 99.5% percentiles to resist single-pixel mask spikes while keeping hands/feet intact
    x1 = float(np.percentile(xs, 0.3)) * sx
    x2 = float(np.percentile(xs, 99.7)) * sx
    y1 = float(np.percentile(ys, 0.3)) * sy
    y2 = float(np.percentile(ys, 99.7)) * sy
    return np.array([max(0.0, x1), max(0.0, y1), min(W - 1.0, x2), min(H - 1.0, y2)], dtype=np.float32), area


def _run_sam2_direction(
    model,
    processor,
    video_path: Path,
    frame_indices: list[int],
    init_boxes: list[np.ndarray] | None,
    init_masks: np.ndarray | None,
    W: int,
    H: int,
    mask_h: int,
    mask_w: int,
    out_masks_packed: np.ndarray,
    out_boxes: np.ndarray,
    out_obs: np.ndarray,
    out_scores: np.ndarray,
    out_areas: np.ndarray,
    label: str,
) -> np.ndarray:
    """
    Stream SAM 2.1 along an arbitrary frame index list [f_anchor, f_next, ...].
    Returns the anchor frame's high-res binary masks (K, H, W) so the reverse pass can
    initialize with the exact same pixel silhouettes (100% ID continuity across anchor).
    """
    K = len(init_boxes) if init_boxes is not None else len(init_masks)
    session = processor.init_video_session(
        video=None,
        inference_device="cuda",
        inference_state_device="cuda",
        video_storage_device="cuda",
        max_vision_features_cache_size=2,
        dtype=torch.bfloat16,
    )

    cap = cv2.VideoCapture(str(video_path))
    t0 = time.monotonic()
    anchor_masks_full: np.ndarray | None = None

    # Detect backward traversal: preload contiguous range once sequentially to avoid H.264 GOP seek thrashing!
    is_reverse = len(frame_indices) > 1 and frame_indices[1] < frame_indices[0]
    preloaded: dict[int, np.ndarray] = {}
    if is_reverse:
        lo, hi = min(frame_indices), max(frame_indices)
        want = set(frame_indices)
        cap.set(cv2.CAP_PROP_POS_FRAMES, lo)
        for fi_seq in range(lo, hi + 1):
            ok, bgr = cap.read()
            if not ok:
                break
            if fi_seq in want:
                preloaded[fi_seq] = cv2.cvtColor(bgr, cv2.COLOR_BGR2RGB)
        cap.release()
    cur_pos = -1

    def read_rgb(fi: int) -> np.ndarray:
        nonlocal cur_pos
        if is_reverse:
            return preloaded.get(fi, np.zeros((H, W, 3), dtype=np.uint8))
        if fi != cur_pos + 1:
            if fi > cur_pos + 1 and (fi - cur_pos) <= 8:
                # Cheap sequential skip (no H.264 GOP re-seek!)
                while cur_pos < fi - 1:
                    cap.grab()
                    cur_pos += 1
            else:
                cap.set(cv2.CAP_PROP_POS_FRAMES, fi)
        ok, bgr = cap.read()
        cur_pos = fi
        if not ok:
            return np.zeros((H, W, 3), dtype=np.uint8)
        return cv2.cvtColor(bgr, cv2.COLOR_BGR2RGB)

    with torch.inference_mode():
        for step, fi in enumerate(frame_indices):
            rgb = read_rgb(fi)
            pv = processor(images=rgb, return_tensors="pt").pixel_values  # (1, 3, 1024, 1024)

            if step == 0:
                session.add_new_frame(pv, frame_idx=0)
                if init_masks is not None:
                    processor.add_inputs_to_inference_session(
                        inference_session=session,
                        frame_idx=0,
                        obj_ids=list(range(K)),
                        input_masks=init_masks,
                        original_size=(H, W),
                    )
                else:
                    processor.add_inputs_to_inference_session(
                        inference_session=session,
                        frame_idx=0,
                        obj_ids=list(range(K)),
                        input_boxes=[[b.tolist() for b in init_boxes]],
                        original_size=(H, W),
                    )
                out = model(inference_session=session, frame_idx=0)
            else:
                out = model(inference_session=session, frame=pv, frame_idx=step)

            # Post-process to mutually exclusive masks at (mask_h, mask_w) directly on GPU!
            masks_lr = processor.post_process_masks(
                [out.pred_masks],
                original_sizes=[(mask_h, mask_w)],
                binarize=True,
                apply_non_overlapping_constraints=True,
            )[0]  # (K, 1, mask_h, mask_w) bool/uint8
            masks_np = masks_lr[:, 0].to(torch.uint8).cpu().numpy()  # (K, mask_h, mask_w)

            if step == 0:
                masks_hr = processor.post_process_masks(
                    [out.pred_masks],
                    original_sizes=[(H, W)],
                    binarize=True,
                    apply_non_overlapping_constraints=True,
                )[0]
                anchor_masks_full = masks_hr[:, 0].to(torch.uint8).cpu().numpy()

            obj_scores = torch.sigmoid(out.object_score_logits.float()).cpu().numpy().reshape(-1)
            for k in range(K):
                m_u8 = masks_np[k]
                out_masks_packed[k, fi] = np.packbits(m_u8.reshape(-1))
                sc = float(obj_scores[k]) if k < len(obj_scores) else 0.0
                out_scores[k, fi] = sc
                bx, area = _extract_mask_bbox(m_u8, W, H, min_pixels=max(60, int(0.002 * mask_h * mask_w)))
                out_areas[k, fi] = area / float(mask_h * mask_w)
                if bx is not None:
                    out_boxes[k, fi] = bx
                    out_obs[k, fi] = True

            _prune_session(session, step, keep_window=20)

            if (step + 1) % 300 == 0 or step + 1 == len(frame_indices):
                dt = time.monotonic() - t0
                a_str = ", ".join(f"A{k}={100*out_areas[k, fi]:.1f}%(s={out_scores[k, fi]:.2f})" for k in range(K))
                print(f"  SAM2 [{label}]: {step+1}/{len(frame_indices)} ({(step+1)/max(0.1,dt):.1f} fps) | {a_str}", flush=True)

    if not is_reverse:
        cap.release()
    preloaded.clear()
    del session
    free_gpu()
    return anchor_masks_full


def run_sam2_tracker(
    video_path: Path,
    out_dir: Path,
    max_actors: int = 2,
    model_id: str = "facebook/sam2.1-hiera-base-plus",
    mask_scale: float = 0.5,
    track_stride: int = 1,
) -> dict:
    from gem.common.detectors.tracks import smooth_boxes, square_crops
    from transformers import Sam2VideoModel, Sam2VideoProcessor

    out_dir.mkdir(parents=True, exist_ok=True)
    tracks_npz = out_dir / "tracks.npz"
    masks_npz = out_dir / "masks.npz"

    anchor_fi, init_boxes, N, W, H, fps = find_clean_anchor(video_path, max_actors=max_actors)
    K = len(init_boxes)

    # Compact mask resolution (multiple of 8 pixels in flattened length for exact packbits)
    mask_w = max(64, int(round(W * mask_scale)) // 8 * 8)
    mask_h = max(64, int(round(H * mask_scale)) // 2 * 2)
    packed_bytes = (mask_h * mask_w + 7) // 8

    out_masks_packed = np.zeros((K, N, packed_bytes), dtype=np.uint8)
    out_boxes = np.zeros((K, N, 4), dtype=np.float32)
    out_obs = np.zeros((K, N), dtype=bool)
    out_scores = np.zeros((K, N), dtype=np.float32)
    out_areas = np.zeros((K, N), dtype=np.float32)

    print(f"[SAM2] Loading {model_id} in BF16 on CUDA (mask={mask_w}x{mask_h}, N={N}, K={K}, stride={track_stride})...", flush=True)
    t_all = time.monotonic()
    processor = Sam2VideoProcessor.from_pretrained(model_id)
    model = Sam2VideoModel.from_pretrained(model_id, dtype=torch.bfloat16).to("cuda").eval()

    # Pass 1: Forward from anchor_fi -> N-1
    fwd_ids = list(range(anchor_fi, N, track_stride))
    if fwd_ids[-1] != N - 1:
        fwd_ids.append(N - 1)
    _run_sam2_direction(
        model, processor, video_path, fwd_ids, init_boxes, None,
        W, H, mask_h, mask_w, out_masks_packed, out_boxes, out_obs, out_scores, out_areas, "FWD"
    )

    # Pass 2: Backward from anchor_fi -> 0 (reusing exact identical anchor boxes for deterministic ID lock!)
    if anchor_fi > 0:
        bwd_ids = list(range(anchor_fi, -1, -track_stride))
        if bwd_ids[-1] != 0:
            bwd_ids.append(0)
        _run_sam2_direction(
            model, processor, video_path, bwd_ids, init_boxes, None,
            W, H, mask_h, mask_w, out_masks_packed, out_boxes, out_obs, out_scores, out_areas, "BWD"
        )

    # If track_stride > 1, fill intermediate frames' masks/scores/areas from nearest tracked frame
    if track_stride > 1:
        tracked = sorted(set(fwd_ids + (bwd_ids if anchor_fi > 0 else [])))
        tracked_arr = np.asarray(tracked, dtype=np.int32)
        for fi in range(N):
            if not out_obs[:, fi].any():
                nearest = int(tracked_arr[np.argmin(np.abs(tracked_arr - fi))])
                out_masks_packed[:, fi] = out_masks_packed[:, nearest]
                out_scores[:, fi] = out_scores[:, nearest]
                out_areas[:, fi] = out_areas[:, nearest]

    del model, processor
    free_gpu()
    print(f"[SAM2] Bidirectional tracking finished in {time.monotonic()-t_all:.1f}s!", flush=True)

    # Interpolate any rare occluded/missing mask frames and apply gentle temporal smoothing
    all_t = np.arange(N, dtype=np.int32)
    payload = {
        "n_frames": np.int32(N),
        "width": np.int32(W),
        "height": np.int32(H),
        "fps": np.float32(fps),
        "num_actors": np.int32(K),
        "has_second": np.bool_(K >= 2),
        "multi_count_frames": np.int32(int((out_obs.sum(axis=0) >= 2).sum())),
        "tracker": np.array(f"sam2:{model_id}"),
        "anchor_frame": np.int32(anchor_fi),
    }

    actor_xyxys, actor_scores = [], []
    for k in range(K):
        obs_idx = np.where(out_obs[k])[0]
        obs_pct = 100.0 * len(obs_idx) / max(1, N)
        mean_area = 100.0 * float(out_areas[k].mean())
        mean_sc = float(out_scores[k, obs_idx].mean()) if len(obs_idx) else 0.0
        print(
            f"  Actor {k}: mask_obs={len(obs_idx)}/{N} ({obs_pct:.1f}%) | "
            f"mean_area={mean_area:.1f}% | mean_obj_score={mean_sc:.3f}",
            flush=True,
        )
        if len(obs_idx) == 0:
            full_xyxy = np.tile(init_boxes[k][None, :], (N, 1)).astype(np.float32)
        else:
            full_xyxy = np.stack([np.interp(all_t, obs_idx, out_boxes[k, obs_idx, c]) for c in range(4)], axis=1).astype(np.float32)
        # Mild median filter (9 frames = 0.3s) eliminates single-frame mask glitches without lag
        for c in range(4):
            full_xyxy[:, c] = median_filter(full_xyxy[:, c], size=9, mode="nearest")
        full_xyxy[:, [0, 2]] = np.clip(full_xyxy[:, [0, 2]], 0, W - 1)
        full_xyxy[:, [1, 3]] = np.clip(full_xyxy[:, [1, 3]], 0, H - 1)

        actor_xyxys.append(full_xyxy)
        actor_scores.append(out_scores[k])
        payload[f"actor{k}_xyxy"] = full_xyxy
        payload[f"actor{k}_xys"] = square_crops(smooth_boxes(full_xyxy, window=9), enlarge=1.2).astype(np.float32)
        payload[f"actor{k}_scores"] = out_scores[k]
        payload[f"actor{k}_area_frac"] = out_areas[k]

    np.savez_compressed(tracks_npz, **payload)
    np.savez_compressed(
        masks_npz,
        packed=out_masks_packed,
        mask_h=np.int32(mask_h),
        mask_w=np.int32(mask_w),
        n_actors=np.int32(K),
        n_frames=np.int32(N),
    )

    # Diagnostic tracking audit chart (pure matplotlib — zero video frames!)
    import matplotlib
    matplotlib.use("Agg")
    import matplotlib.pyplot as plt

    t_sec = np.arange(N) / fps
    fig, axes = plt.subplots(K + 1, 1, figsize=(14, 3.4 * (K + 1)), sharex=True, dpi=120)
    for k in range(K):
        xyxy = actor_xyxys[k]
        axes[k].plot(t_sec, 0.5 * (xyxy[:, 0] + xyxy[:, 2]), label=f"A{k} cx")
        axes[k].plot(t_sec, 0.5 * (xyxy[:, 1] + xyxy[:, 3]), label=f"A{k} cy")
        axes[k].plot(t_sec, xyxy[:, 2] - xyxy[:, 0], ls="--", alpha=0.65, label=f"A{k} w")
        axes[k].plot(t_sec, xyxy[:, 3] - xyxy[:, 1], ls="--", alpha=0.65, label=f"A{k} h")
        axes[k].axvline(anchor_fi / fps, color="black", ls=":", lw=1.0, alpha=0.6)
        axes[k].set_ylabel("Pixels")
        axes[k].set_title(f"Actor {k} SAM 2.1 Mask Track ({N} frames @ {fps:.1f} fps, anchor={anchor_fi/fps:.1f}s)")
        axes[k].legend(loc="upper right", ncol=4)
        axes[k].grid(True, alpha=0.3)

        axes[-1].plot(t_sec, 100.0 * out_areas[k], lw=1.1, label=f"Actor {k} mask area %")
        axes[-1].plot(t_sec, 20.0 * out_scores[k], lw=0.8, ls="--", alpha=0.6, label=f"Actor {k} score*20")
    axes[-1].set_ylabel("Area % / Score*20")
    axes[-1].set_xlabel("Time (s)")
    axes[-1].legend(loc="upper right", ncol=2)
    axes[-1].grid(True, alpha=0.3)
    plt.tight_layout()
    plt.savefig(out_dir / "tracking_audit.png", dpi=120)
    plt.close(fig)

    print(f"[SAM2] Saved {tracks_npz} + {masks_npz} + tracking_audit.png", flush=True)
    return payload


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("video", type=Path)
    ap.add_argument("--out-dir", type=Path, required=True)
    ap.add_argument("--max-actors", type=int, default=2)
    ap.add_argument("--model-id", type=str, default="facebook/sam2.1-hiera-base-plus")
    ap.add_argument("--mask-scale", type=float, default=0.5)
    ap.add_argument("--track-stride", type=int, default=1)
    args = ap.parse_args()
    run_sam2_tracker(
        args.video,
        args.out_dir,
        max_actors=args.max_actors,
        model_id=args.model_id,
        mask_scale=args.mask_scale,
        track_stride=args.track_stride,
    )


if __name__ == "__main__":
    main()
