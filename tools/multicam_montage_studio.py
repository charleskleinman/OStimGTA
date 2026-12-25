#!/usr/bin/env python3
r"""
OStimGTA Multicam Scene Montage Studio (Local Web GUI)
- 4 synchronized recordings (3x Male POV + 1x Female POV) mapped to all 20 scene groups / 88 stages
- Interactive Stage Matrix (4 clips x all stages of current scene): click or drag/Shift-click any stage range (e.g. 1->3, 2->4)
- Precision visual scene timeline with draggable In/Out handles, stage dividers, mouse-wheel & keyboard frame stepping (1/60s)
- Arbitrary overlapping segments from any clip/scene -> right-hand montage list with drag-and-drop, reserve/final toggle, sorting
- One-click NVENC export to MP4 (1440p60 / 1080p60 / 720p <25MB), WebM VP9, or 2-pass palettegen GIF

Usage:
    python multicam_montage_studio.py [--port 8766]
"""
import argparse
import json
import mimetypes
import os
import re
import shutil
import subprocess
import threading
import time
import urllib.parse
import uuid
from http import HTTPStatus
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

DEFAULT_PROJECT_DIR = r"C:\Users\imperator\Videos\OStimGTA_Multicam"
DEFAULT_PLAYLIST = r"C:\Users\imperator\AppData\Local\VODKA\mods\OStimGTA\showcase_playlist.txt"
DEFAULT_CAM_TRACK = r"C:\Users\imperator\AppData\Local\VODKA\mods\OStimGTA\showcase_cam_track.txt"

DEFAULT_VIDEOS = [
    {
        "id": "m1",
        "short": "M1",
        "label": "Муж. POV 1 (Pink)",
        "path": r"C:\Users\imperator\Videos\2026-12-23 19-40-15.mp4",
        "color": "#ec4899",
        "t0": 10.80,
    },
    {
        "id": "m2",
        "short": "M2",
        "label": "Муж. POV 2 (Lapka)",
        "path": r"C:\Users\imperator\Videos\2026-12-23 19-52-08.mp4",
        "color": "#3b82f6",
        "t0": 50.00,
    },
    {
        "id": "m3",
        "short": "M3",
        "label": "Муж. POV 3 (Lucia)",
        "path": r"C:\Users\imperator\Videos\2026-12-23 20-01-57.mp4",
        "color": "#a855f7",
        "t0": 3.23,
    },
    {
        "id": "f1",
        "short": "F1",
        "label": "Жен. POV",
        "path": r"C:\Users\imperator\Videos\2026-12-23 19-25-07.mp4",
        "color": "#22c55e",
        "t0": 36.40,
    },
]


def probe_video_info(path: str):
    if not os.path.isfile(path):
        return 0.0, 60.0, 2560, 1440
    try:
        r = subprocess.run(
            [
                "ffprobe", "-v", "error",
                "-select_streams", "v:0",
                "-show_entries", "format=duration:stream=r_frame_rate,width,height",
                "-of", "json", path,
            ],
            capture_output=True, text=True, timeout=10,
        )
        data = json.loads(r.stdout)
        dur = float(data.get("format", {}).get("duration", 0.0))
        st = (data.get("streams") or [{}])[0]
        w = int(st.get("width", 2560))
        h = int(st.get("height", 1440))
        fps_str = st.get("r_frame_rate", "60/1")
        if "/" in fps_str:
            a, b = fps_str.split("/", 1)
            fps = float(a) / max(1.0, float(b))
        else:
            fps = float(fps_str)
        if fps < 10 or fps > 240:
            fps = 60.0
        return round(dur, 3), round(fps, 3), w, h
    except Exception:
        return 0.0, 60.0, 2560, 1440


def parse_playlist_and_track(playlist_path: str, track_path: str):
    """Parse showcase_playlist.txt into scene groups & stages, enriched with exact durations from showcase_cam_track.txt."""
    track_durs = {}
    if os.path.isfile(track_path):
        with open(track_path, "r", encoding="utf-8", errors="ignore") as f:
            for line in f:
                s = line.strip()
                if not s or s.startswith("#"):
                    continue
                parts = s.split()
                if len(parts) >= 2:
                    try:
                        st = int(parts[0])
                        ms = int(parts[1])
                        if ms > track_durs.get(st, 0):
                            track_durs[st] = ms
                    except ValueError:
                        pass

    groups = []
    stages = []
    cur_group = None
    default_interval = 4.0

    if os.path.isfile(playlist_path):
        with open(playlist_path, "r", encoding="utf-8", errors="ignore") as f:
            for raw in f:
                line = raw.strip()
                if not line:
                    continue
                if line.startswith("#"):
                    m = re.match(r"^#\s*---\s*(.+?)\s*---\s*$", line)
                    if m:
                        cur_group = {
                            "idx": len(groups),
                            "name": m.group(1).strip(),
                            "stage_indices": [],
                        }
                        groups.append(cur_group)
                    continue
                if line.lower().startswith("interval="):
                    try:
                        default_interval = float(line.split("=", 1)[1].strip())
                    except ValueError:
                        pass
                    continue
                parts = line.split()
                sid = parts[0]
                pl_dur = default_interval
                if len(parts) >= 2:
                    try:
                        pl_dur = float(parts[1])
                    except ValueError:
                        pass
                if cur_group is None:
                    cur_group = {"idx": len(groups), "name": sid, "stage_indices": []}
                    groups.append(cur_group)
                st_idx = len(stages)
                # Use measured duration from showcase_cam_track.txt + 0.208s avg stage-switch overhead
                if st_idx in track_durs and track_durs[st_idx] > 500:
                    dur = round(track_durs[st_idx] / 1000.0 + 0.208, 3)
                else:
                    dur = round(pl_dur + 0.208, 3)
                local_num = len(cur_group["stage_indices"]) + 1
                stages.append({
                    "idx": st_idx,
                    "group_idx": cur_group["idx"],
                    "local_num": local_num,
                    "scene_id": sid,
                    "dur": dur,
                    "rel_start": 0.0,
                    "rel_end": 0.0,
                })
                cur_group["stage_indices"].append(st_idx)

    # Compute cumulative relative timestamps
    t = 0.0
    for st in stages:
        st["rel_start"] = round(t, 3)
        t += st["dur"]
        st["rel_end"] = round(t, 3)

    for g in groups:
        if g["stage_indices"]:
            g["rel_start"] = stages[g["stage_indices"][0]]["rel_start"]
            g["rel_end"] = stages[g["stage_indices"][-1]]["rel_end"]
            g["dur"] = round(g["rel_end"] - g["rel_start"], 3)
            g["stage_count"] = len(g["stage_indices"])
        else:
            g["rel_start"] = 0.0
            g["rel_end"] = 0.0
            g["dur"] = 0.0
            g["stage_count"] = 0

    return groups, stages, round(t, 3)


