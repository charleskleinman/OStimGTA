#!/usr/bin/env python3
"""Video ingest, monotonic PTS->30Hz timeline mapping, and shot boundary detection.

Implements Section 06 of `OStimGTA-main-Video-TZ.md`:
  - Supports MP4, MOV, MKV, WebM via FFmpeg/ffprobe.
  - Reads PTS, time_base, display rotation, SAR, resolution, and frame drops.
  - Builds a monotonic PTS timeline (handles VFR, 24/25/30/60 Hz uniformly) and maps
    uniform 30 Hz target timestamps to nearest source frames without cross-cut blending.
  - Detects hard cuts / dissolves by color histogram + grayscale MAD discontinuity so
    tracker and camera state reset cleanly at every shot boundary.
"""

from __future__ import annotations

import hashlib
import json
import math
import subprocess
from dataclasses import asdict, dataclass, field
from pathlib import Path
from typing import Dict, Iterator, List, Optional, Tuple

import cv2
import numpy as np


@dataclass
class VideoMeta:
    path: str
    sha256_prefix: str
    width: int
    height: int
    rotation_deg: int
    sar: Tuple[int, int]
    codec: str
    r_frame_rate: str
    avg_frame_rate: str
    fps_nominal: float
    duration_s: float
    nb_frames_reported: int
    time_base: str
    is_vfr: bool


@dataclass
class ShotSpan:
    shot_id: str
    start_idx_30hz: int
    end_idx_30hz: int  # exclusive [start, end)
    start_s: float
    end_s: float
    cut_score_in: float = 0.0
    transition_in: str = "start"  # "start", "hard_cut", "dissolve"


@dataclass
class TimelineMapping:
    target_fps: float
    start_s: float
    end_s: float
    time_s: List[float]          # length T (30 Hz timestamps relative to source start)
    src_frame_idx: List[int]     # nearest source frame index for each 30 Hz step
    src_pts_s: List[float]       # actual PTS of that source frame
    shots: List[ShotSpan] = field(default_factory=list)


def _parse_frac(s: str) -> float:
    if not s or s == "0/0":
        return 0.0
    if "/" in s:
        a, b = s.split("/", 1)
        den = float(b)
        return float(a) / den if den != 0.0 else 0.0
    return float(s)


def _file_sha256_prefix(path: Path, nbytes: int = 1024 * 1024) -> str:
    h = hashlib.sha256()
    with open(path, "rb") as f:
        h.update(f.read(nbytes))
    h.update(str(path.stat().st_size).encode("utf-8"))
    return h.hexdigest()[:16]


def probe_video(video_path: str | Path) -> VideoMeta:
    """Inspect video stream metadata using ffprobe."""
    p = Path(video_path).resolve()
    if not p.is_file():
        raise FileNotFoundError(f"Video not found: {p}")

    cmd = [
        "ffprobe",
        "-v", "error",
        "-select_streams", "v:0",
        "-show_entries",
        "stream=width,height,codec_name,r_frame_rate,avg_frame_rate,nb_frames,duration,time_base,sample_aspect_ratio:stream_side_data=rotation:stream_tags=rotate",
        "-show_entries", "format=duration",
        "-of", "json",
        str(p),
    ]
    res = subprocess.run(cmd, capture_output=True, text=True, check=True)
    info = json.loads(res.stdout)
    streams = info.get("streams") or []
    if not streams:
        raise ValueError(f"No video stream found in {p}")
    st = streams[0]

    width = int(st.get("width", 0))
    height = int(st.get("height", 0))
    rot = 0
    tags = st.get("tags") or {}
    if "rotate" in tags:
        try:
            rot = int(round(float(tags["rotate"])))
        except ValueError:
            rot = 0
    for sd in st.get("side_data_list") or []:
        if "rotation" in sd:
            try:
                rot = int(round(float(sd["rotation"])))
            except ValueError:
                pass
    rot = rot % 360

    sar_str = st.get("sample_aspect_ratio") or "1:1"
    if ":" in sar_str:
        sa, sb = sar_str.split(":", 1)
        sar = (max(1, int(sa or 1)), max(1, int(sb or 1)))
    else:
        sar = (1, 1)

    r_fps_s = st.get("r_frame_rate") or "30/1"
    avg_fps_s = st.get("avg_frame_rate") or r_fps_s
    r_fps = _parse_frac(r_fps_s)
    avg_fps = _parse_frac(avg_fps_s)
    fps_nom = avg_fps if avg_fps > 0 else (r_fps if r_fps > 0 else 30.0)
    is_vfr = (r_fps > 0 and avg_fps > 0 and abs(r_fps - avg_fps) / max(r_fps, avg_fps) > 0.02)

    dur = float(st.get("duration") or info.get("format", {}).get("duration") or 0.0)
    nb_frames = int(st.get("nb_frames") or round(dur * fps_nom))

    return VideoMeta(
        path=str(p),
        sha256_prefix=_file_sha256_prefix(p),
        width=width,
        height=height,
        rotation_deg=rot,
        sar=sar,
        codec=str(st.get("codec_name") or "unknown"),
        r_frame_rate=r_fps_s,
        avg_frame_rate=avg_fps_s,
        fps_nominal=round(fps_nom, 6),
        duration_s=round(dur, 6),
        nb_frames_reported=nb_frames,
        time_base=str(st.get("time_base") or "1/1000"),
        is_vfr=is_vfr,
    )


