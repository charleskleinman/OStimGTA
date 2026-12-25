#!/usr/bin/env python3
"""M1+M2 Video-to-Scene Analysis Pipeline (`tools/video_scene/pipeline.py`).

Uses Multi-HMR 2 + Anny + FeatPelvisTracker (Section 04 primary model) + M2 modules:
  1. Ingest video with monotonic PTS -> 30 Hz mapping and shot cut detection.
  2. Run per-shot multi-person 3D pose/shape/camera recovery & identity tracking.
  3. M2 BackgroundCameraEstimator: static vs moving camera + CAMERA_UNCERTAIN.
  4. M2 Global tracklet re-association (`reassociate_tracklets`) + ID_AMBIGUOUS + SUPPORT_UNKNOWN.
  5. Retarget all active actors in a single shared world coordinate frame (Section 13).
  6. M2 Cast-change segmentation & periodic loop discovery (`segments.py`) + OStimPeak.
  7. Persist staged project artifacts with resume-on-interrupt support and VRAM/RAM profiling.
"""

from __future__ import annotations

import gc
import time
from pathlib import Path
from typing import Any, Dict, List, Optional, Tuple

import numpy as np
import psutil
import torch
from scipy.spatial.transform import Rotation

from .body_shape import aggregate_body_profile, refine_group_body_profiles
from .camera import BackgroundCameraEstimator
from .contacts import detect_shot_contacts
from .ingest import (
    ShotSpan,
    ingest_video,
    iter_video_frames_30hz,
    serialize_ingest,
)
from .project import (
    DIAG_CAST_OVERFLOW,
    DIAG_NO_PERSON,
    PROV_INFERRED,
    PROV_SYNTHESIZED,
    VIS_OUT_OF_FRAME,
    VIS_UNCERTAIN,
    VIS_VISIBLE,
    VideoSceneProject,
)
from .retarget import (
    ANNY_TO_OSTIM_52_VERSION,
    C_CAM_TO_WORLD,
    align_group_to_stage,
    convert_anny_frame_to_ostim,
    interpolate_and_smooth_track,
    resolve_anny_slot_indices,
)
from .segments import (
    find_best_loop_window,
    segment_shot_by_cast_and_duration,
)
from .solver import refine_shot_contacts
from .stabilizer import stabilize_shot_motion
from .tracker_global import (
    check_lower_body_support,
    reassociate_tracklets,
)

REPO_ROOT = Path(__file__).resolve().parents[2]
DEFAULT_CHECKPOINT = REPO_ROOT / "local" / "checkpoints" / "multihmr2.pt"


def _detect_periodic_peaks(
    root_pos: np.ndarray,   # (T, 3)
    fps: float = 30.0,
    min_period_s: float = 0.45,
) -> List[Dict[str, Any]]:
    """Detect rhythmic motion peaks on the lead actor's pelvis trajectory -> OStimPeak."""
    T = root_pos.shape[0]
    if T < int(fps * 1.0):
        return []
    centered = root_pos - np.mean(root_pos, axis=0, keepdims=True)
    var = np.var(centered, axis=0)
    axis = int(np.argmax(var))
    sig = centered[:, axis]
    amp = float(np.percentile(sig, 95) - np.percentile(sig, 5))
    if amp < 0.03:
        return []

    min_dist = max(3, int(round(min_period_s * fps)))
    peaks: List[int] = []
    thresh = float(np.percentile(sig, 75))
    for i in range(1, T - 1):
        if sig[i] > thresh and sig[i] >= sig[i - 1] and sig[i] > sig[i + 1]:
            if not peaks or (i - peaks[-1]) >= min_dist:
                peaks.append(i)
            elif sig[i] > sig[peaks[-1]]:
                peaks[-1] = i

    return [{"time": round(float(i / fps), 4), "text": "OStimPeak"} for i in peaks if i > 0]


