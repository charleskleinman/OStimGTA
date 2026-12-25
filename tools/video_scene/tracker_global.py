#!/usr/bin/env python3
"""M2 Global Track Re-Association & Cast Diagnostics (TZ Sections 06, 20).

Solves short-term tracker fragmentation (e.g. FeatPelvisTracker max_tskip=50 frames = 1.67s):
  - Aggregates L2-normalized Multi-HMR 2 SAM2.1 tracking embeddings per tracklet.
  - Merges non-overlapping tracklets with high appearance + spatial affinity into a single
    long-lived actor_id, preserving full merge history (`merged_track_ids`).
  - Emits `ID_AMBIGUOUS` diagnostics when two non-overlapping tracklets have moderate
    similarity so the user/review UI can inspect alternatives without silent slot swaps.
  - Detects out-of-frame lower-body chains and emits `SUPPORT_UNKNOWN` with candidates.
"""

from __future__ import annotations

from dataclasses import dataclass, field
from typing import Any, Dict, List, Optional, Tuple

import numpy as np

from .project import (
    DIAG_ID_AMBIGUOUS,
    DIAG_SUPPORT_UNKNOWN,
    VIS_OUT_OF_FRAME,
)

# Canonical leg/foot slot indices in OStimGTA 52-slot layout
LEG_SLOTS = (14, 15, 16, 17, 18, 19, 20, 21)
FOOT_SLOTS = (16, 17, 20, 21)


@dataclass
class TrackletSummary:
    track_id: int
    t_start: int
    t_end: int  # inclusive
    obs_count: int
    mean_conf: float
    mean_feat: np.ndarray        # (D,) L2-normalized
    start_pelvis: np.ndarray     # (3,)
    end_pelvis: np.ndarray       # (3,)
    merged_ids: List[int] = field(default_factory=list)


def _cosine_sim(a: np.ndarray, b: np.ndarray) -> float:
    na = float(np.linalg.norm(a))
    nb = float(np.linalg.norm(b))
    if na < 1e-8 or nb < 1e-8:
        return 0.0
    return float(np.dot(a, b) / (na * nb))