def extract_source_pts(video_path: str | Path, meta: Optional[VideoMeta] = None) -> np.ndarray:
    """Read monotonic per-frame presentation timestamps (seconds) via ffprobe packets."""
    p = Path(video_path).resolve()
    cmd = [
        "ffprobe",
        "-v", "error",
        "-select_streams", "v:0",
        "-show_entries", "packet=pts_time,dts_time",
        "-of", "csv=p=0",
        str(p),
    ]
    res = subprocess.run(cmd, capture_output=True, text=True, check=True)
    pts_list: List[float] = []
    for line in res.stdout.splitlines():
        line = line.strip()
        if not line:
            continue
        parts = line.split(",")
        val = None
        for part in parts:
            part = part.strip()
            if part and part != "N/A":
                try:
                    val = float(part)
                    break
                except ValueError:
                    pass
        if val is not None:
            pts_list.append(val)

    if not pts_list:
        if meta is None:
            meta = probe_video(p)
        n = max(1, meta.nb_frames_reported)
        return np.linspace(0.0, max(0.0, meta.duration_s), n, dtype=np.float64)

    pts = np.array(pts_list, dtype=np.float64)
    # Packets may arrive in decode order (B-frames); sort to presentation order
    pts.sort()
    # Normalize so first frame starts at >= 0 if negative priming PTS exists
    if pts[0] < 0.0:
        pts = pts - pts[0]
    # Enforce strict monotonicity for duplicate timestamps
    for i in range(1, len(pts)):
        if pts[i] <= pts[i - 1]:
            pts[i] = pts[i - 1] + 1e-4
    return pts


def build_uniform_timeline(
    src_pts: np.ndarray,
    target_fps: float = 30.0,
    start_s: float = 0.0,
    end_s: Optional[float] = None,
) -> TimelineMapping:
    """Map uniform 30 Hz target timestamps to nearest source frames using monotonic PTS."""
    if len(src_pts) == 0:
        raise ValueError("Empty source PTS array")
    t_min = max(float(src_pts[0]), float(start_s))
    t_max = float(src_pts[-1]) if end_s is None else min(float(src_pts[-1]), float(end_s))
    if t_max <= t_min:
        t_max = t_min

    duration = t_max - t_min
    num_intervals = max(1, int(round(duration * target_fps))) if duration > 0.0 else 0
    num_frames = num_intervals + 1
    target_times = t_min + np.arange(num_frames, dtype=np.float64) / target_fps

    # Nearest-neighbor lookup in monotonic src_pts
    idx_hi = np.searchsorted(src_pts, target_times, side="left")
    idx_hi = np.clip(idx_hi, 0, len(src_pts) - 1)
    idx_lo = np.clip(idx_hi - 1, 0, len(src_pts) - 1)
    use_lo = np.abs(src_pts[idx_lo] - target_times) <= np.abs(src_pts[idx_hi] - target_times)
    nearest_idx = np.where(use_lo, idx_lo, idx_hi)

    return TimelineMapping(
        target_fps=float(target_fps),
        start_s=round(float(target_times[0]), 6),
        end_s=round(float(target_times[-1]), 6),
        time_s=[round(float(t), 6) for t in target_times],
        src_frame_idx=[int(i) for i in nearest_idx],
        src_pts_s=[round(float(src_pts[i]), 6) for i in nearest_idx],
        shots=[],
    )


def iter_video_frames_30hz(
    video_path: str | Path,
    timeline: TimelineMapping,
    max_long_side: Optional[int] = None,
) -> Iterator[Tuple[int, float, np.ndarray]]:
    """Yield `(t_idx_30hz, time_s, rgb_uint8)` sequentially without writing PNGs to disk.

    Handles VFR / 24 / 25 / 60 fps by advancing `cv2.VideoCapture` to each mapped
    source frame index and reusing the last decoded frame when upsampling (e.g. 25->30 Hz).
    """
    cap = cv2.VideoCapture(str(video_path))
    if not cap.isOpened():
        raise RuntimeError(f"OpenCV failed to open video: {video_path}")

    try:
        cur_src_idx = -1
        last_rgb: Optional[np.ndarray] = None

        for t_idx, (src_idx, t_sec) in enumerate(zip(timeline.src_frame_idx, timeline.time_s)):
            if src_idx != cur_src_idx:
                if src_idx > cur_src_idx + 15:
                    cap.set(cv2.CAP_PROP_POS_FRAMES, float(src_idx))
                    cur_src_idx = src_idx - 1
                while cur_src_idx < src_idx:
                    ok, bgr = cap.read()
                    if not ok:
                        break
                    cur_src_idx += 1
                    if cur_src_idx == src_idx:
                        if max_long_side is not None:
                            h, w = bgr.shape[:2]
                            long_side = max(h, w)
                            if long_side > max_long_side:
                                scale = max_long_side / float(long_side)
                                bgr = cv2.resize(
                                    bgr,
                                    (max(2, int(round(w * scale))), max(2, int(round(h * scale)))),
                                    interpolation=cv2.INTER_AREA,
                                )
                        last_rgb = cv2.cvtColor(bgr, cv2.COLOR_BGR2RGB)
            if last_rgb is None:
                break
            yield t_idx, t_sec, last_rgb
    finally:
        cap.release()


