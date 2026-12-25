#!/usr/bin/env python3
"""Scene compiler: turns a `VideoSceneProject` into an OStimGTA-compatible staging package.

Implements TZ Sections 11, 13, 14, 19, and 20:
  - Supports `segment_mode`:
      * "segments": exports per-cast-change sub-segments (with seamless SLERP loop
        extraction when a periodic loop window is detected, linking sibling segments
        with matching actor counts via `navigations[]`).
      * "shot": exports one node per full shot (M1 behavior).
      * "loops": exports only detected seamless loop windows.
  - Writes `.oanim` v2 clips via shared `tools/oanim_writer.py` and runs `verify_oanim_file`.
  - Merges into `animations/manifest.json` preserving existing packs (F05).
  - Validates coverage via `convert_ostim.verify_scene_animation_coverage`.
  - Bakes `data/contact_tracks.bin` (OCTK v1) via `bake_contacts.bake_dist`.
"""

from __future__ import annotations

import re
import shutil
import struct
import sys
from pathlib import Path
from typing import Any, Dict, List, Optional, Tuple

import numpy as np

REPO_ROOT = Path(__file__).resolve().parents[2]
TOOLS_DIR = REPO_ROOT / "tools"
if str(TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(TOOLS_DIR))

import bake_contacts as bc
import convert_ostim as cv
import oanim_writer as ow

from .actions import (
    ActionRegistry,
    classify_segment_actions,
    filter_safe_annotations,
    validate_and_filter_actions,
)
from .contacts import parse_octk_contacts, verify_contacts_against_octk
from .project import (
    DIAG_CAST_OVERFLOW,
    DIAG_NO_PERSON,
    VideoSceneProject,
    load_json,
    save_json,
)
from .segments import blend_loop_seam

MAX_OSTIM_ACTORS = 8


def _sanitize_id(s: str) -> str:
    s = re.sub(r"[^a-zA-Z0-9_]+", "_", s.strip().lower()).strip("_")
    return s or "vid"


def _load_existing_action_ids(data_dir: Path) -> set[str]:
    actions_dir = data_dir / "actions"
    found: set[str] = set()
    if not actions_dir.is_dir():
        return found
    for p in actions_dir.glob("*.json"):
        found.add(p.stem.lower())
    return found