def reassociate_tracklets(
    shot_id: str,
    shot_obs: Dict[int, List[Tuple[Any, ...]]],
    track_feats: Dict[int, List[np.ndarray]],
    time_arr: np.ndarray,
    *,
    fps: float = 30.0,
    max_gap_s: float = 12.0,
    merge_cos_thresh: float = 0.72,
    near_pelvis_m: float = 0.65,
    near_cos_thresh: float = 0.58,
    ambiguous_cos_thresh: float = 0.45,
    consolidate_to_cast: bool = False,
) -> Tuple[Dict[int, List[Tuple[Any, ...]]], Dict[int, List[int]], List[Dict[str, Any]]]:
    """Globally stitch fragmented non-overlapping tracklets within a single shot.

    Returns:
      merged_obs:  dict mapping canonical track_id -> sorted list of observation tuples
      merge_map:   dict mapping canonical track_id -> list of original track_ids merged
      diagnostics: list of ID_AMBIGUOUS diagnostic dicts
    """
    if len(shot_obs) <= 1:
        merge_map = {tid: [tid] for tid in shot_obs}
        return dict(shot_obs), merge_map, []

    max_gap_frames = int(round(max_gap_s * fps))
    summaries: List[TrackletSummary] = []
    for tid, obs in shot_obs.items():
        if not obs:
            continue
        obs_sorted = sorted(obs, key=lambda x: x[0])
        feats = track_feats.get(tid) or []
        if feats:
            mf = np.mean(np.stack(feats, axis=0), axis=0).astype(np.float64)
            n = float(np.linalg.norm(mf))
            if n > 1e-8:
                mf /= n
        else:
            mf = np.zeros(1, dtype=np.float64)
        summaries.append(
            TrackletSummary(
                track_id=tid,
                t_start=int(obs_sorted[0][0]),
                t_end=int(obs_sorted[-1][0]),
                obs_count=len(obs_sorted),
                mean_conf=float(np.mean([o[1] for o in obs_sorted])),
                mean_feat=mf,
                start_pelvis=np.asarray(obs_sorted[0][2], dtype=np.float64),
                end_pelvis=np.asarray(obs_sorted[-1][2], dtype=np.float64),
                merged_ids=[tid],
            )
        )

    summaries.sort(key=lambda s: (s.t_start, -s.obs_count))
    merged_obs: Dict[int, List[Tuple[Any, ...]]] = {
        s.track_id: sorted(shot_obs[s.track_id], key=lambda x: x[0]) for s in summaries
    }
    diagnostics: List[Dict[str, Any]] = []

    # Greedy chronological stitching of non-overlapping tracklets
    active_chains: List[TrackletSummary] = []
    for cand in summaries:
        best_chain: Optional[TrackletSummary] = None
        best_score = -1.0
        best_cos = 0.0
        best_dist = 999.0
        best_gap = 0

        for chain in active_chains:
            gap = cand.t_start - chain.t_end
            if gap <= 0 or gap > max_gap_frames:
                continue  # overlapping in time or gap too long
            cos = _cosine_sim(chain.mean_feat, cand.mean_feat)
            dist = float(np.linalg.norm(cand.start_pelvis - chain.end_pelvis))
            # Combined affinity score
            score = cos - 0.12 * min(dist, 2.0) - 0.01 * (gap / fps)
            if score > best_score:
                best_score = score
                best_chain = chain
                best_cos = cos
                best_dist = dist
                best_gap = gap

        should_merge = False
        if best_chain is not None:
            if best_cos >= merge_cos_thresh:
                should_merge = True
            elif best_dist <= near_pelvis_m and best_cos >= near_cos_thresh:
                should_merge = True

        if should_merge and best_chain is not None:
            # Merge cand into best_chain
            dst_tid = best_chain.track_id
            src_tid = cand.track_id
            merged_obs[dst_tid].extend(merged_obs.pop(src_tid))
            merged_obs[dst_tid].sort(key=lambda x: x[0])
            total_n = best_chain.obs_count + cand.obs_count
            new_feat = (
                best_chain.mean_feat * best_chain.obs_count
                + cand.mean_feat * cand.obs_count
            ) / max(1, total_n)
            nf = float(np.linalg.norm(new_feat))
            if nf > 1e-8:
                new_feat /= nf
            best_chain.mean_feat = new_feat
            best_chain.t_end = cand.t_end
            best_chain.end_pelvis = cand.end_pelvis
            best_chain.obs_count = total_n
            best_chain.merged_ids.extend(cand.merged_ids)
        else:
            if best_chain is not None and best_cos >= ambiguous_cos_thresh:
                t0 = float(time_arr[min(best_chain.t_end, len(time_arr) - 1)])
                t1 = float(time_arr[min(cand.t_start, len(time_arr) - 1)])
                diagnostics.append({
                    "code": DIAG_ID_AMBIGUOUS,
                    "severity": "warning",
                    "shot_id": shot_id,
                    "span_s": [round(t0, 4), round(t1, 4)],
                    "message": (
                        f"Non-overlapping tracklets {best_chain.track_id} and {cand.track_id} "
                        f"separated by {best_gap / fps:.2f}s have moderate similarity "
                        f"(cos={best_cos:.3f}, pelvis_dist={best_dist:.2f}m)."
                    ),
                    "details": {
                        "track_a": best_chain.track_id,
                        "track_b": cand.track_id,
                        "cosine_sim": round(best_cos, 4),
                        "pelvis_dist_m": round(best_dist, 4),
                        "gap_s": round(best_gap / fps, 3),
                        "alternatives": ["merge_tracks", "keep_separate"],
                    },
                })
            active_chains.append(cand)

    # Phase 2 (optional, used in production pipeline): Cast-aware consolidation.
    # Prevents ghost duplicate clones when an actor is briefly occluded and the
    # short-term tracker spawns a new ID (e.g., 4 tracks in a 2-person shot).
    if consolidate_to_cast and len(active_chains) > 1:
        frame_counts: Dict[int, int] = {}
        for obs_list in merged_obs.values():
            for o in obs_list:
                ft = int(o[0])
                frame_counts[ft] = frame_counts.get(ft, 0) + 1
        if frame_counts:
            counts_arr = np.array(list(frame_counts.values()), dtype=np.float64)
            n_cast = max(1, int(round(float(np.percentile(counts_arr, 95)))))
        else:
            n_cast = 1

        if len(active_chains) > n_cast:
            # Sort by total observation count descending: top n_cast are primary cast slots
            active_chains.sort(key=lambda c: (c.obs_count, c.mean_conf), reverse=True)
            primaries = active_chains[:n_cast]
            extras = active_chains[n_cast:]

            for ext in extras:
                ext_frames = {int(o[0]) for o in merged_obs[ext.track_id]}
                best_p: Optional[TrackletSummary] = None
                best_score = -1e9
                for p in primaries:
                    p_frames = {int(o[0]) for o in merged_obs[p.track_id]}
                    overlap_ratio = len(ext_frames & p_frames) / max(1, len(ext_frames))
                    # Only merge into a primary slot that is mostly absent during ext's span
                    if overlap_ratio > 0.25:
                        continue
                    cos = _cosine_sim(p.mean_feat, ext.mean_feat)
                    # Spatial proximity between median pelvis positions
                    p_pelv = np.median(
                        np.stack([np.asarray(o[2], dtype=np.float64) for o in merged_obs[p.track_id]], axis=0),
                        axis=0,
                    )
                    e_pelv = np.median(
                        np.stack([np.asarray(o[2], dtype=np.float64) for o in merged_obs[ext.track_id]], axis=0),
                        axis=0,
                    )
                    dist = float(np.linalg.norm(p_pelv - e_pelv))
                    score = cos - 0.15 * min(dist, 2.0) - 1.5 * overlap_ratio
                    if score > best_score:
                        best_score = score
                        best_p = p

                ext_obs = merged_obs.pop(ext.track_id)
                if best_p is not None:
                    # Merge observations, keeping higher-confidence entry on any overlapping frame
                    by_frame: Dict[int, Tuple[Any, ...]] = {
                        int(o[0]): o for o in merged_obs[best_p.track_id]
                    }
                    for o in ext_obs:
                        ft = int(o[0])
                        if ft not in by_frame or float(o[1]) > float(by_frame[ft][1]):
                            by_frame[ft] = o
                    merged_obs[best_p.track_id] = [by_frame[k] for k in sorted(by_frame.keys())]
                    total_n = best_p.obs_count + ext.obs_count
                    nf_vec = (best_p.mean_feat * best_p.obs_count + ext.mean_feat * ext.obs_count) / max(1, total_n)
                    nf = float(np.linalg.norm(nf_vec))
                    if nf > 1e-8:
                        nf_vec /= nf
                    best_p.mean_feat = nf_vec
                    best_p.obs_count = len(merged_obs[best_p.track_id])
                    best_p.t_start = min(best_p.t_start, ext.t_start)
                    best_p.t_end = max(best_p.t_end, ext.t_end)
                    best_p.merged_ids.extend(ext.merged_ids)
                # If no non-overlapping primary exists, drop the ghost extra tracklet!
            active_chains = primaries

    merge_map = {c.track_id: c.merged_ids for c in active_chains}
    return merged_obs, merge_map, diagnostics


def check_lower_body_support(
    shot_id: str,
    actor_id: str,
    visibility_actor: np.ndarray,  # (T, 52) uint8
    span_s: List[float],
    oof_thresh: float = 0.75,
) -> Optional[Dict[str, Any]]:
    """Detect when an actor's feet/legs are out-of-frame for most of the shot (O02 / O04)."""
    if visibility_actor.size == 0:
        return None
    feet_vis = visibility_actor[:, FOOT_SLOTS]
    oof_ratio = float(np.mean(feet_vis == VIS_OUT_OF_FRAME))
    if oof_ratio < oof_thresh:
        return None
    return {
        "code": DIAG_SUPPORT_UNKNOWN,
        "severity": "warning",
        "shot_id": shot_id,
        "span_s": span_s,
        "message": (
            f"Actor {actor_id} feet are out_of_frame in {oof_ratio * 100:.1f}% of frames; "
            "lower-body support is synthesized."
        ),
        "details": {
            "actor_id": actor_id,
            "feet_out_of_frame_ratio": round(oof_ratio, 4),
            "candidates": ["standing_feet", "kneeling", "seated"],
        },
    }