class AppState:
    def __init__(self, project_dir: str, playlist_path: str, track_path: str):
        self.project_dir = os.path.abspath(project_dir)
        self.exports_dir = os.path.join(self.project_dir, "EXPORTS")
        self.state_path = os.path.join(self.project_dir, "_multicam_state.json")
        os.makedirs(self.exports_dir, exist_ok=True)

        self.lock = threading.Lock()
        self.groups, self.stages, self.total_track_dur = parse_playlist_and_track(playlist_path, track_path)

        # Initialize 4 videos with ffprobe metadata
        self.videos = []
        for v in DEFAULT_VIDEOS:
            dur, fps, w, h = probe_video_info(v["path"])
            item = dict(v)
            item["dur"] = dur
            item["fps"] = fps
            item["w"] = w
            item["h"] = h
            item["exists"] = os.path.isfile(v["path"])
            self.videos.append(item)

        self.segments = []  # ordered list of {id, video_id, group_idx, stage_from, stage_to, t_in, t_out, label, reserve}
        self.export_job = {
            "running": False,
            "progress": 0,
            "status": "idle",
            "output_file": None,
            "output_size_mb": 0.0,
            "error": None,
        }
        self._load_state()

    def _load_state(self):
        if not os.path.isfile(self.state_path):
            self._save_state_locked()
            return
        try:
            with open(self.state_path, "r", encoding="utf-8") as f:
                data = json.load(f)
            offsets = data.get("video_offsets") or {}
            labels = data.get("video_labels") or {}
            for v in self.videos:
                if v["id"] in offsets:
                    v["t0"] = round(float(offsets[v["id"]]), 3)
                if v["id"] in labels and labels[v["id"]]:
                    v["label"] = str(labels[v["id"]])
            self.segments = list(data.get("segments") or [])
        except Exception:
            pass

    def _save_state_locked(self):
        data = {
            "video_offsets": {v["id"]: v["t0"] for v in self.videos},
            "video_labels": {v["id"]: v["label"] for v in self.videos},
            "segments": self.segments,
        }
        tmp = self.state_path + ".tmp"
        with open(tmp, "w", encoding="utf-8") as f:
            json.dump(data, f, indent=2, ensure_ascii=False)
        os.replace(tmp, self.state_path)

    def get_video(self, vid: str):
        for v in self.videos:
            if v["id"] == vid:
                return v
        return None

    def get_snapshot(self):
        with self.lock:
            return {
                "project_dir": self.project_dir,
                "exports_dir": self.exports_dir,
                "total_track_dur": self.total_track_dur,
                "videos": [dict(v) for v in self.videos],
                "groups": self.groups,
                "stages": self.stages,
                "segments": [dict(s) for s in self.segments],
                "export_job": dict(self.export_job),
            }

    def add_segment(self, body: dict):
        with self.lock:
            vid = str(body.get("video_id", ""))
            v = self.get_video(vid)
            if not v:
                return False, "Unknown video_id", None
            t_in = max(0.0, float(body.get("t_in", 0.0)))
            t_out = min(v["dur"] if v["dur"] > 0 else 99999.0, float(body.get("t_out", t_in + 1.0)))
            if t_out <= t_in + 0.05:
                return False, "Отрезок слишком короткий (< 0.05s)", None
            g_idx = int(body.get("group_idx", 0))
            st_from = int(body.get("stage_from", 1))
            st_to = int(body.get("stage_to", st_from))
            if st_to < st_from:
                st_from, st_to = st_to, st_from
            g_name = self.groups[g_idx]["name"] if 0 <= g_idx < len(self.groups) else "Scene"
            default_label = f"{g_name} ({st_from}–{st_to})" if st_to != st_from else f"{g_name} ({st_from})"
            label = (body.get("label") or "").strip() or default_label
            seg = {
                "id": uuid.uuid4().hex[:10],
                "video_id": vid,
                "group_idx": g_idx,
                "stage_from": st_from,
                "stage_to": st_to,
                "t_in": round(t_in, 4),
                "t_out": round(t_out, 4),
                "label": label,
                "reserve": bool(body.get("reserve", False)),
            }
            self.segments.append(seg)
            self._save_state_locked()
            return True, "ok", seg

    def update_segment(self, body: dict):
        with self.lock:
            sid = str(body.get("id", ""))
            for seg in self.segments:
                if seg["id"] == sid:
                    if "video_id" in body and self.get_video(body["video_id"]):
                        seg["video_id"] = str(body["video_id"])
                    if "group_idx" in body:
                        seg["group_idx"] = int(body["group_idx"])
                    if "stage_from" in body:
                        seg["stage_from"] = int(body["stage_from"])
                    if "stage_to" in body:
                        seg["stage_to"] = int(body["stage_to"])
                    if "t_in" in body:
                        seg["t_in"] = round(max(0.0, float(body["t_in"])), 4)
                    if "t_out" in body:
                        seg["t_out"] = round(max(seg["t_in"] + 0.05, float(body["t_out"])), 4)
                    if "label" in body and str(body["label"]).strip():
                        seg["label"] = str(body["label"]).strip()
                    if "reserve" in body:
                        seg["reserve"] = bool(body["reserve"])
                    self._save_state_locked()
                    return True, "ok"
            return False, "Segment not found"

    def delete_segment(self, sid: str):
        with self.lock:
            before = len(self.segments)
            self.segments = [s for s in self.segments if s["id"] != sid]
            if len(self.segments) != before:
                self._save_state_locked()
            return True, "ok"

    def duplicate_segment(self, sid: str):
        with self.lock:
            for i, s in enumerate(self.segments):
                if s["id"] == sid:
                    cp = dict(s)
                    cp["id"] = uuid.uuid4().hex[:10]
                    self.segments.insert(i + 1, cp)
                    self._save_state_locked()
                    return True, "ok", cp
            return False, "Not found", None

    def reorder_segments(self, id_list):
        with self.lock:
            by_id = {s["id"]: s for s in self.segments}
            new_list = []
            seen = set()
            for sid in id_list:
                if sid in by_id and sid not in seen:
                    new_list.append(by_id[sid])
                    seen.add(sid)
            for s in self.segments:
                if s["id"] not in seen:
                    new_list.append(s)
            self.segments = new_list
            self._save_state_locked()
            return True

    def set_video_offset(self, vid: str, t0=None, label=None):
        with self.lock:
            v = self.get_video(vid)
            if not v:
                return False, "Unknown video"
            if t0 is not None:
                v["t0"] = round(max(0.0, float(t0)), 3)
            if label is not None and str(label).strip():
                v["label"] = str(label).strip()
            self._save_state_locked()
            return True, "ok"

    def start_export(self, opts: dict):
        with self.lock:
            if self.export_job["running"]:
                return False, "Экспорт уже запущен"
            active = [dict(s) for s in self.segments if not s.get("reserve")]
            if not active:
                return False, "Нет активных отрезков для сборки (все в запасе или список пуст)"
            vid_map = {v["id"]: dict(v) for v in self.videos}
            self.export_job = {
                "running": True,
                "progress": 5,
                "status": "Подготовка отрезков...",
                "output_file": None,
                "output_size_mb": 0.0,
                "error": None,
            }
        t = threading.Thread(target=self._run_export, args=(active, vid_map, opts), daemon=True)
        t.start()
        return True, "started"

    def _set_export(self, **kw):
        with self.lock:
            self.export_job.update(kw)

    def _run_export(self, active_segs, vid_map, opts):
        tmp_dir = os.path.join(self.exports_dir, f"_tmp_{int(time.time())}")
        os.makedirs(tmp_dir, exist_ok=True)
        try:
            fmt = opts.get("format", "mp4_1080")
            keep_audio = bool(opts.get("audio", True)) and not fmt.startswith("gif")
            xfade = float(opts.get("xfade", 0.0))
            show_titles = bool(opts.get("titles", False))
            out_name = re.sub(r'[\\/:*?"<>|]+', "_", (opts.get("name") or "OStimGTA_Multicam").strip()) or "OStimGTA_Multicam"

            if fmt == "mp4_1440":
                ow, oh, ofps, ext = 2560, 1440, 60, "mp4"
            elif fmt == "mp4_1080":
                ow, oh, ofps, ext = 1920, 1080, 60, "mp4"
            elif fmt == "mp4_1080_30":
                ow, oh, ofps, ext = 1920, 1080, 30, "mp4"
            elif fmt == "mp4_720_25mb":
                ow, oh, ofps, ext = 1280, 720, 60, "mp4"
            elif fmt == "webm_1080":
                ow, oh, ofps, ext = 1920, 1080, 60, "webm"
            elif fmt == "gif_720":
                ow, oh, ofps, ext = 720, 404, 20, "gif"
            elif fmt == "gif_540":
                ow, oh, ofps, ext = 540, 304, 18, "gif"
            else:
                ow, oh, ofps, ext = 1920, 1080, 60, "mp4"

            ts_tag = time.strftime("%H%M%S")
            out_filename = f"{out_name}_{fmt}_{ts_tag}.{ext}"
            out_path = os.path.join(self.exports_dir, out_filename)

            seg_paths = []
            seg_durs = []
            for i, seg in enumerate(active_segs):
                v = vid_map.get(seg["video_id"])
                if not v or not os.path.isfile(v["path"]):
                    raise RuntimeError(f"Файл не найден для {seg['video_id']}")
                self._set_export(
                    progress=int(8 + 48 * i / max(1, len(active_segs))),
                    status=f"Рендер отрезка {i+1}/{len(active_segs)}: [{v['short']}] {seg['label']}",
                )
                t_in = float(seg["t_in"])
                t_out = float(seg["t_out"])
                dur = max(0.08, t_out - t_in)

                # Fast + frame-accurate hybrid seek
                pre_seek = max(0.0, t_in - 2.5)
                post_seek = t_in - pre_seek

                seg_out = os.path.join(tmp_dir, f"seg_{i:03d}.mp4")
                vf_parts = [f"scale={ow}:{oh}:flags=lanczos", f"fps={ofps}", "setsar=1", "format=yuv420p"]
                if show_titles:
                    title = f"[{v['short']}] {seg['label']}".replace("\\", "").replace(":", "\\:").replace("'", "")
                    vf_parts.append(
                        f"drawtext=text='{title}':x=28:y=h-th-24:fontsize={max(16, oh//34)}:"
                        f"fontcolor=white@0.92:box=1:boxcolor=black@0.48:boxborderw=10"
                    )
                vf = ",".join(vf_parts)

                cmd = [
                    "ffmpeg", "-y", "-hide_banner", "-loglevel", "error",
                    "-ss", f"{pre_seek:.4f}", "-i", v["path"],
                    "-ss", f"{post_seek:.4f}", "-t", f"{dur:.4f}",
                    "-vf", vf,
                    "-c:v", "h264_nvenc", "-preset", "p4", "-rc", "vbr", "-cq", "17", "-b:v", "0",
                ]
                if keep_audio:
                    cmd += ["-c:a", "aac", "-ar", "48000", "-ac", "2", "-b:a", "192k"]
                else:
                    cmd += ["-an"]
                cmd.append(seg_out)
                r = subprocess.run(cmd, capture_output=True, text=True)
                if r.returncode != 0:
                    raise RuntimeError(f"Ошибка на отрезке #{i+1}: {r.stderr.strip()}")
                seg_paths.append(seg_out)
                seg_durs.append(dur)

            total_dur = sum(seg_durs) - max(0.0, xfade) * max(0, len(seg_durs) - 1)
            self._set_export(progress=60, status=f"Склейка {len(seg_paths)} отрезков ({total_dur:.1f}s)...")

            master_mp4 = os.path.join(tmp_dir, "master.mp4")
            if len(seg_paths) == 1:
                shutil.copy2(seg_paths[0], master_mp4)
            elif xfade > 0.04:
                inputs = []
                for p in seg_paths:
                    inputs += ["-i", p]
                v_chain = []
                a_chain = []
                offset = 0.0
                prev_v = "[0:v]"
                prev_a = "[0:a]"
                for i in range(1, len(seg_paths)):
                    d_fade = min(xfade, seg_durs[i - 1] * 0.4, seg_durs[i] * 0.4)
                    offset += seg_durs[i - 1] - d_fade
                    nxt_v = f"[v{i}]"
                    v_chain.append(f"{prev_v}[{i}:v]xfade=transition=fade:duration={d_fade:.3f}:offset={offset:.3f}{nxt_v}")
                    prev_v = nxt_v
                    if keep_audio:
                        nxt_a = f"[a{i}]"
                        a_chain.append(f"{prev_a}[{i}:a]acrossfade=d={d_fade:.3f}{nxt_a}")
                        prev_a = nxt_a
                fc = ";".join(v_chain + a_chain)
                cmd = ["ffmpeg", "-y", "-hide_banner", "-loglevel", "error"] + inputs + [
                    "-filter_complex", fc, "-map", prev_v,
                ]
                if keep_audio:
                    cmd += ["-map", prev_a, "-c:a", "aac", "-b:a", "192k"]
                else:
                    cmd += ["-an"]
                cmd += ["-c:v", "h264_nvenc", "-preset", "p4", "-rc", "vbr", "-cq", "18", "-b:v", "0", master_mp4]
                r = subprocess.run(cmd, capture_output=True, text=True)
                if r.returncode != 0:
                    raise RuntimeError(f"Ошибка crossfade: {r.stderr.strip()}")
            else:
                list_txt = os.path.join(tmp_dir, "concat.txt")
                with open(list_txt, "w", encoding="utf-8") as f:
                    for p in seg_paths:
                        f.write(f"file '{p.replace(chr(92), '/')}'\n")
                cmd = [
                    "ffmpeg", "-y", "-hide_banner", "-loglevel", "error",
                    "-f", "concat", "-safe", "0", "-i", list_txt,
                    "-c", "copy", master_mp4,
                ]
                r = subprocess.run(cmd, capture_output=True, text=True)
                if r.returncode != 0:
                    raise RuntimeError(f"Ошибка склейки: {r.stderr.strip()}")

            self._set_export(progress=78, status=f"Финальное кодирование {ext.upper()}...")
            if fmt in ("mp4_1440", "mp4_1080"):
                cmd = [
                    "ffmpeg", "-y", "-hide_banner", "-loglevel", "error", "-i", master_mp4,
                    "-c:v", "h264_nvenc", "-preset", "p5", "-rc", "vbr", "-cq", "18", "-b:v", "0",
                    "-pix_fmt", "yuv420p", "-movflags", "+faststart",
                ]
                cmd += (["-c:a", "copy"] if keep_audio else ["-an"]) + [out_path]
            elif fmt == "mp4_1080_30":
                cmd = [
                    "ffmpeg", "-y", "-hide_banner", "-loglevel", "error", "-i", master_mp4,
                    "-c:v", "h264_nvenc", "-preset", "p5", "-rc", "vbr", "-cq", "23", "-b:v", "0",
                    "-pix_fmt", "yuv420p", "-movflags", "+faststart",
                ]
                cmd += (["-c:a", "aac", "-b:a", "128k"] if keep_audio else ["-an"]) + [out_path]
            elif fmt == "mp4_720_25mb":
                target_kbps = max(800, min(8000, int((23.0 * 8192) / max(1.0, total_dur)) - (128 if keep_audio else 0)))
                cmd = [
                    "ffmpeg", "-y", "-hide_banner", "-loglevel", "error", "-i", master_mp4,
                    "-c:v", "h264_nvenc", "-preset", "p5", "-b:v", f"{target_kbps}k",
                    "-maxrate", f"{int(target_kbps * 1.25)}k", "-bufsize", f"{target_kbps * 2}k",
                    "-pix_fmt", "yuv420p", "-movflags", "+faststart",
                ]
                cmd += (["-c:a", "aac", "-b:a", "128k"] if keep_audio else ["-an"]) + [out_path]
            elif fmt == "webm_1080":
                cmd = [
                    "ffmpeg", "-y", "-hide_banner", "-loglevel", "error", "-i", master_mp4,
                    "-c:v", "libvpx-vp9", "-crf", "28", "-b:v", "0", "-deadline", "good", "-cpu-used", "4",
                ]
                cmd += (["-c:a", "libopus", "-b:a", "128k"] if keep_audio else ["-an"]) + [out_path]
            elif fmt.startswith("gif"):
                fc = (
                    f"[0:v]fps={ofps},scale={ow}:-1:flags=lanczos,split[s0][s1];"
                    f"[s0]palettegen=max_colors=256:stats_mode=diff[p];"
                    f"[s1][p]paletteuse=dither=bayer:bayer_scale=4:diff_mode=rectangle"
                )
                cmd = ["ffmpeg", "-y", "-hide_banner", "-loglevel", "error", "-i", master_mp4, "-filter_complex", fc, out_path]
            else:
                shutil.copy2(master_mp4, out_path)
                cmd = None

            if cmd:
                r = subprocess.run(cmd, capture_output=True, text=True)
                if r.returncode != 0:
                    raise RuntimeError(f"Финальный энкодер: {r.stderr.strip()}")

            sz_mb = round(os.path.getsize(out_path) / (1024 * 1024), 2)
            self._set_export(running=False, progress=100, status="Готово!", output_file=out_filename, output_size_mb=sz_mb, error=None)
        except Exception as exc:
            self._set_export(running=False, progress=0, status="Ошибка", error=str(exc))
        finally:
            shutil.rmtree(tmp_dir, ignore_errors=True)