def build_staging_package(
    project: VideoSceneProject,
    out_dir: str | Path,
    *,
    mode: str = "draft",
    modpack: str = "VideoScene",
    pack_prefix: Optional[str] = None,
    segment_mode: str = "segments",
    bake_octk: bool = True,
    workers: int = 1,
) -> Dict[str, Any]:
    """Compile analyzed project shots into a ready-to-verify OStimGTA staging directory."""
    if mode not in ("strict", "draft"):
        raise ValueError(f"Unsupported build mode: {mode} (expected 'strict' or 'draft')")
    if segment_mode not in ("segments", "shot", "loops"):
        raise ValueError(f"Unsupported segment_mode: {segment_mode}")

    proj_meta = project.load_project()
    shots = project.load_shots()
    out_root = Path(out_dir).resolve()
    anim_dir = out_root / "animations"
    data_dir = out_root / "data"
    anim_dir.mkdir(parents=True, exist_ok=True)
    data_dir.mkdir(parents=True, exist_ok=True)

    # Preserve existing manifest entries (F05)
    manifest_path = anim_dir / "manifest.json"
    if manifest_path.is_file():
        manifest = load_json(manifest_path)
        existing_clips = dict(manifest.get("animations") or {})
    else:
        existing_clips = {}

    dist_actions = REPO_ROOT / "dist" / "OStimGTA" / "data" / "actions"
    if dist_actions.is_dir() and not (data_dir / "actions").exists():
        shutil.copytree(dist_actions, data_dir / "actions")
    action_registry = ActionRegistry(data_dir / "actions")

    src_stem = _sanitize_id(pack_prefix or Path(proj_meta["input"]["path"]).stem)
    pack_slug = _sanitize_id(modpack)
    scenes_dir = data_dir / "scenes" / pack_slug
    scenes_dir.mkdir(parents=True, exist_ok=True)

    exported_nodes: List[Dict[str, Any]] = []
    skipped_shots: List[Dict[str, Any]] = []
    diagnostics: List[Dict[str, Any]] = []
    new_clips: Dict[str, Dict[str, Any]] = {}
    scene_objs_by_id: Dict[str, Tuple[Path, Dict[str, Any], int]] = {}
    node_contact_checks: List[Tuple[str, List[Dict[str, Any]], Dict[int, int], float, float]] = []

    fps = float(proj_meta["timeline"]["target_fps"])

    for shot in shots:
        shot_id = shot["shot_id"]
        if not project.motion_path(shot_id).is_file() or not project.track_path(shot_id).is_file():
            skipped_shots.append({"shot_id": shot_id, "reason": "missing_motion_or_tracks"})
            continue

        tracks_data = project.load_shot_tracks(shot_id)
        motion = project.load_shot_motion(shot_id)

        active_actors: List[Dict[str, Any]] = list(tracks_data.get("active_actors") or [])
        if len(active_actors) == 0:
            diagnostics.append({
                "code": DIAG_NO_PERSON,
                "severity": "warning",
                "shot_id": shot_id,
                "span_s": [shot["start_s"], shot["end_s"]],
                "message": "No active person tracks detected in shot; no scene node emitted.",
            })
            skipped_shots.append({"shot_id": shot_id, "reason": DIAG_NO_PERSON})
            continue

        mean_conf = float(tracks_data.get("mean_confidence", 0.0))
        if mode == "strict" and mean_conf < 0.65:
            skipped_shots.append({
                "shot_id": shot_id,
                "reason": "low_confidence_strict",
                "mean_confidence": round(mean_conf, 4),
            })
            continue

        root_pos_all = motion["oanim_root_pos"]       # (T, A, 3)
        root_rot_all = motion["oanim_root_rot"]       # (T, A, 4)
        spine0_off_all = motion["oanim_spine0_off"]   # (T, A, 3)
        q_deltas_all = motion["oanim_q_deltas"]       # (T, A, 52, 4)
        slot_ids = motion["oanim_slot_ids"].tolist()  # (52,)
        T_shot = int(len(motion["time_s"]))
        if T_shot < 2:
            skipped_shots.append({"shot_id": shot_id, "reason": "too_short"})
            continue

        # Decide export chunks (full shot vs M2 segments vs loops-only)
        raw_segments = tracks_data.get("segments") or []
        chunks: List[Dict[str, Any]] = []
        if segment_mode == "shot" or not raw_segments:
            chunks.append({
                "suffix": "",
                "f0": 0,
                "f1": T_shot,
                "actor_indices": list(range(len(active_actors))),
                "blend_loop": bool(tracks_data.get("is_looping", False)),
            })
        else:
            for seg in raw_segments:
                lw = seg.get("loop_window")
                if segment_mode == "loops":
                    if not lw:
                        continue
                    chunks.append({
                        "suffix": f"_{seg['seg_id']}_loop",
                        "f0": int(lw["abs_start_frame"]),
                        "f1": int(lw["abs_end_frame"]),
                        "actor_indices": [int(i) for i in seg["actor_indices"]],
                        "blend_loop": True,
                    })
                else:
                    # "segments": if a clean loop exists, export the loop clip; otherwise full segment
                    if lw:
                        chunks.append({
                            "suffix": f"_{seg['seg_id']}_loop",
                            "f0": int(lw["abs_start_frame"]),
                            "f1": int(lw["abs_end_frame"]),
                            "actor_indices": [int(i) for i in seg["actor_indices"]],
                            "blend_loop": True,
                        })
                    else:
                        chunks.append({
                            "suffix": f"_{seg['seg_id']}",
                            "f0": int(seg["start_frame"]),
                            "f1": int(seg["end_frame"]),
                            "actor_indices": [int(i) for i in seg["actor_indices"]],
                            "blend_loop": False,
                        })

        shot_node_ids_by_cast: Dict[int, List[str]] = {}

        for ch in chunks:
            actor_indices: List[int] = list(ch["actor_indices"])
            if len(actor_indices) == 0:
                continue
            if len(actor_indices) > MAX_OSTIM_ACTORS:
                diagnostics.append({
                    "code": DIAG_CAST_OVERFLOW,
                    "severity": "error" if mode == "strict" else "warning",
                    "shot_id": shot_id,
                    "span_s": [shot["start_s"], shot["end_s"]],
                    "message": f"Segment has {len(actor_indices)} actors (max {MAX_OSTIM_ACTORS}).",
                })
                if mode == "strict":
                    continue
                actor_indices = actor_indices[:MAX_OSTIM_ACTORS]

            f0 = max(0, int(ch["f0"]))
            f1 = min(T_shot, int(ch["f1"]))
            num_frames = f1 - f0
            if num_frames < 2:
                continue

            sub_rp = root_pos_all[f0:f1, actor_indices, :]
            sub_rr = root_rot_all[f0:f1, actor_indices, :]
            sub_s0 = spine0_off_all[f0:f1, actor_indices, :]
            sub_qd = q_deltas_all[f0:f1, actor_indices, :, :]
            is_looping = False
            seam_root_gap = None
            seam_pelvis_deg = None

            if ch["blend_loop"] and num_frames >= 16:
                sub_rp, sub_rr, sub_s0, sub_qd, seam_root_gap, seam_pelvis_deg = blend_loop_seam(
                    sub_rp, sub_qd, blend_frames=min(8, num_frames // 5)
                )
                is_looping = (seam_root_gap <= 0.01 and seam_pelvis_deg <= 3.0)

            duration_export = round((num_frames - 1) / fps, 6)
            node_id = _sanitize_id(f"{src_stem}_{shot_id}{ch['suffix']}")
            cast_json: List[Dict[str, Any]] = []

            t_win_start = f0 / fps
            t_win_end = (f1 - 1) / fps

            for slot_idx, a_idx in enumerate(actor_indices):
                actor_info = active_actors[a_idx]
                stem = f"{node_id}_{slot_idx}"
                oanim_path = anim_dir / f"{stem}.oanim"

                anns: List[Tuple[float, str]] = []
                if slot_idx == 0:
                    safe_anns = filter_safe_annotations(tracks_data.get("annotations") or [])
                    for ev in safe_anns:
                        t_ev = float(ev["time"])
                        if t_win_start < t_ev <= t_win_end:
                            rel_t = round(t_ev - t_win_start, 4)
                            if 0.0 < rel_t <= duration_export:
                                anns.append((rel_t, str(ev["text"])))

                clip_meta = ow.write_oanim_v2(
                    str(oanim_path),
                    root_pos=sub_rp[:, slot_idx, :],
                    root_rot_delta=sub_rr[:, slot_idx, :],
                    spine0_off=sub_s0[:, slot_idx, :],
                    q_deltas=sub_qd[:, slot_idx, :, :],
                    slot_ids=slot_ids,
                    duration=duration_export,
                    fps=fps,
                    is_looping=is_looping,
                    sky_pelvis_height_m=ow.DEFAULT_SKY_PELVIS_HEIGHT_M,
                    annotations=anns,
                )
                vf_frames, vf_bones, _vf_anns, vf_dur = cv.verify_oanim_file(str(oanim_path))
                assert vf_frames == num_frames and vf_bones == len(slot_ids)
                assert abs(vf_dur - duration_export) < 1e-4

                new_clips[stem] = clip_meta
                bp = actor_info.get("body_profile") or {}
                actor_scale = round(float(bp.get("scale", 1.0)), 3)
                actor_entry: Dict[str, Any] = {
                    "animationIndex": slot_idx,
                    "scale": actor_scale,
                }
                intended_sex = actor_info.get("intendedSex")
                if intended_sex in ("male", "female"):
                    actor_entry["intendedSex"] = intended_sex
                cast_json.append(actor_entry)

            # M4: Classify geometric actions + validate explicit/manual actions against ActionRegistry (S03)
            a2s_map = {int(a_i): int(s_i) for s_i, a_i in enumerate(actor_indices)}
            auto_actions, action_candidates = classify_segment_actions(
                tracks_data.get("contacts") or [],
                a2s_map,
                f0,
                f1,
                action_registry,
                root_pos_all=root_pos_all,
                mode=mode,
            )
            explicit_valid, unmapped_diags = validate_and_filter_actions(
                tracks_data.get("actions") or [],
                action_registry,
                num_actors=len(cast_json),
                node_id=node_id,
            )
            diagnostics.extend(unmapped_diags)
            # Merge explicit (validated) + auto-classified actions without duplicates
            valid_actions: List[Dict[str, Any]] = list(explicit_valid)
            seen_act_keys = {(a["type"], a["actor"], a["target"]) for a in valid_actions}
            for a in auto_actions:
                k = (a["type"], a["actor"], a["target"])
                if k not in seen_act_keys:
                    seen_act_keys.add(k)
                    valid_actions.append(a)

            num_actors = len(cast_json)
            tags = [f"{num_actors}p", "videoscene"]
            if is_looping:
                tags.append("loop")

            scene_node = {
                "name": f"{src_stem} {shot_id.upper()}{ch['suffix']}",
                "modpack": modpack,
                "length": duration_export,
                "defaultSpeed": 0,
                "tags": tags,
                "furniture": "",
                "noRandomSelection": (mode == "draft"),
                "speeds": [
                    {
                        "animation": node_id,
                        "playbackSpeed": 1.0,
                        "displaySpeed": 1.0,
                    }
                ],
                "actors": cast_json,
                "actions": valid_actions,
                "navigations": [],
            }
            scene_path = scenes_dir / f"{node_id}.json"
            scene_objs_by_id[node_id] = (scene_path, scene_node, num_actors)
            shot_node_ids_by_cast.setdefault(num_actors, []).append(node_id)

            exported_nodes.append({
                "node_id": node_id,
                "shot_id": shot_id,
                "actors": num_actors,
                "frames": num_frames,
                "duration_s": duration_export,
                "looping": is_looping,
                "seam_root_gap_m": seam_root_gap,
                "seam_pelvis_deg": seam_pelvis_deg,
                "scene_json": str(scene_path.relative_to(out_root)),
            })
            if tracks_data.get("contacts"):
                a2s = {int(a_i): int(s_i) for s_i, a_i in enumerate(actor_indices)}
                shot_t0 = float(shot.get("start_s", 0.0)) + t_win_start
                node_contact_checks.append((node_id, list(tracks_data["contacts"]), a2s, shot_t0, duration_export))

        # Link consecutive compatible segments (same actor count) via navigations[] (Section 11)
        for _n_act, nids in shot_node_ids_by_cast.items():
            for i in range(len(nids)):
                _, node_obj, _ = scene_objs_by_id[nids[i]]
                navs = []
                if i + 1 < len(nids):
                    navs.append({"destination": nids[i + 1], "description": "Next segment"})
                if i > 0:
                    navs.append({"destination": nids[i - 1], "description": "Previous segment"})
                node_obj["navigations"] = navs

    # Write all finalized scene JSONs
    for _nid, (spath, sobj, _na) in scene_objs_by_id.items():
        save_json(spath, sobj)

    merged_clips = {**existing_clips, **new_clips}
    save_json(
        manifest_path,
        {
            "version": ow.OANIM_VERSION,
            "fps": int(round(ow.OANIM_TARGET_FPS)),
            "animations": merged_clips,
        },
    )

    refs, missing = cv.verify_scene_animation_coverage(str(data_dir), merged_clips)
    if missing:
        raise RuntimeError(f"Missing animation clips referenced by scenes: {missing[:10]}")

    # F03 guard: explicitly verify every speed in every scene has ALL actor slot clips (no speed-0 fallback)
    for nid, (_sp, sobj, na) in scene_objs_by_id.items():
        for spd_idx, spd in enumerate(sobj.get("speeds") or []):
            anim_stem = str(spd.get("animation") or "")
            for s_i in range(na):
                clip_key = f"{anim_stem}_{s_i}"
                if clip_key not in merged_clips or not (anim_dir / f"{clip_key}.oanim").is_file():
                    raise RuntimeError(
                        f"F03 violation: scene '{nid}' speed {spd_idx} missing clip '{clip_key}.oanim'"
                    )

    octk_summary: Dict[str, Any] = {"baked": False}
    if bake_octk and exported_nodes:
        bc.bake_dist(str(out_root), workers=workers)
        octk_path = data_dir / "contact_tracks.bin"
        raw = octk_path.read_bytes()
        magic, ver, ns, na, nc, names_sz, checksum, reserved = struct.unpack_from("<4s7I", raw)
        assert (magic, ver, reserved) == (b"OCTK", 1, 0), "Invalid OCTK header"
        assert len(raw) == 32 + 16 * ns + 12 * na + 16 * nc + names_sz, "OCTK size mismatch"
        assert bc.fnv1a32(raw[32:]) == checksum, "OCTK checksum mismatch"
        octk_summary = {
            "baked": True,
            "version": ver,
            "speeds": ns,
            "actor_records": na,
            "contacts": nc,
            "bytes": len(raw),
            "checksum": f"0x{checksum:08x}",
        }
        # F04 guard: check OCTK actor clip duration matches .oanim duration within < 0.02s
        octk_parsed = parse_octk_contacts(octk_path)
        for nid, (_sp, sobj, na_cnt) in scene_objs_by_id.items():
            for spd_idx, spd in enumerate(sobj.get("speeds") or []):
                from .contacts import _fnv1a64
                key = _fnv1a64(f"{nid.lower()}#{spd_idx}")
                if key in octk_parsed:
                    anim_stem = str(spd.get("animation") or "")
                    for s_i, recs in enumerate(octk_parsed[key]):
                        if recs:
                            octk_dur = recs[0]["duration_s"]
                            clip_dur = float(merged_clips[f"{anim_stem}_{s_i}"]["duration"])
                            if abs(octk_dur - clip_dur) >= 0.02:
                                raise RuntimeError(
                                    f"F04 duration mismatch for {nid}#{spd_idx} slot {s_i}: "
                                    f"OCTK={octk_dur:.4f}s vs oanim={clip_dur:.4f}s (>= 0.02s)"
                                )
        # Two-level contact verification (TZ Section 09)
        if node_contact_checks:
            mismatch_count = 0
            for nid, n_contacts, a2s, nt0, ndur in node_contact_checks:
                mm = verify_contacts_against_octk(nid, 0, n_contacts, octk_parsed, a2s, nt0, ndur)
                diagnostics.extend(mm)
                mismatch_count += len(mm)
            octk_summary["contact_mismatches"] = mismatch_count

    project.save_scene({
        "mode": mode,
        "segment_mode": segment_mode,
        "modpack": modpack,
        "staging_dir": str(out_root),
        "nodes": exported_nodes,
        "skipped_shots": skipped_shots,
    })

    existing_qa = project.load_qa() if project.qa_json_path.is_file() else {}
    existing_qa["build"] = {
        "mode": mode,
        "segment_mode": segment_mode,
        "staging_dir": str(out_root),
        "exported_nodes": len(exported_nodes),
        "exported_clips": len(new_clips),
        "loop_nodes": sum(1 for n in exported_nodes if n["looping"]),
        "total_manifest_clips": len(merged_clips),
        "verified_scene_refs": refs,
        "missing_refs": len(missing),
        "octk": octk_summary,
        "skipped_shots": skipped_shots,
        "diagnostics": diagnostics,
    }
    project.save_qa(existing_qa)
    return existing_qa["build"]
