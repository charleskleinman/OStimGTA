#!/usr/bin/env python3
"""Working project format for `tools/video_scene` (TZ Sections 12 & 20).

Directory layout:
  <project_dir>/
    project.json        # schema_version, main rev, input meta, model profiles, run params
    shots.json          # shot spans & cut scores
    tracks/
      <shot_id>.json    # actor tracks, spans, mirror/bg flags, cast overflow diagnostics
    motion/
      <shot_id>.npz     # compressed tensors: time_s, K, Tcw, root_m, world_q, joints_m,
                        #   visibility, provenance, confidence, sigma_m, bone_names
      (or .zarr if zarr is enabled)
    scene.json          # compiled scene graph candidates, slots, actions, contacts, annotations
    edits.jsonl         # append-only manual overrides
    qa.json             # metrics, resource usage (VRAM/RAM/time), diagnostics, export losses
"""

from __future__ import annotations

import json
import subprocess
import time
from dataclasses import asdict, dataclass, field
from pathlib import Path
from typing import Any, Dict, List, Optional

import numpy as np

from . import SCHEMA_VERSION

# Visibility enum (Section 07)
VIS_VISIBLE = 0
VIS_OCCLUDED = 1
VIS_OUT_OF_FRAME = 2
VIS_UNCERTAIN = 3
VIS_NAMES = {
    VIS_VISIBLE: "visible",
    VIS_OCCLUDED: "occluded",
    VIS_OUT_OF_FRAME: "out_of_frame",
    VIS_UNCERTAIN: "uncertain",
}

# Provenance enum (Section 12)
PROV_OBSERVED = 0
PROV_INFERRED = 1
PROV_SYNTHESIZED = 2
PROV_MANUAL = 3
PROV_UNKNOWN = 4
PROV_NAMES = {
    PROV_OBSERVED: "observed",
    PROV_INFERRED: "inferred",
    PROV_SYNTHESIZED: "synthesized",
    PROV_MANUAL: "manual",
    PROV_UNKNOWN: "unknown",
}

# Diagnostic codes (Section 20)
DIAG_ID_AMBIGUOUS = "ID_AMBIGUOUS"
DIAG_CAMERA_UNCERTAIN = "CAMERA_UNCERTAIN"
DIAG_SUPPORT_UNKNOWN = "SUPPORT_UNKNOWN"
DIAG_ACTION_UNMAPPED = "ACTION_UNMAPPED"
DIAG_CONTACT_MISMATCH = "CONTACT_MISMATCH"
DIAG_CAST_OVERFLOW = "CAST_OVERFLOW"
DIAG_NO_PERSON = "NO_PERSON"
DIAG_RESOURCE_LIMIT = "RESOURCE_LIMIT"


@dataclass
class Diagnostic:
    code: str
    severity: str  # "info", "warning", "error"
    shot_id: Optional[str]
    span_s: Optional[List[float]]
    message: str
    details: Dict[str, Any] = field(default_factory=dict)


def get_git_head(repo_root: Path) -> str:
    try:
        return subprocess.check_output(
            ["git", "-C", str(repo_root), "rev-parse", "HEAD"],
            text=True,
            stderr=subprocess.DEVNULL,
        ).strip()
    except Exception:
        return "unknown"


def save_json(path: Path, obj: Any) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    tmp = path.with_suffix(path.suffix + ".tmp")
    tmp.write_text(json.dumps(obj, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
    tmp.replace(path)


def load_json(path: Path) -> Any:
    return json.loads(path.read_text(encoding="utf-8"))


class VideoSceneProject:
    """Manages reading/writing staged artifacts of a video-to-scene project."""

    def __init__(self, project_dir: str | Path):
        self.root = Path(project_dir).resolve()
        self.root.mkdir(parents=True, exist_ok=True)
        (self.root / "tracks").mkdir(exist_ok=True)
        (self.root / "motion").mkdir(exist_ok=True)

    @property
    def project_json_path(self) -> Path:
        return self.root / "project.json"

    @property
    def shots_json_path(self) -> Path:
        return self.root / "shots.json"

    @property
    def scene_json_path(self) -> Path:
        return self.root / "scene.json"

    @property
    def qa_json_path(self) -> Path:
        return self.root / "qa.json"

    @property
    def edits_jsonl_path(self) -> Path:
        return self.root / "edits.jsonl"

    def track_path(self, shot_id: str) -> Path:
        return self.root / "tracks" / f"{shot_id}.json"

    def motion_path(self, shot_id: str) -> Path:
        return self.root / "motion" / f"{shot_id}.npz"

    def init_project(
        self,
        *,
        repo_root: Path,
        ingest_data: Dict[str, Any],
        profile: str,
        models: Dict[str, Any],
        params: Dict[str, Any],
        seed: int = 42,
    ) -> Dict[str, Any]:
        proj = {
            "schema_version": SCHEMA_VERSION,
            "created_utc": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime()),
            "main_revision": get_git_head(repo_root),
            "profile": profile,
            "seed": int(seed),
            "models": models,
            "params": params,
            "input": ingest_data["video_meta"],
            "timeline": {
                "target_fps": ingest_data["timeline"]["target_fps"],
                "start_s": ingest_data["timeline"]["start_s"],
                "end_s": ingest_data["timeline"]["end_s"],
                "num_frames_30hz": ingest_data["timeline"]["num_frames_30hz"],
            },
        }
        save_json(self.project_json_path, proj)
        save_json(self.shots_json_path, {"shots": ingest_data["timeline"]["shots"]})
        if not self.edits_jsonl_path.exists():
            self.edits_jsonl_path.write_text("", encoding="utf-8")
        return proj

    def save_shot_tracks(self, shot_id: str, data: Dict[str, Any]) -> None:
        save_json(self.track_path(shot_id), data)

    def load_shot_tracks(self, shot_id: str) -> Dict[str, Any]:
        return load_json(self.track_path(shot_id))

    def save_shot_motion(self, shot_id: str, arrays: Dict[str, np.ndarray]) -> Path:
        dst = self.motion_path(shot_id)
        tmp = dst.with_name(dst.name + ".tmp.npz")
        np.savez_compressed(tmp, **arrays)
        tmp.replace(dst)
        return dst

    def load_shot_motion(self, shot_id: str) -> Dict[str, np.ndarray]:
        with np.load(self.motion_path(shot_id), allow_pickle=False) as z:
            return {k: z[k] for k in z.files}

    def save_scene(self, scene_data: Dict[str, Any]) -> None:
        save_json(self.scene_json_path, scene_data)

    def load_scene(self) -> Dict[str, Any]:
        return load_json(self.scene_json_path)

    def save_qa(self, qa_data: Dict[str, Any]) -> None:
        save_json(self.qa_json_path, qa_data)

    def load_qa(self) -> Dict[str, Any]:
        return load_json(self.qa_json_path)

    def load_project(self) -> Dict[str, Any]:
        return load_json(self.project_json_path)

    def load_shots(self) -> List[Dict[str, Any]]:
        return load_json(self.shots_json_path)["shots"]

    def append_edit(self, edit: Dict[str, Any]) -> None:
        with open(self.edits_jsonl_path, "a", encoding="utf-8") as f:
            f.write(json.dumps(edit, ensure_ascii=False) + "\n")