def _check_loop_seam(root_pos_all: np.ndarray, q_deltas_all: np.ndarray) -> Tuple[bool, float, float]:
    if root_pos_all.shape[0] < 30 or root_pos_all.shape[1] == 0:
        return False, 999.0, 180.0
    root_gap_m = float(np.max(np.linalg.norm(root_pos_all[-1] - root_pos_all[0], axis=-1)))
    dots = np.abs(np.sum(q_deltas_all[-1, :, 0, :] * q_deltas_all[0, :, 0, :], axis=-1))
    dots = np.clip(dots, 0.0, 1.0)
    ang_deg = float(np.max(2.0 * np.degrees(np.arccos(dots))))
    is_loop = (root_gap_m <= 0.06 and ang_deg <= 12.0)
    return is_loop, round(root_gap_m, 4), round(ang_deg, 2)


def _apply_camera_rotation_compensation(
    root_pos_all: np.ndarray,   # (T, A, 3) OStimGTA world
    q_deltas_all: np.ndarray,   # (T, A, 52, 4) xyzw
    Tcw_cam: np.ndarray,        # (T, 4, 4) OpenCV camera R_cw(t)
) -> Tuple[np.ndarray, np.ndarray]:
    """Undo estimated camera rotation R_cw(t) in OStimGTA world coordinates (T10)."""
    T, A, _ = root_pos_all.shape
    rp_out = root_pos_all.copy()
    qd_out = q_deltas_all.copy()
    for t in range(T):
        # Camera->world rotation in OStimGTA basis: R_wc_world = C @ R_cw^T @ C^T
        R_cw = Tcw_cam[t, :3, :3].astype(np.float64)
        R_wc_w = C_CAM_TO_WORLD @ R_cw.T @ C_CAM_TO_WORLD.T
        if np.allclose(R_wc_w, np.eye(3), atol=1e-5):
            continue
        q_wc = Rotation.from_matrix(R_wc_w).as_quat()  # xyzw
        r_wc = Rotation.from_quat(q_wc)
        for a in range(A):
            rp_out[t, a] = R_wc_w @ rp_out[t, a]
            qd_out[t, a] = (r_wc * Rotation.from_quat(qd_out[t, a])).as_quat()
    return rp_out, qd_out