HTML_PAGE = r"""<!DOCTYPE html>
<html lang="ru">
<head>
<meta charset="utf-8"/>
<title>OStimGTA Multicam Montage Studio</title>
<style>
  :root {
    --bg: #0a0d13; --panel: #121722; --panel2: #182030; --panel3: #1e293b;
    --border: #263147; --pink: #ec4899; --pink2: #f472b6; --green: #22c55e;
    --red: #ef4444; --blue: #3b82f6; --purple: #a855f7; --amber: #f59e0b;
    --text: #f3f4f6; --muted: #94a3b8;
  }
  * { box-sizing: border-box; }
  html, body { margin: 0; padding: 0; height: 100%; background: var(--bg); color: var(--text); font-family: 'Segoe UI', system-ui, sans-serif; overflow: hidden; user-select: none; }
  .app { display: grid; grid-template-columns: 270px 1fr 355px; grid-template-rows: 48px 1fr; height: 100vh; }

  header {
    grid-column: 1 / 4; background: var(--panel); border-bottom: 1px solid var(--border);
    display: flex; align-items: center; justify-content: space-between; padding: 0 14px;
  }
  .brand { display: flex; align-items: center; gap: 9px; font-weight: 700; font-size: 15px; }
  .dot { width: 10px; height: 10px; border-radius: 50%; background: var(--pink); box-shadow: 0 0 10px var(--pink); }
  .stats { display: flex; gap: 10px; font-size: 12px; align-items: center; }
  .pill { background: var(--panel2); border: 1px solid var(--border); padding: 3px 10px; border-radius: 999px; color: var(--text); }
  .pill.green { border-color: #166534; color: #86efac; }
  .pill.pink { border-color: #831843; color: #f9a8d4; }

  /* Left: Scene Groups */
  .sidebar-left { background: var(--panel); border-right: 1px solid var(--border); display: flex; flex-direction: column; overflow: hidden; }
  .filters { padding: 8px; border-bottom: 1px solid var(--border); display: flex; flex-direction: column; gap: 6px; }
  .search-input {
    width: 100%; padding: 6px 9px; border-radius: 7px; border: 1px solid var(--border);
    background: var(--bg); color: var(--text); font-size: 12.5px; outline: none;
  }
  .search-input:focus { border-color: var(--pink); }
  .tabs { display: grid; grid-template-columns: repeat(3, 1fr); gap: 4px; }
  .tab {
    background: var(--panel2); border: 1px solid var(--border); color: var(--muted);
    font-size: 11px; padding: 4px 2px; border-radius: 6px; cursor: pointer; text-align: center;
  }
  .tab.active { background: rgba(236,72,153,0.2); border-color: var(--pink); color: #fff; font-weight: 600; }
  .group-list { flex: 1; overflow-y: auto; padding: 6px; }
  .group-row {
    display: flex; align-items: center; gap: 8px; padding: 7px 8px; border-radius: 8px;
    cursor: pointer; border: 1px solid transparent; margin-bottom: 3px; transition: background .1s;
  }
  .group-row:hover { background: var(--panel2); }
  .group-row.active { background: rgba(236,72,153,0.16); border-color: var(--pink); }
  .idx-badge {
    min-width: 24px; height: 22px; border-radius: 6px; background: var(--panel2);
    display: flex; align-items: center; justify-content: center; font-size: 11px; color: var(--muted); font-weight: 600;
  }
  .group-row.has-segs .idx-badge { background: rgba(34,197,94,0.22); color: #86efac; border: 1px solid #166534; }
  .group-meta { flex: 1; min-width: 0; }
  .group-title { font-size: 12.5px; font-weight: 600; white-space: nowrap; overflow: hidden; text-overflow: ellipsis; }
  .group-sub { font-size: 10.5px; color: var(--muted); display: flex; gap: 6px; align-items: center; margin-top: 1px; }
  .seg-count-badge { background: var(--pink); color: #fff; border-radius: 999px; padding: 0 6px; font-size: 10px; font-weight: 700; }

  /* Center Stage */
  .stage { display: flex; flex-direction: column; overflow: hidden; padding: 10px 14px; gap: 8px; }
  .stage-header { display: flex; align-items: center; justify-content: space-between; gap: 8px; flex-wrap: wrap; }
  .stage-title-wrap { display: flex; align-items: center; gap: 8px; min-width: 0; }
  .stage-title { font-size: 15.5px; font-weight: 700; white-space: nowrap; overflow: hidden; text-overflow: ellipsis; }
  .clip-pill {
    padding: 3px 9px; border-radius: 999px; font-size: 11.5px; font-weight: 700; color: #fff; white-space: nowrap;
  }
  .btn-group { display: flex; gap: 5px; align-items: center; flex-wrap: wrap; }

  .video-wrap {
    flex: 1; min-height: 180px; background: #000; border-radius: 10px; border: 1px solid var(--border);
    display: flex; align-items: center; justify-content: center; position: relative; overflow: hidden;
  }
  video { width: 100%; height: 100%; object-fit: contain; outline: none; cursor: pointer; }
  .hud-tc {
    position: absolute; top: 10px; left: 10px; background: rgba(10,13,19,0.78);
    border: 1px solid rgba(255,255,255,0.14); padding: 4px 10px; border-radius: 8px;
    font-family: 'Cascadia Mono', Consolas, monospace; font-size: 12px; color: #f8fafc;
    pointer-events: none; backdrop-filter: blur(5px);
  }
  .hud-edit {
    position: absolute; top: 10px; right: 10px; background: rgba(245,158,11,0.92); color: #451a03;
    padding: 4px 10px; border-radius: 8px; font-size: 11.5px; font-weight: 700; display: none;
  }

  /* Visual Scene Timeline */
  .timeline-box {
    background: var(--panel); border: 1px solid var(--border); border-radius: 10px; padding: 8px 10px;
    display: flex; flex-direction: column; gap: 6px;
  }
  .tl-top { display: flex; align-items: center; justify-content: space-between; font-size: 11.5px; color: var(--muted); gap: 8px; flex-wrap: wrap; }
  .tl-canvas-wrap {
    position: relative; height: 64px; background: #0d121d; border-radius: 7px; border: 1px solid var(--border);
    overflow: hidden; cursor: ew-resize;
  }
  #tlCanvas { width: 100%; height: 100%; display: block; }

  /* Transport & Precision Trim Bar */
  .transport-bar {
    display: flex; align-items: center; justify-content: space-between; gap: 6px; flex-wrap: wrap;
    background: var(--panel); border: 1px solid var(--border); border-radius: 10px; padding: 7px 10px;
  }
  .tc-badge {
    font-family: 'Cascadia Mono', Consolas, monospace; font-size: 12px; padding: 4px 8px;
    background: var(--bg); border: 1px solid var(--border); border-radius: 6px; color: #e2e8f0;
  }
  .tc-badge.in { border-color: #166534; color: #86efac; }
  .tc-badge.out { border-color: #831843; color: #f9a8d4; }
  .tc-badge.dur { border-color: #92400e; color: #fcd34d; font-weight: 700; }

  /* 4-Clip x Stages Matrix */
  .matrix-box {
    background: var(--panel); border: 1px solid var(--border); border-radius: 10px; padding: 8px 10px;
    display: flex; flex-direction: column; gap: 5px;
  }
  .matrix-hdr { display: flex; justify-content: space-between; align-items: center; font-size: 11.5px; color: var(--muted); }
  .matrix-grid { display: flex; flex-direction: column; gap: 4px; }
  .matrix-row { display: grid; align-items: center; gap: 4px; }
  .vid-btn {
    display: flex; align-items: center; gap: 5px; padding: 5px 7px; border-radius: 6px;
    background: var(--panel2); border: 1px solid var(--border); cursor: pointer; font-size: 11.5px; font-weight: 600;
    white-space: nowrap; overflow: hidden; text-overflow: ellipsis; text-align: left;
  }
  .vid-btn:hover { background: var(--panel3); }
  .vid-btn.active { border-color: #fff; box-shadow: 0 0 0 1px rgba(255,255,255,0.25); }
  .vid-dot { width: 8px; height: 8px; border-radius: 50%; flex-shrink: 0; }
  .stage-cell {
    height: 30px; border-radius: 6px; background: var(--panel2); border: 1px solid var(--border);
    display: flex; flex-direction: column; align-items: center; justify-content: center;
    cursor: pointer; font-size: 11px; color: var(--muted); position: relative; transition: background .08s, border-color .08s;
  }
  .stage-cell:hover { background: #243047; color: #fff; }
  .stage-cell.in-range {
    background: rgba(236,72,153,0.28); border-color: var(--pink); color: #fff; font-weight: 700;
  }
  .stage-cell.is-climax { border-style: dashed; }
  .stage-cell .st-dur { font-size: 9px; opacity: 0.72; line-height: 1; }
  .cell-dots { position: absolute; top: 2px; right: 3px; display: flex; gap: 2px; }
  .cell-dot { width: 5px; height: 5px; border-radius: 50%; background: var(--green); }

  button {
    background: var(--panel2); color: var(--text); border: 1px solid var(--border);
    padding: 6px 10px; border-radius: 7px; font-size: 12px; font-weight: 600; cursor: pointer;
    transition: all .1s; display: inline-flex; align-items: center; gap: 4px;
  }
  button:hover { border-color: #4b5563; background: #232f46; }
  button.primary { background: var(--pink); border-color: var(--pink); color: #fff; }
  button.primary:hover { background: #db2777; }
  button.green { background: #16a34a; border-color: #16a34a; color: #fff; }
  button.green:hover { background: #15803d; }
  button.amber { background: rgba(245,158,11,0.18); border-color: #b45309; color: #fcd34d; }
  button.amber:hover { background: rgba(245,158,11,0.32); }
  button.danger { background: rgba(239,68,68,0.16); border-color: #991b1b; color: #fca5a5; }
  button.sm { padding: 4px 8px; font-size: 11.5px; }
  button.xs { padding: 2px 6px; font-size: 11px; border-radius: 5px; }
  .kbd { background: #0f172a; border: 1px solid #334155; padding: 0 4px; border-radius: 4px; font-size: 10px; color: #cbd5e1; }
  .hints { font-size: 11px; color: var(--muted); display: flex; gap: 10px; flex-wrap: wrap; }

  /* Right Sidebar: Montage Playlist & Export */
  .sidebar-right { background: var(--panel); border-left: 1px solid var(--border); display: flex; flex-direction: column; overflow: hidden; }
  .sec-hdr { padding: 9px 12px; border-bottom: 1px solid var(--border); font-weight: 700; font-size: 13px; display: flex; justify-content: space-between; align-items: center; }
  .sel-toolbar {
    padding: 6px 10px; border-bottom: 1px solid var(--border); background: #0f1420;
    display: flex; align-items: center; justify-content: space-between; gap: 6px; font-size: 11px;
  }
  .sel-list { flex: 1; overflow-y: auto; padding: 7px; }
  .seg-item {
    display: flex; align-items: center; gap: 6px; padding: 6px 7px; background: var(--panel2);
    border: 1px solid var(--border); border-radius: 8px; margin-bottom: 5px; font-size: 11.5px;
    cursor: grab; transition: opacity .1s, border-color .1s;
  }
  .seg-item:active { cursor: grabbing; }
  .seg-item.editing { border-color: var(--amber); background: rgba(245,158,11,0.10); }
  .seg-item.is-reserve { opacity: 0.52; border-style: dashed; border-color: #78350f; }
  .seg-item.dragging { opacity: 0.25; }
  .seg-item.drag-over-top { box-shadow: inset 0 3px 0 0 var(--pink); }
  .seg-item.drag-over-bot { box-shadow: inset 0 -3px 0 0 var(--pink); }
  .drag-handle { color: #64748b; font-size: 12px; letter-spacing: -2px; cursor: grab; }
  .seg-vid-tag {
    padding: 2px 5px; border-radius: 4px; font-size: 10px; font-weight: 700; color: #fff; flex-shrink: 0;
  }
  .seg-info { flex: 1; min-width: 0; cursor: pointer; }
  .seg-name { font-weight: 600; white-space: nowrap; overflow: hidden; text-overflow: ellipsis; }
  .seg-sub { font-size: 10px; color: var(--muted); font-family: 'Cascadia Mono', Consolas, monospace; }
  .icon-btn { padding: 2px 5px; font-size: 11px; border-radius: 5px; }
  .icon-btn.inc { background: rgba(34,197,94,0.18); border-color: #166534; color: #86efac; }
  .icon-btn.exc { background: rgba(245,158,11,0.18); border-color: #92400e; color: #fcd34d; }

  .export-box { border-top: 1px solid var(--border); padding: 10px 12px; background: #0f1420; display: flex; flex-direction: column; gap: 7px; }
  .form-row { display: flex; align-items: center; justify-content: space-between; gap: 6px; font-size: 11.5px; }
  .form-row label { color: var(--muted); }
  select, input[type="text"], input[type="number"] {
    background: var(--bg); color: var(--text); border: 1px solid var(--border);
    border-radius: 6px; padding: 4px 7px; font-size: 11.5px;
  }
  .prog-wrap { background: var(--bg); border: 1px solid var(--border); border-radius: 7px; padding: 7px; font-size: 11.5px; display: none; }
  .prog-bar { height: 6px; background: #1f2937; border-radius: 4px; overflow: hidden; margin-top: 5px; }
  .prog-fill { height: 100%; background: linear-gradient(90deg, var(--pink), #a855f7); width: 0%; transition: width .25s; }

  /* Modals */
  .modal-bg {
    position: fixed; inset: 0; background: rgba(0,0,0,0.82); backdrop-filter: blur(4px);
    display: none; align-items: center; justify-content: center; z-index: 50;
  }
  .modal-bg.open { display: flex; }
  .modal {
    background: var(--panel); border: 1px solid var(--border); border-radius: 12px;
    padding: 14px; max-width: 92vw; max-height: 92vh; display: flex; flex-direction: column; gap: 10px;
  }
</style>
</head>
<body>
<div class="app">
  <header>
    <div class="brand"><span class="dot"></span> OStimGTA Multicam Montage Studio <span style="font-size:11px; color:var(--muted); font-weight:400;">4 клипа × 20 сцен (88 этапов)</span></div>
    <div class="stats">
      <span class="pill" id="statGroups">Сцен: 20</span>
      <span class="pill" id="statSegsAll">Отрезков: 0</span>
      <span class="pill green" id="statSegsFinal">В итог: 0</span>
      <span class="pill pink" id="statDur">Итого: 0:00.0</span>
      <button class="xs" id="btnOpenCalib" title="Настройка смещений t0 и названий 4 клипов">⏱ Калибровка 4 видео</button>
    </div>
  </header>

  <!-- LEFT: 20 Scene Groups -->
  <aside class="sidebar-left">
    <div class="filters">
      <input id="searchBox" class="search-input" placeholder="Поиск сцены (Doggy, Cowgirl, BJ...)" />
      <div class="tabs">
        <div class="tab active" data-tab="all">Все (20)</div>
        <div class="tab" data-tab="used">С отр.</div>
        <div class="tab" data-tab="empty">Пустые</div>
      </div>
    </div>
    <div class="group-list" id="groupList"></div>
  </aside>

  <!-- CENTER: Player, Visual Timeline, Transport, 4xN Matrix -->
  <main class="stage">
    <div class="stage-header">
      <div class="stage-title-wrap">
        <span class="clip-pill" id="curClipPill">M1</span>
        <div class="stage-title" id="curGroupTitle">Загрузка...</div>
      </div>
      <div class="btn-group">
        <button class="xs" id="btnSpeed" title="Скорость воспроизведения">1.0x</button>
        <button class="xs" id="btnLoop" title="Зациклить выбранный отрезок [In..Out]">Loop: ON</button>
        <button class="xs" id="btnMute" title="Звук (M)">🔊 Звук</button>
        <button class="xs" id="btnSnap" title="Скачать текущий кадр в полном 2560×1440 PNG (P)">📷 Кадр 2K <span class="kbd">P</span></button>
        <button class="xs" id="btnSyncHere" title="Привязать начало выбранного этапа к текущему кадру (калибровка t0)">⏱ Этап нач. здесь</button>
      </div>
    </div>

    <div class="video-wrap">
      <video id="player" autoplay playsinline></video>
      <div class="hud-tc" id="hudTc">00:00.000 • f0</div>
      <div class="hud-edit" id="hudEdit">✎ РЕДАКТИРОВАНИЕ ОТРЕЗКА</div>
    </div>

    <!-- Visual Scene Timeline -->
    <div class="timeline-box">
      <div class="tl-top">
        <div>
          <span style="color:var(--text); font-weight:600;" id="tlRangeLabel">Диапазон: Этапы 1–1</span>
          <span style="margin-left:8px;" id="tlWindowInfo">Окно сцены</span>
        </div>
        <div class="btn-group">
          <button class="xs" id="btnWinExpandL" title="Расширить таймлайн влево на 5с">← -5с</button>
          <button class="xs" id="btnWinReset" title="Показать ровно границы сцены">Сброс окна</button>
          <button class="xs" id="btnWinExpandR" title="Расширить таймлайн вправо на 5с">+5с →</button>
        </div>
      </div>
      <div class="tl-canvas-wrap" id="tlWrap" title="Клик/перетаскивание: перемотка | Тяните зелёный/розовый маркер: обрезка | Колёсико: ±1 кадр">
        <canvas id="tlCanvas"></canvas>
      </div>
    </div>

    <!-- Precision Transport & Cut Controls -->
    <div class="transport-bar">
      <div class="btn-group">
        <button class="xs" id="btnJumpIn" title="Прыгнуть на начало In (Shift+I)">⏮ In</button>
        <button class="xs" id="btnStepBack1s" title="-1.0 сек (Shift+←)">-1s</button>
        <button class="xs" id="btnStepBack5f" title="-5 кадров (Shift+,)">-5f</button>
        <button class="xs" id="btnStepBack1f" title="-1 кадр (, или Б)">-1f</button>
        <button class="sm" id="btnPlayPause" title="Пауза / Плей (Space)">⏸</button>
        <button class="xs" id="btnStepFwd1f" title="+1 кадр (. или Ю)">+1f</button>
        <button class="xs" id="btnStepFwd5f" title="+5 кадров (Shift+.)">+5f</button>
        <button class="xs" id="btnStepFwd1s" title="+1.0 сек (Shift+→)">+1s</button>
        <button class="xs" id="btnJumpOut" title="Прыгнуть на конец Out (Shift+O)">Out ⏭</button>
      </div>

      <div class="btn-group">
        <button class="xs" id="btnSetIn" title="Поставить начало на текущий кадр (I или [)">✂ In <span class="kbd">I</span></button>
        <span class="tc-badge in" id="badgeIn">0.000s</span>
        <span class="tc-badge dur" id="badgeDur">0.00s</span>
        <span class="tc-badge out" id="badgeOut">0.000s</span>
        <button class="xs" id="btnSetOut" title="Поставить конец на текущий кадр (O или ])">Out ✂ <span class="kbd">O</span></button>
      </div>

      <div class="btn-group">
        <button class="amber sm" id="btnUpdateSeg" style="display:none;" title="Сохранить правки в выбранный отрезок (U)">💾 Обновить <span class="kbd">U</span></button>
        <button class="xs" id="btnCancelEdit" style="display:none;" title="Выйти из редактирования (Esc)">✕</button>
        <button class="green sm" id="btnAddSeg" title="Добавить отрезок в список монтажа (Enter)">＋ В монтаж <span class="kbd">Enter</span></button>
      </div>
    </div>

    <!-- 4-Clip x Stages Matrix -->
    <div class="matrix-box">
      <div class="matrix-hdr">
        <span><b>Этапы сцены × 4 клипа</b> — клик: 1 этап • протянуть мышкой или Shift+клик: диапазон (напр. 1→3, 2→4)</span>
        <span style="color:var(--pink2);">Клавиши <span class="kbd">1</span><span class="kbd">2</span><span class="kbd">3</span><span class="kbd">4</span> — сменить клип</span>
      </div>
      <div class="matrix-grid" id="matrixGrid"></div>
    </div>

    <div class="hints">
      <span><span class="kbd">Space</span> Пауза</span>
      <span><span class="kbd">,</span>/<span class="kbd">.</span> ±1 кадр (<span class="kbd">Shift</span> ±5f)</span>
      <span><span class="kbd">←</span>/<span class="kbd">→</span> ±0.25s (<span class="kbd">Shift</span> ±1s)</span>
      <span><span class="kbd">I</span>/<span class="kbd">O</span> или <span class="kbd">[</span>/<span class="kbd">]</span> Обрезка</span>
      <span><span class="kbd">1</span>-<span class="kbd">4</span> Клипы</span>
      <span><span class="kbd">↑</span>/<span class="kbd">↓</span> Сцены</span>
      <span><span class="kbd">P</span> Скачать кадр 2K</span>
      <span><span class="kbd">Enter</span> Добавить отрезок</span>
    </div>
  </main>

  <!-- RIGHT: Montage Segments & Export -->
  <aside class="sidebar-right">
    <div class="sec-hdr">
      <span>Монтаж (отрезки)</span>
      <span id="selCountRight" style="color:var(--green)">0 / 0</span>
    </div>
    <div class="sel-toolbar">
      <select id="selSort" style="padding:3px 6px; font-size:11px;">
        <option value="">⇅ Сортировать...</option>
        <option value="active_first">В итог наверх</option>
        <option value="scene_asc">По порядку сцен</option>
        <option value="clip_asc">По клипу (M1→F1)</option>
        <option value="dur_asc">По длительности ↑</option>
        <option value="dur_desc">По длительности ↓</option>
      </select>
      <label style="color:var(--muted); cursor:pointer; display:flex; align-items:center; gap:4px; white-space:nowrap;">
        <input type="checkbox" id="chkHideReserve"/> Скрыть запас
      </label>
    </div>
    <div class="sel-list" id="segList"></div>

    <div class="export-box">
      <div style="font-weight:700; font-size:12.5px;">Сборка ролика / GIF</div>
      <div class="form-row">
        <label>Формат</label>
        <select id="expFmt">
          <option value="mp4_1440">MP4 1440p60 (оригинал 2K)</option>
          <option value="mp4_1080">MP4 1080p60 (макс. качество)</option>
          <option value="mp4_1080_30" selected>MP4 1080p30 (компактный)</option>
          <option value="mp4_720_25mb">MP4 720p60 (&lt;25 МБ Discord/Reddit)</option>
          <option value="gif_720">GIF 720p 20fps</option>
          <option value="gif_540">GIF 540p 18fps (лёгкий)</option>
          <option value="webm_1080">WebM VP9 1080p60</option>
        </select>
      </div>
      <div class="form-row">
        <label>Переход</label>
        <select id="expXfade">
          <option value="0" selected>Жёсткая склейка (0s)</option>
          <option value="0.2">Быстрый fade (0.2s)</option>
          <option value="0.35">Плавный fade (0.35s)</option>
          <option value="0.5">Длинный fade (0.5s)</option>
        </select>
      </div>
      <div class="form-row">
        <label><input type="checkbox" id="expAudio" checked/> Со звуком</label>
        <label><input type="checkbox" id="expTitles"/> Подпись сцены</label>
      </div>
      <div class="form-row">
        <label>Имя</label>
        <input id="expName" type="text" value="OStimGTA_Multicam_Promo" style="width:195px"/>
      </div>
      <button class="primary" id="btnExport" style="justify-content:center;">⚡ Собрать из активных отрезков</button>
      <div class="prog-wrap" id="progWrap">
        <div id="progText">Готовлю...</div>
        <div class="prog-bar"><div class="prog-fill" id="progFill"></div></div>
        <div id="exportDoneLinks" style="margin-top:6px; display:none;"></div>
      </div>
    </div>
  </aside>
</div>

<!-- Calibration Modal -->
<div class="modal-bg" id="calibModal">
  <div class="modal" style="width:620px;">
    <div style="display:flex; justify-content:space-between; align-items:center;">
      <strong>⏱ Калибровка старта плейлиста (t0) и названия клипов</strong>
      <button class="xs" id="btnCloseCalib">✕ Закрыть</button>
    </div>
    <div style="font-size:12px; color:var(--muted);">
      Если этапы в одном из видео смещены, подправьте <b>t0 (сек)</b> здесь — или просто перемотайте на точный кадр начала любого этапа в плеере и нажмите <b>«⏱ Этап нач. здесь»</b>.
    </div>
    <div id="calibRows" style="display:flex; flex-direction:column; gap:8px;"></div>
  </div>
</div>

<!-- Export Preview Modal -->
<div class="modal-bg" id="previewModal">
  <div class="modal" style="width:880px;">
    <div style="display:flex; justify-content:space-between; align-items:center;">
      <strong id="prevTitle">Готовый экспорт</strong>
      <button class="xs" id="btnClosePrev">✕ Закрыть</button>
    </div>
    <div id="prevBody" style="background:#000; border-radius:8px; overflow:hidden; max-height:70vh; display:flex; justify-content:center;"></div>
    <div id="prevPath" style="font-size:12px; color:var(--muted);"></div>
  </div>
</div>

<script>
let STATE = null;
let CUR_GROUP = 0;
let CUR_VID = 'm1';
let CUR_ST_FROM = 1;  // 1-based local stage number within CUR_GROUP
let CUR_ST_TO = 1;
let CUR_IN = 0;       // absolute seconds in CUR_VID
let CUR_OUT = 4;      // absolute seconds in CUR_VID
let WIN_PAD_L = 0;    // extra seconds left of scene window
let WIN_PAD_R = 0;    // extra seconds right of scene window
let EDITING_SEG_ID = null;

let FILTER_TAB = 'all';
let SPEEDS = [1.0, 0.5, 0.25, 1.5, 2.0];
let SPEED_IDX = 0;
let LOOP_ON = true;

const player = document.getElementById('player');
const tlCanvas = document.getElementById('tlCanvas');
const tlCtx = tlCanvas.getContext('2d');

async function api(url, body=null) {
  const opts = body ? { method: 'POST', headers: {'Content-Type':'application/json'}, body: JSON.stringify(body) } : {};
  const r = await fetch(url, opts);
  return await r.json();
}

function getVid(id) { return STATE.videos.find(v => v.id === id) || STATE.videos[0]; }
function getGroup(idx) { return STATE.groups[idx] || STATE.groups[0]; }
function getGroupStages(gIdx) {
  const g = getGroup(gIdx);
  return g ? g.stage_indices.map(i => STATE.stages[i]) : [];
}
function getFps() { const v = getVid(CUR_VID); return (v && v.fps) ? v.fps : 60.0; }

function fmtSec(s) {
  if (!isFinite(s) || s < 0) s = 0;
  const m = Math.floor(s / 60);
  const rem = (s % 60).toFixed(1).padStart(4, '0');
  return `${m}:${rem}`;
}
function fmtTc(s) {
  if (!isFinite(s) || s < 0) s = 0;
  const m = Math.floor(s / 60);
  const rem = (s % 60).toFixed(3).padStart(6, '0');
  return `${String(m).padStart(2,'0')}:${rem}`;
}

function getWindowBounds() {
  const v = getVid(CUR_VID);
  const g = getGroup(CUR_GROUP);
  const s0 = Math.max(0, v.t0 + g.rel_start - WIN_PAD_L);
  const s1 = Math.min(v.dur || 9999, v.t0 + g.rel_end + WIN_PAD_R);
  return [s0, Math.max(s0 + 0.5, s1)];
}

function loadVideoSourceIfNeeded(vidId, seekTo) {
  const needChange = (player.dataset.vid !== vidId);
  if (needChange) {
    player.dataset.vid = vidId;
    player.src = `/video/${encodeURIComponent(vidId)}`;
    player.playbackRate = SPEEDS[SPEED_IDX];
    player.onloadedmetadata = () => {
      if (isFinite(seekTo)) player.currentTime = seekTo;
      player.play().catch(()=>{});
    };
  } else if (isFinite(seekTo)) {
    player.currentTime = seekTo;
  }
}

function selectStageRange(vidId, groupIdx, stFrom, stTo, keepEdit=false) {
  if (!keepEdit) EDITING_SEG_ID = null;
  CUR_VID = vidId;
  CUR_GROUP = groupIdx;
  const sts = getGroupStages(groupIdx);
  const maxSt = Math.max(1, sts.length);
  CUR_ST_FROM = Math.max(1, Math.min(maxSt, Math.min(stFrom, stTo)));
  CUR_ST_TO = Math.max(1, Math.min(maxSt, Math.max(stFrom, stTo)));
  WIN_PAD_L = 0;
  WIN_PAD_R = 0;

  const v = getVid(CUR_VID);
  const sFirst = sts[CUR_ST_FROM - 1];
  const sLast = sts[CUR_ST_TO - 1];
  CUR_IN = Math.max(0, v.t0 + sFirst.rel_start);
  CUR_OUT = Math.min(v.dur || 9999, v.t0 + sLast.rel_end);

  loadVideoSourceIfNeeded(CUR_VID, CUR_IN);
  renderAll();
}

function switchClipPreserveRel(vidId) {
  if (!STATE || vidId === CUR_VID) return;
  const oldV = getVid(CUR_VID);
  const newV = getVid(vidId);
  const relCur = (player.currentTime || CUR_IN) - oldV.t0;
  const relIn = CUR_IN - oldV.t0;
  const relOut = CUR_OUT - oldV.t0;
  CUR_VID = vidId;
  CUR_IN = Math.max(0, Math.min(newV.dur - 0.1, newV.t0 + relIn));
  CUR_OUT = Math.max(CUR_IN + 0.1, Math.min(newV.dur, newV.t0 + relOut));
  const targetCur = Math.max(CUR_IN, Math.min(CUR_OUT, newV.t0 + relCur));
  loadVideoSourceIfNeeded(CUR_VID, targetCur);
  renderAll();
}

function openSegmentForEdit(seg) {
  EDITING_SEG_ID = seg.id;
  CUR_VID = seg.video_id;
  CUR_GROUP = seg.group_idx;
  CUR_ST_FROM = seg.stage_from;
  CUR_ST_TO = seg.stage_to;
  CUR_IN = seg.t_in;
  CUR_OUT = seg.t_out;
  const v = getVid(CUR_VID);
  const g = getGroup(CUR_GROUP);
  WIN_PAD_L = Math.max(0, (v.t0 + g.rel_start) - CUR_IN + 1.0);
  WIN_PAD_R = Math.max(0, CUR_OUT - (v.t0 + g.rel_end) + 1.0);
  if (CUR_IN >= v.t0 + g.rel_start) WIN_PAD_L = 0;
  if (CUR_OUT <= v.t0 + g.rel_end) WIN_PAD_R = 0;
  loadVideoSourceIfNeeded(CUR_VID, CUR_IN);
  renderAll();
}

function stepTime(deltaSec, pauseFirst=false) {
  if (pauseFirst && !player.paused) player.pause();
  const v = getVid(CUR_VID);
  const nxt = Math.max(0, Math.min(v.dur || 9999, (player.currentTime || 0) + deltaSec));
  player.currentTime = nxt;
  drawTimeline();
  updateHud();
}

function stepFrames(nFrames) {
  stepTime(nFrames / getFps(), true);
}

function setTrimPoint(which) {
  const t = player.currentTime || 0;
  if (which === 'in') {
    CUR_IN = t;
    if (CUR_OUT <= CUR_IN + 0.05) CUR_OUT = Math.min(getVid(CUR_VID).dur, CUR_IN + 1.0);
  } else {
    CUR_OUT = t;
    if (CUR_OUT <= CUR_IN + 0.05) CUR_IN = Math.max(0, CUR_OUT - 1.0);
  }
  updateTrimBadges();
  drawTimeline();
}

async function addCurrentSegment() {
  const res = await api('/api/segment/add', {
    video_id: CUR_VID,
    group_idx: CUR_GROUP,
    stage_from: CUR_ST_FROM,
    stage_to: CUR_ST_TO,
    t_in: CUR_IN,
    t_out: CUR_OUT,
  });
  if (!res.ok) { alert(res.error); return; }
  EDITING_SEG_ID = null;
  await refreshState();
}

async function updateEditingSegment() {
  if (!EDITING_SEG_ID) return;
  const g = getGroup(CUR_GROUP);
  const lbl = CUR_ST_TO !== CUR_ST_FROM ? `${g.name} (${CUR_ST_FROM}–${CUR_ST_TO})` : `${g.name} (${CUR_ST_FROM})`;
  const res = await api('/api/segment/update', {
    id: EDITING_SEG_ID,
    video_id: CUR_VID,
    group_idx: CUR_GROUP,
    stage_from: CUR_ST_FROM,
    stage_to: CUR_ST_TO,
    t_in: CUR_IN,
    t_out: CUR_OUT,
    label: lbl,
  });
  if (!res.ok) { alert(res.error); return; }
  EDITING_SEG_ID = null;
  await refreshState();
}

// Loop within [CUR_IN .. CUR_OUT]
player.addEventListener('timeupdate', () => {
  if (LOOP_ON && !player.paused && player.currentTime >= CUR_OUT) {
    player.currentTime = CUR_IN;
  }
  updateHud();
});
player.addEventListener('play', () => { document.getElementById('btnPlayPause').textContent = '⏸'; });
player.addEventListener('pause', () => { document.getElementById('btnPlayPause').textContent = '▶'; });
player.addEventListener('click', () => { player.paused ? player.play() : player.pause(); });

function updateHud() {
  const t = player.currentTime || 0;
  const fr = Math.round(t * getFps());
  const rel = t - (getVid(CUR_VID)?.t0 || 0);
  document.getElementById('hudTc').textContent = `${fmtTc(t)} • f${fr} • отн.${rel >= 0 ? '+' : ''}${rel.toFixed(2)}s`;
}

// Continuous smooth playhead redraw at 60fps
function animLoop() {
  if (STATE) drawTimeline();
  requestAnimationFrame(animLoop);
}

// ---- Render Left Group List ----
function filteredGroups() {
  const q = document.getElementById('searchBox').value.trim().toLowerCase();
  const segCounts = {};
  for (const s of STATE.segments) segCounts[s.group_idx] = (segCounts[s.group_idx] || 0) + 1;
  return STATE.groups.filter(g => {
    const cnt = segCounts[g.idx] || 0;
    if (FILTER_TAB === 'used' && cnt === 0) return false;
    if (FILTER_TAB === 'empty' && cnt > 0) return false;
    if (q) {
      const hay = `${g.idx + 1} ${g.name}`.toLowerCase();
      for (const tok of q.split(/\s+/)) if (!hay.includes(tok)) return false;
    }
    return true;
  });
}

function renderGroupList() {
  const segCounts = {};
  for (const s of STATE.segments) segCounts[s.group_idx] = (segCounts[s.group_idx] || 0) + 1;
  const el = document.getElementById('groupList');
  el.innerHTML = '';
  for (const g of filteredGroups()) {
    const cnt = segCounts[g.idx] || 0;
    const row = document.createElement('div');
    row.className = 'group-row' + (g.idx === CUR_GROUP ? ' active' : '') + (cnt > 0 ? ' has-segs' : '');
    row.innerHTML = `
      <div class="idx-badge">${String(g.idx + 1).padStart(2,'0')}</div>
      <div class="group-meta">
        <div class="group-title">${g.name}</div>
        <div class="group-sub">
          <span>${g.stage_count} эт.</span>
          <span>${g.dur.toFixed(1)}s</span>
          ${cnt > 0 ? `<span class="seg-count-badge">${cnt}</span>` : ''}
        </div>
      </div>
    `;
    row.onclick = () => selectStageRange(CUR_VID, g.idx, 1, g.stage_count);
    el.appendChild(row);
  }
}

// ---- Render 4xN Matrix (click or drag to select stage range!) ----
let MATRIX_DRAG = null; // { vid, startSt }

function renderMatrix() {
  const g = getGroup(CUR_GROUP);
  const sts = getGroupStages(CUR_GROUP);
  const grid = document.getElementById('matrixGrid');
  grid.innerHTML = '';

  const cols = `155px 38px repeat(${sts.length}, 1fr)`;

  for (const v of STATE.videos) {
    const row = document.createElement('div');
    row.className = 'matrix-row';
    row.style.gridTemplateColumns = cols;

    // Video label button
    const vb = document.createElement('button');
    vb.className = 'vid-btn' + (v.id === CUR_VID ? ' active' : '');
    vb.innerHTML = `<span class="vid-dot" style="background:${v.color}"></span><span><b>${v.short}</b> ${v.label}</span>`;
    vb.onclick = () => switchClipPreserveRel(v.id);
    row.appendChild(vb);

    // "All" button
    const allBtn = document.createElement('button');
    allBtn.className = 'xs';
    allBtn.style.justifyContent = 'center';
    allBtn.style.height = '30px';
    allBtn.textContent = 'Вся';
    allBtn.title = `Выбрать всю сцену (этапы 1–${sts.length}) в ${v.short}`;
    allBtn.onclick = () => selectStageRange(v.id, CUR_GROUP, 1, sts.length);
    row.appendChild(allBtn);

    // Stage cells
    sts.forEach((st, idx) => {
      const num = idx + 1;
      const isClimax = (idx === sts.length - 1 && sts.length > 1);
      const inRange = (v.id === CUR_VID && num >= CUR_ST_FROM && num <= CUR_ST_TO);
      // Count existing segments covering this clip + stage
      const segHits = STATE.segments.filter(s =>
        s.video_id === v.id && s.group_idx === CUR_GROUP && num >= s.stage_from && num <= s.stage_to
      ).length;

      const cell = document.createElement('div');
      cell.className = 'stage-cell' + (inRange ? ' in-range' : '') + (isClimax ? ' is-climax' : '');
      cell.title = `${v.short} • Этап ${num}${isClimax ? ' (Кульминация)' : ''} • ${st.scene_id} (${st.dur.toFixed(1)}s)`;
      cell.innerHTML = `
        <span>${isClimax ? '★ ' + num : num}</span>
        <span class="st-dur">${st.dur.toFixed(1)}s</span>
        ${segHits > 0 ? `<div class="cell-dots">${'<span class="cell-dot"></span>'.repeat(Math.min(3, segHits))}</div>` : ''}
      `;
      cell.addEventListener('mousedown', e => {
        e.preventDefault();
        if (e.shiftKey && v.id === CUR_VID) {
          selectStageRange(v.id, CUR_GROUP, CUR_ST_FROM, num);
        } else {
          MATRIX_DRAG = { vid: v.id, startSt: num };
          selectStageRange(v.id, CUR_GROUP, num, num);
        }
      });
      cell.addEventListener('mouseenter', () => {
        if (MATRIX_DRAG && MATRIX_DRAG.vid === v.id) {
          selectStageRange(v.id, CUR_GROUP, MATRIX_DRAG.startSt, num);
        }
      });
      row.appendChild(cell);
    });

    grid.appendChild(row);
  }
}
window.addEventListener('mouseup', () => { MATRIX_DRAG = null; });

// ---- Visual Scene Timeline Canvas ----
let TL_DRAG = null; // 'in' | 'out' | 'playhead'

function xToTime(clientX) {
  const r = tlCanvas.getBoundingClientRect();
  const frac = Math.max(0, Math.min(1, (clientX - r.left) / Math.max(1, r.width)));
  const [w0, w1] = getWindowBounds();
  return w0 + frac * (w1 - w0);
}

function timeToX(t, cw) {
  const [w0, w1] = getWindowBounds();
  return ((t - w0) / Math.max(0.001, w1 - w0)) * cw;
}

function drawTimeline() {
  const dpr = window.devicePixelRatio || 1;
  const rect = tlCanvas.getBoundingClientRect();
  if (rect.width < 10) return;
  const cw = Math.round(rect.width * dpr);
  const ch = Math.round(rect.height * dpr);
  if (tlCanvas.width !== cw || tlCanvas.height !== ch) {
    tlCanvas.width = cw;
    tlCanvas.height = ch;
  }
  tlCtx.save();
  tlCtx.scale(dpr, dpr);
  const W = rect.width, H = rect.height;
  tlCtx.clearRect(0, 0, W, H);

  const v = getVid(CUR_VID);
  const sts = getGroupStages(CUR_GROUP);
  const [w0, w1] = getWindowBounds();
  const toX = t => ((t - w0) / Math.max(0.001, w1 - w0)) * W;

  // 1. Stage background blocks
  sts.forEach((st, i) => {
    const x0 = toX(v.t0 + st.rel_start);
    const x1 = toX(v.t0 + st.rel_end);
    tlCtx.fillStyle = (i % 2 === 0) ? 'rgba(30,41,59,0.55)' : 'rgba(20,28,44,0.55)';
    tlCtx.fillRect(x0, 0, Math.max(1, x1 - x0), H);
    tlCtx.strokeStyle = 'rgba(148,163,184,0.22)';
    tlCtx.lineWidth = 1;
    tlCtx.beginPath(); tlCtx.moveTo(x0, 0); tlCtx.lineTo(x0, H); tlCtx.stroke();

    tlCtx.fillStyle = 'rgba(148,163,184,0.8)';
    tlCtx.font = '600 10px Segoe UI, sans-serif';
    tlCtx.fillText(`Этап ${i+1}`, x0 + 5, 13);
  });

  // 2. Existing saved segments on this clip & visible window
  const existing = STATE.segments.filter(s => s.video_id === CUR_VID && s.t_out > w0 && s.t_in < w1);
  existing.forEach((s, idx) => {
    const sx0 = Math.max(0, toX(s.t_in));
    const sx1 = Math.min(W, toX(s.t_out));
    const y = H - 10 - (idx % 2) * 5;
    tlCtx.fillStyle = s.id === EDITING_SEG_ID ? '#f59e0b' : (s.reserve ? 'rgba(245,158,11,0.45)' : 'rgba(34,197,94,0.75)');
    tlCtx.fillRect(sx0, y, Math.max(2, sx1 - sx0), 4);
  });

  // 3. Active In..Out trim selection
  const ix = toX(CUR_IN);
  const ox = toX(CUR_OUT);
  // Dim outside selection
  tlCtx.fillStyle = 'rgba(0,0,0,0.45)';
  if (ix > 0) tlCtx.fillRect(0, 18, ix, H - 18);
  if (ox < W) tlCtx.fillRect(ox, 18, W - ox, H - 18);

  // Highlight inside selection
  tlCtx.fillStyle = 'rgba(236,72,153,0.22)';
  tlCtx.fillRect(ix, 18, Math.max(1, ox - ix), H - 28);
  tlCtx.strokeStyle = 'rgba(236,72,153,0.7)';
  tlCtx.lineWidth = 1.5;
  tlCtx.strokeRect(ix, 18, Math.max(1, ox - ix), H - 28);

  // In handle (green)
  tlCtx.fillStyle = '#22c55e';
  tlCtx.fillRect(ix - 2, 16, 4, H - 16);
  tlCtx.beginPath();
  tlCtx.moveTo(ix, 16); tlCtx.lineTo(ix + 9, 16); tlCtx.lineTo(ix, 26); tlCtx.closePath();
  tlCtx.fill();

  // Out handle (pink)
  tlCtx.fillStyle = '#ec4899';
  tlCtx.fillRect(ox - 2, 16, 4, H - 16);
  tlCtx.beginPath();
  tlCtx.moveTo(ox, 16); tlCtx.lineTo(ox - 9, 16); tlCtx.lineTo(ox, 26); tlCtx.closePath();
  tlCtx.fill();

  // 4. Playhead (amber)
  const px = toX(player.currentTime || 0);
  if (px >= -2 && px <= W + 2) {
    tlCtx.fillStyle = '#facc15';
    tlCtx.fillRect(px - 1, 0, 2, H);
    tlCtx.beginPath();
    tlCtx.moveTo(px - 5, 0); tlCtx.lineTo(px + 5, 0); tlCtx.lineTo(px, 7); tlCtx.closePath();
    tlCtx.fill();
  }

  tlCtx.restore();
}

tlCanvas.addEventListener('mousedown', e => {
  const r = tlCanvas.getBoundingClientRect();
  const mx = e.clientX - r.left;
  const ix = timeToX(CUR_IN, r.width);
  const ox = timeToX(CUR_OUT, r.width);
  if (Math.abs(mx - ix) <= 10) TL_DRAG = 'in';
  else if (Math.abs(mx - ox) <= 10) TL_DRAG = 'out';
  else {
    TL_DRAG = 'playhead';
    player.currentTime = xToTime(e.clientX);
  }
  drawTimeline();
});
window.addEventListener('mousemove', e => {
  if (!TL_DRAG) return;
  const t = xToTime(e.clientX);
  if (TL_DRAG === 'in') {
    CUR_IN = Math.min(CUR_OUT - 0.05, Math.max(0, t));
    player.currentTime = CUR_IN;
    updateTrimBadges();
  } else if (TL_DRAG === 'out') {
    CUR_OUT = Math.max(CUR_IN + 0.05, Math.min(getVid(CUR_VID).dur, t));
    player.currentTime = CUR_OUT;
    updateTrimBadges();
  } else if (TL_DRAG === 'playhead') {
    player.currentTime = t;
  }
  drawTimeline();
  updateHud();
});
window.addEventListener('mouseup', () => { TL_DRAG = null; });
tlCanvas.addEventListener('wheel', e => {
  e.preventDefault();
  const dir = e.deltaY > 0 ? 1 : -1;
  stepFrames(e.shiftKey ? dir * 5 : dir);
}, { passive: false });

// ---- Render Right Montage Segment List ----
let DRAG_SEG_ID = null;

function renderSegList() {
  const hideRes = document.getElementById('chkHideReserve').checked;
  const activeSegs = STATE.segments.filter(s => !s.reserve);
  const totalDur = activeSegs.reduce((acc, s) => acc + Math.max(0, s.t_out - s.t_in), 0);

  document.getElementById('statGroups').textContent = `Сцен: ${STATE.groups.length}`;
  document.getElementById('statSegsAll').textContent = `Отрезков: ${STATE.segments.length}`;
  document.getElementById('statSegsFinal').textContent = `В итог: ${activeSegs.length}`;
  document.getElementById('selCountRight').textContent = `${activeSegs.length} в итог / ${STATE.segments.length}`;
  document.getElementById('statDur').textContent = `Итого: ${fmtSec(totalDur)}`;

  const el = document.getElementById('segList');
  el.innerHTML = '';
  const visible = STATE.segments.filter(s => !(hideRes && s.reserve));
  if (!visible.length) {
    el.innerHTML = `<div style="color:var(--muted); font-size:12px; padding:14px; text-align:center;">
      Список пуст.<br/>Выделите диапазон этапов в матрице, подрежьте <span class="kbd">I</span>/<span class="kbd">O</span> и нажмите <b>＋ В монтаж</b> (<span class="kbd">Enter</span>).
    </div>`;
    return;
  }

  let finalNum = 0;
  for (const seg of visible) {
    const v = getVid(seg.video_id);
    if (!seg.reserve) finalNum++;
    const dur = Math.max(0, seg.t_out - seg.t_in);
    const div = document.createElement('div');
    div.className = 'seg-item' + (seg.id === EDITING_SEG_ID ? ' editing' : '') + (seg.reserve ? ' is-reserve' : '');
    div.draggable = true;
    div.innerHTML = `
      <span class="drag-handle" title="Перетащите">⋮⋮</span>
      <button class="icon-btn ${seg.reserve ? 'exc' : 'inc'}" title="${seg.reserve ? 'В запасе (вернуть в итог)' : 'В итог (убрать в запас)'}">${seg.reserve ? '★' : '✓'}</button>
      <span style="color:var(--muted); font-size:10.5px; min-width:16px;">${seg.reserve ? '—' : finalNum + '.'}</span>
      <span class="seg-vid-tag" style="background:${v.color}">${v.short}</span>
      <div class="seg-info" title="Клик — открыть и подредактировать отрезок">
        <div class="seg-name">${seg.label}</div>
        <div class="seg-sub">${fmtSec(seg.t_in)}→${fmtSec(seg.t_out)} • <b>${dur.toFixed(2)}s</b></div>
      </div>
      <button class="icon-btn" title="Дублировать">⧉</button>
      <button class="icon-btn" title="Удалить" style="color:#fca5a5;">✕</button>
    `;
    div.querySelector('.seg-info').onclick = () => openSegmentForEdit(seg);
    const btns = div.querySelectorAll('button');
    btns[0].onclick = async e => {
      e.stopPropagation();
      await api('/api/segment/update', { id: seg.id, reserve: !seg.reserve });
      await refreshState();
    };
    btns[1].onclick = async e => {
      e.stopPropagation();
      await api('/api/segment/duplicate', { id: seg.id });
      await refreshState();
    };
    btns[2].onclick = async e => {
      e.stopPropagation();
      if (EDITING_SEG_ID === seg.id) EDITING_SEG_ID = null;
      await api('/api/segment/delete', { id: seg.id });
      await refreshState();
    };

    // Drag & drop reorder
    div.addEventListener('dragstart', e => {
      DRAG_SEG_ID = seg.id;
      div.classList.add('dragging');
      e.dataTransfer.effectAllowed = 'move';
      e.dataTransfer.setData('text/plain', seg.id);
    });
    div.addEventListener('dragend', () => {
      DRAG_SEG_ID = null;
      div.classList.remove('dragging');
      el.querySelectorAll('.seg-item').forEach(x => x.classList.remove('drag-over-top', 'drag-over-bot'));
    });
    div.addEventListener('dragover', e => {
      if (!DRAG_SEG_ID || DRAG_SEG_ID === seg.id) return;
      e.preventDefault();
      const r = div.getBoundingClientRect();
      const topHalf = (e.clientY - r.top) < r.height / 2;
      div.classList.toggle('drag-over-top', topHalf);
      div.classList.toggle('drag-over-bot', !topHalf);
    });
    div.addEventListener('dragleave', () => div.classList.remove('drag-over-top', 'drag-over-bot'));
    div.addEventListener('drop', async e => {
      e.preventDefault();
      const fromId = DRAG_SEG_ID || e.dataTransfer.getData('text/plain');
      const r = div.getBoundingClientRect();
      const before = (e.clientY - r.top) < r.height / 2;
      div.classList.remove('drag-over-top', 'drag-over-bot');
      if (!fromId || fromId === seg.id) return;
      const arr = STATE.segments.map(x => x.id).filter(id => id !== fromId);
      let idx = arr.indexOf(seg.id);
      if (idx < 0) return;
      if (!before) idx += 1;
      arr.splice(idx, 0, fromId);
      await api('/api/segment/reorder', { ids: arr });
      await refreshState();
    });

    el.appendChild(div);
  }
}

function updateTrimBadges() {
  const v = getVid(CUR_VID);
  const g = getGroup(CUR_GROUP);
  document.getElementById('curClipPill').textContent = `${v.short} • ${v.label}`;
  document.getElementById('curClipPill').style.background = v.color;
  document.getElementById('curGroupTitle').textContent = `#${String(g.idx + 1).padStart(2,'0')} ${g.name}`;

  const rngTxt = CUR_ST_FROM === CUR_ST_TO ? `Этап ${CUR_ST_FROM}` : `Этапы ${CUR_ST_FROM}–${CUR_ST_TO}`;
  document.getElementById('tlRangeLabel').textContent = `Выделено: ${rngTxt} (${v.short})`;
  const [w0, w1] = getWindowBounds();
  document.getElementById('tlWindowInfo').textContent = `Окно: ${fmtSec(w0)} – ${fmtSec(w1)} (${(w1 - w0).toFixed(1)}s)`;

  document.getElementById('badgeIn').textContent = `In ${fmtSec(CUR_IN)}`;
  document.getElementById('badgeOut').textContent = `Out ${fmtSec(CUR_OUT)}`;
  document.getElementById('badgeDur').textContent = `${Math.max(0, CUR_OUT - CUR_IN).toFixed(2)}s`;

  const isEd = !!EDITING_SEG_ID;
  document.getElementById('hudEdit').style.display = isEd ? 'block' : 'none';
  document.getElementById('btnUpdateSeg').style.display = isEd ? 'inline-flex' : 'none';
  document.getElementById('btnCancelEdit').style.display = isEd ? 'inline-flex' : 'none';
}

function renderAll() {
  renderGroupList();
  renderMatrix();
  renderSegList();
  updateTrimBadges();
  drawTimeline();
  updateHud();
  const act = document.querySelector('.group-row.active');
  if (act) act.scrollIntoView({ block: 'nearest' });
}

async function refreshState() {
  STATE = await api('/api/state');
  renderAll();
}

// ---- Calibration ----
function openCalibModal() {
  const wrap = document.getElementById('calibRows');
  wrap.innerHTML = '';
  for (const v of STATE.videos) {
    const row = document.createElement('div');
    row.style.cssText = 'display:grid; grid-template-columns:44px 1fr 110px 75px; gap:8px; align-items:center;';
    row.innerHTML = `
      <span class="seg-vid-tag" style="background:${v.color}; text-align:center; padding:5px;">${v.short}</span>
      <input type="text" value="${v.label}" id="cal_lbl_${v.id}"/>
      <input type="number" step="0.05" value="${v.t0}" id="cal_t0_${v.id}"/>
      <button class="sm primary">Сохр.</button>
    `;
    row.querySelector('button').onclick = async () => {
      const t0 = parseFloat(document.getElementById(`cal_t0_${v.id}`).value);
      const lbl = document.getElementById(`cal_lbl_${v.id}`).value;
      await api('/api/video/offset', { id: v.id, t0, label: lbl });
      await refreshState();
      selectStageRange(CUR_VID, CUR_GROUP, CUR_ST_FROM, CUR_ST_TO);
    };
    wrap.appendChild(row);
  }
  document.getElementById('calibModal').classList.add('open');
}

document.getElementById('btnSyncHere').onclick = async () => {
  const sts = getGroupStages(CUR_GROUP);
  const st = sts[CUR_ST_FROM - 1];
  if (!st) return;
  const curT = player.currentTime || 0;
  const newT0 = Math.max(0, curT - st.rel_start);
  await api('/api/video/offset', { id: CUR_VID, t0: newT0 });
  await refreshState();
  selectStageRange(CUR_VID, CUR_GROUP, CUR_ST_FROM, CUR_ST_TO);
};

// ---- Sort ----
document.getElementById('selSort').onchange = async e => {
  const mode = e.target.value;
  if (!mode) return;
  const arr = [...STATE.segments];
  const vidOrd = { m1: 0, m2: 1, m3: 2, f1: 3 };
  if (mode === 'active_first') arr.sort((a, b) => (a.reserve ? 1 : 0) - (b.reserve ? 1 : 0));
  else if (mode === 'scene_asc') arr.sort((a, b) => (a.group_idx - b.group_idx) || (a.stage_from - b.stage_from));
  else if (mode === 'clip_asc') arr.sort((a, b) => (vidOrd[a.video_id] - vidOrd[b.video_id]) || (a.t_in - b.t_in));
  else if (mode === 'dur_asc') arr.sort((a, b) => (a.t_out - a.t_in) - (b.t_out - b.t_in));
  else if (mode === 'dur_desc') arr.sort((a, b) => (b.t_out - b.t_in) - (a.t_out - a.t_in));
  await api('/api/segment/reorder', { ids: arr.map(x => x.id) });
  e.target.value = '';
  await refreshState();
};

// ---- Export ----
let pollTimer = null;
async function startExport() {
  const opts = {
    format: document.getElementById('expFmt').value,
    xfade: parseFloat(document.getElementById('expXfade').value),
    audio: document.getElementById('expAudio').checked,
    titles: document.getElementById('expTitles').checked,
    name: document.getElementById('expName').value,
  };
  const res = await api('/api/export', opts);
  if (!res.ok) { alert(res.error); return; }
  document.getElementById('progWrap').style.display = 'block';
  document.getElementById('exportDoneLinks').style.display = 'none';
  if (pollTimer) clearInterval(pollTimer);
  pollTimer = setInterval(pollExport, 600);
}
async function pollExport() {
  const job = await api('/api/export_status');
  document.getElementById('progFill').style.width = job.progress + '%';
  document.getElementById('progText').textContent = job.error ? ('Ошибка: ' + job.error) : `${job.status} (${job.progress}%)`;
  if (!job.running) {
    clearInterval(pollTimer);
    if (job.output_file) {
      const links = document.getElementById('exportDoneLinks');
      links.style.display = 'block';
      links.innerHTML = `<button class="green xs" onclick="openPreview('${job.output_file}', ${job.output_size_mb})">▶ Посмотреть (${job.output_size_mb} МБ)</button>`;
    }
  }
}
window.openPreview = function(fn, mb) {
  document.getElementById('prevTitle').textContent = `${fn} (${mb} МБ)`;
  document.getElementById('prevPath').textContent = `Сохранено: ${STATE.exports_dir}\\${fn}`;
  const body = document.getElementById('prevBody');
  if (fn.endsWith('.gif')) {
    body.innerHTML = `<img src="/export/${encodeURIComponent(fn)}" style="max-width:100%; max-height:68vh;"/>`;
  } else {
    body.innerHTML = `<video src="/export/${encodeURIComponent(fn)}" controls autoplay loop style="width:100%; max-height:68vh;"></video>`;
  }
  document.getElementById('previewModal').classList.add('open');
};

// ---- Wire Buttons ----
document.getElementById('btnOpenCalib').onclick = openCalibModal;
document.getElementById('btnCloseCalib').onclick = () => document.getElementById('calibModal').classList.remove('open');
document.getElementById('btnClosePrev').onclick = () => {
  document.getElementById('prevBody').innerHTML = '';
  document.getElementById('previewModal').classList.remove('open');
};
document.getElementById('btnSpeed').onclick = () => {
  SPEED_IDX = (SPEED_IDX + 1) % SPEEDS.length;
  player.playbackRate = SPEEDS[SPEED_IDX];
  document.getElementById('btnSpeed').textContent = SPEEDS[SPEED_IDX].toFixed(2).replace(/\.00$/, '.0') + 'x';
};
document.getElementById('btnLoop').onclick = () => {
  LOOP_ON = !LOOP_ON;
  document.getElementById('btnLoop').textContent = 'Loop: ' + (LOOP_ON ? 'ON' : 'OFF');
};
document.getElementById('btnMute').onclick = () => {
  player.muted = !player.muted;
  document.getElementById('btnMute').textContent = player.muted ? '🔇 Без звука' : '🔊 Звук';
};
async function downloadCurrentFrame() {
  if (!STATE) return;
  const btn = document.getElementById('btnSnap');
  const orig = btn.innerHTML;
  btn.disabled = true;
  btn.textContent = '📷 Извлекаю 2K...';
  try {
    const t = (player.currentTime || 0).toFixed(4);
    const g = getGroup(CUR_GROUP);
    const gName = (g ? g.name : 'scene').replace(/[^a-zA-Z0-9_-]+/g, '_');
    const url = `/api/frame?vid=${encodeURIComponent(CUR_VID)}&t=${t}&name=${encodeURIComponent(gName)}`;
    const r = await fetch(url);
    if (!r.ok) throw new Error('HTTP ' + r.status);
    const blob = await r.blob();
    const cd = r.headers.get('Content-Disposition') || '';
    const m = cd.match(/filename="([^"]+)"/);
    const fn = m ? m[1] : `frame_${CUR_VID}_${t}s.png`;
    const a = document.createElement('a');
    a.href = URL.createObjectURL(blob);
    a.download = fn;
    document.body.appendChild(a);
    a.click();
    setTimeout(() => { URL.revokeObjectURL(a.href); a.remove(); }, 1000);
  } catch (err) {
    alert('Ошибка сохранения кадра: ' + err);
  } finally {
    btn.disabled = false;
    btn.innerHTML = orig;
  }
}
document.getElementById('btnSnap').onclick = downloadCurrentFrame;
document.getElementById('btnWinExpandL').onclick = () => { WIN_PAD_L += 5; updateTrimBadges(); drawTimeline(); };
document.getElementById('btnWinExpandR').onclick = () => { WIN_PAD_R += 5; updateTrimBadges(); drawTimeline(); };
document.getElementById('btnWinReset').onclick = () => { WIN_PAD_L = 0; WIN_PAD_R = 0; updateTrimBadges(); drawTimeline(); };

document.getElementById('btnJumpIn').onclick = () => { player.currentTime = CUR_IN; };
document.getElementById('btnJumpOut').onclick = () => { player.currentTime = CUR_OUT; player.pause(); };
document.getElementById('btnStepBack1s').onclick = () => stepTime(-1.0);
document.getElementById('btnStepBack5f').onclick = () => stepFrames(-5);
document.getElementById('btnStepBack1f').onclick = () => stepFrames(-1);
document.getElementById('btnPlayPause').onclick = () => { player.paused ? player.play() : player.pause(); };
document.getElementById('btnStepFwd1f').onclick = () => stepFrames(1);
document.getElementById('btnStepFwd5f').onclick = () => stepFrames(5);
document.getElementById('btnStepFwd1s').onclick = () => stepTime(1.0);
document.getElementById('btnSetIn').onclick = () => setTrimPoint('in');
document.getElementById('btnSetOut').onclick = () => setTrimPoint('out');
document.getElementById('btnAddSeg').onclick = addCurrentSegment;
document.getElementById('btnUpdateSeg').onclick = updateEditingSegment;
document.getElementById('btnCancelEdit').onclick = () => { EDITING_SEG_ID = null; renderAll(); };
document.getElementById('chkHideReserve').onchange = renderSegList;
document.getElementById('btnExport').onclick = startExport;
document.getElementById('searchBox').oninput = renderGroupList;
document.querySelectorAll('.tab').forEach(t => {
  t.onclick = () => {
    document.querySelectorAll('.tab').forEach(x => x.classList.remove('active'));
    t.classList.add('active');
    FILTER_TAB = t.dataset.tab;
    renderGroupList();
  };
});

// ---- Keyboard Shortcuts (EN + RU layouts!) ----
document.addEventListener('keydown', e => {
  if (e.target.tagName === 'INPUT' || e.target.tagName === 'SELECT') return;
  if (document.getElementById('calibModal').classList.contains('open')) {
    if (e.key === 'Escape') document.getElementById('calibModal').classList.remove('open');
    return;
  }
  const k = e.key.toLowerCase();
  if (e.code === 'Space') { e.preventDefault(); player.paused ? player.play() : player.pause(); }
  // Frame stepping: , / . (and Russian б / ю)
  else if (e.code === 'Comma') { e.preventDefault(); stepFrames(e.shiftKey ? -5 : -1); }
  else if (e.code === 'Period') { e.preventDefault(); stepFrames(e.shiftKey ? 5 : 1); }
  // Fine seek: Left / Right (Ctrl = 1 frame, normal = 0.25s, Shift = 1.0s)
  else if (e.key === 'ArrowLeft') { e.preventDefault(); e.ctrlKey ? stepFrames(-1) : stepTime(e.shiftKey ? -1.0 : -0.25); }
  else if (e.key === 'ArrowRight') { e.preventDefault(); e.ctrlKey ? stepFrames(1) : stepTime(e.shiftKey ? 1.0 : 0.25); }
  // Scene group navigation: Up / Down
  else if (e.key === 'ArrowUp') {
    e.preventDefault();
    const gs = filteredGroups();
    const i = gs.findIndex(g => g.idx === CUR_GROUP);
    if (gs.length) { const ng = gs[(i <= 0 ? gs.length - 1 : i - 1)]; selectStageRange(CUR_VID, ng.idx, 1, ng.stage_count); }
  }
  else if (e.key === 'ArrowDown') {
    e.preventDefault();
    const gs = filteredGroups();
    const i = gs.findIndex(g => g.idx === CUR_GROUP);
    if (gs.length) { const ng = gs[(i < 0 || i >= gs.length - 1 ? 0 : i + 1)]; selectStageRange(CUR_VID, ng.idx, 1, ng.stage_count); }
  }
  // In / Out points: I/O or [/]
  else if (e.code === 'KeyI' || e.code === 'BracketLeft') {
    e.preventDefault();
    if (e.shiftKey) { player.currentTime = CUR_IN; } else { setTrimPoint('in'); }
  }
  else if (e.code === 'KeyO' || e.code === 'BracketRight') {
    e.preventDefault();
    if (e.shiftKey) { player.currentTime = CUR_OUT; player.pause(); } else { setTrimPoint('out'); }
  }
  // Switch between 4 clips: 1..4
  else if (e.key === '1') { e.preventDefault(); switchClipPreserveRel('m1'); }
  else if (e.key === '2') { e.preventDefault(); switchClipPreserveRel('m2'); }
  else if (e.key === '3') { e.preventDefault(); switchClipPreserveRel('m3'); }
  else if (e.key === '4') { e.preventDefault(); switchClipPreserveRel('f1'); }
  // J / K / L shuttle
  else if (e.code === 'KeyK') { e.preventDefault(); player.pause(); }
  else if (e.code === 'KeyJ') { e.preventDefault(); stepTime(-0.5); }
  else if (e.code === 'KeyL') { e.preventDefault(); stepTime(0.5); }
  // Mute & Full-res frame snapshot
  else if (e.code === 'KeyM') { e.preventDefault(); document.getElementById('btnMute').click(); }
  else if (e.code === 'KeyP') { e.preventDefault(); downloadCurrentFrame(); }
  // Add / Update segment
  else if (e.key === 'Enter') { e.preventDefault(); addCurrentSegment(); }
  else if (e.code === 'KeyU' && EDITING_SEG_ID) { e.preventDefault(); updateEditingSegment(); }
  else if (e.key === 'Escape' && EDITING_SEG_ID) { e.preventDefault(); EDITING_SEG_ID = null; renderAll(); }
});

(async () => {
  await refreshState();
  if (STATE.groups.length) {
    selectStageRange('m1', 0, 1, STATE.groups[0].stage_count);
  }
  requestAnimationFrame(animLoop);
})();
</script>
</body>
</html>
"""