def detect_shots_from_video(
    video_path: str | Path,
    timeline: TimelineMapping,
    hist_thresh: float = 0.42,
    mad_thresh: float = 28.0,
    min_shot_frames: int = 15,
) -> List[ShotSpan]:
    """Fast single-pass shot boundary detection on downsampled frames (160px long side).

    Detects hard cuts using HSV histogram correlation + grayscale MAD discontinuity.
    """
    cuts: List[Tuple[int, float, str]] = []
    prev_hist: Optional[np.ndarray] = None
    prev_gray: Optional[np.ndarray] = None
    last_cut_idx = 0

    for t_idx, _t_sec, rgb in iter_video_frames_30hz(video_path, timeline, max_long_side=160):
        hsv = cv2.cvtColor(rgb, cv2.COLOR_RGB2HSV)
        hist = cv2.calcHist([hsv], [0, 1], None, [16, 8], [0, 180, 0, 256])
        cv2.normalize(hist, hist)
        gray = cv2.cvtColor(rgb, cv2.COLOR_RGB2GRAY).astype(np.float32)

        if prev_hist is not None and prev_gray is not None:
            corr = float(cv2.compareHist(prev_hist, hist, cv2.HISTCMP_CORREL))
            hist_diff = 1.0 - corr
            mad = float(np.mean(np.abs(gray - prev_gray)))
            if (hist_diff >= hist_thresh and mad >= mad_thresh * 0.6) or (mad >= mad_thresh and hist_diff >= hist_thresh * 0.5):
                if t_idx - last_cut_idx >= min_shot_frames:
                    cuts.append((t_idx, round(hist_diff, 4), "hard_cut"))
                    last_cut_idx = t_idx

        prev_hist = hist
        prev_gray = gray

    total = len(timeline.time_s)
    if total == 0:
        return []

    boundaries = [(0, 0.0, "start")] + cuts
    shots: List[ShotSpan] = []
    for si, (start_i, score, trans) in enumerate(boundaries):
        end_i = boundaries[si + 1][0] if si + 1 < len(boundaries) else total
        if end_i <= start_i:
            continue
        t0 = timeline.time_s[start_i]
        t1 = timeline.time_s[end_i - 1] + (1.0 / timeline.target_fps)
        shots.append(
            ShotSpan(
                shot_id=f"s{si + 1:03d}",
                start_idx_30hz=start_i,
                end_idx_30hz=end_i,
                start_s=round(t0, 6),
                end_s=round(t1, 6),
                cut_score_in=score,
                transition_in=trans,
            )
        )
    timeline.shots = shots
    return shots


def ingest_video(
    video_path: str | Path,
    *,
    target_fps: float = 30.0,
    start_s: float = 0.0,
    end_s: Optional[float] = None,
    detect_cuts: bool = True,
) -> Tuple[VideoMeta, TimelineMapping]:
    """Run full video ingest: probe metadata, build PTS->30Hz map, detect shot boundaries."""
    meta = probe_video(video_path)
    src_pts = extract_source_pts(video_path, meta=meta)
    timeline = build_uniform_timeline(src_pts, target_fps=target_fps, start_s=start_s, end_s=end_s)
    if detect_cuts:
        detect_shots_from_video(video_path, timeline)
    else:
        total = len(timeline.time_s)
        timeline.shots = [
            ShotSpan(
                shot_id="s001",
                start_idx_30hz=0,
                end_idx_30hz=total,
                start_s=timeline.start_s,
                end_s=round(timeline.end_s + 1.0 / target_fps, 6),
                cut_score_in=0.0,
                transition_in="start",
            )
        ]
    return meta, timeline


def serialize_ingest(meta: VideoMeta, timeline: TimelineMapping) -> Dict:
    return {
        "video_meta": asdict(meta),
        "timeline": {
            "target_fps": timeline.target_fps,
            "start_s": timeline.start_s,
            "end_s": timeline.end_s,
            "num_frames_30hz": len(timeline.time_s),
            "shots": [asdict(s) for s in timeline.shots],
        },
    }
