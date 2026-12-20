#!/usr/bin/env python3
"""
Fast GPU NMS-free Multi-Person Detector & Swap-Proof Hungarian Tracker (RT-DETR v2 R50)
producing GEM-X compatible `tracks.npz` + `tracking_audit.png`.

Why RT-DETR v2 instead of CPU YOLOX for 2-actor overlapping scenes:
  - End-to-end Transformer set prediction (NO greedy NMS suppressing overlapping partners!)
  - Batched FP16 on RTX 5080 (~150-250 fps -> 15,000 frames in ~60s instead of 90 min CPU!)
  - Persistent bidirectional Hungarian matching with HSV appearance + spatial + area continuity.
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
from scipy.optimize import linear_sum_assignment
from transformers import AutoImageProcessor, RTDetrV2ForObjectDetection

ENGINE_DIR = Path(r"Z:\GEMX_env\engine")
if str(ENGINE_DIR) not in sys.path:
    sys.path.insert(0, str(ENGINE_DIR))


def box_iou(a: np.ndarray, b: np.ndarray) -> float:
    ix1, iy1 = max(a[0], b[0]), max(a[1], b[1])
    ix2, iy2 = min(a[2], b[2]), min(a[3], b[3])
    inter = max(0.0, ix2 - ix1) * max(0.0, iy2 - iy1)
    aa = max(0.0, a[2] - a[0]) * max(0.0, a[3] - a[1])
    ab = max(0.0, b[2] - b[0]) * max(0.0, b[3] - b[1])
    return inter / (aa + ab - inter + 1e-6)


def dedup_boxes(boxes: np.ndarray, scores: np.ndarray, iou_thr: float = 0.85) -> tuple[np.ndarray, np.ndarray]:
    if len(boxes) <= 1:
        return boxes, scores
    order = np.argsort(-scores)
    keep = []
    for i in order:
        if all(box_iou(boxes[i], boxes[k]) < iou_thr for k in keep):
            keep.append(int(i))
    boxes, scores = boxes[keep], scores[keep]
    # Suppress union boxes: if a large box covers >= 80% of TWO distinct smaller boxes (with IoU < 0.72), drop the union box!
    if len(boxes) >= 3:
        areas = (boxes[:, 2] - boxes[:, 0]) * (boxes[:, 3] - boxes[:, 1])
        drop = set()
        for i in range(len(boxes)):
            covered = []
            for j in range(len(boxes)):
                if i == j or areas[j] >= 0.88 * areas[i]:
                    continue
                ix1, iy1 = max(boxes[i, 0], boxes[j, 0]), max(boxes[i, 1], boxes[j, 1])
                ix2, iy2 = min(boxes[i, 2], boxes[j, 2]), min(boxes[i, 3], boxes[j, 3])
                inter = max(0.0, ix2 - ix1) * max(0.0, iy2 - iy1)
                if inter / max(areas[j], 1.0) >= 0.82 and scores[j] >= 0.42:
                    covered.append(j)
            # Check if any pair in `covered` are genuinely distinct actors (IoU < 0.72)
            for a_idx in range(len(covered)):
                for b_idx in range(a_idx + 1, len(covered)):
                    if box_iou(boxes[covered[a_idx]], boxes[covered[b_idx]]) < 0.72:
                        drop.add(i)
                        break
                if i in drop:
                    break
        if drop and len(boxes) - len(drop) >= 2:
            keep2 = [i for i in range(len(boxes)) if i not in drop]
            boxes, scores = boxes[keep2], scores[keep2]
    return boxes, scores


def box_hsv_hist(rgb: np.ndarray, box: np.ndarray) -> np.ndarray:
    H, W = rgb.shape[:2]
    x1, y1, x2, y2 = [int(round(v)) for v in box[:4]]
    x1, y1 = max(0, min(W - 2, x1)), max(0, min(H - 2, y1))
    x2, y2 = max(x1 + 2, min(W, x2)), max(y1 + 2, min(H, y2))
    dx, dy = int(0.15 * (x2 - x1)), int(0.15 * (y2 - y1))
    crop = rgb[y1 + dy : max(y1 + dy + 2, y2 - dy), x1 + dx : max(x1 + dx + 2, x2 - dx)]
    hsv = cv2.cvtColor(crop, cv2.COLOR_RGB2HSV)
    hist = cv2.calcHist([hsv], [0, 1], None, [16, 16], [0, 180, 0, 256]).flatten()
    n = float(np.linalg.norm(hist))
    return (hist / n).astype(np.float32) if n > 1e-6 else np.zeros(256, dtype=np.float32)


def track_video_rtdetr(
    video_path: Path,
    out_dir: Path,
    *,
    max_actors: int = 2,
    stride: int = 1,
    batch_size: int = 32,
    score_thr: float = 0.35,
) -> Path:
    from gem.common.detectors.tracks import smooth_boxes, square_crops

    out_dir.mkdir(parents=True, exist_ok=True)
    tracks_npz = out_dir / "tracks.npz"

    cap = cv2.VideoCapture(str(video_path))
    N = int(cap.get(cv2.CAP_PROP_FRAME_COUNT))
    W = int(cap.get(cv2.CAP_PROP_FRAME_WIDTH))
    H = int(cap.get(cv2.CAP_PROP_FRAME_HEIGHT))
    fps = float(cap.get(cv2.CAP_PROP_FPS) or 30.0)

    print(f"[RT-DETR] Loading PekingU/rtdetr_v2_r50vd on CUDA (batch={batch_size}, stride={stride})...", flush=True)
    t0 = time.monotonic()
    processor = AutoImageProcessor.from_pretrained("PekingU/rtdetr_v2_r50vd")
    model = RTDetrV2ForObjectDetection.from_pretrained("PekingU/rtdetr_v2_r50vd").to("cuda").eval()

    sample_ids = list(range(0, N, stride))
    if sample_ids[-1] != N - 1:
        sample_ids.append(N - 1)
    sample_set = set(sample_ids)

    results = {}
    buf_ids, buf_rgbs = [], []

    def flush_batch():
        if not buf_rgbs:
            return
        inputs = processor(images=buf_rgbs, return_tensors="pt")
        inputs = {k: v.to("cuda") for k, v in inputs.items()}
        with torch.inference_mode(), torch.autocast("cuda", dtype=torch.float16):
            outputs = model(**inputs)
        target_sizes = torch.tensor([[H, W]] * len(buf_rgbs), device="cuda")
        dets = processor.post_process_object_detection(outputs, target_sizes=target_sizes, threshold=score_thr)
        for fi, rgb, det in zip(buf_ids, buf_rgbs, dets):
            labels = det["labels"].cpu().numpy()
            keep_p = (labels == 0)  # COCO class 0 = person
            boxes = det["boxes"].cpu().numpy()[keep_p].astype(np.float32)
            scores = det["scores"].cpu().numpy()[keep_p].astype(np.float32)
            if len(boxes):
                boxes[:, [0, 2]] = np.clip(boxes[:, [0, 2]], 0, W - 1)
                boxes[:, [1, 3]] = np.clip(boxes[:, [1, 3]], 0, H - 1)
                valid = ((boxes[:, 2] - boxes[:, 0]) > 15) & ((boxes[:, 3] - boxes[:, 1]) > 15)
                boxes, scores = boxes[valid], scores[valid]
                boxes, scores = dedup_boxes(boxes, scores, iou_thr=0.88)
            hists = np.stack([box_hsv_hist(rgb, b) for b in boxes], axis=0) if len(boxes) else np.zeros((0, 256), np.float32)
            results[fi] = (boxes, scores, hists)
        buf_ids.clear()
        buf_rgbs.clear()

    fi = 0
    while True:
        ok, bgr = cap.read()
        if not ok or fi >= N:
            break
        if fi in sample_set:
            buf_ids.append(fi)
            buf_rgbs.append(cv2.cvtColor(bgr, cv2.COLOR_BGR2RGB))
            if len(buf_rgbs) >= batch_size:
                flush_batch()
                if len(results) % 1000 < batch_size:
                    dt = time.monotonic() - t0
                    print(f"  RT-DETR: {len(results)}/{len(sample_ids)} ({len(results)/max(0.1,dt):.1f} fps)", flush=True)
        fi += 1
    flush_batch()
    cap.release()
    del model, processor
    gc.collect()
    torch.cuda.empty_cache()

    counts = [len(results[i][0]) for i in sample_ids if i in results]
    multi_frames = sum(1 for c in counts if c >= 2)
    print(
        f"[RT-DETR] Done in {time.monotonic()-t0:.1f}s | count dist: "
        f"0:{counts.count(0)}, 1:{counts.count(1)}, 2:{counts.count(2)}, 3+:{sum(1 for c in counts if c>=3)}",
        flush=True,
    )

    valid_ids = [i for i in sample_ids if i in results]
    want_two = (max_actors >= 2) and (multi_frames >= max(5, int(0.08 * len(valid_ids))))
    K = 2 if want_two else 1
    diag = math.hypot(W, H)

    # Pick cleanest anchor frame (2 well-separated high-confidence actors)
    anchor_pos, anchor_boxes, anchor_hists = 0, None, None
    best_sc = -1.0
    for idx_pos, f_i in enumerate(valid_ids):
        b, s, h = results[f_i]
        if len(b) >= K:
            top = np.argsort(-s)[:K]
            sc = float(np.sum(s[top]))
            if K == 2:
                iou01 = box_iou(b[top[0]], b[top[1]])
                c0 = 0.5 * (b[top[0], :2] + b[top[0], 2:])
                c1 = 0.5 * (b[top[1], :2] + b[top[1], 2:])
                sc += 0.6 * float(np.linalg.norm(c0 - c1)) / diag - 0.5 * iou01
            if sc > best_sc:
                best_sc = sc
                anchor_pos = idx_pos
                sel = sorted(top.tolist(), key=lambda j: (b[j, 0] + b[j, 2]) * 0.5)
                anchor_boxes = [b[j].copy() for j in sel]
                anchor_hists = [h[j].copy() for j in sel]

    assert anchor_boxes is not None, "No person detected in video!"
    print(f"  Anchor frame: f={valid_ids[anchor_pos]} ({valid_ids[anchor_pos]/fps:.1f}s), K={K}", flush=True)

    obs = [{} for _ in range(K)]  # obs[k][fi] = (box, score)

    def run_pass(indices_seq):
        last_box = [b.copy() for b in anchor_boxes]
        ema_hist = [h.copy() for h in anchor_hists]
        for f_i in indices_seq:
            b, s, h = results[f_i]
            if len(b) == 0:
                continue
            top = np.argsort(-s)[:4]
            b, s, h = b[top], s[top], h[top]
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
                    iou = box_iou(lb, cb)
                    cdist = float(np.linalg.norm(cc - lc)) / diag
                    size_pen = abs(math.log(max(0.2, (cw * ch_) / (lw * lh_))))
                    app_dist = 1.0 - float(np.dot(ema_hist[k], h[m]))
                    cost[k, m] = 1.8 * cdist + 1.1 * (1.0 - iou) + 1.35 * size_pen + 0.85 * app_dist - 0.15 * float(s[m])
            r_ind, c_ind = linear_sum_assignment(cost)
            for k, m in zip(r_ind, c_ind):
                if cost[k, m] > 1.45:
                    continue
                obs[k][f_i] = (b[m].copy(), float(s[m]))
                last_box[k] = 0.55 * b[m] + 0.45 * last_box[k]
                nh = 0.94 * ema_hist[k] + 0.06 * h[m]
                nrm = float(np.linalg.norm(nh))
                if nrm > 1e-6:
                    ema_hist[k] = (nh / nrm).astype(np.float32)

    # Bidirectional pass from cleanest anchor frame!
    run_pass(valid_ids[anchor_pos:])
    if anchor_pos > 0:
        run_pass(list(reversed(valid_ids[: anchor_pos + 1])))

    all_t = np.arange(N, dtype=np.int32)
    payload = {
        "n_frames": np.int32(N),
        "width": np.int32(W),
        "height": np.int32(H),
        "fps": np.float32(fps),
        "multi_count_frames": np.int32(multi_frames),
    }
    actor_xyxys, actor_scores = [], []
    for k in range(K):
        if len(obs[k]) < max(3, int(0.05 * len(valid_ids))):
            continue
        ts = np.array(sorted(obs[k].keys()), dtype=np.int32)
        bxs = np.stack([obs[k][t][0] for t in ts], axis=0).astype(np.float32)
        scs = np.array([obs[k][t][1] for t in ts], dtype=np.float32)
        from scipy.ndimage import median_filter
        full_xyxy = np.stack([np.interp(all_t, ts, bxs[:, c]) for c in range(4)], axis=1).astype(np.float32)
        # Remove single-frame detector box-size flickers via temporal median filter (15 frames = 0.5s)
        if N >= 15:
            for c in range(4):
                full_xyxy[:, c] = median_filter(full_xyxy[:, c], size=15, mode="nearest")
        full_xyxy[:, [0, 2]] = np.clip(full_xyxy[:, [0, 2]], 0, W - 1)
        full_xyxy[:, [1, 3]] = np.clip(full_xyxy[:, [1, 3]], 0, H - 1)
        full_sc = np.interp(all_t, ts, scs).astype(np.float32)
        ai = len(actor_xyxys)
        actor_xyxys.append(full_xyxy)
        actor_scores.append(full_sc)
        payload[f"actor{ai}_xyxy"] = full_xyxy
        payload[f"actor{ai}_xys"] = square_crops(smooth_boxes(full_xyxy, window=5), enlarge=1.2).astype(np.float32)
        payload[f"actor{ai}_scores"] = full_sc
        print(f"  Actor {ai}: observed {len(ts)}/{len(valid_ids)} frames ({100*len(ts)/len(valid_ids):.1f}%), mean_conf={scs.mean():.2f}", flush=True)

    payload["num_actors"] = np.int32(len(actor_xyxys))
    payload["has_second"] = np.bool_(len(actor_xyxys) >= 2)
    np.savez_compressed(tracks_npz, **payload)

    # Pure matplotlib diagnostic plot (zero video pixels)
    import matplotlib
    matplotlib.use("Agg")
    import matplotlib.pyplot as plt

    t_sec = all_t / fps
    fig, axes = plt.subplots(len(actor_xyxys) + 1, 1, figsize=(14, 3.2 * (len(actor_xyxys) + 1)), sharex=True, dpi=120)
    for ai, (xyxy, sc) in enumerate(zip(actor_xyxys, actor_scores)):
        axes[ai].plot(t_sec, 0.5 * (xyxy[:, 0] + xyxy[:, 2]), label=f"A{ai} cx")
        axes[ai].plot(t_sec, 0.5 * (xyxy[:, 1] + xyxy[:, 3]), label=f"A{ai} cy")
        axes[ai].plot(t_sec, xyxy[:, 2] - xyxy[:, 0], ls="--", alpha=0.6, label=f"A{ai} w")
        axes[ai].plot(t_sec, xyxy[:, 3] - xyxy[:, 1], ls="--", alpha=0.6, label=f"A{ai} h")
        axes[ai].set_ylabel("Pixels")
        axes[ai].set_title(f"Actor {ai} RT-DETR Track ({N} frames @ {fps:.1f} fps)")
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
    print(f"[RT-DETR] Saved {tracks_npz} + tracking_audit.png", flush=True)
    return tracks_npz


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("video", type=Path)
    ap.add_argument("--out-dir", type=Path, required=True)
    ap.add_argument("--max-actors", type=int, default=2)
    ap.add_argument("--stride", type=int, default=1)
    ap.add_argument("--batch-size", type=int, default=32)
    ap.add_argument("--score-thr", type=float, default=0.35)
    args = ap.parse_args()
    track_video_rtdetr(
        args.video, args.out_dir,
        max_actors=args.max_actors, stride=args.stride,
        batch_size=args.batch_size, score_thr=args.score_thr,
    )


if __name__ == "__main__":
    main()