def make_handler(app: AppState):
    class Handler(BaseHTTPRequestHandler):
        def log_message(self, format, *args):
            pass

        def send_json(self, obj, code=200):
            body = json.dumps(obj, ensure_ascii=False).encode("utf-8")
            self.send_response(code)
            self.send_header("Content-Type", "application/json; charset=utf-8")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

        def send_file_range(self, filepath: str):
            if not os.path.isfile(filepath):
                self.send_error(HTTPStatus.NOT_FOUND)
                return
            file_size = os.path.getsize(filepath)
            ctype = mimetypes.guess_type(filepath)[0] or "video/mp4"
            rng = self.headers.get("Range")
            if rng and rng.startswith("bytes="):
                m = re.match(r"bytes=(\d+)-(\d*)", rng)
                if m:
                    start = int(m.group(1))
                    end = int(m.group(2)) if m.group(2) else file_size - 1
                    end = min(end, file_size - 1)
                    if start > end or start >= file_size:
                        self.send_error(HTTPStatus.REQUESTED_RANGE_NOT_SATISFIABLE)
                        return
                    length = end - start + 1
                    self.send_response(HTTPStatus.PARTIAL_CONTENT)
                    self.send_header("Content-Type", ctype)
                    self.send_header("Accept-Ranges", "bytes")
                    self.send_header("Content-Range", f"bytes {start}-{end}/{file_size}")
                    self.send_header("Content-Length", str(length))
                    self.end_headers()
                    with open(filepath, "rb") as f:
                        f.seek(start)
                        rem = length
                        while rem > 0:
                            chunk = f.read(min(512 * 1024, rem))
                            if not chunk:
                                break
                            try:
                                self.wfile.write(chunk)
                            except (BrokenPipeError, ConnectionResetError, ConnectionAbortedError):
                                return
                            rem -= len(chunk)
                    return

            self.send_response(HTTPStatus.OK)
            self.send_header("Content-Type", ctype)
            self.send_header("Accept-Ranges", "bytes")
            self.send_header("Content-Length", str(file_size))
            self.end_headers()
            with open(filepath, "rb") as f:
                while True:
                    chunk = f.read(512 * 1024)
                    if not chunk:
                        break
                    try:
                        self.wfile.write(chunk)
                    except (BrokenPipeError, ConnectionResetError, ConnectionAbortedError):
                        return

        def do_GET(self):
            parsed = urllib.parse.urlparse(self.path)
            path = parsed.path
            if path == "/" or path == "/index.html":
                body = HTML_PAGE.encode("utf-8")
                self.send_response(200)
                self.send_header("Content-Type", "text/html; charset=utf-8")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)
                return
            if path == "/api/state":
                self.send_json(app.get_snapshot())
                return
            if path == "/api/export_status":
                with app.lock:
                    self.send_json(dict(app.export_job))
                return
            if path.startswith("/video/"):
                vid = urllib.parse.unquote(path[len("/video/"):])
                v = app.get_video(vid)
                if not v:
                    self.send_error(404)
                    return
                self.send_file_range(v["path"])
                return
            if path.startswith("/export/"):
                fn = os.path.basename(urllib.parse.unquote(path[len("/export/"):]))
                self.send_file_range(os.path.join(app.exports_dir, fn))
                return
            if path == "/api/frame":
                qs = urllib.parse.parse_qs(parsed.query)
                vid = (qs.get("vid") or [""])[0]
                t_val = float((qs.get("t") or ["0"])[0])
                gname = re.sub(r"[^a-zA-Z0-9_-]+", "_", (qs.get("name") or ["scene"])[0]).strip("_") or "scene"
                v = app.get_video(vid)
                if not v or not os.path.isfile(v["path"]):
                    self.send_error(404)
                    return
                t_val = max(0.0, min(v["dur"] if v["dur"] > 0 else 99999.0, t_val))
                pre = max(0.0, t_val - 2.0)
                post = t_val - pre
                cmd = [
                    "ffmpeg", "-hide_banner", "-loglevel", "error",
                    "-ss", f"{pre:.4f}", "-i", v["path"],
                    "-ss", f"{post:.4f}", "-frames:v", "1",
                    "-f", "image2pipe", "-vcodec", "png", "-",
                ]
                res = subprocess.run(cmd, capture_output=True)
                if res.returncode != 0 or not res.stdout:
                    self.send_error(500)
                    return
                mm = int(t_val // 60)
                ss = t_val % 60
                dl_name = f"OStimGTA_{v['short']}_{gname}_{mm:02d}m{ss:05.2f}s.png".replace(".", "_")[:-4] + ".png"
                self.send_response(200)
                self.send_header("Content-Type", "image/png")
                self.send_header("Content-Disposition", f'attachment; filename="{dl_name}"')
                self.send_header("Content-Length", str(len(res.stdout)))
                self.end_headers()
                self.wfile.write(res.stdout)
                return
            self.send_error(404)

        def do_POST(self):
            length = int(self.headers.get("Content-Length", "0"))
            raw = self.rfile.read(length) if length > 0 else b"{}"
            try:
                body = json.loads(raw.decode("utf-8"))
            except Exception:
                body = {}
            path = urllib.parse.urlparse(self.path).path
            if path == "/api/segment/add":
                ok, msg, seg = app.add_segment(body)
                self.send_json({"ok": ok, "error": None if ok else msg, "segment": seg})
                return
            if path == "/api/segment/update":
                ok, msg = app.update_segment(body)
                self.send_json({"ok": ok, "error": None if ok else msg})
                return
            if path == "/api/segment/delete":
                ok, msg = app.delete_segment(str(body.get("id", "")))
                self.send_json({"ok": ok, "error": None if ok else msg})
                return
            if path == "/api/segment/duplicate":
                ok, msg, seg = app.duplicate_segment(str(body.get("id", "")))
                self.send_json({"ok": ok, "error": None if ok else msg, "segment": seg})
                return
            if path == "/api/segment/reorder":
                app.reorder_segments(body.get("ids") or [])
                self.send_json({"ok": True})
                return
            if path == "/api/video/offset":
                ok, msg = app.set_video_offset(str(body.get("id", "")), body.get("t0"), body.get("label"))
                self.send_json({"ok": ok, "error": None if ok else msg})
                return
            if path == "/api/export":
                ok, msg = app.start_export(body)
                self.send_json({"ok": ok, "error": None if ok else msg})
                return
            self.send_error(404)

    return Handler


def main():
    ap = argparse.ArgumentParser(description="OStimGTA Multicam Montage Studio")
    ap.add_argument("--dir", default=DEFAULT_PROJECT_DIR)
    ap.add_argument("--playlist", default=DEFAULT_PLAYLIST)
    ap.add_argument("--track", default=DEFAULT_CAM_TRACK)
    ap.add_argument("--port", type=int, default=8766)
    args = ap.parse_args()

    app = AppState(args.dir, args.playlist, args.track)
    srv = ThreadingHTTPServer(("127.0.0.1", args.port), make_handler(app))
    print(f"[MulticamStudio] Serving on http://127.0.0.1:{args.port} ({len(app.groups)} scenes, {len(app.stages)} stages)")
    for v in app.videos:
        print(f"  [{v['short']}] {v['label']} -> {os.path.basename(v['path'])} (dur={v['dur']}s, t0={v['t0']}s, exists={v['exists']})")
    try:
        srv.serve_forever()
    except KeyboardInterrupt:
        pass


if __name__ == "__main__":
    main()