def analyze_video(
    video_path: str | Path,
    project_dir: str | Path,
    *,
    profile: str = "local16",
    start_s: float = 0.0,
    end_s: Optional[float] = None,
    detect_cuts: bool = True,
    conf_thresh: float = 0.40,
    dist_thresh_nms: float = 0.25,
    max_shots: Optional[int] = None,
    frame_stride: int = 1,
    lowres: bool = False,
    batch_size: int = 8,
    refine_2d_depth: bool = True,
    checkpoint: Optional[str | Path] = None,
    resume: bool = True,
    max_segment_s: float = 60.0,
) -> Dict[str, Any]:
    """Run M1+M2 analysis on a video and write a resumable `VideoSceneProject`."""
    t_wall_start = time.perf_counter()
    proc = psutil.Process()
    peak_ram_gb = proc.memory_info().rss / (1024 ** 3)

    ckpt_path = Path(checkpoint).resolve() if checkpoint else DEFAULT_CHECKPOINT
    if not ckpt_path.is_file():
        raise FileNotFoundError(
            f"Multi-HMR 2 checkpoint not found at {ckpt_path}. "
            "Download multihmr2.pt to local/checkpoints/multihmr2.pt first."
        )

    # 1. Ingest video & detect shot boundaries
    t_ing0 = time.perf_counter()
    meta, timeline = ingest_video(
        video_path,
        target_fps=30.0,
        start_s=start_s,
        end_s=end_s,
        detect_cuts=detect_cuts,
    )
    ingest_s = time.perf_counter() - t_ing0

    project = VideoSceneProject(project_dir)
    ingest_ser = serialize_ingest(meta, timeline)
    project.init_project(
        repo_root=REPO_ROOT,
        ingest_data=ingest_ser,
        profile=profile,
        models={
            "hmr_tracker": {
                "name": "Multi-HMR 2 + Anny + FeatPelvisTracker + M2 GlobalStitch",
                "checkpoint": str(ckpt_path),
                "retarget_map": ANNY_TO_OSTIM_52_VERSION,
                "lowres": bool(lowres),
            },
            "camera": {"name": "BackgroundCameraEstimator (LK optical flow)"},
        },
        params={
            "start_s": start_s,
            "end_s": end_s,
            "detect_cuts": detect_cuts,
            "conf_thresh": conf_thresh,
            "dist_thresh_nms": dist_thresh_nms,
            "frame_stride": max(1, int(frame_stride)),
            "max_shots": max_shots,
            "max_segment_s": float(max_segment_s),
        },
    )

    # 2. Load Multi-HMR 2 on CUDA (or CPU if profile == 'cpu')
    from multihmr2.api import InferenceSession
    from multihmr2.tracker import FeatPelvisTracker

    device = "cpu" if profile == "cpu" else ("cuda" if torch.cuda.is_available() else "cpu")
    t_load0 = time.perf_counter()
    session = InferenceSession(ckpt_path, device=device, compile_model=False)
    model_load_s = time.perf_counter() - t_load0

    if torch.cuda.is_available():
        torch.cuda.reset_peak_memory_stats()

    bm = session.model.full_body_decoder.body_model
    anny_labels = list(bm.bone_labels)
    anny_phenotype_labels = list(getattr(bm, "phenotype_labels", []))
    slot_ids, anny_indices = resolve_anny_slot_indices(anny_labels)

    shots_to_run: List[ShotSpan] = timeline.shots[:max_shots] if max_shots else timeline.shots
    shot_by_end = {s.end_idx_30hz: s for s in shots_to_run}
    shot_lookup = {}
    for s in shots_to_run:
        for i in range(s.start_idx_30hz, s.end_idx_30hz):
            shot_lookup[i] = s

    pending_shots = []
    for s in shots_to_run:
        if resume and project.motion_path(s.shot_id).is_file() and project.track_path(s.shot_id).is_file():
            continue
        pending_shots.append(s)
    pending_ids = {s.shot_id for s in pending_shots}

    cur_shot: Optional[ShotSpan] = None
    tracker = FeatPelvisTracker()
    cam_est = BackgroundCameraEstimator()
    shot_K: List[np.ndarray] = []
    shot_times: List[float] = []
    shot_obs: Dict[int, List[Tuple[int, float, np.ndarray, np.ndarray, np.ndarray, np.ndarray]]] = {}
    shot_feats: Dict[int, List[np.ndarray]] = {}
    shot_shapes: Dict[int, List[np.ndarray]] = {}
    shot_summaries: List[Dict[str, Any]] = []
    diagnostics: List[Dict[str, Any]] = []

    stride = max(1, int(frame_stride))
    frames_inferred = 0

    def finalize_shot(shot: ShotSpan) -> None:
        nonlocal peak_ram_gb
        T = len(shot_times)
        if T == 0:
            return
        K_arr = np.stack(shot_K, axis=0).astype(np.float32)
        time_arr = np.array(shot_times, dtype=np.float64)

        # M2: Finalize camera track
        cam_res = cam_est.finalize(shot.shot_id, [shot.start_s, shot.end_s])
        Tcw_arr = cam_res.Tcw
        if cam_res.diagnostic is not None:
            diagnostics.append(cam_res.diagnostic)

        # M2: Global tracklet re-association across non-overlapping gaps + cast-cap consolidation
        stitched_obs, merge_map, id_diags = reassociate_tracklets(
            shot.shot_id,
            shot_obs,
            shot_feats,
            time_arr,
            fps=timeline.target_fps,
            consolidate_to_cast=True,
        )
        diagnostics.extend(id_diags)

        # Filter active tracks: must appear in at least max(2, 8% of inferred frames)
        min_obs = max(2, int(round(max(1, T / stride) * 0.08)))
        ranked_tracks = sorted(
            stitched_obs.items(),
            key=lambda kv: (len(kv[1]), float(np.mean([o[1] for o in kv[1]]))),
            reverse=True,
        )
        kept = [(tid, obs) for tid, obs in ranked_tracks if len(obs) >= min_obs]
        if not kept and ranked_tracks:
            kept = [ranked_tracks[0]]

        num_actors = len(kept)
        if num_actors == 0:
            diagnostics.append({
                "code": DIAG_NO_PERSON,
                "severity": "warning",
                "shot_id": shot.shot_id,
                "span_s": [shot.start_s, shot.end_s],
                "message": "No persons detected in shot.",
            })
            project.save_shot_tracks(shot.shot_id, {
                "shot_id": shot.shot_id,
                "num_frames": T,
                "camera_mode": cam_res.mode,
                "active_actors": [],
                "segments": [],
                "mean_confidence": 0.0,
                "is_looping": False,
                "annotations": [],
                "actions": [],
            })
            project.save_shot_motion(shot.shot_id, {
                "time_s": time_arr,
                "K": K_arr,
                "Tcw": Tcw_arr,
                "oanim_slot_ids": slot_ids,
                "oanim_root_pos": np.zeros((T, 0, 3), dtype=np.float32),
                "oanim_root_rot": np.zeros((T, 0, 4), dtype=np.float32),
                "oanim_spine0_off": np.zeros((T, 0, 3), dtype=np.float32),
                "oanim_q_deltas": np.zeros((T, 0, 52, 4), dtype=np.float32),
                "observed_masks": np.zeros((T, 0), dtype=bool),
            })
            shot_summaries.append({"shot_id": shot.shot_id, "frames": T, "actors": 0, "camera": cam_res.mode})
            return

        if num_actors > 8:
            diagnostics.append({
                "code": DIAG_CAST_OVERFLOW,
                "severity": "warning",
                "shot_id": shot.shot_id,
                "span_s": [shot.start_s, shot.end_s],
                "message": f"{num_actors} active tracks exceed OStimGTA 8-actor limit.",
            })

        root_pos_all = np.zeros((T, num_actors, 3), dtype=np.float64)
        root_rot_all = np.zeros((T, num_actors, 4), dtype=np.float64)
        spine0_off_all = np.zeros((T, num_actors, 3), dtype=np.float64)
        q_deltas_all = np.zeros((T, num_actors, 52, 4), dtype=np.float64)
        joints_w_all = np.full((T, num_actors, 52, 3), np.nan, dtype=np.float32)
        visibility_all = np.full((T, num_actors, 52), VIS_UNCERTAIN, dtype=np.uint8)
        provenance_all = np.full((T, num_actors, 52), PROV_SYNTHESIZED, dtype=np.uint8)
        confidence_all = np.zeros((T, num_actors), dtype=np.float32)
        observed_masks = np.zeros((T, num_actors), dtype=bool)

        active_actors_meta: List[Dict[str, Any]] = []
        all_confs: List[float] = []

        for a_idx, (tid, obs_list) in enumerate(kept):
            valid_mask = np.zeros(T, dtype=bool)
            raw_root = np.zeros((T, 3), dtype=np.float64)
            raw_qd = np.zeros((T, 52, 4), dtype=np.float64)
            raw_qd[:, :, 3] = 1.0

            obs_confs = []
            for local_t, conf, r_w, qd, j3d_w, j_vis in obs_list:
                valid_mask[local_t] = True
                raw_root[local_t] = r_w
                raw_qd[local_t] = qd
                joints_w_all[local_t, a_idx] = j3d_w
                visibility_all[local_t, a_idx] = j_vis
                provenance_all[local_t, a_idx] = PROV_INFERRED
                confidence_all[local_t, a_idx] = conf
                obs_confs.append(conf)

            observed_masks[:, a_idx] = valid_mask
            rp, rr, s0, qd_f = interpolate_and_smooth_track(
                valid_mask, raw_root, raw_qd, smooth_sigma_frames=1.0
            )
            root_pos_all[:, a_idx, :] = rp
            root_rot_all[:, a_idx, :] = rr
            spine0_off_all[:, a_idx, :] = s0
            q_deltas_all[:, a_idx, :, :] = qd_f

            mean_c = float(np.mean(obs_confs)) if obs_confs else 0.0
            all_confs.append(mean_c)
            t_indices = [o[0] for o in obs_list]
            actor_id = f"a{a_idx + 1:02d}"
            span = [round(float(time_arr[min(t_indices)]), 4), round(float(time_arr[max(t_indices)]), 4)]

            # M2: Check if lower body/feet are out-of-frame (SUPPORT_UNKNOWN)
            sup_diag = check_lower_body_support(
                shot.shot_id, actor_id, visibility_all[valid_mask, a_idx, :], span
            )
            if sup_diag is not None:
                diagnostics.append(sup_diag)

            # Aggregate video-inferred body complexion (Anny phenotype + metric anthropometry)
            merged_tids = [int(m) for m in merge_map.get(tid, [tid])]
            actor_shapes: List[np.ndarray] = []
            for mtid in merged_tids:
                actor_shapes.extend(shot_shapes.get(mtid, []))
            body_profile = aggregate_body_profile(
                actor_shapes,
                anny_phenotype_labels,
                joints_w=joints_w_all[valid_mask, a_idx, :, :],
            )

            active_actors_meta.append({
                "actor_id": actor_id,
                "track_id": int(tid),
                "merged_track_ids": merged_tids,
                "motion_index": a_idx,
                "observed_frames": len(obs_list),
                "coverage": round(len(obs_list) / max(1.0, T / stride), 4),
                "span_s": span,
                "mean_confidence": round(mean_c, 4),
                "lower_body_synthesized": sup_diag is not None,
                "intendedSex": None,
                "body_profile": body_profile,
            })

        # Relative pair refinement so male/female builds separate cleanly
        refine_group_body_profiles([a["body_profile"] for a in active_actors_meta])

        # GPU 2D-Pose (ViTPose-Huge) + Depth (Depth-Anything-V2-Large) 3D refinement
        refine_metrics: Dict[str, Any] = {"refined": False}
        if refine_2d_depth and device == "cuda" and num_actors > 0:
            from .refiner_gpu import DepthPoseRefiner

            if not hasattr(finalize_shot, "_gpu_refiner"):
                finalize_shot._gpu_refiner = DepthPoseRefiner(device=device)  # type: ignore[attr-defined]
            root_pos_all, q_deltas_all, refine_metrics = finalize_shot._gpu_refiner.refine_shot_sequence(  # type: ignore[attr-defined]
                video_path=str(video_path),
                time_arr=time_arr,
                K_raw_arr=K_arr,
                root_pos_all=root_pos_all,
                q_deltas_all=q_deltas_all,
                actor_profiles=[a["body_profile"] for a in active_actors_meta],
                stride=max(3, stride),
                batch_size=12,
                window_size=180,
                iters=150,
            )
            root_rot_all = q_deltas_all[:, :, 0, :].copy()

        # M2: Apply camera rotation compensation if camera is moving
        if cam_res.mode == "moving":
            root_pos_all, q_deltas_all = _apply_camera_rotation_compensation(
                root_pos_all, q_deltas_all, Tcw_arr
            )
            root_rot_all = q_deltas_all[:, :, 0, :].copy()

        # Align entire group ONCE to stage origin/floor (Section 13)
        root_pos_aligned, stage_shift = align_group_to_stage(root_pos_all, joints_w_all)
        if np.any(np.isfinite(joints_w_all)):
            joints_w_all = joints_w_all + stage_shift.astype(np.float32)[None, None, None, :]

        # Physical stage stabilization: remove depth drift & suppress monocular leg jitter
        root_pos_aligned, root_rot_all, q_deltas_all, stab_metrics = stabilize_shot_motion(
            root_pos_aligned,
            spine0_off_all,
            q_deltas_all,
            fps=timeline.target_fps,
        )

        # M3: Local-frame contact detection & 2-bone IK contact refinement (Sections 08 & 09)
        actor_ids_list = [a["actor_id"] for a in active_actors_meta]
        shot_contacts, partner_boundaries = detect_shot_contacts(
            shot.shot_id,
            time_arr,
            root_pos_aligned,
            spine0_off_all,
            q_deltas_all,
            actor_ids_list,
            visibility_all=visibility_all,
            fps=timeline.target_fps,
        )
        q_deltas_all, solver_metrics = refine_shot_contacts(
            root_pos_aligned,
            spine0_off_all,
            q_deltas_all,
            shot_contacts,
        )
        root_rot_all = q_deltas_all[:, :, 0, :].copy()

        is_loop, root_gap_m, ang_gap_deg = _check_loop_seam(root_pos_aligned, q_deltas_all)
        annotations = _detect_periodic_peaks(root_pos_aligned[:, 0, :], fps=timeline.target_fps)

        # M2 + M3: Cast-change segmentation & per-segment loop discovery
        seg_spans = segment_shot_by_cast_and_duration(
            observed_masks,
            fps=timeline.target_fps,
            min_segment_s=2.0,
            max_segment_s=max_segment_s,
            hysteresis_s=max(1.5, stride * 2.0 / timeline.target_fps),
        )
        segments_meta: List[Dict[str, Any]] = []
        for si, (s0, s1, cast_idxs) in enumerate(seg_spans):
            seg_rp = root_pos_aligned[s0:s1, cast_idxs, :]
            seg_qd = q_deltas_all[s0:s1, cast_idxs, :, :]
            loop_win = find_best_loop_window(seg_rp, seg_qd, fps=timeline.target_fps)
            seg_entry: Dict[str, Any] = {
                "seg_id": f"seg{si + 1:02d}",
                "start_frame": int(s0),
                "end_frame": int(s1),
                "duration_s": round(float((s1 - s0 - 1) / timeline.target_fps), 4),
                "actor_indices": [int(i) for i in cast_idxs],
                "loop_window": None,
            }
            if loop_win is not None:
                li0, li1, l_rg, l_pd = loop_win
                seg_entry["loop_window"] = {
                    "rel_start_frame": int(li0),
                    "rel_end_frame": int(li1),
                    "abs_start_frame": int(s0 + li0),
                    "abs_end_frame": int(s0 + li1),
                    "duration_s": round(float((li1 - li0 - 1) / timeline.target_fps), 4),
                    "raw_root_gap_m": round(float(l_rg), 4),
                    "raw_pelvis_deg": round(float(l_pd), 2),
                }
            segments_meta.append(seg_entry)

        project.save_shot_tracks(shot.shot_id, {
            "shot_id": shot.shot_id,
            "num_frames": T,
            "start_s": shot.start_s,
            "end_s": shot.end_s,
            "camera_mode": cam_res.mode,
            "camera_median_bg_flow_px": cam_res.median_bg_flow_px,
            "camera_valid_frame_ratio": cam_res.valid_frame_ratio,
            "stage_shift_m": [round(float(x), 4) for x in stage_shift],
            "active_actors": active_actors_meta,
            "segments": segments_meta,
            "contacts": shot_contacts,
            "partner_change_boundaries": partner_boundaries,
            "solver_metrics": solver_metrics,
            "stabilizer_metrics": stab_metrics,
            "mean_confidence": round(float(np.mean(all_confs)), 4) if all_confs else 0.0,
            "is_looping": is_loop,
            "seam_root_gap_m": root_gap_m,
            "seam_pelvis_deg": ang_gap_deg,
            "annotations": annotations,
            "actions": [],
        })

        project.save_shot_motion(shot.shot_id, {
            "time_s": time_arr,
            "K": K_arr,
            "Tcw": Tcw_arr,
            "oanim_slot_ids": slot_ids,
            "oanim_root_pos": root_pos_aligned.astype(np.float32),
            "oanim_root_rot": root_rot_all.astype(np.float32),
            "oanim_spine0_off": spine0_off_all.astype(np.float32),
            "oanim_q_deltas": q_deltas_all.astype(np.float32),
            "joints_m": joints_w_all,
            "visibility": visibility_all,
            "provenance": provenance_all,
            "confidence": confidence_all,
            "observed_masks": observed_masks,
        })

        peak_ram_gb = max(peak_ram_gb, proc.memory_info().rss / (1024 ** 3))
        loops_found = sum(1 for seg in segments_meta if seg["loop_window"] is not None)
        shot_summaries.append({
            "shot_id": shot.shot_id,
            "frames": T,
            "actors": num_actors,
            "stitched_merges": sum(max(0, len(m["merged_track_ids"]) - 1) for m in active_actors_meta),
            "camera": cam_res.mode,
            "segments": len(segments_meta),
            "loops_found": loops_found,
            "mean_confidence": round(float(np.mean(all_confs)), 4) if all_confs else 0.0,
            "peaks": len(annotations),
        })

    # 3. Stream frames sequentially with batched GPU inference (maximizes GPU utilization)
    t_inf0 = time.perf_counter()
    eff_batch = max(1, int(batch_size)) if device == "cuda" else 1

    def _consume_prediction(local_t: int, pred: Any, rgb: np.ndarray, h_img: int, w_img: int) -> None:
        nonlocal frames_inferred
        frames_inferred += 1
        K_cur = pred.K.numpy().astype(np.float32)
        shot_K.append(K_cur)
        person_bboxes: List[Tuple[float, float, float, float]] = []

        if len(pred) > 0:
            p = pred.persons
            trackfeat = p.trackfeat.clone().float()
            pelvis_xyz = p.transl_pelvis.clone().float()
            pelvis_ijn = torch.cat(
                [
                    p.j2d[:, 0] / session.img_size,
                    torch.log(1.0 / pelvis_xyz[:, 2:3].clamp_min(1e-5)),
                ],
                dim=-1,
            ).clone().float()
            pelvis_ori = p.bone_poses[:, 0, :3, :3].clone().float()
            human_ids = tracker.track_next_frame(
                local_t, trackfeat, pelvis_xyz, pelvis_ijn, pelvis_ori
            )

            bone_poses_np = p.bone_poses.numpy()
            rest_poses_np = p.rest_bone_poses.numpy()
            transl_np = p.transl_pelvis.numpy()
            j3d_np = p.j3d.numpy()
            j2d_np = p.j2d.numpy()
            conf_np = p.conf.squeeze(-1).numpy()
            feat_np = trackfeat.numpy()
            shape_np = p.shape.numpy() if getattr(p, "shape", None) is not None else None

            sx = float(w_img) / float(session.img_size)
            sy = float(h_img) / float(session.img_size)

            for pi in range(len(pred)):
                tid = int(human_ids[pi].item())
                r_w, _rr, _s0, qd = convert_anny_frame_to_ostim(
                    bone_poses_np[pi], rest_poses_np[pi], transl_np[pi], anny_indices
                )
                j3d_sel = j3d_np[pi, anny_indices, :].astype(np.float64)
                j3d_w = (j3d_sel @ C_CAM_TO_WORLD.T).astype(np.float32)

                j2d_sel = j2d_np[pi, anny_indices, :]
                in_bounds = (
                    (j2d_sel[:, 0] >= 0.0)
                    & (j2d_sel[:, 0] <= session.img_size)
                    & (j2d_sel[:, 1] >= 0.0)
                    & (j2d_sel[:, 1] <= session.img_size)
                )
                j_vis = np.where(in_bounds, VIS_VISIBLE, VIS_OUT_OF_FRAME).astype(np.uint8)
                shot_obs.setdefault(tid, []).append(
                    (local_t, float(conf_np[pi]), r_w, qd, j3d_w, j_vis)
                )
                shot_feats.setdefault(tid, []).append(feat_np[pi].astype(np.float32))
                if shape_np is not None:
                    shot_shapes.setdefault(tid, []).append(shape_np[pi].astype(np.float32))

                x0 = float(np.min(j2d_sel[:, 0])) * sx
                y0 = float(np.min(j2d_sel[:, 1])) * sy
                x1 = float(np.max(j2d_sel[:, 0])) * sx
                y1 = float(np.max(j2d_sel[:, 1])) * sy
                person_bboxes.append((x0, y0, x1, y1))
        else:
            tracker.track_next_frame(
                local_t,
                features=torch.empty((0, 1)),
                pelvis_xyz=torch.empty((0, 3)),
                pelvis_ijn=torch.empty((0, 3)),
                pelvis_ori=torch.empty((0, 3, 3)),
            )

        cam_est.update(rgb, K_cur, person_bboxes if person_bboxes else None)

    def _flush_batch(batch_items: List[Tuple[int, np.ndarray, bool, int, int]]) -> None:
        if not batch_items:
            return
        inf_slots = [idx for idx, it in enumerate(batch_items) if it[2]]
        preds_by_slot: Dict[int, Any] = {}
        if inf_slots:
            x_batch = torch.stack([session.preprocessor(batch_items[idx][1]) for idx in inf_slots], dim=0)
            with torch.inference_mode():
                with torch.amp.autocast(device_type="cuda", enabled=(device == "cuda")):
                    pred_list = session.model(
                        x_batch.to(session.device, non_blocking=True),
                        conf_thresh=conf_thresh,
                        dist_thresh_nms=dist_thresh_nms,
                        lowres=lowres,
                    )
            for slot_i, pr in zip(inf_slots, pred_list):
                preds_by_slot[slot_i] = pr.to("cpu")

        for idx, (local_t, rgb, run_m, h_img, w_img) in enumerate(batch_items):
            if run_m:
                _consume_prediction(local_t, preds_by_slot[idx], rgb, h_img, w_img)
            else:
                if shot_K:
                    K_cur = shot_K[-1].copy()
                else:
                    f_est = float(max(w_img, h_img))
                    K_cur = np.array([[f_est, 0, w_img / 2], [0, f_est, h_img / 2], [0, 0, 1]], dtype=np.float32)
                shot_K.append(K_cur)
                cam_est.update(rgb, K_cur, None)
        batch_items.clear()

    if pending_ids:
        max_end_idx = max(s.end_idx_30hz for s in pending_shots)
        batch_buf: List[Tuple[int, np.ndarray, bool, int, int]] = []
        inf_in_buf = 0

        for t_idx, t_sec, rgb in iter_video_frames_30hz(video_path, timeline):
            if t_idx >= max_end_idx:
                break
            shot = shot_lookup.get(t_idx)
            if shot is None or shot.shot_id not in pending_ids:
                continue

            if cur_shot is None or shot.shot_id != cur_shot.shot_id:
                if cur_shot is not None:
                    _flush_batch(batch_buf)
                    inf_in_buf = 0
                    finalize_shot(cur_shot)
                cur_shot = shot
                tracker = FeatPelvisTracker()
                tracker.reset()
                cam_est = BackgroundCameraEstimator()
                shot_K = []
                shot_times = []
                shot_obs = {}
                shot_feats = {}
                shot_shapes = {}

            local_t = t_idx - shot.start_idx_30hz
            shot_times.append(t_sec)
            h_img, w_img = rgb.shape[:2]

            run_model = (local_t % stride == 0) or (t_idx == shot.end_idx_30hz - 1)
            batch_buf.append((local_t, rgb, run_model, h_img, w_img))
            if run_model:
                inf_in_buf += 1

            if inf_in_buf >= eff_batch:
                _flush_batch(batch_buf)
                inf_in_buf = 0

            if t_idx + 1 in shot_by_end and cur_shot is not None:
                _flush_batch(batch_buf)
                inf_in_buf = 0
                finalize_shot(cur_shot)
                cur_shot = None

        if batch_buf:
            _flush_batch(batch_buf)
            inf_in_buf = 0

        if cur_shot is not None:
            finalize_shot(cur_shot)
            cur_shot = None

    inference_s = time.perf_counter() - t_inf0
    peak_vram_gb = (
        torch.cuda.max_memory_allocated() / (1024 ** 3) if torch.cuda.is_available() else 0.0
    )
    peak_ram_gb = max(peak_ram_gb, proc.memory_info().rss / (1024 ** 3))

    del session
    gc.collect()
    if torch.cuda.is_available():
        torch.cuda.empty_cache()

    total_s = time.perf_counter() - t_wall_start
    qa_report = {
        "analyze": {
            "video": str(Path(video_path).resolve()),
            "profile": profile,
            "device": device,
            "frame_stride": stride,
            "lowres": bool(lowres),
            "total_shots": len(timeline.shots),
            "processed_shots": len(shots_to_run),
            "frames_inferred": frames_inferred,
            "ms_per_inferred_frame": round((inference_s * 1000.0) / max(1, frames_inferred), 2),
            "timings_s": {
                "ingest": round(ingest_s, 2),
                "model_load": round(model_load_s, 2),
                "inference": round(inference_s, 2),
                "total": round(total_s, 2),
            },
            "resources": {
                "peak_vram_gib": round(peak_vram_gb, 3),
                "peak_ram_gib": round(peak_ram_gb, 3),
            },
            "shots": shot_summaries,
            "diagnostics": diagnostics,
        }
    }
    project.save_qa(qa_report)
    return qa_report["analyze"]
